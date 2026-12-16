/* SPDX-License-Identifier: MIT */
/* NeoSymbian: no syslog in P.I.P.S.; Mesa's MESA_LOG=syslog is then silent. */
#ifndef NEOSYMBIAN_SYSLOG_H
#define NEOSYMBIAN_SYSLOG_H
#define LOG_ERR 3
#define LOG_WARNING 4
#define LOG_INFO 6
#define LOG_DEBUG 7
#define LOG_USER (1 << 3)
#define LOG_PID 0x01
#define LOG_NDELAY 0x08
/* shortcut: messages are dropped; route to RDebug when Mesa's logging is needed on the device */
static inline void syslog(int priority, const char *fmt, ...) { (void)priority; (void)fmt; }
static inline void openlog(const char *ident, int option, int facility) { (void)ident; (void)option; (void)facility; }
#endif
