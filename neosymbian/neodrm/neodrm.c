/* SPDX-License-Identifier: Apache-2.0 */
/* neodrm: libdrm for Mesa's freedreno msm backend over the NeoGpu LDD. Requests are decoded by DRM command index
 * (the low byte of the request, below the 'd' group byte), never by whole Linux ioctl numbers: P.I.P.S. builds them
 * with BSD <sys/ioccom.h> encoding. The device, prime buffers and sync files are fds neodrm owns (a range above
 * P.I.P.S.'s); neodrm.h says how Mesa's libc calls reach them. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include "msm_drm.h"
#include "neosymbian_hooks.h"
#include "neodrm.h"
#include "neodrm_uapi.h"

#ifndef ETIME
#define ETIME ETIMEDOUT /* as Mesa's Symbian build sees it */
#endif
#define LINUX_F_DUPFD_CLOEXEC 1030 /* what util/os_file.c uses where libc lacks it (P.I.P.S.) */
#define SYNC_IOC_GROUP '>'
#define SYNC_IOC_NR_MERGE 3
#define SYNC_IOC_NR_FILE_INFO 4
#define MSM_SUBMIT_FD_FLAGS (MSM_SUBMIT_FENCE_FD_IN | MSM_SUBMIT_FENCE_FD_OUT)
#define MSM_SUBMIT_SYNCOBJ_FLAGS (MSM_SUBMIT_SYNCOBJ_IN | MSM_SUBMIT_SYNCOBJ_OUT)

/* Mesa's own copies of the sync-file structs (util/libsync.h) */
struct neodrm_sync_merge { char name[32]; int32_t fd2, fence; uint32_t flags, pad; };
struct neodrm_sync_file_info { char name[32]; int32_t status; uint32_t flags, num_fences, pad; uint64_t info; };

/* pass-through ops: the msm struct is the NeoGpu one */
_Static_assert(sizeof(struct drm_msm_param) == sizeof(struct neo_gpu_param), "param");
_Static_assert(sizeof(struct drm_msm_gem_new) == sizeof(struct neo_gpu_gem_new), "gem_new");
_Static_assert(sizeof(struct drm_msm_gem_info) == sizeof(struct neo_gpu_gem_info), "gem_info");
_Static_assert(sizeof(struct drm_msm_submitqueue_query) == sizeof(struct neo_gpu_queue_query), "queue_query");
_Static_assert(sizeof(struct drm_msm_gem_submit_bo) == sizeof(struct neo_gpu_submit_bo), "submit_bo");
_Static_assert(sizeof(struct drm_msm_syncobj) == sizeof(struct neo_gpu_syncobj_ref), "syncobj_ref");
_Static_assert(sizeof(struct drm_syncobj_create) == sizeof(struct neo_gpu_syncobj), "syncobj");
_Static_assert(sizeof(struct drm_syncobj_timeline_array) == sizeof(struct neo_gpu_syncobj_array), "array");

/* ---- fds ---- */

enum { K_DEV = 1, K_PRIME, K_FENCE };
#define FENCE_MAX 8 /* sync objects one sync file stands for (merges add up) */
struct obj {
   int kind, refs;
   int32_t chunk;                /* K_PRIME: the chunk handle (owned) */
   unsigned n;                   /* K_FENCE: signalled when all of these are */
   uint32_t syncobj[FENCE_MAX];  /* owned */
};
#define FD_BASE (1 << 24)
#define NFD 256
static struct obj *fds[NFD];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const struct neodrm_transport *T;
static int channel_users; /* live objects: the channel stays open while there are any */

void neodrm_set_transport(const struct neodrm_transport *t) { T = t; }

static int chan_get(void)
{
   int r = 0;
   pthread_mutex_lock(&lock);
   if (!T)
      T = neodrm_transport_default();
   if (!T)
      r = -ENODEV;
   else if (channel_users == 0)
      r = T->open();
   if (r == 0)
      channel_users++;
   pthread_mutex_unlock(&lock);
   return r;
}

static void chan_put(void)
{
   pthread_mutex_lock(&lock);
   if (--channel_users == 0)
      T->close();
   pthread_mutex_unlock(&lock);
}

static int ctl(int fn, void *a1) { return T->control(fn, a1); }
static int ctl_val(int fn, uint32_t v) { return T->control(fn, (void *)(uintptr_t)v); }

static struct obj *obj_new(int kind)
{
   if (chan_get())
      return NULL;
   struct obj *o = calloc(1, sizeof(*o));
   if (!o) {
      chan_put();
      return NULL;
   }
   o->kind = kind;
   o->refs = 1;
   return o;
}

static void obj_put(struct obj *o)
{
   pthread_mutex_lock(&lock);
   bool last = --o->refs == 0;
   pthread_mutex_unlock(&lock);
   if (!last)
      return;
   if (o->kind == K_PRIME)
      T->close_handle(o->chunk);
   for (unsigned i = 0; i < o->n; i++)
      ctl_val(NEO_GPU_SYNCOBJ_DESTROY, o->syncobj[i]);
   free(o);
   chan_put();
}

/* a new fd for o, taking over the caller's reference; -errno if none is free */
static int fd_new(struct obj *o)
{
   pthread_mutex_lock(&lock);
   for (int i = 0; i < NFD; i++) {
      if (!fds[i]) {
         fds[i] = o;
         pthread_mutex_unlock(&lock);
         return FD_BASE + i;
      }
   }
   pthread_mutex_unlock(&lock);
   return -EMFILE;
}

static bool is_ours(int fd) { return fd >= FD_BASE && fd < FD_BASE + NFD; }

/* the object behind one of our fds, with a reference for the caller */
static struct obj *fd_get(int fd, int kind)
{
   struct obj *o = NULL;
   if (!is_ours(fd))
      return NULL;
   pthread_mutex_lock(&lock);
   o = fds[fd - FD_BASE];
   if (o && kind && o->kind != kind)
      o = NULL;
   if (o)
      o->refs++;
   pthread_mutex_unlock(&lock);
   return o;
}

static bool is_dev(int fd)
{
   struct obj *o = fd_get(fd, K_DEV);
   if (o)
      obj_put(o);
   return o != NULL;
}

/* ---- small sorted maps: GEM handle -> its GET_OFFSET chunk, GPU map address -> map count ---- */

struct pair { uint64_t key; int64_t val; };
struct map { struct pair *p; unsigned n, cap; };
static struct map gem_chunks, gpu_maps;

static unsigned map_find(const struct map *m, uint64_t key)
{
   unsigned lo = 0, hi = m->n;
   while (lo < hi) {
      unsigned mid = (lo + hi) / 2;
      if (m->p[mid].key < key)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

static int64_t *map_get(struct map *m, uint64_t key)
{
   unsigned i = map_find(m, key);
   return i < m->n && m->p[i].key == key ? &m->p[i].val : NULL;
}

static bool map_put(struct map *m, uint64_t key, int64_t val)
{
   if (m->n == m->cap) {
      unsigned cap = m->cap ? m->cap * 2 : 64;
      struct pair *p = realloc(m->p, cap * sizeof(*p));
      if (!p)
         return false;
      m->p = p;
      m->cap = cap;
   }
   unsigned i = map_find(m, key);
   memmove(&m->p[i + 1], &m->p[i], (m->n - i) * sizeof(*m->p));
   m->p[i] = (struct pair){key, val};
   m->n++;
   return true;
}

static void map_del(struct map *m, uint64_t key)
{
   unsigned i = map_find(m, key);
   if (i < m->n && m->p[i].key == key) {
      memmove(&m->p[i], &m->p[i + 1], (m->n - i - 1) * sizeof(*m->p));
      m->n--;
   }
}

/* ---- time: msm and DRM give absolute CLOCK_MONOTONIC times, the uAPI wants the time left (relative ns) ---- */

static int64_t deadline(int64_t abs_mono_ns)
{
   if (abs_mono_ns == INT64_MAX)
      return INT64_MAX; /* DRM's "forever" */
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   int64_t now = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
   return abs_mono_ns > now ? abs_mono_ns - now : 0;
}

static int64_t deadline_ts(const struct drm_msm_timespec *ts)
{
   return deadline(ts->tv_sec * 1000000000 + ts->tv_nsec);
}

static int64_t deadline_rel_ms(int ms) { return ms < 0 ? INT64_MAX : (int64_t)ms * 1000000; }

/* ---- sync objects ---- */

static int syncobj_wait(const uint32_t *h, unsigned n, int64_t timeout, bool async)
{
   if (n == 0)
      return 0;
   struct neo_gpu_syncobj_wait w = {
      .handles = (uintptr_t)h, .timeout_ns = timeout, .count = n, .flags = NEO_GPU_WAIT_ALL,
   };
   return async ? T->request(NEO_GPU_NOTIFY_SYNCOBJ, &w) : ctl(NEO_GPU_SYNCOBJ_WAIT, &w);
}

/* a new sync object holding h's current fence (a sync file's snapshot) */
static int syncobj_snapshot(uint32_t h, uint32_t *out)
{
   struct neo_gpu_share s = {.handle = h};
   int r = ctl(NEO_GPU_SYNCOBJ_EXPORT, &s);
   if (r)
      return r;
   struct neo_gpu_share i = {.chunk = s.chunk};
   r = ctl(NEO_GPU_SYNCOBJ_IMPORT, &i);
   T->close_handle(s.chunk);
   if (r == 0)
      *out = i.handle;
   return r;
}

/* a sync-file fd for sync objects the caller hands over */
static int fence_fd(const uint32_t *h, unsigned n)
{
   struct obj *o = obj_new(K_FENCE);
   if (!o) {
      for (unsigned i = 0; i < n; i++)
         ctl_val(NEO_GPU_SYNCOBJ_DESTROY, h[i]);
      return -ENOMEM;
   }
   memcpy(o->syncobj, h, n * sizeof(*h));
   o->n = n;
   int fd = fd_new(o);
   if (fd < 0)
      obj_put(o);
   return fd;
}

/* the sync object for a FENCE_FD_OUT: created before the submit, so a full fd table fails it cleanly */
static int fence_fd_new(uint32_t *handle, int *fd)
{
   struct neo_gpu_syncobj c = {0};
   int r = ctl(NEO_GPU_SYNCOBJ_CREATE, &c);
   if (r)
      return r;
   *handle = c.handle;
   *fd = fence_fd(&c.handle, 1);
   return *fd < 0 ? *fd : 0;
}

static int sync_merge(struct obj *a, int fd2, struct neodrm_sync_merge *m)
{
   struct obj *b = fd_get(fd2, K_FENCE);
   if (!b)
      return -EINVAL;
   uint32_t h[FENCE_MAX];
   unsigned n = 0;
   int r = 0;
   /* shortcut: past FENCE_MAX sync objects the older sync file is waited for on the CPU, so it drops out; fine for
    * Mesa's sync_accumulate (a few fences per flush), revisit if merges ever pile up */
   bool drop_a = a->n + b->n > FENCE_MAX;
   if (drop_a)
      r = syncobj_wait(a->syncobj, a->n, INT64_MAX, false);
   for (unsigned i = 0; r == 0 && !drop_a && i < a->n; i++)
      if ((r = syncobj_snapshot(a->syncobj[i], &h[n])) == 0)
         n++;
   for (unsigned i = 0; r == 0 && i < b->n; i++)
      if ((r = syncobj_snapshot(b->syncobj[i], &h[n])) == 0)
         n++;
   obj_put(b);
   if (r) {
      while (n--)
         ctl_val(NEO_GPU_SYNCOBJ_DESTROY, h[n]);
      return r;
   }
   int fd = fence_fd(h, n);
   if (fd < 0)
      return fd;
   m->fence = fd;
   return 0;
}

/* ---- the msm commands ---- */

static int gem_info(struct drm_msm_gem_info *a)
{
   int r = ctl(NEO_GPU_GEM_INFO, a);
   if (r || a->info != MSM_INFO_GET_OFFSET)
      return r;
   /* the "mmap offset" is a chunk handle opened for us: keep one per buffer, closed with it */
   pthread_mutex_lock(&lock);
   int64_t *old = map_get(&gem_chunks, a->handle);
   int32_t extra = 0;
   if (old && *old != (int64_t)a->value) {
      extra = (int32_t)a->value;
      a->value = (uint64_t)*old;
   } else if (!old && !map_put(&gem_chunks, a->handle, (int64_t)a->value)) {
      r = -ENOMEM;
   }
   pthread_mutex_unlock(&lock);
   if (extra)
      T->close_handle(extra);
   return r;
}

/* the handle's chunk is forgotten before the LDD frees the handle: the LDD reuses it at once, and another thread's new
 * buffer with it must not get this buffer's chunk (closed below) from GEM_INFO */
static int gem_close(uint32_t handle)
{
   pthread_mutex_lock(&lock);
   int64_t *c = map_get(&gem_chunks, handle);
   int32_t chunk = c ? (int32_t)*c : 0;
   if (c)
      map_del(&gem_chunks, handle);
   pthread_mutex_unlock(&lock);
   int r = ctl_val(NEO_GPU_GEM_CLOSE, handle);
   if (chunk)
      T->close_handle(chunk);
   return r;
}

static int submit(struct drm_msm_gem_submit *s)
{
   if (s->flags & MSM_SUBMIT_FENCE_SN_IN)
      return -EINVAL; /* userspace fence numbers: not in uAPI v1 */
   const struct drm_msm_gem_submit_cmd *mc = (const void *)(uintptr_t)s->cmds;
   struct neo_gpu_submit_cmd *cmds = calloc(s->nr_cmds ? s->nr_cmds : 1, sizeof(*cmds));
   struct obj *in = NULL;
   unsigned nin = 0, nout = 0;
   uint32_t out_handle = 0;
   int out_fd = -1, r = 0;
   if (!cmds)
      return -ENOMEM;
   for (unsigned i = 0; i < s->nr_cmds; i++) {
      if (mc[i].nr_relocs)
         r = -EINVAL; /* softpin only */
      cmds[i] = (struct neo_gpu_submit_cmd){
         .type = mc[i].type, .submit_idx = mc[i].submit_idx, .submit_offset = mc[i].submit_offset,
         .size = mc[i].size, .iova = mc[i].iova,
      };
   }
   if (r == 0 && (s->flags & MSM_SUBMIT_FENCE_FD_IN) && !(in = fd_get(s->fence_fd, K_FENCE)))
      r = -EINVAL;
   unsigned uin = (s->flags & MSM_SUBMIT_SYNCOBJ_IN) ? s->nr_in_syncobjs : 0;
   unsigned uout = (s->flags & MSM_SUBMIT_SYNCOBJ_OUT) ? s->nr_out_syncobjs : 0;
   unsigned stride = s->syncobj_stride;
   if ((uin || uout) && stride < sizeof(struct drm_msm_syncobj))
      r = -EINVAL;
   struct neo_gpu_syncobj_ref *refs = calloc((in ? in->n : 0) + uin + uout + 1, sizeof(*refs));
   if (!refs)
      r = -ENOMEM;
   if (r == 0 && (s->flags & MSM_SUBMIT_FENCE_FD_OUT))
      r = fence_fd_new(&out_handle, &out_fd);
   if (r == 0) {
      /* in: the sync file's objects, then the caller's; out: ours, then the caller's */
      for (unsigned i = 0; in && i < in->n; i++)
         refs[nin++] = (struct neo_gpu_syncobj_ref){.handle = in->syncobj[i]};
      for (unsigned i = 0; i < uin; i++)
         memcpy(&refs[nin++], (const char *)(uintptr_t)s->in_syncobjs + i * stride, sizeof(*refs));
      struct neo_gpu_syncobj_ref *outs = refs + nin;
      if (out_fd >= 0)
         outs[nout++] = (struct neo_gpu_syncobj_ref){.handle = out_handle};
      for (unsigned i = 0; i < uout; i++)
         memcpy(&outs[nout++], (const char *)(uintptr_t)s->out_syncobjs + i * stride, sizeof(*refs));
      struct neo_gpu_submit k = {
         /* the LDD takes sync objects only under their flag bits (MSM_SUBMIT_SYNCOBJ_IN/OUT values) */
         .flags = (s->flags & ~(MSM_SUBMIT_FD_FLAGS | MSM_SUBMIT_SYNCOBJ_FLAGS)) |
                  (nin ? MSM_SUBMIT_SYNCOBJ_IN : 0) | (nout ? MSM_SUBMIT_SYNCOBJ_OUT : 0),
         .nr_bos = s->nr_bos, .nr_cmds = s->nr_cmds, .bos = s->bos, .cmds = (uintptr_t)cmds,
         .fence_fd = -1, .queue_id = s->queueid,
         .in_syncobjs = nin ? (uintptr_t)refs : 0, .out_syncobjs = nout ? (uintptr_t)outs : 0,
         .nr_in_syncobjs = nin, .nr_out_syncobjs = nout, .syncobj_stride = sizeof(*refs),
      };
      r = ctl(NEO_GPU_SUBMIT, &k);
      if (r == 0) {
         s->fence = k.fence;
         if (out_fd >= 0)
            s->fence_fd = out_fd;
      }
   }
   if (r && out_fd >= 0)
      neosymbian_close(out_fd);
   if (in)
      obj_put(in);
   free(refs);
   free(cmds);
   return r;
}

/* NEODRM_FAKE_A615 (tests on QEMU virt, whose stub GPU reports no chip): an A615's identity where the device gives
 * 0, so freedreno builds its screen, compiles and submits; the stub runs nothing, so rendered pixels are not real */
static int get_param(struct drm_msm_param *a)
{
   int r = ctl(NEO_GPU_GET_PARAM, a);
   if (r || a->value || !getenv("NEODRM_FAKE_A615"))
      return r;
   switch (a->param) {
   case MSM_PARAM_GPU_ID: a->value = 615; break;
   case MSM_PARAM_CHIP_ID: a->value = 0x06010500; break;
   case MSM_PARAM_GMEM_SIZE: a->value = 512 * 1024; break;
   case MSM_PARAM_GMEM_BASE: a->value = 0x100000; break;
   }
   return 0;
}

static int msm_cmd(unsigned cmd, void *arg)
{
   switch (cmd) {
   case DRM_MSM_GET_PARAM:
      return get_param(arg);
   case DRM_MSM_SET_PARAM:
      return ctl(NEO_GPU_SET_PARAM, arg);
   case DRM_MSM_GEM_NEW: {
      struct drm_msm_gem_new *a = arg;
      /* the Adreno doesn't snoop: no CACHED_COHERENT, so freedreno's probe fails and its command buffers and fence
       * page stay WC. MSM_BO_CACHED (staging read-backs, NEO_BO_CACHED) passes: the kernel cleans it at SUBMIT and
       * invalidates it at CPU_PREP (GL5) */
      if (a->flags & MSM_BO_CACHED_COHERENT)
         return -EINVAL;
      return ctl(NEO_GPU_GEM_NEW, arg);
   }
   case DRM_MSM_GEM_INFO:
      return gem_info(arg);
   case DRM_MSM_GEM_CPU_PREP: {
      struct drm_msm_gem_cpu_prep *a = arg;
      struct neo_gpu_cpu_prep k = {.handle = a->handle, .op = a->op, .timeout_ns = deadline_ts(&a->timeout)};
      return ctl(NEO_GPU_GEM_CPU_PREP, &k);
   }
   case DRM_MSM_GEM_CPU_FINI:
      return ctl_val(NEO_GPU_GEM_CPU_FINI, ((struct drm_msm_gem_cpu_fini *)arg)->handle);
   case DRM_MSM_GEM_SUBMIT:
      return submit(arg);
   case DRM_MSM_WAIT_FENCE: {
      struct drm_msm_wait_fence *a = arg;
      struct neo_gpu_wait k = {.fence = a->fence, .timeout_ns = deadline_ts(&a->timeout), .queue_id = a->queueid};
      return ctl(NEO_GPU_WAIT_FENCE, &k);
   }
   case DRM_MSM_GEM_MADVISE: {
      struct drm_msm_gem_madvise *a = arg;
      struct neo_gpu_madvise k = {.handle = a->handle, .madv = a->madv};
      int r = ctl(NEO_GPU_GEM_MADVISE, &k);
      a->retained = k.retained;
      return r;
   }
   case DRM_MSM_SUBMITQUEUE_NEW: {
      struct drm_msm_submitqueue *a = arg;
      struct neo_gpu_queue k = {.flags = a->flags, .prio = a->prio};
      int r = ctl(NEO_GPU_QUEUE_NEW, &k);
      a->id = k.id;
      return r;
   }
   case DRM_MSM_SUBMITQUEUE_CLOSE:
      return ctl_val(NEO_GPU_QUEUE_CLOSE, *(uint32_t *)arg);
   case DRM_MSM_SUBMITQUEUE_QUERY:
      return ctl(NEO_GPU_QUEUE_QUERY, arg);
   default:
      return -EINVAL; /* SVM_NEW, VM_BIND, PERFCNTR_CONFIG: not in uAPI v1 */
   }
}

/* ---- the core DRM ioctls ---- */

static int syncobj_array(int fn, const struct drm_syncobj_array *a)
{
   struct neo_gpu_syncobj_array k = {.handles = a->handles, .count = a->count_handles};
   return ctl(fn, &k);
}

static int syncobj_wait_ioctl(uint64_t handles, uint64_t points, int64_t timeout, uint32_t count, uint32_t flags,
                              uint32_t *first)
{
   struct neo_gpu_syncobj_wait k = {
      .handles = handles, .points = points, .timeout_ns = deadline(timeout), .count = count,
      .flags = flags & (NEO_GPU_WAIT_ALL | NEO_GPU_WAIT_FOR_SUBMIT | NEO_GPU_WAIT_AVAILABLE),
   };
   int r = ctl(NEO_GPU_SYNCOBJ_WAIT, &k);
   *first = k.first_signaled;
   return r == -ETIMEDOUT ? -ETIME : r;
}

/* shortcut: no "replace this sync object's fence" in uAPI v1, so importing a fence into an existing sync object
 * (sync-file import, transfer) waits for it on the CPU and then signals. Only GL_EXT_semaphore_fd paths do this. */
static int syncobj_set_signaled_after(const uint32_t *wait, const uint64_t *points, unsigned n, uint32_t dst,
                                      uint64_t dst_point)
{
   struct neo_gpu_syncobj_wait w = {
      .handles = (uintptr_t)wait, .points = (uintptr_t)points, .timeout_ns = INT64_MAX, .count = n,
      .flags = NEO_GPU_WAIT_ALL | NEO_GPU_WAIT_FOR_SUBMIT,
   };
   int r = n ? ctl(NEO_GPU_SYNCOBJ_WAIT, &w) : 0;
   struct neo_gpu_syncobj_array s = {
      .handles = (uintptr_t)&dst, .points = dst_point ? (uintptr_t)&dst_point : 0, .count = 1,
   };
   return r ? r : ctl(NEO_GPU_SYNCOBJ_SIGNAL, &s);
}

static int drm_cmd(unsigned nr, void *arg)
{
   if (nr >= DRM_COMMAND_BASE && nr < DRM_COMMAND_END)
      return msm_cmd(nr - DRM_COMMAND_BASE, arg);
   switch (nr) {
   case DRM_IOCTL_NR(DRM_IOCTL_GEM_CLOSE):
      return gem_close(((struct drm_gem_close *)arg)->handle);
   case DRM_IOCTL_NR(DRM_IOCTL_GET_CAP): {
      struct drm_get_cap *a = arg;
      switch (a->capability) {
      case DRM_CAP_SYNCOBJ:
      case DRM_CAP_SYNCOBJ_TIMELINE:
         a->value = 1;
         return 0;
      case DRM_CAP_PRIME:
         a->value = DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT;
         return 0;
      default:
         return -EINVAL;
      }
   }
   case DRM_IOCTL_NR(DRM_IOCTL_PRIME_HANDLE_TO_FD): {
      struct drm_prime_handle *a = arg;
      struct neo_gpu_share k = {.handle = a->handle};
      int r = ctl(NEO_GPU_GEM_EXPORT, &k);
      if (r)
         return r;
      struct obj *o = obj_new(K_PRIME);
      if (!o) {
         T->close_handle(k.chunk);
         return -ENOMEM;
      }
      o->chunk = k.chunk;
      int fd = fd_new(o);
      if (fd < 0) {
         obj_put(o);
         return fd;
      }
      a->fd = fd;
      return 0;
   }
   case DRM_IOCTL_NR(DRM_IOCTL_PRIME_FD_TO_HANDLE): {
      struct drm_prime_handle *a = arg;
      struct obj *o = fd_get(a->fd, K_PRIME);
      if (!o)
         return -EBADF;
      struct neo_gpu_share k = {.chunk = o->chunk};
      int r = ctl(NEO_GPU_GEM_IMPORT, &k);
      obj_put(o);
      a->handle = k.handle;
      return r;
   }
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_CREATE):
      return ctl(NEO_GPU_SYNCOBJ_CREATE, arg);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_DESTROY):
      return ctl_val(NEO_GPU_SYNCOBJ_DESTROY, ((struct drm_syncobj_destroy *)arg)->handle);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD): {
      struct drm_syncobj_handle *a = arg;
      /* opaque sync-object fds (Vulkan interop) are not in uAPI v1: only sync files */
      if (!(a->flags & DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE))
         return -EINVAL;
      uint32_t h;
      int r = syncobj_snapshot(a->handle, &h);
      if (r)
         return r;
      int fd = fence_fd(&h, 1);
      if (fd < 0)
         return fd;
      a->fd = fd;
      return 0;
   }
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE): {
      struct drm_syncobj_handle *a = arg;
      if (!(a->flags & DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE))
         return -EINVAL;
      struct obj *o = fd_get(a->fd, K_FENCE);
      if (!o)
         return -EINVAL;
      int r = syncobj_set_signaled_after(o->syncobj, NULL, o->n, a->handle, 0);
      obj_put(o);
      return r;
   }
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_WAIT): {
      struct drm_syncobj_wait *a = arg;
      return syncobj_wait_ioctl(a->handles, 0, a->timeout_nsec, a->count_handles, a->flags, &a->first_signaled);
   }
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT): {
      struct drm_syncobj_timeline_wait *a = arg;
      return syncobj_wait_ioctl(a->handles, a->points, a->timeout_nsec, a->count_handles, a->flags,
                                &a->first_signaled);
   }
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_RESET):
      return syncobj_array(NEO_GPU_SYNCOBJ_RESET, arg);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_SIGNAL):
      return syncobj_array(NEO_GPU_SYNCOBJ_SIGNAL, arg);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL):
      return ctl(NEO_GPU_SYNCOBJ_SIGNAL, arg);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_QUERY):
      return ctl(NEO_GPU_SYNCOBJ_QUERY, arg);
   case DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TRANSFER): {
      struct drm_syncobj_transfer *a = arg;
      return syncobj_set_signaled_after(&a->src_handle, a->src_point ? &a->src_point : NULL, 1, a->dst_handle,
                                        a->dst_point);
   }
   default:
      return -EINVAL; /* GEM_OPEN/FLINK (global names), modesetting, ... */
   }
}

/* ---- libdrm ---- */

/* drmIoctl's convention: -1 and errno */
static int as_ioctl(int r)
{
   if (r == 0)
      return 0;
   errno = -r;
   return -1;
}

static int ioc(int fd, unsigned nr, void *arg)
{
   return as_ioctl(is_dev(fd) ? drm_cmd(nr, arg) : -EBADF);
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
   if (((request >> 8) & 0xff) != DRM_IOCTL_BASE)
      return as_ioctl(-ENOTTY);
   return ioc(fd, request & 0xff, arg);
}

int drmCommandNone(int fd, unsigned long index)
{
   return is_dev(fd) ? drm_cmd(DRM_COMMAND_BASE + index, NULL) : -EBADF;
}
int drmCommandRead(int fd, unsigned long index, void *data, unsigned long size)
{
   (void)size;
   return is_dev(fd) ? drm_cmd(DRM_COMMAND_BASE + index, data) : -EBADF;
}
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{
   return drmCommandRead(fd, index, data, size);
}
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
   return drmCommandRead(fd, index, data, size);
}

drmVersionPtr drmGetVersion(int fd)
{
   if (!is_dev(fd)) {
      errno = EBADF;
      return NULL;
   }
   drmVersionPtr v = calloc(1, sizeof(*v));
   if (!v)
      return NULL;
   /* msm 1.12: SOFTPIN (4), ROBUSTNESS (5), SUSPENDS (7), CACHED_COHERENT probe (8), VA_SIZE (9) are all in v1 */
   v->version_major = 1;
   v->version_minor = 12;
   v->name = strdup("msm");
   v->name_len = 3;
   v->date = strdup("20261216");
   v->date_len = 8;
   v->desc = strdup("NeoGpu");
   v->desc_len = 6;
   if (!v->name || !v->date || !v->desc) {
      drmFreeVersion(v);
      return NULL;
   }
   return v;
}

void drmFreeVersion(drmVersionPtr v)
{
   if (!v)
      return;
   free(v->name);
   free(v->date);
   free(v->desc);
   free(v);
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
   struct drm_get_cap a = {.capability = capability};
   int r = ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_GET_CAP), &a);
   if (r == 0)
      *value = a.value;
   return r;
}

/* the one device: the Adreno on the platform bus, a render node only */
struct device_block {
   drmDevice d;
   char *nodes[DRM_NODE_MAX];
   drmPlatformBusInfo bus;
   drmPlatformDeviceInfo info;
   char *compatible[2];
   char node[sizeof(NEODRM_RENDER_NODE)];
   char compat0[24];
};

static drmDevicePtr device_new(void)
{
   struct device_block *b = calloc(1, sizeof(*b));
   if (!b)
      return NULL;
   memcpy(b->node, NEODRM_RENDER_NODE, sizeof(b->node));
   strcpy(b->compat0, "qcom,adreno");
   strcpy(b->bus.fullname, "/soc/gpu@5000000");
   b->nodes[DRM_NODE_RENDER] = b->node;
   b->compatible[0] = b->compat0;
   b->info.compatible = b->compatible;
   b->d.nodes = b->nodes;
   b->d.available_nodes = 1 << DRM_NODE_RENDER;
   b->d.bustype = DRM_BUS_PLATFORM;
   b->d.businfo.platform = &b->bus;
   b->d.deviceinfo.platform = &b->info;
   return &b->d;
}

int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
   (void)flags;
   if (chan_get())
      return 0; /* no driver, no device */
   chan_put();
   if (devices && max_devices > 0) {
      devices[0] = device_new();
      if (!devices[0])
         return -ENOMEM;
   }
   return 1;
}

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
   (void)flags;
   if (!is_dev(fd))
      return -ENODEV;
   *device = device_new();
   return *device ? 0 : -ENOMEM;
}

int drmGetDeviceFromDevId(dev_t dev_id, uint32_t flags, drmDevicePtr *device)
{
   (void)dev_id;
   (void)flags;
   (void)device;
   return -ENODEV;
}

void drmFreeDevice(drmDevicePtr *device)
{
   if (device) {
      free(*device);
      *device = NULL;
   }
}

void drmFreeDevices(drmDevicePtr devices[], int count)
{
   for (int i = 0; devices && i < count; i++)
      drmFreeDevice(&devices[i]);
}

int drmDevicesEqual(drmDevicePtr a, drmDevicePtr b)
{
   return a && b && a->bustype == b->bustype && a->bustype == DRM_BUS_PLATFORM &&
          strcmp(a->businfo.platform->fullname, b->businfo.platform->fullname) == 0;
}

char *drmGetDeviceNameFromFd2(int fd) { return is_dev(fd) ? strdup(NEODRM_RENDER_NODE) : NULL; }
char *drmGetRenderDeviceNameFromFd(int fd) { return drmGetDeviceNameFromFd2(fd); }
char *drmGetPrimaryDeviceNameFromFd(int fd) { (void)fd; return NULL; }

int drmOpenWithType(const char *name, const char *busid, int type)
{
   (void)busid;
   if ((name && strcmp(name, "msm") != 0) || type != DRM_NODE_RENDER)
      return -ENODEV;
   int fd = neosymbian_open(NEODRM_RENDER_NODE, O_RDWR);
   return fd < 0 ? -errno : fd;
}

int neodrm_prime_fd_from_chunk(int32_t chunk)
{
   struct obj *o = obj_new(K_PRIME);
   if (!o) {
      if (T)
         T->close_handle(chunk);
      return -ENOMEM;
   }
   o->chunk = chunk;
   int fd = fd_new(o);
   if (fd < 0)
      obj_put(o);
   return fd;
}

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
   struct drm_prime_handle a = {.handle = handle, .flags = flags, .fd = -1};
   int r = ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_PRIME_HANDLE_TO_FD), &a);
   *prime_fd = a.fd;
   return r;
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
   struct drm_prime_handle a = {.fd = prime_fd};
   int r = ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_PRIME_FD_TO_HANDLE), &a);
   if (r == 0)
      *handle = a.handle;
   return r;
}

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
   struct drm_syncobj_create a = {.flags = flags};
   int r = ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_CREATE), &a);
   if (r == 0)
      *handle = a.handle;
   return r;
}

int drmSyncobjDestroy(int fd, uint32_t handle)
{
   struct drm_syncobj_destroy a = {.handle = handle};
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_DESTROY), &a);
}

static int syncobj_fd(int fd, unsigned nr, uint32_t handle, uint32_t flags, int obj_fd, int *out_fd,
                      uint32_t *out_handle)
{
   struct drm_syncobj_handle a = {.handle = handle, .flags = flags, .fd = obj_fd};
   int r = ioc(fd, nr, &a);
   if (r == 0 && out_fd)
      *out_fd = a.fd;
   if (r == 0 && out_handle)
      *out_handle = a.handle;
   return r;
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
   return syncobj_fd(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD), handle, 0, -1, obj_fd, NULL);
}
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
   return syncobj_fd(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE), 0, 0, obj_fd, NULL, handle);
}
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
   return syncobj_fd(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE), handle,
                     DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE, sync_file_fd, NULL, NULL);
}
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
   return syncobj_fd(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD), handle,
                     DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE, -1, sync_file_fd, NULL);
}

int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec, unsigned flags,
                   uint32_t *first_signaled)
{
   struct drm_syncobj_wait a = {
      .handles = (uintptr_t)handles, .timeout_nsec = timeout_nsec, .count_handles = num_handles, .flags = flags,
   };
   if (ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_WAIT), &a))
      return -errno;
   if (first_signaled)
      *first_signaled = a.first_signaled;
   return 0;
}

int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles, int64_t timeout_nsec,
                           unsigned flags, uint32_t *first_signaled)
{
   struct drm_syncobj_timeline_wait a = {
      .handles = (uintptr_t)handles, .points = (uintptr_t)points, .timeout_nsec = timeout_nsec,
      .count_handles = num_handles, .flags = flags,
   };
   if (ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT), &a))
      return -errno;
   if (first_signaled)
      *first_signaled = a.first_signaled;
   return 0;
}

int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count)
{
   struct drm_syncobj_array a = {.handles = (uintptr_t)handles, .count_handles = count};
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_RESET), &a);
}

int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t count)
{
   struct drm_syncobj_array a = {.handles = (uintptr_t)handles, .count_handles = count};
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_SIGNAL), &a);
}

int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t count)
{
   struct drm_syncobj_timeline_array a = {
      .handles = (uintptr_t)handles, .points = (uintptr_t)points, .count_handles = count,
   };
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL), &a);
}

int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t count, uint32_t flags)
{
   struct drm_syncobj_timeline_array a = {
      .handles = (uintptr_t)handles, .points = (uintptr_t)points, .count_handles = count, .flags = flags,
   };
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_QUERY), &a);
}

int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t count)
{
   return drmSyncobjQuery2(fd, handles, points, count, 0);
}

int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle, uint64_t src_point,
                       uint32_t flags)
{
   struct drm_syncobj_transfer a = {
      .src_handle = src_handle, .dst_handle = dst_handle, .src_point = src_point, .dst_point = dst_point,
      .flags = flags,
   };
   return ioc(fd, DRM_IOCTL_NR(DRM_IOCTL_SYNCOBJ_TRANSFER), &a);
}

/* ---- the libc calls Mesa makes on our fds ---- */

static int fail(int err)
{
   errno = err;
   return -1;
}

int neosymbian_open(const char *path, int flags, ...)
{
   if (path && strcmp(path, NEODRM_RENDER_NODE) == 0) {
      struct obj *o = obj_new(K_DEV);
      if (!o)
         return fail(ENODEV);
      int fd = fd_new(o);
      if (fd < 0) {
         obj_put(o);
         return fail(-fd);
      }
      return fd;
   }
   va_list ap;
   va_start(ap, flags);
   int mode = (flags & O_CREAT) ? va_arg(ap, int) : 0;
   va_end(ap);
   return open(path, flags, mode);
}

int neosymbian_close(int fd)
{
   if (!is_ours(fd))
      return close(fd);
   pthread_mutex_lock(&lock);
   struct obj *o = fds[fd - FD_BASE];
   fds[fd - FD_BASE] = NULL;
   pthread_mutex_unlock(&lock);
   if (!o)
      return fail(EBADF);
   obj_put(o);
   return 0;
}

static int dup_ours(int fd)
{
   struct obj *o = fd_get(fd, 0);
   if (!o)
      return fail(EBADF);
   int nfd = fd_new(o);
   if (nfd < 0) {
      obj_put(o);
      return fail(-nfd);
   }
   return nfd;
}

int neosymbian_dup(int fd) { return is_ours(fd) ? dup_ours(fd) : dup(fd); }

int neosymbian_fcntl(int fd, int cmd, ...)
{
   va_list ap;
   va_start(ap, cmd);
   intptr_t arg = va_arg(ap, intptr_t);
   va_end(ap);
   if (!is_ours(fd))
      return fcntl(fd, cmd, arg);
   struct obj *o = fd_get(fd, 0);
   if (!o)
      return fail(EBADF);
   obj_put(o);
   switch (cmd) {
   case F_DUPFD:
#ifdef F_DUPFD_CLOEXEC
   case F_DUPFD_CLOEXEC:
#endif
#if !defined(F_DUPFD_CLOEXEC) || F_DUPFD_CLOEXEC != LINUX_F_DUPFD_CLOEXEC
   case LINUX_F_DUPFD_CLOEXEC:
#endif
      return dup_ours(fd);
   case F_GETFD:
      return FD_CLOEXEC;
   case F_SETFD:
      return 0;
   case F_GETFL:
      return O_RDWR;
   default:
      return fail(EINVAL);
   }
}

static int sync_file_info(struct obj *o, struct neodrm_sync_file_info *info)
{
   memset(info->name, 0, sizeof(info->name));
   strcpy(info->name, "neodrm");
   info->num_fences = o->n;
   info->status = syncobj_wait(o->syncobj, o->n, 0, false) == 0 ? 1 : 0;
   return 0;
}

int neosymbian_ioctl(int fd, unsigned long request, ...)
{
   va_list ap;
   va_start(ap, request);
   void *arg = va_arg(ap, void *);
   va_end(ap);
   if (!is_ours(fd))
      return ioctl(fd, request, arg);
   unsigned group = (request >> 8) & 0xff, nr = request & 0xff;
   if (group == DRM_IOCTL_BASE)
      return drmIoctl(fd, request, arg);
   struct obj *o = fd_get(fd, K_FENCE);
   if (!o)
      return fail(ENOTTY);
   int r = -ENOTTY;
   if (group == SYNC_IOC_GROUP && nr == SYNC_IOC_NR_MERGE)
      r = sync_merge(o, ((struct neodrm_sync_merge *)arg)->fd2, arg);
   else if (group == SYNC_IOC_GROUP && nr == SYNC_IOC_NR_FILE_INFO)
      r = sync_file_info(o, arg);
   obj_put(o);
   return as_ioctl(r);
}

off_t neosymbian_lseek(int fd, off_t offset, int whence)
{
   if (!is_ours(fd))
      return lseek(fd, offset, whence);
   struct obj *o = fd_get(fd, K_PRIME);
   if (!o)
      return fail(ESPIPE);
   uint64_t size = 0;
   bool ok = whence != SEEK_END || T->map(o->chunk, &size);
   obj_put(o);
   if (!ok)
      return fail(EIO);
   return whence == SEEK_END ? (off_t)size : 0; /* a buffer's size; Mesa only asks for that */
}

int neosymbian_fstat(int fd, struct stat *st)
{
   if (!is_ours(fd))
      return fstat(fd, st);
   struct obj *o = fd_get(fd, 0);
   if (!o)
      return fail(EBADF);
   memset(st, 0, sizeof(*st));
   st->st_mode = S_IFCHR | 0666;
   st->st_rdev = o->kind == K_DEV ? (226 << 8) | 128 : 0; /* DRM major, render minor */
   st->st_ino = (ino_t)(uintptr_t)o; /* one per open file description: dups compare equal */
   obj_put(o);
   return 0;
}

int neosymbian_poll(struct pollfd *pfds, unsigned int nfds, int timeout)
{
   bool ours = false;
   for (unsigned i = 0; i < nfds; i++)
      ours |= is_ours(pfds[i].fd);
   if (!ours)
      return poll(pfds, nfds, timeout);
   /* shortcut: one fd at a time (Mesa's sync_wait); a mixed set would need the waits on one TRequestStatus */
   if (nfds != 1)
      return fail(EINVAL);
   struct obj *o = fd_get(pfds[0].fd, 0);
   if (!o) {
      pfds[0].revents = POLLNVAL;
      return 1;
   }
   int r = 0, kind = o->kind;
   if (kind == K_FENCE)
      r = syncobj_wait(o->syncobj, o->n, deadline_rel_ms(timeout), true);
   obj_put(o);
   if (kind == K_DEV)
      return 0; /* no DRM events (modesetting) */
   if (r == -ETIMEDOUT)
      return 0;
   pfds[0].revents = r ? POLLERR : (pfds[0].events & (POLLIN | POLLOUT));
   return 1;
}

/* ---- buffer maps (util/os_mman.h): the device fd's "offset" is a chunk handle ---- */

void *neosymbian_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
   if (!is_ours(fd))
      return mmap(addr, length, prot, flags, fd, offset);
   if (!is_dev(fd))
      return (errno = ENODEV, MAP_FAILED);
   uint64_t size = 0;
   void *p = T->map((int32_t)offset, &size);
   if (!p || length > size)
      return (errno = EINVAL, MAP_FAILED);
   pthread_mutex_lock(&lock);
   int64_t *n = map_get(&gpu_maps, (uintptr_t)p);
   bool ok = n ? (++*n, true) : map_put(&gpu_maps, (uintptr_t)p, 1);
   pthread_mutex_unlock(&lock);
   return ok ? p : (errno = ENOMEM, MAP_FAILED);
}

int neosymbian_munmap(void *addr, size_t length)
{
   pthread_mutex_lock(&lock);
   int64_t *n = map_get(&gpu_maps, (uintptr_t)addr);
   bool gpu = n != NULL;
   if (n && --*n == 0)
      map_del(&gpu_maps, (uintptr_t)addr);
   pthread_mutex_unlock(&lock);
   /* a buffer stays mapped while its chunk handle is open; GEM_CLOSE closes that */
   return gpu ? 0 : munmap(addr, length);
}
