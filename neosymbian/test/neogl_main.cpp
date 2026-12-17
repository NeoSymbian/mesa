// SPDX-License-Identifier: Apache-2.0
// NEOGL.EXE's start (docs hardware/gpu-mesa.md, GL1): runs neogl.c's test and prints to the debug log. The exit
// reason is the number of failed checks. Linked by build's build_rust_exe.py from libneogl.a (build.sh), with
// libs=libc,libpthread,libm (neosymbian/exes.txt).
#include <e32std.h>
#include <e32base.h>
#include <e32debug.h>
#include <stdlib.h>

extern "C" {
int neogl_run(void);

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
	RDebug::Printf("neogl: cxxrt fatal: %.100s %.100s", aWhat, aDetail ? aDetail : "");
	abort();
	}
}

TInt E32Main()
	{
	// P.I.P.S. pushes onto the cleanup stack, so it needs one and a TRAP around it (E32USER-CBase 66 without the TRAP),
	// as a C program's crt0 gives main
	CTrapCleanup* cleanup = CTrapCleanup::New();
	RDebug::Printf("neogl: start");
	// Mesa's messages (EGL, the loader, freedreno) to the debug log too; the caller's environment wins
	setenv("MESA_LOG", "syslog", 0);
	setenv("EGL_LOG_LEVEL", "debug", 0);
	setenv("MESA_LOG_LEVEL", "debug", 0);
	// "neogl fake" (QEMU virt): neodrm reports an A615 for the stub GPU, so the whole CPU side runs (no real pixels)
	TBuf<16> arg;
	if (User::CommandLineLength() <= arg.MaxLength())
		User::CommandLine(arg);
	if (arg == _L("fake"))
		setenv("NEODRM_FAKE_A615", "1", 1);
	TInt failures = 0;
	TRAPD(leave, failures = neogl_run());
	if (leave != KErrNone)
		{
		RDebug::Printf("neogl: left with %d", leave);
		failures++;
		}
	RDebug::Printf("neogl: %s (%d failed)", failures ? "FAIL" : "PASS", failures);
	delete cleanup;
	return failures;
	}
