#!/bin/sh
# Boot a raw PRG as the disk shell. The kernel selects the interpreter by magic.
set -eu
kernel=${1:?pTOS build tree}
interpreter=${2:?ORTHOTOS.TOS}
work=$(mktemp -d)
pid=
cleanup() {
	if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
	rm -rf "$work"
}
trap cleanup EXIT
mkdir "$work/BIN"
cp "$interpreter" "$work/BIN/ORTHOTOS.TOS"
prefix=${CROSS_COMPILE:-m68k-unknown-ptos-prgelf-}
"${prefix}gcc" -m68000 -c "$(dirname "$0")/entry.S" -o "$work/entry.o"
"${prefix}objcopy" -O binary -j .text "$work/entry.o" "$work/EMUCON.TOS"
cat > "$work/PTOS.INI" <<'INI'
[binfmt.tos68k]
magic=601a
interpreter=/BIN/ORTHOTOS.TOS
INI
sh "$kernel/tools/mkhdisk.sh" "$work/disk.img" 33554432 "$work/BIN" "$work/EMUCON.TOS" "$work/PTOS.INI" >/dev/null
qemu-system-m68k -M virt -cpu m68040 -m 128 -nic none -display none -monitor none \
	-kernel "$kernel/virt-m68k.elf" -global virtio-mmio.force-legacy=false \
	-drive "if=none,id=disk,format=raw,file=$work/disk.img" -device virtio-blk-device,drive=disk \
	-serial "file:$work/serial" &
pid=$!
for i in $(seq 1 40); do
	if grep -Fq 'OrthoTOS native PRG entry and relocation: PASS' "$work/serial" 2>/dev/null; then
		echo 'OrthoTOS native PRG entry and relocation: PASS'
		exit 0
	fi
	kill -0 "$pid" || break
	sleep 1
done
cat "$work/serial" >&2
exit 1
