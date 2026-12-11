#! /bin/bash
# Cross-build kek for the Luckfox Pico (Plus/Mini/Pro/Max).
# Downloads a musl toolchain and builds static ncurses + jansson on first run.
# Result: LUCKFOX/out/kek (static ARMv7 hard-float executable)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
WORK=${LUCKFOX_WORK:-$HERE/work}
JOBS=$(nproc)

TC_NAME=armv7-eabihf--musl--stable-2026.08-1
TC_URL=https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/$TC_NAME.tar.xz
NCURSES_VER=6.5
JANSSON_VER=2.14.1

export LUCKFOX_TOOLCHAIN=$WORK/$TC_NAME
export LUCKFOX_SYSROOT=$WORK/sysroot
mkdir -p "$WORK/dl" "$LUCKFOX_SYSROOT"
CPU_FLAGS="-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard"

fetch() { [ -f "$WORK/dl/$2" ] || curl -fL -o "$WORK/dl/$2" "$1"; }

# --- toolchain -----------------------------------------------------------
if [ ! -x "$LUCKFOX_TOOLCHAIN/bin/arm-linux-g++" ]; then
	fetch "$TC_URL" "$TC_NAME.tar.xz"
	tar -C "$WORK" -xf "$WORK/dl/$TC_NAME.tar.xz"
	(cd "$LUCKFOX_TOOLCHAIN" && ./relocate-sdk.sh >/dev/null)
fi
export PATH=$LUCKFOX_TOOLCHAIN/bin:$PATH
CROSS="--host=arm-linux --prefix=$LUCKFOX_SYSROOT --disable-shared --enable-static"

# --- ncurses (with panel) -------------------------------------------------
if [ ! -f "$LUCKFOX_SYSROOT/lib/libpanelw.a" ]; then
	fetch https://ftp.gnu.org/gnu/ncurses/ncurses-$NCURSES_VER.tar.gz ncurses-$NCURSES_VER.tar.gz
	rm -rf "$WORK/ncurses-$NCURSES_VER"; tar -C "$WORK" -xf "$WORK/dl/ncurses-$NCURSES_VER.tar.gz"
	(cd "$WORK/ncurses-$NCURSES_VER" && \
	 CC=arm-linux-gcc CXX=arm-linux-g++ CFLAGS="$CPU_FLAGS -O2 -std=gnu17" CXXFLAGS="$CPU_FLAGS -O2" ./configure $CROSS --with-cxx \
		--without-cxx-binding --without-ada --without-tests --without-progs --without-manpages \
		--without-debug --enable-pc-files --with-pkg-config-libdir=$LUCKFOX_SYSROOT/lib/pkgconfig \
		--enable-widec --with-termlib=no \
		--with-default-terminfo-dir=/usr/share/terminfo \
		--with-terminfo-dirs=/etc/terminfo:/usr/share/terminfo:/lib/terminfo \
		--with-fallbacks=linux,vt100,vt102,xterm,xterm-256color,screen \
		--disable-db-install \
	 && make -j$JOBS && make install)
	# CMakeLists asks pkg-config for "ncurses" and "panel"
	ln -sf ncursesw.pc "$LUCKFOX_SYSROOT/lib/pkgconfig/ncurses.pc"
	ln -sf panelw.pc "$LUCKFOX_SYSROOT/lib/pkgconfig/panel.pc"
fi

# --- jansson --------------------------------------------------------------
if [ ! -f "$LUCKFOX_SYSROOT/lib/libjansson.a" ]; then
	fetch https://github.com/akheron/jansson/releases/download/v$JANSSON_VER/jansson-$JANSSON_VER.tar.gz jansson-$JANSSON_VER.tar.gz
	rm -rf "$WORK/jansson-$JANSSON_VER"; tar -C "$WORK" -xf "$WORK/dl/jansson-$JANSSON_VER.tar.gz"
	(cd "$WORK/jansson-$JANSSON_VER" && CFLAGS="$CPU_FLAGS -O2" ./configure $CROSS && make -j$JOBS && make install)
fi

# --- kek ------------------------------------------------------------------
[ -f "$TOP/arduinojson/CMakeLists.txt" ] || (cd "$TOP" && git submodule update --init --depth 1 arduinojson)

# Optional speed switches:
#   KEK_TURBO=1   compile out all logging (TURBO build)
#   KEK_OPT=-O3   optimisation level (default -O2, as upstream's RelWithDebInfo)
KEK_TURBO=${KEK_TURBO:-0}
KEK_OPT=${KEK_OPT:--O2}
KEK_PROF=${KEK_PROF:-0}   # 1: link the SIGPROF sampler from prof/ (see prof/sampler.c)
SUFFIX=""
PROF_LDFLAGS=""
if [ "$KEK_PROF" = 1 ]; then
	mkdir -p "$HERE/prof/obj"
	arm-linux-gcc $CPU_FLAGS -O2 -c "$HERE/prof/sampler.c" -o "$HERE/prof/obj/sampler.o"
	PROF_LDFLAGS="$HERE/prof/obj/sampler.o"
fi
[ "$KEK_TURBO" = 1 ] && SUFFIX="$SUFFIX-turbo"
[ "$KEK_OPT" != "-O2" ] && SUFFIX="$SUFFIX${KEK_OPT//-/-}"
[ "$KEK_PROF" = 1 ] && SUFFIX="$SUFFIX-prof"
BUILD="$HERE/build$SUFFIX"
OUT="$HERE/out/kek$SUFFIX"

cmake -S "$TOP" -B "$BUILD" \
	-DCMAKE_TOOLCHAIN_FILE="$HERE/toolchain-luckfox.cmake" \
	-DLUCKFOX_TOOLCHAIN="$LUCKFOX_TOOLCHAIN" -DLUCKFOX_SYSROOT="$LUCKFOX_SYSROOT" \
	-DSDL3_FOUND=OFF -DTURBO=$KEK_TURBO \
	-DCMAKE_CXX_FLAGS_RELWITHDEBINFO="$KEK_OPT -g -DNDEBUG" \
	-DCMAKE_EXE_LINKER_FLAGS="-static -L$LUCKFOX_SYSROOT/lib $PROF_LDFLAGS"
# CMake does not know the sampler object (it is passed as a linker flag): relink when profiling
[ "$KEK_PROF" = 1 ] && rm -f "$BUILD/kek"
cmake --build "$BUILD" --target kek -j$JOBS

mkdir -p "$HERE/out"
arm-linux-strip -o "$OUT" "$BUILD/kek"
file "$OUT"
ls -l "$OUT"
