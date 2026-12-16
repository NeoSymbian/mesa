// SPDX-License-Identifier: Apache-2.0
// neodrm's transport on the device: the NeoGpu LDD through an RBusLogicalChannel (euser), plus the platform hooks
// GL0 left (neosymbian_hooks.h). Built for the device only: needs the kernel's neo_gpu.h on the include path.
#include <e32std.h>
#include <e32hal.h>
#include <e32svr.h>
#include <u32hal.h>
#include <errno.h>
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

static int Control(int aFn, void* a1) { return Errno(Gpu().Control(aFn, a1)); }

static int Request(int aFn, void* a1)
	{
	TRequestStatus s;
	Gpu().Request(aFn, s, a1);
	User::WaitForRequest(s);
	return Errno(s.Int());
	}

static void* Map(int32_t aChunk, uint64_t* aSize)
	{
	RChunk c;
	c.SetHandle(aChunk);
	*aSize = (uint64_t)c.Size();
	return c.Base();
	}

static void CloseHandle(int32_t aHandle)
	{
	RHandleBase h;
	h.SetHandle(aHandle);
	h.Close();
	}

// The uAPI's timeouts are on the kernel's fast counter, in ns; the user side reads only its low 32 bits.
// shortcut: wraps are counted here, so a gap of more than one wrap between calls (2^32 ticks: 223 s at 19.2 MHz) loses
// time and timeouts end early; drop this when the uAPI takes relative timeouts (or a 64-bit "now").
static uint64_t gTicks; // high 32 bits: wraps seen; low: the last reading

static int64_t NowNs()
	{
	static TInt hz;
	if (!hz && UserSvr::HalFunction(EHalGroupKernel, EKernelHalFastCounterFrequency, &hz, NULL) != KErrNone)
		hz = 1000000;
	uint64_t old = __atomic_load_n(&gTicks, __ATOMIC_ACQUIRE), ticks;
	do
		{
		TUint32 c = User::FastCounter();
		ticks = ((old >> 32) + (c < (TUint32)old ? 1 : 0)) << 32 | c;
		} while (!__atomic_compare_exchange_n(&gTicks, &old, ticks, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
	return (int64_t)(ticks / hz * 1000000000 + ticks % hz * 1000000000 / hz);
	}

static const neodrm_transport KTransport = {Open, Close, Control, Request, Map, CloseHandle, NowNs};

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
