/* SPDX-License-Identifier: MIT */
/* NeoSymbian: what Mesa calls that the platform glue (GL1: the msm DRM shim over the kernel driver) provides. GL0
 * links glue/glue_stub.c instead. */
#ifndef NEOSYMBIAN_HOOKS_H
#define NEOSYMBIAN_HOOKS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
/* os_mmap/os_munmap (util/os_mman.h): GEM buffer maps of the DRM fd; P.I.P.S. mmap maps only files */
void *neosymbian_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
int neosymbian_munmap(void *addr, size_t length);
/* os_get_total_physical_memory (util/os_misc.c): no _SC_PHYS_PAGES in P.I.P.S. (HAL EMemoryRAM) */
bool neosymbian_get_total_physical_memory(uint64_t *size);
/* the shader cache's home (util/disk_cache_os.c) without MESA_SHADER_CACHE_DIR: C:/private/<SID>, created if missing */
const char *neosymbian_cache_home(void);
/* u_thread_setname (util/u_thread.c): the thread's Symbian name (User::RenameThread), so a panic names the queue */
void neosymbian_thread_setname(const char *name);
#ifdef __cplusplus
}
#endif
#endif
