// SPDX-License-Identifier: Apache-2.0
// NEOGL.EXE's and NEOGLES.EXE's start (docs hardware/gpu-mesa.md, GL1, GL2): runs neogl.c's test, or neogles.c's
// cases when built with -DNEOGLES, and prints to the debug log. The exit reason is the number of failures. Linked by
// build's build_rust_exe.py from libneogl.a / libneogles.a (build.sh), with the libs of neosymbian/exes.txt.
#include <e32std.h>
#include <e32base.h>
#include <e32debug.h>
#include <stdlib.h>
#include <string.h>

#ifdef NEOGLES
#define NAME "neogles"
#define RUN neogles_run
#define LOG_LEVEL "warning" // the cases time shader compiles: no per-shader debug lines
#else
#define NAME "neogl"
#define RUN neogl_run
#define LOG_LEVEL "debug"
#endif

extern "C" {
int RUN(const char* aArgs);

void neogl_log(const char* aLine) { RDebug::Printf("%s", aLine); }

// not in P.I.P.S.: sync (ddebug's hang report)
void sync(void) {}

// zlib, only for freedreno's FD_RD_DUMP command-stream dumps (a debug option): not linked
typedef void* gzFile;
gzFile gzopen(const char*, const char*) { return NULL; }
int gzwrite(gzFile, const void*, unsigned) { return 0; }
int gzflush(gzFile, int) { return -1; }
int gzclose(gzFile) { return -1; }
const char* gzerror(gzFile, int* aErr) { if (aErr) *aErr = -1; return "no zlib"; }

// the browser's cxxrt reports fatal C++ runtime errors here (its Rust side in a browser EXE)
void cxxrt_fatal(const char* aWhat, const char* aDetail)
	{
	RDebug::Printf(NAME ": cxxrt fatal: %.100s %.100s", aWhat, aDetail ? aDetail : "");
	abort();
	}
}

// A run that hangs (a Mesa thread that died while the main thread waits for it) would keep the shell waiting, so the
// next run never starts: after KHangSecs without an end the watchdog says so and ends the process. Not a P.I.P.S.
// thread, so it works whatever state P.I.P.S. is in.
const TInt KHangSecs = 300;

static TInt Watchdog(TAny*)
	{
	User::After(KHangSecs * 1000000);
	RDebug::Printf(NAME ": HANG, no end after %d s (the last lines show where); ending the process", KHangSecs);
	RProcess().Kill(KErrTimedOut);
	return KErrNone;
	}

TInt E32Main()
	{
	// P.I.P.S. pushes onto the cleanup stack, so it needs one and a TRAP around it (E32USER-CBase 66 without the TRAP),
	// as a C program's crt0 gives main
	CTrapCleanup* cleanup = CTrapCleanup::New();
	RDebug::Printf(NAME ": start");
	// Mesa's messages (EGL, the loader, freedreno) to the debug log too; the caller's environment wins
	setenv("MESA_LOG", "syslog", 0);
	setenv("EGL_LOG_LEVEL", "debug", 0);
	setenv("MESA_LOG_LEVEL", LOG_LEVEL, 0);
	// "fake" (QEMU virt): neodrm reports an A615 for the stub GPU, so the whole CPU side runs (no real pixels)
	TBuf<64> arg;
	if (User::CommandLineLength() <= arg.MaxLength())
		User::CommandLine(arg);
	TBuf8<64> args;
	args.Copy(arg);
	const char* argz = (const char*)args.PtrZ();
	if (strstr(argz, "fake"))
		setenv("NEODRM_FAKE_A615", "1", 1);
	RThread watchdog;
	TBool watched = watchdog.Create(_L("watchdog"), Watchdog, 0x2000, NULL, NULL) == KErrNone;
	if (watched)
		watchdog.Resume();
	TInt failures = 0;
	TRAPD(leave, failures = RUN(argz));
	if (watched)
		{
		watchdog.Kill(KErrNone);
		watchdog.Close();
		}
	if (leave != KErrNone)
		{
		RDebug::Printf(NAME ": left with %d", leave);
		failures++;
		}
	RDebug::Printf(NAME ": %s (%d failed)", failures ? "FAIL" : "PASS", failures);
	delete cleanup;
	return failures;
	}
