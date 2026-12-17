#!/bin/sh
# SPDX-License-Identifier: MIT
# Mesa (freedreno + GLES2 + EGL surfaceless) as static libraries for the NeoSymbian user side, neodrm, then the
# egltest link. Usage: neosymbian/build.sh [BUILDDIR]   (needs meson >= 1.5, mako, pyyaml on PATH, the browser
# SDK, NeoSymbian/browser tools/symbian-sdk.sh, at $NEOSYMBIAN_SDK or ~/.local/share/neosymbian-sdk, and the kernel's
# neo_gpu.h: a NeoSymbian/kernel checkout at $NEOSYMBIAN_KERNEL, default fork/mesa/../../kernel)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(dirname "$HERE")
B=${1:-$SRC/build/symbian}
SDK=${NEOSYMBIAN_SDK:-$HOME/.local/share/neosymbian-sdk}
export PATH="$SDK/bin:$PATH"
# bison >= 3 (macOS ships 2.3: brew install bison, keg-only)
[ -d /opt/homebrew/opt/bison/bin ] && PATH="/opt/homebrew/opt/bison/bin:$PATH"
[ -f "$B/build.ninja" ] || meson setup "$B" "$SRC" --cross-file "$HERE/cross-armv8-symbian.txt" \
	--buildtype=${BUILDTYPE:-release} --wrap-mode=nodownload -Db_ndebug=true -Ddefault_library=static \
	-Dgallium-drivers=freedreno -Dfreedreno-kmds=msm -Dvulkan-drivers= -Dplatforms= \
	-Degl=enabled -Degl-native-platform=surfaceless -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
	-Dglx=disabled -Dgbm=disabled -Dglvnd=disabled -Dllvm=disabled -Dshader-cache=enabled \
	-Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled -Dexpat=disabled -Dxmlconfig=disabled \
	-Dlmsensors=disabled -Dperfetto=false -Dbuild-tests=false -Dtools= -Dvideo-codecs= -Dgallium-va=disabled \
	-Dmesa-clc=auto -Dzlib=enabled -Ddisplay-info=disabled -Dsplit-debug=disabled
[ -n "${CONFIGURE_ONLY:-}" ] && exit 0
# Symbian has no DSOs: what libgallium, libEGL and libGLESv2 would be linked from goes into one static archive,
# $B/neosymbian/libneomesa.a (the .so links themselves are not built, nor are the host test tools)
SOS="src/gallium/targets/dri/libgallium-$(cat "$SRC/VERSION").so src/egl/libEGL.so.1.0.0 src/mesa/glapi/es2api/libGLESv2.so.2.0.0"
INPUTS=$(for so in $SOS; do ninja -C "$B" -t commands "$so" | tail -1 | tr ' ' '\n' | grep -E '^src/.*\.(o|a)$'; done | awk '!seen[$0]++')
nice ninja -C "$B" -j "${JOBS:-10}" $INPUTS
mkdir -p "$B/neosymbian"
rm -f "$B/neosymbian/libneomesa.a"
{
	echo "CREATE $B/neosymbian/libneomesa.a"
	for f in $INPUTS; do case "$f" in *.a) echo "ADDLIB $B/$f" ;; *) echo "ADDMOD $B/$f" ;; esac; done
	echo SAVE; echo END
} | armv8-symbian-ar -M
# Mesa's open/close/dup/fcntl/ioctl/poll/lseek/fstat go through neodrm, which owns the DRM fds (neodrm/neodrm.h)
REDEFINE=$(for f in open close dup fcntl ioctl poll lseek fstat; do printf ' --redefine-sym %s=neosymbian_%s' $f $f; done)
# the shader cache's zlib calls go to P.I.P.S.'s libzcore.dll, which exports them as *_r (libz.dll is not in the ROM)
REDEFINE="$REDEFINE$(for f in deflateInit_ deflate deflateEnd inflateInit_ inflate inflateEnd crc32; do printf ' --redefine-sym %s=%s_r' $f $f; done)"
armv8-symbian-objcopy $REDEFINE "$B/neosymbian/libneomesa.a"
armv8-symbian-ranlib "$B/neosymbian/libneomesa.a"
# neodrm: the libdrm subset over the NeoGpu LDD (the EXE links neodrm.o and neodrm_euser.o with the archive)
KERNEL=${NEOSYMBIAN_KERNEL:-$SRC/../../kernel}
armv8-symbian-gcc -O2 -Wall -isystem "$HERE/compat" -I"$HERE/libdrm-stub/include" -I"$SRC/include/drm-uapi" \
	-c "$HERE/neodrm/neodrm.c" -o "$B/neosymbian/neodrm.o"
armv8-symbian-g++ -O2 -Wall -I"$KERNEL/baseport/arm64/common/inc" -iquote "$HERE/compat" \
	-c "$HERE/neodrm/neodrm_euser.cpp" -o "$B/neosymbian/neodrm_euser.o"
# GL3: neodrm as one archive for the browser's engine (NEOWEBE links it with libneomesa.a, std/webengine's build.rs)
rm -f "$B/neosymbian/libneodrm.a"
armv8-symbian-ar rcs "$B/neosymbian/libneodrm.a" "$B/neosymbian/neodrm.o" "$B/neosymbian/neodrm_euser.o"
# The link test: egltest + the archive + neodrm + the glue stubs, into an ELF (the real EXE link, into an E32 image, is
# build's build_rust_exe.py)
armv8-symbian-gcc -O2 -I"$SRC/include" -c "$HERE/test/egltest.c" -o "$B/neosymbian/egltest.o"
armv8-symbian-gcc -O2 -c "$HERE/glue/glue_stub.c" -o "$B/neosymbian/glue_stub.o"
# the C++ runtime a browser EXE links (NeoSymbian/browser std/cxxrt: cxxrt.cpp + libstdc++'s self-contained members
# from the ARMv5TE multilib, as its build.rs does); operator delete from libsupc++ and new from glue_stub.c here
# (build's start-up code on the device)
BROWSER=${NEOSYMBIAN_BROWSER:-$SRC/../../browser}
armv8-symbian-g++ -O2 -c "$BROWSER/std/cxxrt/src/cxxrt.cpp" -o "$B/neosymbian/cxxrt.o"
GCC="${NEOSYMBIAN_SDK:-$HOME/.local/share/neosymbian-sdk}/arm-gnu/bin/arm-none-eabi-gcc"
(cd "$B/neosymbian" && armv8-symbian-ar x "$("$GCC" -marm -march=armv5te+fp -mfloat-abi=softfp -print-file-name=libstdc++.a)" \
	tree.o list.o hashtable_c++0x.o class_type_info.o si_class_type_info.o tinfo.o dyncast.o vmi_class_type_info.o \
	del_op.o del_ops.o del_opv.o del_opvs.o)
CXXRT="$B/neosymbian/cxxrt.o"
for m in tree list hashtable_c++0x class_type_info si_class_type_info tinfo dyncast vmi_class_type_info \
	del_op del_ops del_opv del_opvs; do CXXRT="$CXXRT $B/neosymbian/$m.o"; done
armv8-symbian-g++ -o "$B/neosymbian/egltest.elf" "$B/neosymbian/egltest.o" -Wl,--gc-sections -Wl,-u,main \
	-Wl,--start-group "$B/neosymbian/libneomesa.a" "$B/neosymbian/neodrm.o" "$B/neosymbian/neodrm_euser.o" \
	"$B/neosymbian/glue_stub.o" $CXXRT -Wl,--end-group \
	-Wl,-Map,"$B/neosymbian/egltest.map"
armv8-symbian-gcc -o "$B/neosymbian/egltest-alone.elf" "$B/neosymbian/egltest.o" -Wl,--gc-sections -Wl,-u,main \
	-Wl,--unresolved-symbols=ignore-all
armv8-symbian-size "$B/neosymbian/egltest-alone.elf" "$B/neosymbian/egltest.elf" 2>/dev/null || \
	"${NEOSYMBIAN_SDK:-$HOME/.local/share/neosymbian-sdk}/arm-gnu/bin/arm-none-eabi-size" "$B/neosymbian/egltest-alone.elf" "$B/neosymbian/egltest.elf"
# NEOGL.EXE (GL1): its test and start-up, neodrm, the C++ runtime (operator new/delete are build's start-up code's)
# and the Mesa archive, as one archive build's build_rust_exe.py links (exes.txt here)
armv8-symbian-gcc -O2 -Wall -I"$SRC/include" -c "$HERE/test/neogl.c" -o "$B/neosymbian/neogl.o"
armv8-symbian-g++ -O2 -Wall -c "$HERE/test/neogl_main.cpp" -o "$B/neosymbian/neogl_main.o"
rm -f "$B/neosymbian/libneogl.a"
{
	echo "CREATE $B/neosymbian/libneogl.a"
	echo "ADDLIB $B/neosymbian/libneomesa.a"
	for m in neogl neogl_main neodrm neodrm_euser cxxrt tree list hashtable_c++0x class_type_info si_class_type_info \
		tinfo dyncast vmi_class_type_info; do echo "ADDMOD $B/neosymbian/$m.o"; done
	echo SAVE; echo END
} | armv8-symbian-ar -M
armv8-symbian-ranlib "$B/neosymbian/libneogl.a"
# NEOGLES.EXE (GL2): the GLES 3 cases and WebRender's shaders (test/wr_shaders.h), the same start-up built with
# -DNEOGLES, neodrm, the C++ runtime and the Mesa archive
armv8-symbian-gcc -O2 -Wall -I"$SRC/include" -I"$HERE/test" -c "$HERE/test/neogles.c" -o "$B/neosymbian/neogles.o"
armv8-symbian-g++ -O2 -Wall -DNEOGLES -c "$HERE/test/neogl_main.cpp" -o "$B/neosymbian/neogles_main.o"
rm -f "$B/neosymbian/libneogles.a"
{
	echo "CREATE $B/neosymbian/libneogles.a"
	echo "ADDLIB $B/neosymbian/libneomesa.a"
	for m in neogles neogles_main neodrm neodrm_euser cxxrt tree list hashtable_c++0x class_type_info \
		si_class_type_info tinfo dyncast vmi_class_type_info; do echo "ADDMOD $B/neosymbian/$m.o"; done
	echo SAVE; echo END
} | armv8-symbian-ar -M
armv8-symbian-ranlib "$B/neosymbian/libneogles.a"
# the EXEs take the archives without debug info (215 MB with -g, 31 MB without)
[ -z "${STRIP:-}" ] || armv8-symbian-strip --strip-debug "$B/neosymbian/libneogl.a" "$B/neosymbian/libneogles.a"
ls -l "$B/neosymbian/libneogl.a" "$B/neosymbian/libneogles.a"
