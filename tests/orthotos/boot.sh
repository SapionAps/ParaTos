#!/bin/sh
# Boot a raw PRG as the disk shell. The kernel selects the interpreter by magic.
set -eu
kernel=${1:?pTOS build tree}
interpreter=${2:?para.tos}
library=${3:?m68k libcmpt.so}
libc=${4:?matching m68k libc.so}
vdi=${5:-}
aes=${6:-}
if [ -n "$aes" ] && [ -z "$vdi" ]; then
	echo "The AES interleave test also requires the matching VDI library." >&2
	exit 1
fi
work=$(mktemp -d)
pid=
cleanup() {
	if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
	rm -rf "$work"
}
trap cleanup EXIT
mkdir -p "$work/BIN" "$work/GEMSYS/LIB/M68K"
cp "$kernel/obj/ldso/ld.so" "$work/GEMSYS/LIB/M68K/LD.SO"
case "$(basename "$library")" in
	libcmpt.so|LIBCMPT.SO) soname=libcmpt.so; libc_name=libc.so ;;
	libcmptf.so|LIBCMPTF.SO) soname=libcmptf.so; libc_name=libcf.so ;;
	*) echo "Unknown m68k compatibility library: $library" >&2; exit 1 ;;
esac
cp "$library" "$work/GEMSYS/LIB/M68K/$(printf '%s' "$soname" | tr '[:lower:]' '[:upper:]')"
cp "$libc" "$work/GEMSYS/LIB/M68K/$(printf '%s' "$libc_name" | tr '[:lower:]' '[:upper:]')"
cp "$interpreter" "$work/BIN/para.tos"
vdi_define=
if [ -n "$vdi" ]; then
	case "$soname" in
		libcmptf.so) name=LIBVDIF.SO; freetype=LIBFT2F.SO ;;
		*) name=LIBVDI.SO; freetype=LIBFT2.SO ;;
	esac
	cp "$vdi" "$work/GEMSYS/LIB/M68K/$name"
	if [ -f "$kernel/obj/ldso/runtime/GEMSYS/LIB/M68K/$freetype" ]; then
		cp "$kernel/obj/ldso/runtime/GEMSYS/LIB/M68K/$freetype" "$work/GEMSYS/LIB/M68K/$freetype"
		vdi_define=-DORTHO_GDOS_TEST
	fi
	vdi_define="$vdi_define -DORTHO_VDI_TEST"
fi
if [ -n "$aes" ]; then
	case "$soname" in
		libcmptf.so) name=LIBAESF.SO ;;
		*) name=LIBAES.SO ;;
	esac
	cp "$aes" "$work/GEMSYS/LIB/M68K/$name"
	vdi_define="$vdi_define -DORTHO_AES_TEST"
fi
prefix=${CROSS_COMPILE:-m68k-unknown-ptos-prgelf-}
"${prefix}gcc" -m68000 -c "$(dirname "$0")/entry.S" -o "$work/entry.o"
"${prefix}objcopy" -O binary -j .text "$work/entry.o" "$work/EMUCON.TOS"
"${prefix}readelf" -dW "$interpreter" | grep -F '(NEEDED)' | grep -F "[$soname]"
"${prefix}readelf" -dW "$interpreter" | grep -F '(NEEDED)' | grep -F "[$libc_name]"
"${prefix}readelf" -dW "$libc" | grep -F '(SONAME)' | grep -F "[$libc_name]"
for api in cmpt_dopendir cmpt_dreaddir cmpt_dxreaddir cmpt_drewinddir cmpt_dclosedir cmpt_fgetdta cmpt_fsetdta cmpt_dta_first cmpt_dta_next cmpt_fselect cmpt_fpoll; do
    "${prefix}nm" -Du "$interpreter" | grep -q " U $api$"
done
src=$(dirname "$0")
"${prefix}gcc" -m68000 -Os -ffreestanding -fno-builtin -nostdlib -no-pie -DPTLIBC_LEGACY_GEMDOS_FDS \
	-include "$kernel/obj/autoconf.h" -I"$kernel/lib/pt-libc/include" -iquote "$kernel/include" -Wl,-m,m68kmintelf,-e,_start,--build-id=none \
	"$src/staged.S" "$src/staged.c" "$src/graphics.c" $vdi_define -I"$kernel/lib/gemlib" -I"$kernel/lib/vdi/include" -o "$work/STAGED.PRG"
"${prefix}gcc" -m68000 -Os -ffreestanding -fno-builtin -nostdlib -static -no-pie \
	-include "$kernel/obj/autoconf.h" -I"$kernel/lib/pt-libc/include" -iquote "$kernel/include" \
	-Wl,-m,m68kelf,-e,_start,--build-id=none,-z,noexecstack \
	"$src/vectors.c" -o "$work/VECTORS.ELF"
set --
if [ -n "$aes" ]; then
	mkdir -p "$work/APPS"
	touch "$work/APPS/First long name.txt" "$work/APPS/Second long name.txt"
	cp "$work/STAGED.PRG" "$work/APPS/AESCHILD.PRG"
	cp "$work/STAGED.PRG" "$work/APPS/AESACC01.ACC"
	set -- "$work/APPS"
fi
"${prefix}gcc" -m68000 -c "$src/return.S" -o "$work/return.o"
"${prefix}objcopy" -O binary -j .text "$work/return.o" "$work/RETURN.PRG"
cat > "$work/PTOS.INI" <<'INI'
[binfmt.tos68k]
magic=601a
interpreter=/BIN/para.tos
INI
sh "$kernel/tools/mkhdisk.sh" "$work/disk.img" 33554432 "$work/BIN" "$work/GEMSYS" "$work/EMUCON.TOS" "$work/STAGED.PRG" "$work/RETURN.PRG" "$work/VECTORS.ELF" "$work/PTOS.INI" "$@" >/dev/null
set --
if [ -n "$vdi" ]; then set -- -device virtio-gpu-device; fi
if [ -n "$aes" ]; then
	mkfifo "$work/keys"
	exec 3<>"$work/keys"
	set -- "$@" -device virtio-keyboard-device -monitor stdio
else
	exec 3</dev/null
	set -- "$@" -monitor none
fi
qemu-system-m68k "$@" -M virt -cpu m68040 -m 128 -nic none -display none \
	-kernel "$kernel/virt-m68k.elf" -global virtio-mmio.force-legacy=false \
	-drive "if=none,id=disk,format=raw,file=$work/disk.img" -device virtio-blk-device,drive=disk \
	-serial "file:$work/serial" <&3 >"$work/monitor" &
pid=$!
for i in $(seq 1 40); do
	# READY precedes the blocking trap. A key sent before the dialog has
	# focus may be lost, so retry on the next poll until the guest confirms.
	if [ -n "$aes" ] && grep -Fq "OrthoTOS selector modal: READY" "$work/serial" 2>/dev/null &&
	   ! grep -Fq "OrthoTOS native selector: PASS" "$work/serial"; then
		echo "sendkey ret" >&3
	fi
	grep -Fq "FAIL" "$work/serial" 2>/dev/null && break
	if grep -Fq 'OrthoTOS native PRG entry and relocation: PASS' "$work/serial" 2>/dev/null; then
		if [ -n "$aes" ]; then
			grep -Fq 'OrthoTOS legacy AES and VDI interleave: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS native font selector callback: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS shared-VM AES client isolation: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS bounded AES names and allocation identity: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS read-only classic object trees: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS native selector: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			echo 'OrthoTOS legacy AES and VDI interleave: PASS'
			grep -F 'OrthoTOS staged AES launch metadata: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS redirected AES accessory startup: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		fi
		if [ -n "$vdi" ]; then
			grep -F 'OrthoTOS Line-A state, CCR and delegated pixels: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			grep -F 'OrthoTOS legacy VDI trap and bitmap: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			if grep -q '^#define CONF_WITH_USER_CALLBACKS 1$' "$kernel/obj/autoconf.h"; then
				grep -F 'OrthoTOS legacy VDI timer callback: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			fi
		fi
		grep -F 'OrthoTOS native FreeMiNT socket ABI: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -Fq 'OrthoTOS raw directory traps through libcmpt: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -Fq 'OrthoTOS raw libcmpt traps: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -F 'OrthoTOS read-only XBIOS Keytbl: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -F 'ParaTOS virtual supervisor and external FPU probe: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -E 'OrthoTOS (raw Pfork wildcard inheritance|unavailable Pfork preserves wildcard search): PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -F 'OrthoTOS staged Pexec with descriptor pressure and active Fsfirst: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -F 'OrthoTOS classic Pexec vectors and replacement: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		if grep -qx '#define CONF_WITH_EXEC_REPLACE 1' "$kernel/obj/autoconf.h"; then
			grep -F 'OrthoTOS PRG and ELF image replacement: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			if grep -qx '#define CONF_WITH_FORK 1' "$kernel/obj/autoconf.h"; then
				grep -F 'OrthoTOS Pvfork mixed ELF and PRG replacement: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
			fi
		fi
		grep -Fq 'OrthoTOS native staged Pexec: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		grep -Fq 'OrthoTOS raw shared-VM DTA isolation: PASS' "$work/serial" || { cat "$work/serial" >&2; exit 1; }
		echo 'OrthoTOS raw libcmpt traps: PASS'
		echo 'OrthoTOS raw shared-VM DTA isolation: PASS'
		echo 'OrthoTOS native staged Pexec: PASS'
		echo 'OrthoTOS native PRG entry and relocation: PASS'
		exit 0
	fi
	kill -0 "$pid" || break
	sleep 1
done
cat "$work/serial" >&2
exit 1
