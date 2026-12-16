/* SPDX-License-Identifier: MIT */
/* What an EXE's start-up code and libraries give the egltest link check. The DRM calls, buffer maps and memory
 * size are neodrm's (neodrm/). */
#include <stdlib.h>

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
