/* SPDX-License-Identifier: MIT */
/* GL0: what the platform glue provides, as stubs, so the link can be checked. GL1 replaces these with the msm DRM
 * shim over the kernel GPU driver (drmIoctl and friends) and RChunk-backed buffer maps. Every call fails cleanly. */
#include <errno.h>
#include <stdlib.h>
#include <xf86drm.h>
#include "neosymbian_hooks.h"

void *neosymbian_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
   (void)addr; (void)length; (void)prot; (void)flags; (void)fd; (void)offset;
   errno = ENODEV;
   return (void *)-1; /* MAP_FAILED */
}

int neosymbian_munmap(void *addr, size_t length)
{
   (void)addr; (void)length;
   return 0;
}

bool neosymbian_get_total_physical_memory(uint64_t *size)
{
   (void)size;
   return false;
}

int drmIoctl(int fd, unsigned long request, void *arg)
{
   (void)fd; (void)request; (void)arg;
   errno = ENODEV;
   return -1;
}

/* libdrm (xf86drm.h): the rest of what Mesa calls; GL1's shim implements them over the kernel GPU driver */
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size)
{ (void)fd; (void)index; (void)data; (void)size; return -ENODEV; }
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{ (void)fd; (void)index; (void)data; (void)size; return -ENODEV; }
drmVersionPtr drmGetVersion(int fd) { (void)fd; return NULL; }
void drmFreeVersion(drmVersionPtr v) { free(v); }
int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{ (void)fd; (void)capability; (void)value; return -ENODEV; }
int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{ (void)fd; (void)flags; *device = NULL; return -ENODEV; }
int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{ (void)flags; (void)devices; (void)max_devices; return 0; }
void drmFreeDevice(drmDevicePtr *device) { if (device) *device = NULL; }
void drmFreeDevices(drmDevicePtr devices[], int count) { (void)devices; (void)count; }
int drmDevicesEqual(drmDevicePtr a, drmDevicePtr b) { return a == b; }
char *drmGetRenderDeviceNameFromFd(int fd) { (void)fd; return NULL; }
char *drmGetPrimaryDeviceNameFromFd(int fd) { (void)fd; return NULL; }
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{ (void)fd; (void)handle; (void)flags; (void)prime_fd; return -ENODEV; }
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{ (void)fd; (void)prime_fd; (void)handle; return -ENODEV; }
int drmSyncobjDestroy(int fd, uint32_t handle) { (void)fd; (void)handle; return -ENODEV; }
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count)
{ (void)fd; (void)handles; (void)count; return -ENODEV; }
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{ (void)fd; (void)obj_fd; (void)handle; return -ENODEV; }
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{ (void)fd; (void)handle; (void)sync_file_fd; return -ENODEV; }
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{ (void)fd; (void)handle; (void)sync_file_fd; return -ENODEV; }

/* not in P.I.P.S.: sync (ddebug's hang report). dlsym (EGL's OpenCL-event interop) is the browser cxxrt's stub. */
void sync(void) {}

/* operator new/new[] come from build's start-up code in an EXE; libsupc++'s would pull in exceptions */
void *_Znwj(unsigned size);
void *_Znaj(unsigned size);
void *_Znwj(unsigned size) { void *p = malloc(size ? size : 1); if (!p) abort(); return p; }
void *_Znaj(unsigned size) { return _Znwj(size); }

/* zlib, for freedreno's FD_RD_DUMP command-stream dumps: on the device P.I.P.S.'s libz.dll (an EXE's libs=libz);
 * the link check has no import library for it */
typedef void *gzFile;
gzFile gzopen(const char *path, const char *mode) { (void)path; (void)mode; return NULL; }
int gzwrite(gzFile f, const void *buf, unsigned len) { (void)f; (void)buf; (void)len; return 0; }
int gzflush(gzFile f, int flush) { (void)f; (void)flush; return -1; }
int gzclose(gzFile f) { (void)f; return -1; }
const char *gzerror(gzFile f, int *errnum) { (void)f; if (errnum) *errnum = -1; return "no zlib"; }

/* the browser's cxxrt (linked into the test) reports fatal C++ errors through its Rust side */
void cxxrt_fatal(const char *what, const char *detail);
void cxxrt_fatal(const char *what, const char *detail) { (void)what; (void)detail; abort(); }
