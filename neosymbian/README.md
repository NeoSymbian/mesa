# Mesa for NeoSymbian (GL0)

GL0 is a time-boxed spike. It shows that Mesa's freedreno gallium driver, with GLES2 and EGL (surfaceless), builds as
**static** code for the NeoSymbian user side and links into one program. The user side is ARMv8-A AArch32 with the
softfp calling convention and P.I.P.S. libc (never an `eabihf` target).

There is no GPU yet. The msm DRM calls go to stubs that fail (`glue/glue_stub.c`). GL1 replaces those stubs with the
real shim over the kernel driver.

## Build

```sh
# host: meson >= 1.5, mako, pyyaml, packaging (e.g. a uv venv on PATH); bison >= 3 (macOS: brew install bison,
# found at /opt/homebrew/opt/bison by build.sh); flex; pkg-config; the browser SDK
# (NeoSymbian/browser tools/symbian-sdk.sh -> ~/.local/share/neosymbian-sdk)
fork/mesa/neosymbian/build.sh [BUILDDIR]            # default BUILDDIR: fork/mesa/build/symbian (ignored)
BUILDTYPE=minsize fork/mesa/neosymbian/build.sh DIR  # -Os
```

The script runs four steps:
1. `meson setup` with `cross-armv8-symbian.txt`. Host system `symbian`, `arm` / `armv8-a`. The compilers are the SDK's
   `armv8-symbian-gcc/g++/ar`. The options are freedreno (msm), GLES2, EGL surfaceless and `opengl=true`. Everything
   else is off: no Vulkan, X11/Wayland, GBM, LLVM, shader cache, zstd, expat, zlib or xmlconfig.
   `--wrap-mode=nodownload` keeps the host-tool subprojects (libarchive, libxml2, lua) out.
2. `ninja` builds only what libgallium, libEGL and libGLESv2 would be linked from. Symbian has no DSOs, so the `.so`
   links themselves are never built, and neither are the host tools (`fd5_layout`, `fd6_layout`).
3. Those objects and archives are merged into **`BUILDDIR/neosymbian/libneomesa.a`** (about 36 MB with symbols): the
   static library an EXE links.
4. `test/egltest.c` is linked into `BUILDDIR/neosymbian/egltest.elf`. The test calls `eglGetPlatformDisplay(SURFACELESS)`,
   `eglInitialize` and `glGetString`. It links against `libneomesa.a`, the glue stubs, and the C++ runtime a browser
   EXE gets (the browser's `std/cxxrt/src/cxxrt.cpp` plus the self-contained libstdc++ members from the ARMv5TE
   multilib). The link uses the SDK's link mode: P.I.P.S., libm, libpthread and euser resolve against weak stubs of
   their frozen exports, so a symbol P.I.P.S. lacks shows up as undefined. The link has **no undefined symbols**.

The real EXE link (into an E32 image) is build's `build_rust_exe.py` on the build machine: a `rust/exes.txt` line with
`libs=libc,libpthread,libm` (plus `libz` for freedreno's command-stream dumps).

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
| No build-id notes (`dl_iterate_phdr`) | freedreno/ir3/ir3_disk_cache.cpp | No ir3 disk cache without them (the shader cache is off anyway) | cf966fe |
| ir3 tests always built (they need `fmemopen`, `errx`) | freedreno/ir3/meson.build | Built only with `-Dbuild-tests=true` | e1c858c |
| No `static_assert` macro in C (`<assert.h>` predates C11) | everywhere | compat: `static_assert` → `_Static_assert` | compat |
| `NULL` is a plain `0` in C (e32def.h) | `%p` and varargs, e.g. freedreno's `DBG_BLIT` | compat: `((void *)0)` in C | compat |
| `offsetof` goes through `__offsetof`, which fd6_query.cc redefines | freedreno a6xx | compat: `offsetof` → `__builtin_offsetof` | compat |
| `ENODATA`, `O_CLOEXEC` missing | freedreno/drm/msm, drm.h | compat: defined (`O_CLOEXEC` = 0: there is no exec) | compat |
| No `alloca` declaration | nir_vla.h | compat: `__builtin_alloca` | compat |
| No `log2`/`log2f` in C | u_math.c, nir constant folding, tgsi | compat: frexp-based, exact for powers of two (as the browser SDK's C++ one) | compat |
| No `getline` | ir3 assembler lexer | compat: an inline implementation | compat |
| No `poll.h` (our ossrv exports `poll`) | util/libsync.h | compat/poll.h matching ossrv's `neo_posix.cpp` | compat |
| No `syslog.h` | util/log.c | compat/syslog.h: no-op (shortcut: messages are dropped) | compat |
| No `mkstemps` | util/log.c (`MESA_LOG_FILE_AUTO`) | compat: fails, so only `MESA_LOG_FILE` works | compat |
| No `sys/syscall.h` (`syscall(SYS_gettid)`) | freedreno_util.h `DBG()` | compat: the pthread id stands in for the tid | compat |
| `open_memstream` called directly | freedreno/ir3/ir3_shader.c | compat: a tmpfile stand-in. The disasm round trip works; IR3_SHADER_DEBUG dumps print nothing | compat |
| No `__cxa_atexit`/`__dso_handle` | C++ static destructors | `-fno-use-cxa-atexit` in the cross file (`atexit()`) | compat |
| No libdrm | freedreno/drm, loader, EGL | `libdrm-stub/`: libdrm 2.4.133's own `xf86drm.h` (MIT) plus Mesa's drm-uapi headers via `libdrm.pc`. The ~25 `drm*` functions Mesa calls are stubs in `glue/glue_stub.c` | compat |
| No `sync()`, `dlsym`, zlib import library | ddebug, EGL (CL events), FD_RD_DUMP | glue stubs; `dlsym` comes from the browser's cxxrt. On the device, zlib is P.I.P.S. `libz` | compat |
| The C++ runtime | operator new/delete, RTTI vtables, hashtable, `__throw_*`, rwlocks, emulated TLS | The browser's cxxrt plus the libstdc++ members it extracts (`operator new` from build's start-up code in an EXE, from the glue here) | compat |

## For GL1 (not blockers for GL0, but they need decisions)

- **The DRM fd.** EGL surfaceless and pipe_loader find the GPU with `drmGetDevices2`, then `open("/dev/dri/renderD128")`
  and `drmGetVersion` (the name must be `msm`). P.I.P.S. `open()` can't reach the kernel driver. Either the shim owns
  an fd range that `open`/`close`/`poll` are routed through (a P.I.P.S. hook), or Mesa's loader opens through a
  `neosymbian_open_device` hook (a small patch in `loader_open_device`).
- **ioctl numbers.** The DRM headers take P.I.P.S.'s BSD `<sys/ioccom.h>` encoding, not Linux `_IOC`. The shim should
  decode `DRM_IOCTL_NR` or the `drmCommand*` index, not compare raw Linux numbers.
- **Fences.** freedreno uses syncobjs and sync-file fds (`drmSyncobj*`, `poll` on fence fds). They need kernel
  semantics and a pollable handle, or the driver has to stay on `MSM_WAIT_FENCE` only.
- **Size.** 15 to 19 MB of code and rodata per EXE that links GL. Before several EXEs use GL, decide between one shared
  GL server process and a DLL (E32 DLLs need a frozen .def, and `__thread`/emutls across a DLL boundary needs checking).
  Thumb-2 (`-mthumb` with `-mword-relocations`) is untried, but it would likely cut code by about a quarter.
- `-Dopengl=true` also builds desktop GL. GLES-only (`-Dopengl=false`) was not tried.
