// SPDX-License-Identifier: Apache-2.0
// neodrm's transport on the device: the NeoGpu LDD through an RBusLogicalChannel (euser), plus the platform hooks
// GL0 left (neosymbian_hooks.h). Built for the device only: needs the kernel's neo_gpu.h on the include path.
#include <e32std.h>
#include <e32hal.h>
#include <e32svr.h>
#include <u32hal.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <e32debug.h>
#include "neo_gpu.h"
extern "C" {
#include "neodrm.h"
#include "neodrm_uapi.h"
#include "neosymbian_hooks.h"
}

// the C mirror (neodrm_uapi.h) is the kernel's header
#define SAME(c, k) static_assert(sizeof(c) == sizeof(k), #c)
SAME(neo_gpu_param, TNeoGpuParam);
SAME(neo_gpu_gem_new, TNeoGpuGemNew);
SAME(neo_gpu_gem_info, TNeoGpuGemInfo);
SAME(neo_gpu_cpu_prep, TNeoGpuCpuPrep);
SAME(neo_gpu_madvise, TNeoGpuMadvise);
SAME(neo_gpu_share, TNeoGpuShare);
SAME(neo_gpu_queue, TNeoGpuQueue);
SAME(neo_gpu_queue_query, TNeoGpuQueueQuery);
SAME(neo_gpu_submit_bo, TNeoGpuSubmitBo);
SAME(neo_gpu_submit_cmd, TNeoGpuSubmitCmd);
SAME(neo_gpu_submit, TNeoGpuSubmit);
SAME(neo_gpu_wait, TNeoGpuWait);
SAME(neo_gpu_syncobj, TNeoGpuSyncobj);
SAME(neo_gpu_syncobj_ref, TNeoGpuSyncobjRef);
SAME(neo_gpu_syncobj_array, TNeoGpuSyncobjArray);
SAME(neo_gpu_syncobj_wait, TNeoGpuSyncobjWait);
static_assert(NEO_GPU_VERSION == KNeoGpuVersion, "version");
static_assert(int(NEO_GPU_GET_PARAM) == int(ENeoGpuGetParam) && int(NEO_GPU_SUBMIT) == int(ENeoGpuSubmit) &&
              int(NEO_GPU_SYNCOBJ_IMPORT) == int(ENeoGpuSyncobjImport), "controls");
static_assert(int(NEO_GPU_NOTIFY_SYNCOBJ) == int(ENeoGpuNotifySyncobj), "requests");
static_assert(NEO_GPU_SUBMIT_SYNCOBJ_IN == KNeoGpuSubmitSyncobjIn && NEO_GPU_SUBMIT_SYNCOBJ_OUT == KNeoGpuSubmitSyncobjOut,
              "submit flags");

class RNeoGpu : public RBusLogicalChannel
	{
public:
	TInt Open() { return DoCreate(KNeoGpuName, TVersion(KNeoGpuVersion, 0, 0), KNullUnit, NULL, NULL, EOwnerProcess); }
	TInt Control(TInt aFn, TAny* a1) { return DoControl(aFn, a1); }
	void Request(TInt aFn, TRequestStatus& aStatus, TAny* a1) { DoRequest(aFn, aStatus, a1); }
	};

static TInt gChannel; // the channel's handle; neodrm opens it once per process and serialises open/close

static RNeoGpu Gpu()
	{
	RNeoGpu g;
	g.SetHandle(gChannel);
	return g;
	}

static int Errno(TInt aErr)
	{
	switch (aErr)
		{
	case KErrNone: return 0;
	case KErrNotFound: return -ENOENT;
	case KErrBadHandle: return -ENOENT; // a GEM or sync object handle the channel doesn't have
	case KErrNoMemory: return -ENOMEM;
	case KErrArgument: return -EINVAL;
	case KErrNotSupported: return -EINVAL;
	case KErrTimedOut: return -ETIMEDOUT;
	case KErrInUse: return -EBUSY;
	case KErrPermissionDenied: return -EPERM;
	case KErrOverflow: return -EOVERFLOW;
	case KErrCancel: return -ECANCELED;
	default: return aErr > 0 ? 0 : -EIO; // KErrAbort (a faulted submit), KErrDied, ...
		}
	}

static int Open()
	{
	RNeoGpu g;
	TInt r = g.Open();
	if (r == KErrNone)
		gChannel = g.Handle();
	return r == KErrNotFound ? -ENODEV : Errno(r);
	}

static void Close()
	{
	Gpu().Close();
	gChannel = 0;
	}

// GL7: each control's calls and time since the last neodrm_stats, for the engine's 2 s line (index 0: Map)
const int KStats = 32;
static uint32_t gCalls[KStats];
static uint64_t gNs[KStats];

static uint64_t Now()
	{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
	}

static void Count(int aIndex, uint64_t aStart)
	{
	__atomic_add_fetch(&gCalls[aIndex], 1, __ATOMIC_RELAXED);
	__atomic_add_fetch(&gNs[aIndex], Now() - aStart, __ATOMIC_RELAXED);
	}

static int Control(int aFn, void* a1)
	{
	uint64_t t = Now();
	TInt r = Gpu().Control(aFn, a1);
	if (aFn > 0 && aFn < KStats)
		Count(aFn, t);
	return Errno(r);
	}

static int Request(int aFn, void* a1)
	{
	TRequestStatus s;
	Gpu().Request(aFn, s, a1);
	User::WaitForRequest(s);
	return Errno(s.Int());
	}

static void* Map(int32_t aChunk, uint64_t* aSize)
	{
	uint64_t t = Now();
	RChunk c;
	c.SetHandle(aChunk);
	*aSize = (uint64_t)c.Size();
	void* p = c.Base();
	Count(0, t);
	return p;
	}

// " name calls/total us" for each control called since the last call (then cleared), into aBuf; its length
extern "C" int neodrm_stats(char* aBuf, int aLen)
	{
	static const char* const KNames[] = {"map", "param", "setparam", "new", "info", "close", "prep", "fini",
		"madvise", "export", "import", "qnew", "qclose", "qquery", "submit", "wait", "fw", "sonew", "sodel", "soreset",
		"sosignal", "sowait", "soquery", "soexport", "soimport"};
	const int names = sizeof(KNames) / sizeof(KNames[0]);
	int n = 0;
	for (int i = 0; i < KStats && n < aLen; ++i)
		{
		uint32_t calls = __atomic_exchange_n(&gCalls[i], 0, __ATOMIC_RELAXED);
		uint64_t ns = __atomic_exchange_n(&gNs[i], 0, __ATOMIC_RELAXED);
		if (calls)
			n += snprintf(aBuf + n, aLen - n, " %s %u/%u us", i < names ? KNames[i] : "?", (unsigned)calls,
				(unsigned)(ns / 1000));
		}
	return n < aLen ? n : aLen - 1;
	}

static void CloseHandle(int32_t aHandle)
	{
	RHandleBase h;
	h.SetHandle(aHandle);
	h.Close();
	}

static const neodrm_transport KTransport = {Open, Close, Control, Request, Map, CloseHandle};

extern "C" const neodrm_transport* neodrm_transport_default(void) { return &KTransport; }

// os_get_total_physical_memory (util/os_misc.c): no _SC_PHYS_PAGES in P.I.P.S.
extern "C" bool neosymbian_get_total_physical_memory(uint64_t* aSize)
	{
	TMemoryInfoV1Buf info;
	if (UserHal::MemoryInfo(info) != KErrNone)
		return false;
	*aSize = (uint64_t)(TUint)info().iTotalRamInBytes;
	return true;
	}

// the shader cache's home without MESA_SHADER_CACHE_DIR (util/disk_cache_os.c): the process's private folder on C:,
// where data caging lets only this process write
extern "C" const char* neosymbian_cache_home(void)
	{
	static char path[24];
	snprintf(path, sizeof(path), "C:/private/%08x", (unsigned)RProcess().SecureId().iId);
	mkdir("C:/private", 0755);
	mkdir(path, 0755);
	return path;
	}

// Mesa's queue threads by name ("ir3q0", "gdrv0", "disk$0"), not the P.I.P.S. default, so a panic names the thread;
// shortcut: a name another thread of the process already has keeps the default (RenameThread fails), fine for logs
extern "C" void neosymbian_thread_setname(const char* aName)
	{
	TBuf<KMaxKernelName> name;
	name.Copy(TPtrC8((const TUint8*)aName, Min((TInt)strlen(aName), 32)));
	User::RenameThread(name);
	}

// Mesa's log with MESA_LOG=syslog (compat/syslog.h): one debug-log line per message, cut at 200 bytes (the debug
// monitor faults on lines over 256)
extern "C" void syslog(int /*aPriority*/, const char* aFmt, ...)
	{
	char line[200];
	va_list ap;
	va_start(ap, aFmt);
	vsnprintf(line, sizeof(line), aFmt, ap);
	va_end(ap);
	size_t n = strlen(line);
	if (n && line[n - 1] == '\n')
		line[n - 1] = 0;
	RDebug::Printf("mesa: %s", line);
	}
