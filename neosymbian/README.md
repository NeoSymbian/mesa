# Mesa for NeoSymbian (GL0, GL1, GL2)

GL0 was a time-boxed spike. It showed that Mesa's freedreno gallium driver, with GLES2 and EGL (surfaceless), builds
as **static** code for the NeoSymbian user side and links into one program. The user side is ARMv8-A AArch32 with the
softfp calling convention and P.I.P.S. libc (never an `eabihf` target).

GL1 adds **`neodrm/`** (Apache-2.0): the libdrm subset freedreno's msm backend and EGL call, over the NeoGpu LDD's
uAPI v1 (kernel `baseport/arm64/common/inc/neo_gpu.h`, docs `hardware/gpu.md`). See [neodrm](#neodrm-gl1) below.

## Build

```sh
# host: meson >= 1.5, mako, pyyaml, packaging (e.g. a uv venv on PATH); bison >= 3 (macOS: brew install bison,
# found at /opt/homebrew/opt/bison by build.sh); flex; pkg-config; the browser SDK
# (NeoSymbian/browser tools/symbian-sdk.sh -> ~/.local/share/neosymbian-sdk); the kernel's neo_gpu.h
# (NEOSYMBIAN_KERNEL=<a NeoSymbian/kernel checkout>, default fork/mesa/../../kernel)
fork/mesa/neosymbian/build.sh [BUILDDIR]            # default BUILDDIR: fork/mesa/build/symbian (ignored)
BUILDTYPE=minsize fork/mesa/neosymbian/build.sh DIR  # -Os
```

The script runs six steps:
1. `meson setup` with `cross-armv8-symbian.txt`. Host system `symbian`, `arm` / `armv8-a`. The compilers are the SDK's
   `armv8-symbian-gcc/g++/ar`. The options are freedreno (msm), GLES2, EGL surfaceless and `opengl=true`. Everything
   else is off: no Vulkan, X11/Wayland, GBM, LLVM, zstd, expat or xmlconfig. The shader cache is on (GL2, below),
   with zlib: P.I.P.S.'s `zlib.h` through `libdrm-stub/pkgconfig/zlib.pc`.
   `--wrap-mode=nodownload` keeps the host-tool subprojects (libarchive, libxml2, lua) out.
2. `ninja` builds only what libgallium, libEGL and libGLESv2 would be linked from. Symbian has no DSOs, so the `.so`
   links themselves are never built, and neither are the host tools (`fd5_layout`, `fd6_layout`).
3. Those objects and archives are merged into **`BUILDDIR/neosymbian/libneomesa.a`** (about 36 MB with symbols): the
   static library an EXE links. Its calls to `open`, `close`, `dup`, `fcntl`, `ioctl`, `poll`, `lseek` and `fstat` are
   renamed to `neosymbian_*` (`objcopy --redefine-sym`), neodrm's (see the device fd below). Its zlib calls
   (`deflateInit_`, `deflate`, `deflateEnd`, `inflateInit_`, `inflate`, `inflateEnd`, `crc32`) are renamed to the
   `*_r` names `libzcore.dll` exports (P.I.P.S.'s `libz.dll` is not in the ROM), so the EXEs link `libs=...,libzcore`.
4. `neodrm/neodrm.c` and `neodrm/neodrm_euser.cpp` are compiled: `neodrm.o` and `neodrm_euser.o`, which an EXE links
   with the archive.
5. `test/egltest.c` is linked into `BUILDDIR/neosymbian/egltest.elf`. The test calls `eglGetPlatformDisplay(SURFACELESS)`,
   `eglInitialize` and `glGetString`. It links against `libneomesa.a`, neodrm, the glue stubs, and the C++ runtime a browser
   EXE gets (the browser's `std/cxxrt/src/cxxrt.cpp` plus the self-contained libstdc++ members from the ARMv5TE
   multilib). The link uses the SDK's link mode: P.I.P.S., libm, libpthread and euser resolve against weak stubs of
   their frozen exports, so a symbol P.I.P.S. lacks shows up as undefined. The link has **no undefined symbols**.

6. **`BUILDDIR/neosymbian/libneogl.a`** (GL1): `test/neogl.c` (the test), `test/neogl_main.cpp` (`E32Main`, the debug
   log, the few stubs an EXE still needs), neodrm, the C++ runtime and `libneomesa.a` in one archive.

**NEOGL.EXE** (0xE000A001, `exes.txt` here) is linked by build's `build_rust_exe.py`, which takes any static archive
that defines `E32Main`: copy `libneogl.a` and `exes.txt` (as e.g. `rust/neogl.txt`, or its line into `rust/exes.txt`)
into build's `rust/`. Since GL2, build's `neo apps` does that from its `sources.lock` pin (`mesa`), with
`BUILDTYPE=minsize STRIP=1`. With `BUILDTYPE=minsize` the image is 15.1 MB (code 14.9 MB); `strip --strip-debug` the archive
first (215 MB with `-g`, 31 MB without). It imports 198 functions (euser 24, libc 114, libpthread 26, libm 34). The
test makes a surfaceless EGL context (`EGL_NO_CONFIG_KHR`, GLES 3.0), draws a red triangle over a blue clear into a
64×64 RGBA8 renderbuffer, reads it back and checks every pixel, and checks that `GL_RENDERER` names a 615. Each line goes
to the debug log (`RDebug::Printf`, prefix `neogl:`), the last one `neogl: PASS|FAIL (N failed)`; the exit reason is N.
Mesa's threads get a 1 MB stack (`thrd_create`; P.I.P.S. gives 8 KB by default). FD_RD_DUMP's zlib calls are stubs.
`E32Main` runs the test under a TRAP with a cleanup stack (P.I.P.S. pushes onto it: E32USER-CBase 66 without the TRAP)
and sets `MESA_LOG=syslog` and debug log levels, so EGL's, the loader's and freedreno's messages appear as `mesa: ...`
lines. `neogl fake` sets `NEODRM_FAKE_A615`: on QEMU `virt`, whose stub GPU reports chip 0, neodrm then answers an
A615's GPU id, chip id and GMEM, so EGL, the GLES 3.2 context, the shader compiler and the submits all run; the stub
runs no command, so the pixel checks fail (3 failed, the expected result). Plain `neogl` on `virt` fails at
`eglInitialize` (exit 1) after opening the device.

## Size (egltest.elf, `--gc-sections`, ARM state)

| Build | text (.text + .rodata) | data | bss |
|---|---|---|---|
| release (-O3) | 19.2 MB (10.1 MB code + 9.1 MB rodata) | 11 KB | 182 KB |
| minsize (-Os) | 14.9 MB | 11 KB | 182 KB |
| egltest alone | 13.7 KB | 0 | 0 |

The biggest single object is `nir_opt_algebraic.c` at 7.2 MB (-O3). Next come `main_dlist.c` (408 KB), the format
tables (364 KB), `vbo_exec_api.c` (347 KB) and `nir_constant_expressions.c` (336 KB). The image has only `R_ARM_ABS32`,
`R_ARM_CALL`, `R_ARM_JUMP24` and `R_ARM_TARGET1` relocations and no TLS sections: `__thread` goes through emulated TLS
(the browser's cxxrt). That suits an E32 image.

## Portability gaps

Libc gaps are handled in `compat/`. The cross file puts that folder on the include path and force-includes
`compat/neosymbian_compat.h`, so Mesa's sources stay untouched for them. Where Mesa's own logic had to change, the
patch is guarded by `DETECT_OS_SYMBIAN`, `__symbian__` or `host_machine.system() == 'symbian'`, with one concern per
commit. "compat" in the table means this folder, added in the commit that adds this README.

| Gap | Where | Fix | Patch commit |
|---|---|---|---|
| No `symbian` host in Mesa's build | meson.build, util/detect_os.h | `symbian` joins the KMS/DRM systems (freedreno, DRI and EGL get built). Adds `DETECT_OS_SYMBIAN` (+ `DETECT_OS_POSIX`) | b257eb2 |
| Endianness not detectable (no `endian.h`) | util/u_endian.h | Little-endian, as on Android and Windows | b257eb2 |
| No `dlopen` / libdl | meson.build | `dep_dl` skipped. Drivers are linked in statically (pipe_loader_static); EGL links libgallium directly | b257eb2 |
| `has_function('clock_gettime')` is a false NO (the SDK wrapper force-includes `<pthread.h>`, which clashes with meson's prototype-less probe), then `-lrt` is required | meson.build | No librt probe on symbian: `clock_gettime` is in P.I.P.S. libc | b257eb2 |
| No `posix_memalign` (GCC's builtin passes the probe) | meson.build | Probe skipped; `os_malloc_aligned` over-allocates instead | b257eb2 |
| No `pthread_barrier_t` | util/u_thread.h, u_thread.c | Mesa's mutex + condvar barrier | 416d5c9 |
| No `pthread_sigmask`, no `pthread_getcpuclockid` | util/u_thread.c | Threads are created without signal masking; the per-thread CPU time is 0 | 416d5c9 |
| No `pthread_condattr_setclock` | util/cnd_monotonic.c, egl/drivers/dri2/egl_dri2.c | Condvars stay on CLOCK_REALTIME. Monotonic deadlines become relative waits on the real-time clock. EGL reusable syncs compute deadlines on CLOCK_REALTIME | 34cabfa |
| `mmap` only maps files (no GEM buffer maps of the DRM fd) | util/os_mman.h | `os_mmap`/`os_munmap` → `neosymbian_mmap`/`neosymbian_munmap` (`compat/neosymbian_hooks.h`). GL1: RChunk-backed BO maps | 399b320 |
| No `_SC_PHYS_PAGES` (`os_get_total_physical_memory`) | util/os_misc.c | `neosymbian_get_total_physical_memory` hook. GL1: HAL `EMemoryRAM` | 399b320 |
| No `open_memstream` (no `funopen` either) | util/memstream.c/.h | `u_memstream` over `tmpfile()`, as on Windows | a15b443 |
| No `std::mutex` (arm-none-eabi's libstdc++ has no gthreads) | util/texcompress_astc_luts.* | `simple_mtx_t` plus a scope unlock | 00014d3 |
| No `MAP_ANON` | gallium/auxiliary/rtasm/rtasm_execmem.c | The malloc fallback. rtasm only matters on x86 | f2ace9f |
| No `nftw` and no `/proc/device-tree` | freedreno/perfcntrs/freedreno_dt.c | Not built on symbian; only tools (fdperf, pps) use it | f98598c |
| No build-id notes (`dl_iterate_phdr`) | freedreno/ir3/ir3_disk_cache.cpp | GL2: the cache key is Mesa's version and git commit (`git_sha1.h`) instead | cf966fe, 49fcbc3 |
| No `openat`/`fstatat`/`unlinkat`/`dirfd`, no `statvfs` | util/disk_cache.c, disk_cache_os.c | GL2: the shader cache is always the database type (`mesa_cache_db`); the multi-file cache's folder walks are left out | 06f3bf4 |
| No `MAP_FIXED`/`MAP_ANONYMOUS` (the cache index's guard pages); P.I.P.S.'s file `mmap` goes through System V shared memory, which fails here | util/disk_cache_os.c | GL2: the index is read into the heap when the cache opens and written back when it closes (one process per cache) | 06f3bf4 + GL2 fix |
| No `HOME` or passwd database (the cache's folder) | util/disk_cache_os.c | GL2: without `MESA_SHADER_CACHE_DIR`, the cache lives in `C:/private/<SID>` (`neosymbian_cache_home`, neodrm_euser.cpp) | 06f3bf4 |
| P.I.P.S. file calls are slow (each a file-server request): a cache miss reads every database part's headers, 50 parts by default | util/mesa_cache_db_multipart.c | GL2: one part on Symbian (`MESA_DISK_CACHE_DATABASE_NUM_PARTS` still overrides) | GL2 |
| No `flock` | util/mesa_cache_db.c | compat: always succeeds. Data caging gives each process its own cache folder, so one process writes it | compat |
| A shader cache writer thread panicked (KERN-EXEC 0) at `eglTerminate` on the Pixel (image 4: `disk$1`, a thread the queue starts on demand from another worker) | util/disk_cache.c | one cache thread on Symbian, started with the cache; NEOGLES ends a hung run after 300 s so the shell carries on | 2026-12-17 |
| ir3 tests always built (they need `fmemopen`, `errx`) | freedreno/ir3/meson.build | Built only with `-Dbuild-tests=true` | e1c858c |
| No `static_assert` macro in C (`<assert.h>` predates C11) | everywhere | compat: `static_assert` → `_Static_assert` | compat |
| `NULL` is a plain `0` in C (e32def.h) | `%p` and varargs, e.g. freedreno's `DBG_BLIT` | compat: `((void *)0)` in C | compat |
| `offsetof` goes through `__offsetof`, which fd6_query.cc redefines | freedreno a6xx | compat: `offsetof` → `__builtin_offsetof` | compat |
| `ENODATA`, `O_CLOEXEC` missing | freedreno/drm/msm, drm.h | compat: defined (`O_CLOEXEC` = 0: there is no exec) | compat |
| No `alloca` declaration | nir_vla.h | compat: `__builtin_alloca` | compat |
| No `log2`/`log2f` in C | u_math.c, nir constant folding, tgsi | compat: frexp-based, exact for powers of two (as the browser SDK's C++ one) | compat |
| No `getline` | ir3 assembler lexer | compat: an inline implementation | compat |
| No `poll.h` (our ossrv exports `poll`) | util/libsync.h | compat/poll.h matching ossrv's `neo_posix.cpp` | compat |
| No `syslog.h` | util/log.c | compat/syslog.h declares `syslog`; neodrm_euser.cpp prints each message to the debug log (`mesa: ...`), so `MESA_LOG=syslog` shows Mesa's messages on the device | compat |
| No `mkstemps` | util/log.c (`MESA_LOG_FILE_AUTO`) | compat: fails, so only `MESA_LOG_FILE` works | compat |
| No `sys/syscall.h` (`syscall(SYS_gettid)`) | freedreno_util.h `DBG()` | compat: the pthread id stands in for the tid | compat |
| `open_memstream` called directly | freedreno/ir3/ir3_shader.c | compat: a tmpfile stand-in. The disasm round trip works; IR3_SHADER_DEBUG dumps print nothing | compat |
| No `__cxa_atexit`/`__dso_handle` | C++ static destructors | `-fno-use-cxa-atexit` in the cross file (`atexit()`) | compat |
| No libdrm | freedreno/drm, loader, EGL | `libdrm-stub/`: libdrm 2.4.133's own `xf86drm.h` (MIT) plus Mesa's drm-uapi headers via `libdrm.pc`. The `drm*` functions Mesa calls are neodrm's (GL1) | compat |
| No `sync()`, `dlsym`, zlib import library | ddebug, EGL (CL events), FD_RD_DUMP | glue stubs; `dlsym` comes from the browser's cxxrt. On the device, zlib is P.I.P.S. `libz` | compat |
| The C++ runtime | operator new/delete, RTTI vtables, hashtable, `__throw_*`, rwlocks, emulated TLS | The browser's cxxrt plus the libstdc++ members it extracts (`operator new` from build's start-up code in an EXE, from the glue here) | compat |

## neodrm (GL1)

| File | What |
|---|---|
| `neodrm/neodrm.h` | The transport interface (`open`, `close`, `control` = DoControl, `request` = DoRequest waited for, `map` a chunk handle, `close_handle`) and the `neosymbian_*` libc entry points |
| `neodrm/neodrm_uapi.h` | uAPI v1 in C, a mirror of `neo_gpu.h` (checked against it, size by size, when `neodrm_euser.cpp` compiles) |
| `neodrm/neodrm.c` | `drmIoctl`, `drmCommand*`, `drmGetVersion` (msm 1.12), `drmGetCap`, `drmGetDevice(s)2`, `drmPrime*`, `drmSyncobj*`; the DRM fds; `neosymbian_mmap/munmap` (the `os_mmap` hook) |
| `neodrm/neodrm_euser.cpp` | The device transport over `RBusLogicalChannel` ("NeoGpu"), plus `neosymbian_get_total_physical_memory` (`UserHal::MemoryInfo`). Device only |
| `neodrm_prime_fd_from_chunk` | GL3: a prime fd for a chunk handle another process shared (the browser's protocol 1.26 buffers), for `glImportMemoryFdEXT`; `build.sh` also writes `libneodrm.a` (neodrm.o + neodrm_euser.o) for the browser's engine |
| `neodrm/test/` | The host tests: a mock LDD (`neodrm_mock.c`) and `neodrm_test.c` |

**Host tests:** `fork/mesa/neosymbian/neodrm/test/run.sh` builds `neodrm.c` with the mock using the host's `cc`
(ASan + UBSan, `-Werror`) and runs it: `neodrm: 156 checks, 0 failed`. The tests go through the calls Mesa makes:
the device (probe, open, version, caps, `fcntl(F_DUPFD_CLOEXEC)`, `fstat`), params (BSD- and Linux-encoded requests),
GEM (new, info, the offset as a chunk handle, `mmap`, CPU_PREP with its deadline, madvise, close), submit (bos, cmds,
FENCE_FD_IN/OUT, SYNCOBJ_IN/OUT, relocs refused, WAIT_FENCE, submit queues), sync objects (create, wait, reset, signal,
timeline signal and query, sync-file export and import, transfer, `poll`, `SYNC_IOC_MERGE`, `SYNC_IOC_FILE_INFO`),
prime (export, `lseek`, import) and leaks (every handle, sync object and buffer gone at the end).

**The device fd (decided):** neodrm owns its fds. `/dev/dri/renderD128` opens a fake fd from a range above
P.I.P.S.'s (`1 << 24`); prime buffers and sync files are fds in the same range. Mesa reaches them because build.sh
renames the archive's references to eight libc calls to `neosymbian_*`, which handle neodrm's fds and pass every other
fd on to P.I.P.S. Why not a loader open hook: `loader_open_device` is only the start. The fd is then dup'd
(`os_dupfd_cloexec`), `close`d in five places, `fstat`ed (the screen table), and sync files are `poll`ed, merged by
`ioctl` and `lseek`ed. That is a patch at each of those places, against zero Mesa patches for the rename.
- **Requests** are decoded by command index (the low byte, under the `'d'` group byte), never by whole numbers: the
  BSD encoding P.I.P.S. uses and Linux's agree on those two bytes.
- **Sync files** are fds standing for up to 8 sync objects (a snapshot through SYNCOBJ_EXPORT + IMPORT). A submit's
  FENCE_FD_OUT is a new out sync object, its FENCE_FD_IN the file's objects as in sync objects. `poll` waits through
  `request` (NOTIFY_SYNCOBJ). A merge past 8 waits for the older file on the CPU.
- **Timeouts:** msm and DRM pass absolute CLOCK_MONOTONIC times; uAPI v1 takes the time left in ns (0 = poll,
  `INT64_MAX` = forever), so neodrm subtracts the current CLOCK_MONOTONIC time.
- **Submit flags:** the LDD ignores msm's flag bits except SYNCOBJ_IN/OUT, so neodrm sets those whenever it passes
  sync objects (its own FENCE_FD_IN/OUT ones included).
- **MSM_BO_CACHED_COHERENT is refused** (the LDD answers KErrNotSupported too: the Adreno 615's SMMU has no
  `dma-coherent`), so freedreno's probe fails and its command buffers, descriptors and fence page stay write-combined.
  **MSM_BO_CACHED passes** (GL5): the LDD maps it CPU-cached, cleans it at every SUBMIT that lists it and invalidates
  it at CPU_PREP. On Symbian freedreno asks for it where it would ask for CACHED_COHERENT on a bo the CPU reads only
  after `fd_bo_cpu_prep` (`NEO_BO_CACHED` in `freedreno_priv.h`: the staging read-backs of `glReadPixels` and tiled
  maps, not persistent maps), and `fd_bo_cpu_prep` then always calls the kernel's CPU_PREP for such a bo.

**Not in uAPI v1, so neodrm refuses or works around them:** opaque sync-object fds (`drmSyncobjHandleToFD` without
EXPORT_SYNC_FILE; Vulkan interop), importing a fence into an existing sync object (sync-file import and TRANSFER wait
on the CPU, then signal: only the GL_EXT_semaphore_fd paths use them), GEM_OPEN/FLINK, VM_BIND, userspace fence
numbers (FENCE_SN_IN), relocs.

**Not tried (GL1 stretch):** a native host build of freedreno + EGL over the mock. Mesa's meson has no darwin KMS
system, and EGL and the DRI loader assume DSOs there, so it would need host-only Mesa patches.

## GL2: NEOGLES and the shader cache

**NEOGLES.EXE** (0xE000A003, `exes.txt`): `test/neogles.c`, started by `test/neogl_main.cpp` built with `-DNEOGLES`.
Our own focused cases rather than a dEQP slice (dEQP's framework is C++ with exceptions and a test-log layer; porting
it is out of proportion to the subset the browser needs). Each case prints `NEOGLES <case>: ok` or
`NEOGLES <case>: FAIL <why>` to the debug log; the last lines are `NEOGLES: N cases, N ok, N failed` and
`neogles: PASS|FAIL (N failed)` (the exit reason is N).

| Case | What |
|---|---|
| info | GL_VERSION is OpenGL ES 3.x, GLSL 3.x, the renderer a 615; prints the extensions WebRender looks for |
| triangle | NEOGL's GL1 check: a triangle over a 64x64 RGBA8 renderbuffer, every pixel as drawn (so an image can carry NEOGLES alone) |
| limits | texture, renderbuffer, attribute, sampler, uniform-buffer, attachment, sample and feedback limits |
| state | enable defaults, depth func, front face, unpack alignment, blend state round trip, INVALID_ENUM |
| buffers | BufferData/SubData, MapBufferRange read and write, CopyBufferSubData |
| tex_rgba8, tex_bgra8, tex_r8, tex_rg8, tex_rgba16f | a 2x2 texture of the format sampled texel for texel; the renderable ones also cleared as a framebuffer and read back |
| pbo | an upload from a pixel unpack buffer with UNPACK_ROW_LENGTH, a readback into a pixel pack buffer |
| mipmap | GenerateMipmap, textureLod of the 1x1 level |
| fbo_completeness | missing attachment, empty texture, RGBA8, RGBA8 + D24S8, mixed sample counts |
| blit | BlitFramebuffer 1:1, flipped in y, scaled down with GL_LINEAR |
| msaa_resolve | a 4x RGBA8 renderbuffer drawn and resolved by a blit; the edge has part-covered pixels |
| draw_elements_depth | DrawElements and DrawRangeElements with a depth buffer and the scissor |
| instanced | DrawArraysInstanced with per-instance attributes (VertexAttribDivisor) |
| ubo | two std140 blocks at BindBufferRange offsets |
| vertex_texture_fetch | RGBA32F and RGBA32I textures read with texelFetch in the vertex shader (WebRender's GPU cache) |
| transform_feedback | a varying captured with RASTERIZER_DISCARD, PRIMITIVES_WRITTEN |
| sync_query | FenceSync/ClientWaitSync, ANY_SAMPLES_PASSED with and without samples |
| shader_errors | a compile error and a link error are reported |
| blend_mrt | WebRender's premultiplied blend (ONE, ONE_MINUS_SRC_ALPHA), two colour attachments |
| wr_<shader>(<features>) | 33 WebRender programs (`test/wr_shaders.h`) compiled and linked, timed |

**WebRender's shaders:** `test/wr_shaders.py WEBRENDER_CHECKOUT > test/wr_shaders.h` takes every `webrender/res` file
the 33 programs include (MPL-2.0, so the generated header says so) and the (shader, features) list: the variants a plain
page needs first, from `webrender_build`'s `shader_features.rs` for GLES without advanced blend, dual-source blending or
external textures. `neogles.c` assembles each program as `build_shader_strings` does for `ShaderVersion::Gles`. A
program's time is compile + link + the wait for freedreno's compile threads (`GL_COMPLETION_STATUS_KHR` of
GL_KHR_parallel_shader_compile), which a first draw would otherwise wait for. The summary line is
`NEOGLES wr: N programs, compile+link min/avg/max, total (shader cache on|off)`.

**Arguments:** `fake` (QEMU `virt`, as NEOGL's), `nocache` (`MESA_SHADER_CACHE_DISABLE`: the compile cost alone),
`clean` (empties the cache first: a cold run), `wronly` (only the WebRender programs).

**The shader cache:** Mesa's disk cache, type database (`mesa_shader_cache_db/`), in `C:/private/<SID>` of the process
(`C:/private/e000a003` for NEOGLES) unless `MESA_SHADER_CACHE_DIR` says otherwise. Two layers use it: the GLSL cache
(a warm `glCompileShader`/`glLinkProgram` skips the GLSL compile and link) and ir3's (the freedreno binaries). Writes go
through a cache thread; `eglTerminate` waits for them. The key is Mesa's version and commit: a Mesa rebuilt from a dirty
tree keeps the old key, so run `neogles clean` after one.

## Decisions taken in GL1 (from GL0's list)

- **The DRM fd:** neodrm's own fds, reached by renaming libc calls in the archive (above).
- **ioctl numbers:** decoded by command index (above).
- **Fences:** sync files over uAPI v1 sync objects (above).
- **Size.** 15 to 19 MB of code and rodata per EXE that links GL. Before several EXEs use GL, decide between one shared
  GL server process and a DLL (E32 DLLs need a frozen .def, and `__thread`/emutls across a DLL boundary needs checking).
  Thumb-2 (`-mthumb` with `-mword-relocations`) is untried, but it would likely cut code by about a quarter. (Open.)
- `-Dopengl=true` also builds desktop GL. GLES-only (`-Dopengl=false`) was not tried.
