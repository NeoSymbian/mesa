/* SPDX-License-Identifier: MIT */
/* NeoSymbian: poll() is in our P.I.P.S. libc (ossrv fork, neo_posix.cpp) but has no header; this matches it. */
#ifndef NEOSYMBIAN_POLL_H
#define NEOSYMBIAN_POLL_H
#ifdef __cplusplus
extern "C" {
#endif
struct pollfd { int fd; short events; short revents; };
typedef unsigned int nfds_t;
#define POLLIN 0x1
#define POLLPRI 0x2
#define POLLOUT 0x4
#define POLLERR 0x8
#define POLLHUP 0x10
#define POLLNVAL 0x20
int poll(struct pollfd *fds, nfds_t nfds, int timeout);
#ifdef __cplusplus
}
#endif
#endif
