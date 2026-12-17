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
	// P.I.P.S. needs a cleanup stack, which a C program's crt0 would make
	CTrapCleanup* cleanup = CTrapCleanup::New();
	RDebug::Printf("neogl: start");
	TInt failures = neogl_run();
	RDebug::Printf("neogl: %s (%d failed)", failures ? "FAIL" : "PASS", failures);
	delete cleanup;
	return failures;
	}
