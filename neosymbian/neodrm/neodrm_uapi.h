/* SPDX-License-Identifier: Apache-2.0 */
/* The NeoGpu uAPI v1 in C: a mirror of the kernel's baseport/arm64/common/inc/neo_gpu.h (C++, e32def.h types), as
 * e32-sys's gpu.rs is. neodrm_euser.cpp checks it against the real header when built for the device. */
#ifndef NEODRM_UAPI_H
#define NEODRM_UAPI_H
#include <stdint.h>

#define NEO_GPU_VERSION 1

enum neo_gpu_control {
   NEO_GPU_GET_PARAM = 1,
   NEO_GPU_SET_PARAM,
   NEO_GPU_GEM_NEW,
   NEO_GPU_GEM_INFO,
   NEO_GPU_GEM_CLOSE,       /* a1 = handle by value */
   NEO_GPU_GEM_CPU_PREP,
   NEO_GPU_GEM_CPU_FINI,    /* a1 = handle by value */
   NEO_GPU_GEM_MADVISE,
   NEO_GPU_GEM_EXPORT,
   NEO_GPU_GEM_IMPORT,
   NEO_GPU_QUEUE_NEW,
   NEO_GPU_QUEUE_CLOSE,     /* a1 = queue id by value */
   NEO_GPU_QUEUE_QUERY,
   NEO_GPU_SUBMIT,
   NEO_GPU_WAIT_FENCE,
   NEO_GPU_LOAD_FIRMWARE,
   NEO_GPU_SYNCOBJ_CREATE,
   NEO_GPU_SYNCOBJ_DESTROY, /* a1 = handle by value */
   NEO_GPU_SYNCOBJ_RESET,
   NEO_GPU_SYNCOBJ_SIGNAL,
   NEO_GPU_SYNCOBJ_WAIT,
   NEO_GPU_SYNCOBJ_QUERY,
   NEO_GPU_SYNCOBJ_EXPORT,
   NEO_GPU_SYNCOBJ_IMPORT,
};

enum neo_gpu_request { NEO_GPU_NOTIFY_FENCE = 1, NEO_GPU_NOTIFY_SYNCOBJ = 2 };

#define NEO_GPU_WAIT_ALL 0x1u
#define NEO_GPU_WAIT_FOR_SUBMIT 0x2u
#define NEO_GPU_WAIT_AVAILABLE 0x4u

/* Timeouts are relative ns (0 = poll; INT64_MAX = forever). SUBMIT honours only SYNCOBJ_IN/OUT of msm's flags. */
#define NEO_GPU_SUBMIT_SYNCOBJ_IN 0x08000000u
#define NEO_GPU_SUBMIT_SYNCOBJ_OUT 0x04000000u
struct neo_gpu_param { uint32_t pipe, param; uint64_t value; uint32_t len, pad; };
struct neo_gpu_gem_new { uint64_t size; uint32_t flags, handle; };
struct neo_gpu_gem_info { uint32_t handle, info; uint64_t value; uint32_t len, pad; };
struct neo_gpu_cpu_prep { uint32_t handle, op; int64_t timeout_ns; };
struct neo_gpu_madvise { uint32_t handle, madv, retained, pad; };
struct neo_gpu_share { uint32_t handle; int32_t chunk; };
struct neo_gpu_queue { uint32_t flags, prio, id, pad; };
struct neo_gpu_queue_query { uint64_t data; uint32_t id, param, len, pad; };
struct neo_gpu_submit_bo { uint32_t flags, handle; uint64_t presumed; };
struct neo_gpu_submit_cmd { uint32_t type, submit_idx, submit_offset, size, pad, nr_relocs; uint64_t relocs, iova; };
struct neo_gpu_submit {
   uint32_t flags, fence, nr_bos, nr_cmds;
   uint64_t bos, cmds;
   int32_t fence_fd;
   uint32_t queue_id;
   uint64_t in_syncobjs, out_syncobjs;
   uint32_t nr_in_syncobjs, nr_out_syncobjs, syncobj_stride, pad;
};
struct neo_gpu_wait { uint32_t fence, pad; int64_t timeout_ns; uint32_t queue_id, pad2; };
struct neo_gpu_syncobj { uint32_t handle, flags; };
struct neo_gpu_syncobj_ref { uint32_t handle, flags; uint64_t point; };
struct neo_gpu_syncobj_array { uint64_t handles, points; uint32_t count, flags; };
struct neo_gpu_syncobj_wait {
   uint64_t handles, points;
   int64_t timeout_ns;
   uint32_t count, flags, first_signaled, pad;
};

#ifdef __cplusplus
#define NEO_GPU_CHECK_SIZE(t, n) static_assert(sizeof(struct t) == (n), #t)
#else
#define NEO_GPU_CHECK_SIZE(t, n) _Static_assert(sizeof(struct t) == (n), #t)
#endif
NEO_GPU_CHECK_SIZE(neo_gpu_param, 24);
NEO_GPU_CHECK_SIZE(neo_gpu_gem_new, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_gem_info, 24);
NEO_GPU_CHECK_SIZE(neo_gpu_cpu_prep, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_madvise, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_share, 8);
NEO_GPU_CHECK_SIZE(neo_gpu_queue, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_queue_query, 24);
NEO_GPU_CHECK_SIZE(neo_gpu_submit_bo, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_submit_cmd, 40);
NEO_GPU_CHECK_SIZE(neo_gpu_submit, 72);
NEO_GPU_CHECK_SIZE(neo_gpu_wait, 24);
NEO_GPU_CHECK_SIZE(neo_gpu_syncobj, 8);
NEO_GPU_CHECK_SIZE(neo_gpu_syncobj_ref, 16);
NEO_GPU_CHECK_SIZE(neo_gpu_syncobj_array, 24);
NEO_GPU_CHECK_SIZE(neo_gpu_syncobj_wait, 40);
#endif
