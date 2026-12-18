/* SPDX-License-Identifier: Apache-2.0 */
/* neodrm: the libdrm subset Mesa's freedreno (msm backend) and EGL call, over the NeoGpu LDD (neodrm_uapi.h). */
#ifndef NEODRM_H
#define NEODRM_H
#include <stdint.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif

/* How neodrm reaches the kernel. Every int result is 0 or a negative errno. */
struct neodrm_transport {
   int (*open)(void);                          /* the process's channel to NeoGpu */
   void (*close)(void);
   int (*control)(int fn, void *a1);           /* DoControl: enum neo_gpu_control */
   int (*request)(int fn, void *a1);           /* DoRequest (enum neo_gpu_request), waited for */
   void *(*map)(int32_t chunk, uint64_t *size); /* a chunk handle's base and size here; NULL if it fails */
   void (*close_handle)(int32_t handle);       /* a kernel handle the driver opened in this process */
};

/* The platform's transport: neodrm_euser.cpp on the device, the mock in host tests. */
const struct neodrm_transport *neodrm_transport_default(void);
/* Replaces it (tests); call before the first open. */
void neodrm_set_transport(const struct neodrm_transport *t);

/* GL3: a prime (dma-buf) fd for a chunk handle another process shared (the browser's protocol 1.26 buffers), for
 * glImportMemoryFdEXT or EGL's dma-buf import. It takes the handle over (closed with the fd); -errno on failure, the
 * handle closed then too. */
int neodrm_prime_fd_from_chunk(int32_t chunk);

/* GL7: " name calls/total us" for each NeoGpu control (and chunk map) since the last call, which clears them, into buf
 * (at most len bytes with the NUL); the text's length. Device only (neodrm_euser.cpp). */
int neodrm_stats(char *buf, int len);

/* The DRM render node neodrm answers for. */
#define NEODRM_RENDER_NODE "/dev/dri/renderD128"

/* libneomesa.a's calls to these libc functions are renamed to them (build.sh: objcopy --redefine-sym), so the fds
 * neodrm hands out (the device, prime buffers, sync files) work with Mesa's open/close/dup/poll; other fds go on to
 * P.I.P.S. */
int neosymbian_open(const char *path, int flags, ...);
int neosymbian_close(int fd);
int neosymbian_dup(int fd);
int neosymbian_fcntl(int fd, int cmd, ...);
int neosymbian_ioctl(int fd, unsigned long request, ...);
off_t neosymbian_lseek(int fd, off_t offset, int whence);
struct stat;
int neosymbian_fstat(int fd, struct stat *st);
struct pollfd;
int neosymbian_poll(struct pollfd *fds, unsigned int nfds, int timeout);

#ifdef __cplusplus
}
#endif
#endif
