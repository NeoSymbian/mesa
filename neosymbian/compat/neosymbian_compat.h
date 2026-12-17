/* SPDX-License-Identifier: MIT */
/* NeoSymbian: what Mesa expects from libc that P.I.P.S. lacks; force-included by cross-armv8-symbian.txt. */
#ifndef NEOSYMBIAN_MESA_COMPAT_H
#define NEOSYMBIAN_MESA_COMPAT_H
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/syslimits.h>
#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert /* C11 <assert.h> */
#endif
/* P.I.P.S.'s offsetof goes through __offsetof, which fd6_query.cc redefines: use the builtin directly */
#undef offsetof
#define offsetof(type, field) __builtin_offsetof(type, field)
/* e32def.h's NULL is a plain 0, an int in C (varargs, %p) */
#ifndef __cplusplus
#undef NULL
#define NULL ((void *)0)
#endif
#ifndef ENODATA
#define ENODATA 61 /* only compared against, never returned by P.I.P.S. */
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0 /* no exec() on Symbian: nothing to close */
#endif
/* shortcut: no mkstemps, so MESA_LOG_FILE_AUTO opens nothing (MESA_LOG_FILE works) */
#define mkstemps(template, suffixlen) ((void)(template), (void)(suffixlen), -1)
#ifndef __cplusplus
/* P.I.P.S. lacks log2 (C++ gets it from the browser SDK's compat math.h): exact for powers of two, like that one */
#include <math.h>
static inline double neosymbian_log2(double x)
{
   int e;
   if (!(x > 0) || x == __builtin_inf())
      return log(x);
   double m = frexp(x, &e);
   return m == 0.5 ? e - 1 : e + log(m) * 1.4426950408889634;
}
#define log2(x) neosymbian_log2(x)
#define log2f(x) ((float)neosymbian_log2(x))
/* P.I.P.S. lacks getline (POSIX 2008); the ir3 assembler's lexer reads lines with it */
#include <stdio.h>
#include <stdlib.h>
static inline ssize_t neosymbian_getline(char **line, size_t *cap, FILE *f)
{
   size_t n = 0;
   int c;
   while ((c = fgetc(f)) != EOF) {
      if (n + 2 > *cap) {
         size_t want = *cap ? *cap * 2 : 128;
         char *p = (char *)realloc(*line, want);
         if (!p)
            return -1;
         *line = p;
         *cap = want;
      }
      (*line)[n++] = (char)c;
      if (c == '\n')
         break;
   }
   if (n == 0)
      return -1;
   (*line)[n] = '\0';
   return (ssize_t)n;
}
#define getline(line, cap, f) neosymbian_getline(line, cap, f)
#endif
/* shortcut: no open_memstream (P.I.P.S. has no funopen). A tmpfile stands in: what is written can be read back
 * from the stream (ir3's disasm round trip), but the buffer stays "" so ir3's disasm dumps (IR3_SHADER_DEBUG) print
 * nothing. Move ir3_shader.c to util/u_memstream if they are needed on the device. */
static inline FILE *neosymbian_open_memstream(char **bufp, size_t *sizep)
{
   *bufp = (char *)calloc(1, 1);
   *sizep = 0;
   return tmpfile();
}
#define open_memstream(bufp, sizep) neosymbian_open_memstream(bufp, sizep)
#ifndef alloca
#define alloca __builtin_alloca
#endif
/* shortcut: no flock in P.I.P.S.; the shader cache's database (mesa_cache_db.c) locks with it. Each process keeps its
 * cache in its own C:\private\<SID> (data caging), so one process writes it: the lock always succeeds. Use an
 * RFile-based lock if two processes ever share a cache. */
#define flock(fd, op) ((void)(fd), (void)(op), 0)
#endif
