/* SPDX-License-Identifier: Apache-2.0 */
#include "neodrm_mock.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../neodrm.h"

struct mock mock;

void mock_reset(void)
{
   for (int i = 0; i < MOCK_N; i++)
      free(mock.bo[i].mem);
   memset(&mock, 0, sizeof(mock));
   mock.auto_retire = true;
}

void mock_retire(void) { mock.retired = mock.next_fence; }

static int count(const void *base, size_t stride)
{
   int n = 0;
   for (int i = 0; i < MOCK_N; i++)
      n += *(const bool *)((const char *)base + i * stride);
   return n;
}
int mock_open_handles(void) { return count(mock.handle, sizeof(mock.handle[0])); }
int mock_live_syncobjs(void) { return count(mock.syncobj, sizeof(mock.syncobj[0])); }
int mock_live_bos(void) { return count(mock.bo, sizeof(mock.bo[0])); }

static struct mock_bo *bo(uint32_t h) { return h && h <= MOCK_N && mock.bo[h - 1].used ? &mock.bo[h - 1] : NULL; }
static struct mock_syncobj *so(uint32_t h)
{
   return h && h <= MOCK_N && mock.syncobj[h - 1].used ? &mock.syncobj[h - 1] : NULL;
}
static struct mock_handle *kh(int32_t h)
{
   return h >= 0x100 && h < 0x100 + MOCK_N && mock.handle[h - 0x100].used ? &mock.handle[h - 0x100] : NULL;
}

static int32_t handle_new(struct mock_handle v)
{
   for (int i = 0; i < MOCK_N; i++) {
      if (!mock.handle[i].used) {
         mock.handle[i] = v;
         mock.handle[i].used = true;
         return 0x100 + i;
      }
   }
   return -ENFILE;
}

static uint32_t syncobj_new(bool has_fence, uint32_t fence)
{
   for (int i = 0; i < MOCK_N; i++) {
      if (!mock.syncobj[i].used) {
         mock.syncobj[i] = (struct mock_syncobj){true, has_fence, fence};
         return i + 1;
      }
   }
   return 0;
}

static bool signaled(const struct mock_syncobj *s) { return s->has_fence && s->fence <= mock.retired; }

static int mock_wait(struct neo_gpu_syncobj_wait *w)
{
   const uint32_t *h = (const uint32_t *)(uintptr_t)w->handles;
   unsigned done = 0;
   mock.last_timeout = w->timeout_ns;
   for (unsigned i = 0; i < w->count; i++) {
      struct mock_syncobj *s = so(h[i]);
      if (!s)
         return -EINVAL;
      if (!s->has_fence && !(w->flags & NEO_GPU_WAIT_FOR_SUBMIT))
         return -EINVAL;
      if (signaled(s)) {
         if (!done)
            w->first_signaled = i;
         done++;
      }
   }
   bool ok = (w->flags & NEO_GPU_WAIT_ALL) ? done == w->count : done > 0;
   return ok ? 0 : -ETIMEDOUT; /* the mock never blocks: an unretired fence times out at once */
}

static int control(int fn, void *a1)
{
   mock.last_fn = fn;
   uint32_t v = (uint32_t)(uintptr_t)a1;
   switch (fn) {
   case NEO_GPU_GET_PARAM: {
      struct neo_gpu_param *p = a1;
      static const uint64_t val[] = {[1] = 615, 512 * 1024, 0x06010500, 780000000, 0, 0x100000, 1, 1, 0, 0, 0, 0, 0,
                                     0x100000000ULL, 0xfff00000ULL};
      if (p->pipe != 0x10 || p->param == 0 || p->param >= sizeof(val) / sizeof(val[0]))
         return -EINVAL;
      p->value = p->param == 5 ? 1000000000000ULL : val[p->param];
      return 0;
   }
   case NEO_GPU_SET_PARAM:
      return 0;
   case NEO_GPU_GEM_NEW: {
      struct neo_gpu_gem_new *g = a1;
      for (int i = 0; i < MOCK_N; i++) {
         if (!mock.bo[i].used) {
            mock.bo[i] = (struct mock_bo){.used = true, .size = g->size, .flags = g->flags, .mem = calloc(1, g->size)};
            g->handle = i + 1;
            return 0;
         }
      }
      return -ENOMEM;
   }
   case NEO_GPU_GEM_INFO: {
      struct neo_gpu_gem_info *g = a1;
      struct mock_bo *b = bo(g->handle);
      if (!b)
         return -ENOENT;
      switch (g->info) {
      case 0: { /* GET_OFFSET: a new chunk handle each time */
         int32_t c = handle_new((struct mock_handle){.is_chunk = true, .bo = g->handle});
         if (c < 0)
            return c;
         g->value = (uint64_t)c;
         return 0;
      }
      case 1:
         g->value = 0x100000000ULL + (uint64_t)(g->handle - 1) * 0x1000000;
         return 0;
      case 2:
         memcpy(b->name, (const void *)(uintptr_t)g->value, g->len < 31 ? g->len : 31);
         return 0;
      case 5:
         g->value = b->flags;
         return 0;
      default:
         return -EINVAL;
      }
   }
   case NEO_GPU_GEM_CLOSE: {
      struct mock_bo *b = bo(v);
      if (!b)
         return -ENOENT;
      free(b->mem);
      memset(b, 0, sizeof(*b));
      void (*during)(void) = mock.during_gem_close;
      mock.during_gem_close = NULL;
      if (during)
         during();
      return 0;
   }
   case NEO_GPU_GEM_CPU_PREP:
      mock.last_timeout = ((struct neo_gpu_cpu_prep *)a1)->timeout_ns;
      return bo(((struct neo_gpu_cpu_prep *)a1)->handle) ? 0 : -ENOENT;
   case NEO_GPU_GEM_CPU_FINI:
      return bo(v) ? 0 : -ENOENT;
   case NEO_GPU_GEM_MADVISE:
      ((struct neo_gpu_madvise *)a1)->retained = 1;
      return 0;
   case NEO_GPU_GEM_EXPORT: {
      struct neo_gpu_share *s = a1;
      if (!bo(s->handle))
         return -ENOENT;
      s->chunk = handle_new((struct mock_handle){.is_chunk = true, .bo = s->handle});
      return s->chunk < 0 ? s->chunk : 0;
   }
   case NEO_GPU_GEM_IMPORT: {
      struct neo_gpu_share *s = a1;
      struct mock_handle *h = kh(s->chunk);
      if (!h || !h->is_chunk)
         return -EBADF;
      s->handle = h->bo;
      return 0;
   }
   case NEO_GPU_QUEUE_NEW: {
      struct neo_gpu_queue *q = a1;
      q->id = ++mock.next_queue;
      mock.queue[q->id] = true;
      return 0;
   }
   case NEO_GPU_QUEUE_CLOSE:
      if (v >= MOCK_N || !mock.queue[v])
         return -ENOENT;
      mock.queue[v] = false;
      return 0;
   case NEO_GPU_QUEUE_QUERY: {
      struct neo_gpu_queue_query *q = a1;
      if (q->id >= MOCK_N || !mock.queue[q->id] || q->param != 0 || q->len != 4)
         return -EINVAL;
      *(uint32_t *)(uintptr_t)q->data = 0;
      return 0;
   }
   case NEO_GPU_SUBMIT: {
      struct neo_gpu_submit *s = a1;
      /* as the LDD: sync objects only under their flag bits */
      if (!(s->flags & NEO_GPU_SUBMIT_SYNCOBJ_IN))
         s->nr_in_syncobjs = 0;
      if (!(s->flags & NEO_GPU_SUBMIT_SYNCOBJ_OUT))
         s->nr_out_syncobjs = 0;
      const struct neo_gpu_submit_bo *bos = (const void *)(uintptr_t)s->bos;
      const struct neo_gpu_submit_cmd *cmds = (const void *)(uintptr_t)s->cmds;
      if (s->nr_bos > 8 || s->nr_cmds > 8 || s->nr_in_syncobjs > 8 || s->nr_out_syncobjs > 8 ||
          s->syncobj_stride != sizeof(struct neo_gpu_syncobj_ref) || s->fence_fd != -1 || !mock.queue[s->queue_id])
         return -EINVAL;
      for (unsigned i = 0; i < s->nr_bos; i++)
         if (!bo(bos[i].handle))
            return -ENOENT;
      for (unsigned i = 0; i < s->nr_cmds; i++)
         if (cmds[i].submit_idx >= s->nr_bos || cmds[i].nr_relocs)
            return -EINVAL;
      mock.submit = *s;
      memcpy(mock.bos, bos, s->nr_bos * sizeof(*bos));
      memcpy(mock.cmds, cmds, s->nr_cmds * sizeof(*cmds));
      memcpy(mock.in, (const void *)(uintptr_t)s->in_syncobjs, s->nr_in_syncobjs * sizeof(mock.in[0]));
      memcpy(mock.out, (const void *)(uintptr_t)s->out_syncobjs, s->nr_out_syncobjs * sizeof(mock.out[0]));
      s->fence = ++mock.next_fence;
      for (unsigned i = 0; i < s->nr_out_syncobjs; i++) {
         struct mock_syncobj *o = so(mock.out[i].handle);
         if (o)
            *o = (struct mock_syncobj){true, true, s->fence};
      }
      if (mock.auto_retire)
         mock_retire();
      return 0;
   }
   case NEO_GPU_WAIT_FENCE: {
      struct neo_gpu_wait *w = a1;
      mock.last_timeout = w->timeout_ns;
      return w->fence <= mock.retired ? 0 : -ETIMEDOUT;
   }
   case NEO_GPU_SYNCOBJ_CREATE: {
      struct neo_gpu_syncobj *c = a1;
      c->handle = syncobj_new(c->flags & 1, 0);
      return c->handle ? 0 : -ENOMEM;
   }
   case NEO_GPU_SYNCOBJ_DESTROY:
      if (!so(v))
         return -EINVAL;
      mock.syncobj[v - 1].used = false;
      return 0;
   case NEO_GPU_SYNCOBJ_RESET:
   case NEO_GPU_SYNCOBJ_SIGNAL: {
      struct neo_gpu_syncobj_array *a = a1;
      const uint32_t *h = (const uint32_t *)(uintptr_t)a->handles;
      for (unsigned i = 0; i < a->count; i++) {
         struct mock_syncobj *s = so(h[i]);
         if (!s)
            return -EINVAL;
         s->has_fence = fn == NEO_GPU_SYNCOBJ_SIGNAL;
         s->fence = 0;
      }
      return 0;
   }
   case NEO_GPU_SYNCOBJ_WAIT:
      return mock_wait(a1);
   case NEO_GPU_SYNCOBJ_QUERY: {
      struct neo_gpu_syncobj_array *a = a1;
      const uint32_t *h = (const uint32_t *)(uintptr_t)a->handles;
      uint64_t *p = (uint64_t *)(uintptr_t)a->points;
      for (unsigned i = 0; i < a->count; i++)
         p[i] = so(h[i]) && signaled(so(h[i])) ? 1 : 0;
      return 0;
   }
   case NEO_GPU_SYNCOBJ_EXPORT: {
      struct neo_gpu_share *s = a1;
      struct mock_syncobj *o = so(s->handle);
      if (!o || !o->has_fence)
         return -EINVAL;
      s->chunk = handle_new((struct mock_handle){.has_fence = true, .fence = o->fence});
      return s->chunk < 0 ? s->chunk : 0;
   }
   case NEO_GPU_SYNCOBJ_IMPORT: {
      struct neo_gpu_share *s = a1;
      struct mock_handle *h = kh(s->chunk);
      if (!h || h->is_chunk)
         return -EBADF;
      s->handle = syncobj_new(true, h->fence);
      return s->handle ? 0 : -ENOMEM;
   }
   default:
      return -EINVAL;
   }
}

static int request(int fn, void *a1)
{
   if (fn == NEO_GPU_NOTIFY_SYNCOBJ)
      return control(NEO_GPU_SYNCOBJ_WAIT, a1);
   if (fn == NEO_GPU_NOTIFY_FENCE)
      return control(NEO_GPU_WAIT_FENCE, a1);
   return -EINVAL;
}

static int open_(void)
{
   if (mock.fail_open)
      return -ENOENT;
   mock.channel_open++;
   mock.opens++;
   return 0;
}
static void close_(void) { mock.channel_open--; }

static void *map(int32_t chunk, uint64_t *size)
{
   struct mock_handle *h = kh(chunk);
   if (!h || !h->is_chunk || !bo(h->bo))
      return NULL;
   *size = mock.bo[h->bo - 1].size;
   return mock.bo[h->bo - 1].mem;
}

static void close_handle(int32_t h)
{
   if (kh(h))
      mock.handle[h - 0x100].used = false;
}


static const struct neodrm_transport mock_transport = {open_, close_, control, request, map, close_handle};
const struct neodrm_transport *neodrm_transport_default(void) { return &mock_transport; }
