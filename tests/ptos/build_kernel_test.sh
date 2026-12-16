#!/bin/sh
# Build both sides and run the real-kernel tests. Requires installed tools;
# changes the ignored kernel and pt/libc configurations, sequentially.
set -eu
if [ "$#" -ne 2 ]; then
    echo "usage: $0 arm|x32 /path/to/pTOS" >&2
    exit 2
fi
arch=$1
kernel=$(cd "$2" && pwd)
# Current native kernels and the classic Atari guest disk have different build profiles.
guest_source=${PTOS_GUEST_SOURCE:-$kernel}
if [ ! -f "$guest_source/configs/atari512_defconfig" ]; then
    echo "Set PTOS_GUEST_SOURCE to the pTOS last-non-mmu checkout for the classic PRG disk" >&2
    exit 1
fi
top=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
build=$top/build/ptos/kernel-$arch
pt_libc=$(cd "${PTOS_NATIVE_LIBCMINI_ROOT:-$kernel/lib/pt-libc}" && pwd)
case $arch in
    arm)
        config=virt-arm-aspace
        libc_config=ptos_arm_defconfig
        prefix=arm-none-eabi-
        kernel_prefix=arm-unknown-ptos-elf-
        native_flags="-march=armv6k -marm -mfpu=vfp -mfloat-abi=hard"
        toolchain=ptos-arm.cmake
        ;;
    x32)
        config=pc-x86_64
        libc_config=ptos_x86_64_defconfig
        prefix=
        kernel_prefix=x86_64-unknown-ptos-elfx32-
        native_flags="-march=x86-64 -fcf-protection=none"
        toolchain=ptos-x32.cmake
        ;;
    *) echo "unknown architecture: $arch" >&2; exit 2 ;;
esac
guest_prefix=m68k-atari-mintelf-
if [ "${PTOS_USE_SDK:-0}" = 1 ]; then
    guest_prefix=m68k-unknown-ptos-prgelf-
    prefix=$kernel_prefix
fi
guest_cc=$(command -v "${guest_prefix}gcc") || {
    echo "Cannot find ${guest_prefix}gcc for the guest fixtures and AES image" >&2
    exit 1
}
native_flags="$native_flags -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables"

configure_xfs() (
 cd "$2"
 CONFIG_= python3 - "$1" "${PTOS_USE_SDK:-0}" <<'PY'
import sys

import kconfiglib

config = kconfiglib.Kconfig()
config.load_config()
legacy_xfs = config.syms.get("CONF_WITH_XFS")
if sys.argv[1] == "guest":
    if legacy_xfs is not None:
        legacy_xfs.set_value(2)
    if sys.argv[2] != "1":
        config.syms["BUILD_TOOLCHAIN_MINTELF"].set_value(2)
if sys.argv[1] == "x32":
    config.syms["CONF_WITH_MMAP"].set_value(2)
    config.syms["CONF_WITH_X86_64_MEMTEST"].set_value(0)
if sys.argv[1] != "guest":
    config.syms["CONF_WITH_ELF_SHARED"].set_value(2)
    config.syms["CONF_WITH_CDIS_SURFACES"].set_value(2)
    config.syms["CONF_WITH_LIBAES"].set_value(2)
    assert config.syms["CONF_WITH_CUIS"].tri_value == 2
    assert config.syms["CONF_WITH_ELF_SHARED"].tri_value == 2
    assert config.syms["CONF_WITH_CDIS_SURFACES"].tri_value == 2
assert legacy_xfs is None or legacy_xfs.tri_value == 2
if sys.argv[1] != "guest":
    for symbol in ("CONF_WITH_FPIPE", "CONF_WITH_FPOLL_TIME64"):
        setting = config.syms.get(symbol)
        assert setting is None or setting.tri_value == 2, symbol
    assert config.syms["CONF_WITH_SIGNALS"].tri_value == 2
config.write_config()
PY
)

# Build pTOS's own m68k regression disk, with its existing CLI suites and
# full TOS startup. The native minicrt0 used by other pTOS tests emits ELF.
make -C "$pt_libc" BUILDDIR="$build/guest-pt-libc" CROSSPREFIX="$guest_prefix" mintelf_defconfig
if [ -d "$build/guest-pt-libc/objs" ]; then
    make -C "$pt_libc" BUILDDIR="$build/guest-pt-libc" CROSSPREFIX="$guest_prefix" clean
fi
make -C "$pt_libc" BUILDDIR="$build/guest-pt-libc" CROSSPREFIX="$guest_prefix" ONLY_68K=y \
    ARCH_CFLAGS="-DPTLIBC_LEGACY_GEMDOS_FDS" -j4 dirs libs startups
make -C "$guest_source" atari512_defconfig
# The guest is an Atari PRG, but its filesystem calls run on the native
# XFS FAT provider. Build the matching stock FAT/VFAT assertions and fixtures.
configure_xfs guest "$guest_source"
# Keep the classic PRG build profile but use the kernel's Pumask and
# supplementary group assertions (ptOS 328218f36 and c88d8d66c).
(
    cd "$guest_source"
    git apply "$top/tests/ptos/classic-kernel.patch"
    trap 'git apply -R "$top/tests/ptos/classic-kernel.patch"' EXIT
    make CROSS_COMPILE="$guest_prefix" \
        TEST_SUITES="cookie_values fseek_rewind open_unlink process_calls sysconf" \
        TEST_STARTUP="$build/guest-pt-libc/objs/crt0.o" -j4 test-hd
)
cp "$guest_source/test-hd.img" "$build/m68k-test-hd.img"

# The two archives have separate build directories but share pt/libc's
# source configuration. Restore it even for an incremental kernel build.
make -C "$pt_libc" BUILDDIR="$build/pt-libc" CROSSPREFIX="$kernel_prefix" "$libc_config"
make -C "$kernel" "${config}_defconfig"
configure_xfs "$arch" "$kernel"
# The kernel's shared runtime uses its SDK regardless of the emulator compiler.
make -C "$kernel" CROSS_COMPILE="$kernel_prefix" -j4
vdi_library=$kernel/obj/libvdi/libvdi.so
runtime=$kernel/obj/ldso/runtime/GEMSYS/LIB/$(printf '%s' "$arch" | tr '[:lower:]' '[:upper:]')

if [ -d "$build/pt-libc/objs" ]; then
    make -C "$pt_libc" BUILDDIR="$build/pt-libc" CROSSPREFIX="$kernel_prefix" clean
fi
make -C "$pt_libc" BUILDDIR="$build/pt-libc" CROSSPREFIX="$kernel_prefix" \
    ARCH_CFLAGS="$native_flags" -j4 dirs libs startups
cmake -S "$top" -B "$build/native" \
    -DCMAKE_C_COMPILER="${prefix}gcc" -DCMAKE_ASM_COMPILER="${prefix}gcc" \
    -DPTOS_M68K_CC="$guest_cc" \
    -DCMAKE_TOOLCHAIN_FILE="$top/cmake/$toolchain" -DCMAKE_BUILD_TYPE=Release \
    -DPTOS_LIBCMINI_ROOT="$pt_libc" -DPTOS_LIBCMINI_ARCHIVE="$build/pt-libc/libc.a" \
    -DPTOS_KERNEL_DIR="$kernel" -DPTOS_AES_LIBRARY="$kernel/obj/libaes/libaes.so" -DPTOS_REQUIRE_OPAQUE_DRAG="${PTOS_REQUIRE_OPAQUE_DRAG:-OFF}" \
    -DPTOS_ELF_CRT0="$build/pt-libc/objs/elfcrt0.o" \
    -DPTOS_GUEST_LIBCMINI_DIR="$build/guest-pt-libc" \
    -DPTOS_M68K_TEST_DISK="$build/m68k-test-hd.img" \
    -DPTOS_VDI_LIBRARY="$vdi_library" \
    -DPTOS_SHARED_LIBC="$runtime/LIBC.SO" \
    -DPTOS_OVMF_DIR="${OVMF_DIR:-/usr/share/OVMF}" \
    -DPTOS_QEMU_DATA_DIR="${QEMU_DATA_DIR:-}"
cmake --build "$build/native" -j4
if [ "${PTOS_REQUIRE_OPAQUE_DRAG:-OFF}" = ON ]; then
    ctest --test-dir "$build/native" --output-on-failure --no-tests=error -R '^ptos_kernel_aes_classic$'
else
    ctest --test-dir "$build/native" --output-on-failure
fi
