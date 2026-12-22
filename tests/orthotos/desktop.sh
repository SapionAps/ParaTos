#!/bin/sh
# Boot the external EmuDesk and load a classic accessory via OrthoTOS.
set -eu
kernel=${1:?pTOS build tree}
interpreter=${2:?para.tos}
abi=${3:?stack or fastcall}
case "$abi" in
    stack|fastcall) ;;
    *) echo "Unsupported OrthoTOS ABI: $abi" >&2; exit 2 ;;
esac

work=$(mktemp -d)
pid=
cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT

libs=$work/GEMSYS/LIB/M68K
runtime=$kernel/obj/ldso/runtime/GEMSYS/LIB/M68K
mkdir -p "$work/BIN" "$libs"
for library in LD LIBC LIBCMPT LIBFT2 LIBVDI LIBAES; do
    cp "$runtime/$library.SO" "$libs/"
done
if [ "$abi" = fastcall ]; then
    for library in LIBCF LIBCMPTF LIBFT2F LIBVDIF LIBAESF; do
        cp "$runtime/$library.SO" "$libs/"
    done
fi
cp "$interpreter" "$work/BIN/para.tos"
cp "$kernel/configs/m68k/PTOS.INI" "$work/PTOS.INI"
cp "$kernel/emudesk.prg" "$work/EMUDESK.PRG"
cp "$kernel/cli/emucon.tos" "$work/EMUCON.TOS"
"${CROSS_COMPILE:-m68k-unknown-ptos-prgelf-}gcc" -m68000 -nostdlib -no-pie \
    -Wl,-m,m68kmintelf,-e,_start,--build-id=none -o "$work/CLASSIC.ACC" \
    "$(dirname "$0")/desktop_accessory.S"
sh "$kernel/tools/mkhdisk.sh" "$work/disk.img" 33554432 \
    "$work/BIN" "$work/GEMSYS" "$work/PTOS.INI" "$work/EMUDESK.PRG" \
    "$work/EMUCON.TOS" "$work/CLASSIC.ACC" >/dev/null

set --
if [ -n "${QEMU_DATA_DIR:-}" ]; then set -- -L "$QEMU_DATA_DIR"; fi
mkfifo "$work/keys"
exec 3<>"$work/keys"
touch "$work/serial"
qemu-system-m68k "$@" -M virt -cpu m68040 -m 128 -nic none -display none \
    -kernel "$kernel/virt-m68k.elf" -global virtio-mmio.force-legacy=false \
    -drive "if=none,id=disk,format=raw,file=$work/disk.img" -device virtio-blk-device,drive=disk \
    -device virtio-gpu-device -device virtio-mouse-device -device virtio-keyboard-device \
    -serial "file:$work/serial" -monitor stdio <&3 >"$work/monitor" &
pid=$!
for i in $(seq 1 40); do
    if grep -Fq 'Classic OrthoTOS accessory: FAIL' "$work/serial"; then break; fi
    if grep -Fq 'Classic OrthoTOS form ready' "$work/serial"; then
        if grep -Fq 'Classic OrthoTOS accessory: PASS' "$work/serial"; then
            echo "Classic OrthoTOS accessory under EmuDesk ($abi): PASS"
            exit 0
        fi
        # The key may arrive before the form has focus. Retry until it exits.
        echo 'sendkey ret' >&3
    fi
    kill -0 "$pid" 2>/dev/null || break
    sleep 1
done
cat "$work/serial" >&2
exit 1
