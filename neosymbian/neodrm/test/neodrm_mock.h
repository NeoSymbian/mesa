/* SPDX-License-Identifier: Apache-2.0 */
/* A host stand-in for the NeoGpu LDD: buffers in malloc'd memory, fences that retire at once (or when told). */
#ifndef NEODRM_MOCK_H
#define NEODRM_MOCK_H
#include <stdbool.h>
#include <stdint.h>
#include "../neodrm_uapi.h"

#define MOCK_N 64
struct mock_bo { bool used; uint64_t size; uint32_t flags; void *mem; char name[32]; };
struct mock_syncobj { bool used, has_fence; uint32_t fence; };
struct mock_handle { bool used; bool is_chunk; uint32_t bo; bool has_fence; uint32_t fence; };
struct mock {
   int channel_open, opens;
   bool auto_retire, fail_open;
   uint32_t next_fence, retired, next_queue;
   struct mock_bo bo[MOCK_N];
   struct mock_syncobj syncobj[MOCK_N];
   struct mock_handle handle[MOCK_N];
   bool queue[MOCK_N];
   /* what the last ops saw */
   /* runs inside GEM_CLOSE once the handle is free: another thread's work in that window */
   void (*during_gem_close)(void);
   int last_fn;
   int64_t last_timeout;
   struct neo_gpu_submit submit;
   struct neo_gpu_submit_cmd cmds[8];
   struct neo_gpu_submit_bo bos[8];
   struct neo_gpu_syncobj_ref in[8], out[8];
};
extern struct mock mock;
void mock_reset(void);
void mock_retire(void);
int mock_open_handles(void);
int mock_live_syncobjs(void);
int mock_live_bos(void);
#endif
