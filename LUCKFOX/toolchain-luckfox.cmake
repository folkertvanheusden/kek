# CMake toolchain for the Luckfox Pico (Rockchip RV1103/RV1106, Cortex-A7, hard float).
# Builds a fully static binary with musl so it runs on the Buildroot (uClibc) and Ubuntu images alike.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(LUCKFOX_TOOLCHAIN "$ENV{LUCKFOX_TOOLCHAIN}" CACHE PATH "Toolchain root")
set(LUCKFOX_SYSROOT   "$ENV{LUCKFOX_SYSROOT}"   CACHE PATH "Prefix with the static ncurses/jansson")

set(CMAKE_C_COMPILER   ${LUCKFOX_TOOLCHAIN}/bin/arm-linux-gcc)
set(CMAKE_CXX_COMPILER ${LUCKFOX_TOOLCHAIN}/bin/arm-linux-g++)

# -mthumb: Thumb-2 code is about 12 % smaller than ARM code here, which keeps more of the emulator's
# hot loop in the A7's 32 KB I-cache. Measured +6 % (no MMU) / +8 % (MMU) on the PDP-11 benchmark.
set(CPU_FLAGS "-mcpu=cortex-a7 -mthumb -mfpu=neon-vfpv4 -mfloat-abi=hard -Wno-psabi")
set(CMAKE_C_FLAGS_INIT   "${CPU_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${CPU_FLAGS}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -L${LUCKFOX_SYSROOT}/lib")

set(CMAKE_FIND_ROOT_PATH ${LUCKFOX_SYSROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# pkg-config must only see the cross libraries
set(ENV{PKG_CONFIG_DIR} "")
set(ENV{PKG_CONFIG_LIBDIR} "${LUCKFOX_SYSROOT}/lib/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "")
