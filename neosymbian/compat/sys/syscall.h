/* SPDX-License-Identifier: MIT */
/* NeoSymbian: no syscall(); only freedreno's DBG() uses it, for syscall(SYS_gettid) in its log lines. */
#ifndef NEOSYMBIAN_SYS_SYSCALL_H
#define NEOSYMBIAN_SYS_SYSCALL_H
#include <pthread.h>
#define SYS_gettid 0
/* shortcut: only SYS_gettid (the thread's pthread id stands in for a tid), extend if another caller appears */
#define syscall(n) ((long)pthread_self())
#endif
