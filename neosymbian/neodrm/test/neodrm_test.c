/* SPDX-License-Identifier: Apache-2.0 */
/* neodrm's translations against the mock LDD, through the calls Mesa makes (test/run.sh). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include "msm_drm.h"
#include "../neodrm.h"
#include "neodrm_mock.h"
#include "neosymbian_hooks.h"

static int failures, checks;
#define CHECK(c)                                                                                                     \
   do {                                                                                                              \
      checks++;                                                                                                      \
      if (!(c)) {                                                                                                    \
         failures++;                                                                                                 \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);                                                     \
      }                                                                                                              \
   } while (0)

/* libsync's (util/libsync.h) */
struct sync_merge_data { char name[32]; int32_t fd2, fence; uint32_t flags, pad; };
struct sync_file_info { char name[32]; int32_t status; uint32_t flags, num_fences, pad; uint64_t sync_fence_info; };
#define SYNC_IOC_MERGE _IOWR('>', 3, struct sync_merge_data)
#define SYNC_IOC_FILE_INFO _IOWR('>', 4, struct sync_file_info)
/* the same request in Linux _IOC encoding: dir in bits 30-31, size in 16-29 */
#define LINUX_IOWR(nr, size) ((3u << 30) | ((unsigned)(size) << 16) | ('d' << 8) | (nr))

static int64_t mono_ns(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static bool near(int64_t a, int64_t b) { return a > b - 200000000 && a < b + 200000000; }

static int open_dev(void) { return neosymbian_open(NEODRM_RENDER_NODE, O_RDWR | O_CLOEXEC); }

static uint64_t param(int fd, uint32_t p)
{
   struct drm_msm_param req = {.pipe = MSM_PIPE_3D0, .param = p};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &req, sizeof(req)) == 0);
   return req.value;
}

static uint32_t gem_new(int fd, uint64_t size, uint32_t flags)
{
   struct drm_msm_gem_new req = {.size = size, .flags = flags};
   return drmCommandWriteRead(fd, DRM_MSM_GEM_NEW, &req, sizeof(req)) == 0 ? req.handle : 0;
}

static uint64_t gem_info(int fd, uint32_t handle, uint32_t info)
{
   struct drm_msm_gem_info req = {.handle = handle, .info = info};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_INFO, &req, sizeof(req)) == 0);
   return req.value;
}

static void gem_close(int fd, uint32_t handle)
{
   struct drm_gem_close req = {.handle = handle};
   CHECK(drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &req) == 0);
}

static uint32_t queue_new(int fd)
{
   struct drm_msm_submitqueue q = {.flags = 0, .prio = 0};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_SUBMITQUEUE_NEW, &q, sizeof(q)) == 0);
   return q.id;
}

static void test_device(void)
{
   drmDevicePtr devs[4];
   CHECK(drmGetDevices2(0, NULL, 0) == 1);
   CHECK(drmGetDevices2(0, devs, 4) == 1);
   CHECK(devs[0]->available_nodes == 1 << DRM_NODE_RENDER);
   CHECK(strcmp(devs[0]->nodes[DRM_NODE_RENDER], NEODRM_RENDER_NODE) == 0);
   CHECK(mock.channel_open == 0); /* the probe closes the channel again */

   int fd = open_dev();
   CHECK(fd >= 0 && mock.channel_open == 1);
   drmVersionPtr v = drmGetVersion(fd);
   CHECK(v && strcmp(v->name, "msm") == 0 && v->version_major == 1 && v->version_minor == 12);
   drmFreeVersion(v);
   drmDevicePtr d;
   CHECK(drmGetDevice2(fd, 0, &d) == 0 && drmDevicesEqual(d, devs[0]));
   drmFreeDevice(&d);
   drmFreeDevices(devs, 1);
   char *name = drmGetRenderDeviceNameFromFd(fd);
   CHECK(name && strcmp(name, NEODRM_RENDER_NODE) == 0);
   free(name);
   CHECK(drmGetPrimaryDeviceNameFromFd(fd) == NULL);

   uint64_t cap = 0;
   CHECK(drmGetCap(fd, DRM_CAP_SYNCOBJ, &cap) == 0 && cap == 1);
   CHECK(drmGetCap(fd, DRM_CAP_PRIME, &cap) == 0 && cap == 3);
   CHECK(drmGetCap(fd, 0x9999, &cap) == -1 && errno == EINVAL);

   /* os_dupfd_cloexec: F_DUPFD_CLOEXEC as Linux numbers it, then the fd behaves as the same open file */
   int fd2 = neosymbian_fcntl(fd, 1030, 3);
   CHECK(fd2 >= 0 && fd2 != fd);
   struct stat s1, s2;
   CHECK(neosymbian_fstat(fd, &s1) == 0 && neosymbian_fstat(fd2, &s2) == 0);
   CHECK(s1.st_ino == s2.st_ino && S_ISCHR(s1.st_mode) && (s1.st_rdev & 0xff) == 128);
   CHECK(neosymbian_fcntl(fd2, F_GETFD) == FD_CLOEXEC);
   int fd3 = neosymbian_dup(fd);
   CHECK(fd3 >= 0);
   CHECK(neosymbian_close(fd) == 0);
   CHECK(param(fd2, MSM_PARAM_GPU_ID) == 615); /* still open through the dup */
   CHECK(neosymbian_close(fd2) == 0 && neosymbian_close(fd3) == 0);
   CHECK(mock.channel_open == 0);
   CHECK(neosymbian_close(fd3) == -1 && errno == EBADF);

   /* fds that are not ours go on to libc */
   int p[2];
   CHECK(pipe(p) == 0);
   CHECK(neosymbian_close(p[0]) == 0 && neosymbian_close(p[1]) == 0);
   CHECK(drmGetVersion(p[0]) == NULL);

   mock.fail_open = true;
   CHECK(drmGetDevices2(0, NULL, 0) == 0); /* no driver: no device */
   CHECK(open_dev() == -1);
   mock.fail_open = false;
}

static void test_params(int fd)
{
   CHECK(param(fd, MSM_PARAM_CHIP_ID) == 0x06010500);
   CHECK(param(fd, MSM_PARAM_GMEM_SIZE) == 512 * 1024);
   CHECK(param(fd, MSM_PARAM_VA_SIZE) == 0xfff00000ULL);
   /* drmIoctl decodes by command index: the BSD-encoded and the Linux-encoded request both reach GET_PARAM */
   struct drm_msm_param req = {.pipe = MSM_PIPE_3D0, .param = MSM_PARAM_GPU_ID};
   CHECK(drmIoctl(fd, DRM_IOCTL_MSM_GET_PARAM, &req) == 0 && req.value == 615);
   req.value = 0;
   CHECK(drmIoctl(fd, LINUX_IOWR(DRM_COMMAND_BASE + DRM_MSM_GET_PARAM, sizeof(req)), &req) == 0 && req.value == 615);
   CHECK(neosymbian_ioctl(fd, DRM_IOCTL_MSM_GET_PARAM, &req) == 0 && mock.last_fn == NEO_GPU_GET_PARAM);
   CHECK(drmIoctl(fd, _IOWR('x', 0x40, struct drm_msm_param), &req) == -1 && errno == ENOTTY);
   req.param = 0x77;
   CHECK(drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &req, sizeof(req)) == -EINVAL);
   struct drm_msm_param set = {.pipe = MSM_PIPE_3D0, .param = MSM_PARAM_COMM, .value = (uintptr_t) "egl", .len = 3};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_SET_PARAM, &set, sizeof(set)) == 0 && mock.last_fn == NEO_GPU_SET_PARAM);
   CHECK(drmCommandWrite(fd, DRM_MSM_VM_BIND, &req, sizeof(req)) == -EINVAL);
}

static void test_gem(int fd)
{
   CHECK(gem_new(fd, 4096, MSM_BO_CACHED_COHERENT) == 0); /* refused: freedreno falls back to WC */
   uint32_t c = gem_new(fd, 4096, MSM_BO_CACHED); /* GL5: staging read-backs, kernel-maintained */
   CHECK(c && mock.bo[c - 1].flags == MSM_BO_CACHED);
   gem_close(fd, c);
   uint32_t h = gem_new(fd, 8192, MSM_BO_WC);
   CHECK(h && mock.bo[h - 1].flags == MSM_BO_WC && mock.bo[h - 1].size == 8192);
   CHECK(gem_info(fd, h, MSM_INFO_GET_IOVA) == 0x100000000ULL + (h - 1) * 0x1000000ULL);
   struct drm_msm_gem_info name = {.handle = h, .info = MSM_INFO_SET_NAME, .value = (uintptr_t) "ring", .len = 4};
   CHECK(drmCommandWrite(fd, DRM_MSM_GEM_INFO, &name, sizeof(name)) == 0 && strcmp(mock.bo[h - 1].name, "ring") == 0);

   /* the mmap offset is a chunk handle; asking twice gives the same one and leaves one open */
   uint64_t off = gem_info(fd, h, MSM_INFO_GET_OFFSET);
   CHECK(gem_info(fd, h, MSM_INFO_GET_OFFSET) == off);
   CHECK(mock_open_handles() == 1);
   uint32_t *p = neosymbian_mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off);
   CHECK(p != MAP_FAILED && (void *)p == mock.bo[h - 1].mem);
   p[0] = 0xc0ffee;
   CHECK(*(uint32_t *)mock.bo[h - 1].mem == 0xc0ffee);
   CHECK(neosymbian_mmap(NULL, 16384, PROT_READ, MAP_SHARED, fd, (off_t)off) == MAP_FAILED); /* past the end */
   CHECK(neosymbian_munmap(p, 8192) == 0);

   /* CPU_PREP: msm's absolute CLOCK_MONOTONIC time becomes the time left */
   int64_t t = mono_ns() + 1000000000;
   struct drm_msm_gem_cpu_prep prep = {.handle = h, .op = MSM_PREP_READ};
   prep.timeout.tv_sec = t / 1000000000;
   prep.timeout.tv_nsec = t % 1000000000;
   CHECK(drmCommandWrite(fd, DRM_MSM_GEM_CPU_PREP, &prep, sizeof(prep)) == 0);
   CHECK(mock.last_fn == NEO_GPU_GEM_CPU_PREP && near(mock.last_timeout, 1000000000));
   struct drm_msm_gem_cpu_fini fini = {.handle = h};
   CHECK(drmCommandWrite(fd, DRM_MSM_GEM_CPU_FINI, &fini, sizeof(fini)) == 0);
   struct drm_msm_gem_madvise madv = {.handle = h, .madv = MSM_MADV_WILLNEED};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_MADVISE, &madv, sizeof(madv)) == 0 && madv.retained == 1);

   gem_close(fd, h);
   CHECK(mock_live_bos() == 0 && mock_open_handles() == 0); /* the chunk handle went with it */
   struct drm_gem_close bad = {.handle = h};
   CHECK(drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &bad) == -1 && errno == ENOENT);
}

/* A buffer freed on one thread while another makes one: the LDD hands out the lowest free GEM handle at once, so the
 * new buffer can get the closing one's handle before neodrm forgets that handle's chunk. The new buffer's map must be
 * its own chunk, still open once the close is done. */
static int race_fd;
static uint32_t race_h;
static uint64_t race_off;
static void race_new_buffer(void)
{
   race_h = gem_new(race_fd, 4096, MSM_BO_WC);
   race_off = gem_info(race_fd, race_h, MSM_INFO_GET_OFFSET);
}

static void test_gem_close_race(int fd)
{
   uint32_t h = gem_new(fd, 8192, MSM_BO_WC);
   gem_info(fd, h, MSM_INFO_GET_OFFSET);
   race_fd = fd;
   mock.during_gem_close = race_new_buffer;
   gem_close(fd, h);
   CHECK(race_h == h); /* the handle was reused */
   void *p = neosymbian_mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)race_off);
   CHECK(p != MAP_FAILED && p == mock.bo[race_h - 1].mem);
   CHECK(mock_open_handles() == 1);
   gem_close(fd, race_h);
   CHECK(mock_live_bos() == 0 && mock_open_handles() == 0);
}

static int submit(int fd, struct drm_msm_gem_submit *req)
{
   return drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, req, sizeof(*req));
}

static void test_submit(int fd)
{
   uint32_t q = queue_new(fd);
   uint32_t ring = gem_new(fd, 4096, MSM_BO_WC | MSM_BO_GPU_READONLY), tex = gem_new(fd, 65536, MSM_BO_WC);
   struct drm_msm_gem_submit_bo bos[2] = {
      {.flags = MSM_SUBMIT_BO_READ, .handle = ring},
      {.flags = MSM_SUBMIT_BO_READ | MSM_SUBMIT_BO_WRITE, .handle = tex},
   };
   struct drm_msm_gem_submit_cmd cmds[2] = {
      {.type = MSM_SUBMIT_CMD_BUF, .submit_idx = 0, .submit_offset = 0, .size = 256},
      {.type = MSM_SUBMIT_CMD_BUF, .submit_idx = 0, .submit_offset = 512, .size = 128},
   };
   struct drm_msm_gem_submit req = {
      .flags = MSM_PIPE_3D0 | MSM_SUBMIT_FENCE_FD_OUT, .nr_bos = 2, .nr_cmds = 2,
      .bos = (uintptr_t)bos, .cmds = (uintptr_t)cmds, .fence_fd = -1, .queueid = q,
   };
   CHECK(submit(fd, &req) == 0);
   CHECK(req.fence == 1 && req.fence_fd >= 0);
   CHECK(mock.submit.flags == (MSM_PIPE_3D0 | MSM_SUBMIT_SYNCOBJ_OUT) && mock.submit.queue_id == q && mock.submit.fence_fd == -1);
   CHECK(mock.submit.nr_bos == 2 && mock.bos[1].handle == tex && mock.bos[1].flags == bos[1].flags);
   CHECK(mock.submit.nr_cmds == 2 && mock.cmds[1].type == MSM_SUBMIT_CMD_BUF && mock.cmds[1].submit_offset == 512 &&
         mock.cmds[1].size == 128 && mock.cmds[1].nr_relocs == 0);
   CHECK(mock.submit.nr_in_syncobjs == 0 && mock.submit.nr_out_syncobjs == 1);

   /* the out fence is a sync file: poll (sync_wait) sees it retire */
   int out = req.fence_fd;
   struct pollfd pfd = {.fd = out, .events = POLLIN};
   CHECK(neosymbian_poll(&pfd, 1, 100) == 1 && pfd.revents == POLLIN);

   /* FENCE_FD_IN plus the caller's own sync objects (SYNCOBJ_IN/OUT, a 24-byte stride) */
   uint32_t so_in = 0, so_out = 0;
   CHECK(drmSyncobjCreate(fd, DRM_SYNCOBJ_CREATE_SIGNALED, &so_in) == 0 && drmSyncobjCreate(fd, 0, &so_out) == 0);
   struct { struct drm_msm_syncobj s; uint64_t extra; } in[1] = {{{.handle = so_in}, 0}},
                                                                   outs[1] = {{{.handle = so_out}, 0}};
   req = (struct drm_msm_gem_submit){
      .flags = MSM_PIPE_3D0 | MSM_SUBMIT_FENCE_FD_IN | MSM_SUBMIT_SYNCOBJ_IN | MSM_SUBMIT_SYNCOBJ_OUT,
      .nr_bos = 2, .nr_cmds = 1, .bos = (uintptr_t)bos, .cmds = (uintptr_t)cmds, .fence_fd = out, .queueid = q,
      .in_syncobjs = (uintptr_t)in, .out_syncobjs = (uintptr_t)outs, .nr_in_syncobjs = 1, .nr_out_syncobjs = 1,
      .syncobj_stride = sizeof(in[0]),
   };
   CHECK(submit(fd, &req) == 0 && req.fence == 2);
   CHECK(mock.submit.nr_in_syncobjs == 2 && mock.in[1].handle == so_in);
   CHECK(mock.submit.nr_out_syncobjs == 1 && mock.out[0].handle == so_out);
   CHECK(mock.syncobj[so_out - 1].fence == 2);
   CHECK(mock.submit.flags == (MSM_PIPE_3D0 | MSM_SUBMIT_SYNCOBJ_IN | MSM_SUBMIT_SYNCOBJ_OUT));

   /* relocs are refused (softpin only), and a failed submit leaves no sync file behind */
   int before = mock_live_syncobjs();
   cmds[0].nr_relocs = 1;
   req = (struct drm_msm_gem_submit){
      .flags = MSM_PIPE_3D0 | MSM_SUBMIT_FENCE_FD_OUT, .nr_bos = 2, .nr_cmds = 1, .bos = (uintptr_t)bos,
      .cmds = (uintptr_t)cmds, .fence_fd = -1, .queueid = q,
   };
   CHECK(submit(fd, &req) == -EINVAL && mock_live_syncobjs() == before);
   cmds[0].nr_relocs = 0;

   /* WAIT_FENCE: times out until the fence retires */
   mock.auto_retire = false;
   req = (struct drm_msm_gem_submit){
      .flags = MSM_PIPE_3D0, .nr_bos = 2, .nr_cmds = 1, .bos = (uintptr_t)bos, .cmds = (uintptr_t)cmds,
      .queueid = q,
   };
   CHECK(submit(fd, &req) == 0 && req.fence == 3);
   int64_t t = mono_ns() + 2000000000;
   struct drm_msm_wait_fence w = {.fence = 3, .queueid = q};
   w.timeout.tv_sec = t / 1000000000;
   w.timeout.tv_nsec = t % 1000000000;
   CHECK(drmCommandWrite(fd, DRM_MSM_WAIT_FENCE, &w, sizeof(w)) == -ETIMEDOUT);
   CHECK(near(mock.last_timeout, 2000000000));
   mock_retire();
   CHECK(drmCommandWrite(fd, DRM_MSM_WAIT_FENCE, &w, sizeof(w)) == 0);
   mock.auto_retire = true;

   /* submit queues */
   uint32_t faults = 99;
   struct drm_msm_submitqueue_query qq = {.data = (uintptr_t)&faults, .id = q, .param = MSM_SUBMITQUEUE_PARAM_FAULTS,
                                          .len = sizeof(faults)};
   CHECK(drmCommandWriteRead(fd, DRM_MSM_SUBMITQUEUE_QUERY, &qq, sizeof(qq)) == 0 && faults == 0);
   CHECK(drmCommandWrite(fd, DRM_MSM_SUBMITQUEUE_CLOSE, &q, sizeof(q)) == 0 && !mock.queue[q]);

   CHECK(neosymbian_close(out) == 0);
   CHECK(drmSyncobjDestroy(fd, so_in) == 0 && drmSyncobjDestroy(fd, so_out) == 0);
   gem_close(fd, ring);
   gem_close(fd, tex);
}

static void test_syncobj(int fd)
{
   uint32_t a = 0, b = 0;
   CHECK(drmSyncobjCreate(fd, DRM_SYNCOBJ_CREATE_SIGNALED, &a) == 0 && drmSyncobjCreate(fd, 0, &b) == 0);
   uint32_t first = 9;
   CHECK(drmSyncobjWait(fd, &a, 1, INT64_MAX, 0, &first) == 0 && first == 0);
   CHECK(mock.last_timeout == INT64_MAX); /* "forever" saturates */
   CHECK(drmSyncobjReset(fd, &a, 1) == 0);
   CHECK(drmSyncobjWait(fd, &a, 1, mono_ns(), DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, NULL) == -ETIME);
   CHECK(drmSyncobjSignal(fd, &a, 1) == 0);
   uint32_t ab[2] = {b, a};
   CHECK(drmSyncobjWait(fd, ab, 2, mono_ns(), DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, &first) == 0 && first == 1);
   CHECK(drmSyncobjWait(fd, ab, 2, mono_ns(),
                        DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, NULL) == -ETIME);
   uint64_t pt = 1, pts[2] = {0, 0};
   CHECK(drmSyncobjTimelineSignal(fd, &b, &pt, 1) == 0);
   CHECK(drmSyncobjQuery(fd, ab, pts, 2) == 0 && pts[0] == 1 && pts[1] == 1);
   CHECK(drmSyncobjTimelineWait(fd, ab, pts, 2, mono_ns(), DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL) == 0);

   /* sync files: export a snapshot, import it into another sync object */
   int sf = -1;
   CHECK(drmSyncobjExportSyncFile(fd, a, &sf) == 0 && sf >= 0);
   CHECK(mock_open_handles() == 0); /* the export handle was closed after the import */
   CHECK(drmSyncobjReset(fd, &b, 1) == 0);
   CHECK(drmSyncobjImportSyncFile(fd, b, sf) == 0);
   CHECK(drmSyncobjWait(fd, &b, 1, mono_ns(), 0, NULL) == 0);
   struct pollfd pfd = {.fd = sf, .events = POLLIN};
   CHECK(neosymbian_poll(&pfd, 1, -1) == 1 && pfd.revents == POLLIN && mock.last_timeout == INT64_MAX);
   CHECK(drmSyncobjTransfer(fd, b, 0, a, 0, 0) == 0);

   /* opaque sync-object fds are not in uAPI v1 */
   int ofd;
   CHECK(drmSyncobjHandleToFD(fd, a, &ofd) == -1 && errno == EINVAL);
   uint32_t h;
   CHECK(drmSyncobjFDToHandle(fd, sf, &h) == -1 && errno == EINVAL);

   /* an unsignalled sync file polls as not ready */
   mock.auto_retire = false;
   uint32_t c;
   CHECK(drmSyncobjCreate(fd, 0, &c) == 0);
   mock.syncobj[c - 1] = (struct mock_syncobj){true, true, 77};
   int sf2;
   CHECK(drmSyncobjExportSyncFile(fd, c, &sf2) == 0);
   pfd.fd = sf2;
   pfd.revents = 0;
   CHECK(neosymbian_poll(&pfd, 1, 10) == 0 && mock.last_timeout == 10000000);

   /* SYNC_IOC_MERGE: a sync file for both; FILE_INFO counts them */
   struct sync_merge_data m = {.fd2 = sf2};
   CHECK(neosymbian_ioctl(sf, SYNC_IOC_MERGE, &m) == 0 && m.fence >= 0);
   struct sync_file_info info = {0};
   CHECK(neosymbian_ioctl(m.fence, SYNC_IOC_FILE_INFO, &info) == 0 && info.num_fences == 2 && info.status == 0);
   mock.retired = 77;
   CHECK(neosymbian_ioctl(m.fence, SYNC_IOC_FILE_INFO, &info) == 0 && info.status == 1);
   pfd.fd = m.fence;
   CHECK(neosymbian_poll(&pfd, 1, 0) == 1);
   /* merging past FENCE_MAX waits for the older side first */
   int acc = neosymbian_dup(m.fence);
   for (int i = 0; i < 6; i++) {
      struct sync_merge_data mm = {.fd2 = sf2};
      CHECK(neosymbian_ioctl(acc, SYNC_IOC_MERGE, &mm) == 0);
      CHECK(neosymbian_close(acc) == 0);
      acc = mm.fence;
   }
   CHECK(neosymbian_ioctl(acc, SYNC_IOC_FILE_INFO, &info) == 0 && info.num_fences <= 8);
   mock.auto_retire = true;

   CHECK(neosymbian_ioctl(sf, _IOWR('>', 9, struct sync_merge_data), &m) == -1 && errno == ENOTTY);
   int all[] = {sf, sf2, m.fence, acc};
   for (int i = 0; i < 4; i++)
      CHECK(neosymbian_close(all[i]) == 0);
   CHECK(drmSyncobjDestroy(fd, a) == 0 && drmSyncobjDestroy(fd, b) == 0 && drmSyncobjDestroy(fd, c) == 0);
   CHECK(mock_live_syncobjs() == 0);
}

static void test_prime(int fd)
{
   uint32_t h = gem_new(fd, 12288, MSM_BO_WC | MSM_BO_SCANOUT);
   int pfd = -1;
   CHECK(drmPrimeHandleToFD(fd, h, DRM_CLOEXEC | DRM_RDWR, &pfd) == 0 && pfd >= 0);
   CHECK(mock_open_handles() == 1);
   CHECK(neosymbian_lseek(pfd, 0, SEEK_END) == 12288 && neosymbian_lseek(pfd, 0, SEEK_CUR) == 0);
   uint32_t h2 = 0;
   CHECK(drmPrimeFDToHandle(fd, pfd, &h2) == 0 && h2 == h);
   CHECK(drmPrimeFDToHandle(fd, fd, &h2) == -1 && errno == EBADF);
   CHECK(neosymbian_close(pfd) == 0 && mock_open_handles() == 0);
   /* GL3: a chunk handle from another process (the mock's export makes one) as a prime fd, imported to the buffer */
   struct neo_gpu_share k = {.handle = h};
   CHECK(neodrm_transport_default()->control(NEO_GPU_GEM_EXPORT, &k) == 0);
   int cfd = neodrm_prime_fd_from_chunk(k.chunk);
   CHECK(cfd >= 0 && neosymbian_lseek(cfd, 0, SEEK_END) == 12288);
   CHECK(drmPrimeFDToHandle(fd, cfd, &h2) == 0 && h2 == h);
   CHECK(neosymbian_close(cfd) == 0 && mock_open_handles() == 0);
   gem_close(fd, h);
}

int main(void)
{
   mock_reset();
   test_device();
   int fd = open_dev();
   CHECK(fd >= 0);
   test_params(fd);
   test_gem(fd);
   test_gem_close_race(fd);
   test_submit(fd);
   test_syncobj(fd);
   test_prime(fd);
   CHECK(neosymbian_close(fd) == 0);
   CHECK(mock.channel_open == 0 && mock_live_bos() == 0 && mock_open_handles() == 0 && mock_live_syncobjs() == 0);
   printf("neodrm: %d checks, %d failed\n", checks, failures);
   return failures != 0;
}
