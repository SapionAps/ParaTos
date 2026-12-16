#!/usr/bin/env python3
"""Boot a prepared pTOS kernel and exercise native Paratos with real 68k PRGs.

The kernel checkout is read only during this test. Logs, the FAT disk and EFI
variables are kept in --output; no injected syscall implementation is used.
"""
import argparse
from contextlib import nullcontext
import json
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

BEGIN = "pTOS Paratos kernel integration: BEGIN"
PASS = "pTOS Paratos kernel integration: PASS"
FAIL = "pTOS Paratos kernel integration: FAIL"


def verify_image(path, arch):
    data = path.read_bytes()
    if data[:6] != b"\x7fELF\x01\x01":
        raise ValueError("Paratos must be a little-endian ELF32 native image")
    header = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
    _, machine, _, entry, phoff, _, flags, _, phsize, phnum, *_ = header
    if machine != {"arm": 40, "x32": 62}[arch] or phsize != 32:
        raise ValueError("Paratos ELF architecture/program headers do not match the test")
    if arch == "arm" and not flags & 0x400:
        raise ValueError("Paratos ARM image must use the VFP hard-float ABI")
    segments = [struct.unpack_from("<IIIIIIII", data, phoff + i * phsize)
                for i in range(phnum)]
    loads = [p for p in segments if p[0] == 1]
    if not loads or min(p[2] for p in loads) != 0x41000000 or entry < 0x41000000:
        raise ValueError("Paratos must retain its high native load address")
    interpreters = [p for p in segments if p[0] == 3]
    if not interpreters:
        return False
    name = f"/GEMSYS/LIB/{arch.upper()}/LD.SO\0".encode("ascii")
    if len(interpreters) != 1 or data[interpreters[0][1]:][:interpreters[0][4]] != name:
        raise ValueError("Unexpected native Paratos ELF interpreter")
    return True


def check_drag_and_slide(qmp_path, screenshot, log, deadline):
    def remaining(limit):
        seconds = limit - time.monotonic()
        if seconds <= 0:
            raise TimeoutError("AES pointer tracking exceeded its QEMU monitor deadline")
        return seconds

    def pause(seconds):
        time.sleep(min(seconds, remaining(deadline)))

    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(remaining(deadline))
        connection.connect(str(qmp_path))
        pending = bytearray()
        sequence = 0

        def receive(limit):
            while b"\n" not in pending:
                connection.settimeout(remaining(limit))
                data = connection.recv(4096)
                if not data:
                    raise RuntimeError("QEMU closed the monitor connection")
                pending.extend(data)
            end = pending.index(b"\n")
            response = json.loads(pending[:end])
            del pending[:end + 1]
            return response

        def command(name, limit=deadline, **arguments):
            nonlocal sequence
            sequence += 1
            request = {"execute": name, "arguments": arguments, "id": sequence}
            connection.settimeout(remaining(limit))
            connection.sendall(json.dumps(request).encode() + b"\n")
            while True:
                remaining(limit)
                response = receive(limit)
                if response.get("id") != sequence:
                    continue
                if "error" in response:
                    raise RuntimeError(f"QMP {name}: {response['error']}")
                return response["return"]

        def sample():
            command("screendump", filename=str(screenshot))
            magic, size, maximum, pixels = screenshot.read_bytes().split(b"\n", 3)
            width, height = map(int, size.split())
            probes = (60, 220, 240, 370, 480)
            if magic != b"P6" or maximum != b"255" or width <= probes[-1] or height <= 76:
                raise RuntimeError("Unexpected QEMU scanout format for AES drag")
            return tuple(pixels[3 * (76 * width + x):3 * (76 * width + x + 1)] for x in probes)

        def send(*events):
            command("input-send-event", events=list(events))
            pause(0.06)

        def motion(x, y):
            send(*({"type": "rel", "data": {"axis": axis, "value": delta}}
                   for axis, delta in (("x", x), ("y", y)) if delta))

        receive(deadline)  # QMP greeting.
        command("qmp_capabilities")
        # READY is printed before FSLX_DO takes focus. Retry until the
        # guest confirms selection, within the existing monitor deadline.
        while "68k AES selector: PASS" not in log.read_text(errors="replace"):
            command("send-key", keys=[{"type": "qcode", "data": "ret"}])
            pause(0.5)
        while "68k AES drag: BACKDROP" not in log.read_text(errors="replace"):
            pause(0.05)
        while True:
            original_backdrop, left_backdrop, *destination_backdrops, marker = sample()
            if marker == b"\x00\xff\x00":
                break
            pause(0.05)
        command("send-key", keys=[{"type": "qcode", "data": "spc"}])
        foreground = b"\xff\x00\x00"
        while sample()[0] != foreground:
            pause(0.05)

        # Clamp the relative pointer to the upper-left corner.
        for _ in range(16):
            motion(-120, -120)
        motion(100, 40)
        left = {"type": "btn", "data": {"button": "left", "down": True}}

        def release():
            left["data"]["down"] = False
            command("input-send-event", time.monotonic() + 1, events=[left])

        try:
            send(left)
            motion(100, 0)
            motion(100, 0)
            expected = [bytes((7 * fg + 3 * bg + 5) // 10 for fg, bg in zip(foreground, backdrop))
                        for backdrop in destination_backdrops]
            while True:
                # The final frame clears x=220 and covers both sides of the
                # destination work area. A frame at the first stop cannot pass.
                old, left_pixel, *moved, _ = sample()
                if old == original_backdrop and left_pixel == left_backdrop and moved == expected:
                    break
                pause(0.05)
        except BaseException:
            try:
                release()
            except Exception:
                pass  # Preserve the original test failure.
            raise
        release()

        while "68k AES slidebox: READY" not in log.read_text(errors="replace"):
            pause(0.05)
        left["data"]["down"] = True
        try:
            send(left)
            while "68k AES slidebox: PRESSED" not in log.read_text(errors="replace"):
                pause(0.05)
            motion(40, 0)
        finally:
            release()


def run(args):
    kernel = args.kernel_dir.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    begin = "pTOS 68k test disk: BEGIN" if args.test_disk else BEGIN
    passed = "pTOS 68k test disk: PASS" if args.test_disk else PASS
    failed = "pTOS 68k test disk: FAIL" if args.test_disk else FAIL
    config = (kernel / "obj/autoconf.h").read_text()

    def enabled(name, default=False):
        option = re.search(r"^#define\s+" + name + r"\s+([01])\s*$", config, re.M)
        return option[1] == "1" if option else default

    # Older kernels have a separate switch for booting the shell from disk.
    shell_option = ("CONF_EXTERNAL_CLI" if re.search(r"^#define\s+CONF_EXTERNAL_CLI\b", config, re.M)
                    else "CONF_WITH_CLI")
    for name in ("CONF_WITH_MMAP", "CONF_WITH_BINFMT", shell_option):
        if not enabled(name):
            raise ValueError("The prepared kernel must enable " + name)
    if not enabled("CONF_WITH_ELF_LOADER", default=True):
        raise ValueError("The prepared kernel must support native ELF executables")
    machine = "MACHINE_VIRT_ARM" if args.arch == "arm" else "MACHINE_PC_X86_64"
    if not enabled(machine) or (args.arch == "arm" and not enabled("CONF_WITH_USER_ASPACE", default=True)):
        raise ValueError("The prepared kernel does not match the selected architecture/address spaces")
    preview = args.classic_aes and enabled("CONF_WITH_AES_OPAQUE_MOVES")
    if args.require_opaque_drag and not args.classic_aes:
        raise ValueError("--require-opaque-drag requires --classic-aes")
    if preview and args.arch == "arm":
        missing = [driver for driver in ("CONF_WITH_VIRTIO_INPUT", "CONF_WITH_VIRTIO_GPU")
                   if not enabled(driver)]
        if missing:
            reason = "The ARM AES drag check requires " + " and ".join(missing)
            if args.require_opaque_drag:
                raise ValueError(reason)
            print("Skipping AES drag check. " + reason)
            preview = False
    if args.require_opaque_drag and not preview:
        raise ValueError("This CI job requires the opaque AES drag check")
    shared = verify_image(args.paratos, args.arch)
    for name in ("cli", "semantics", "overlay", "fault", "interpreter", "filesystem", "fs_overlay", "vdi", "vdi_overlay"):
        if (args.fixtures / (name + ".tos")).read_bytes()[:2] != b"\x60\x1a":
            raise ValueError(name + " must be a compiled 68k TOS PRG")
    revision = "unknown"
    if (kernel / "SOURCE_REVISION").is_file():
        revision = (kernel / "SOURCE_REVISION").read_text().strip()
    elif (kernel / ".git").exists():
        try:
            revision = subprocess.check_output(["git", "-C", str(kernel), "rev-parse", "HEAD"],
                                               text=True, stderr=subprocess.DEVNULL).strip()
        except (OSError, subprocess.CalledProcessError):
            pass
    (output / "kernel.json").write_text(json.dumps({"source": str(kernel), "revision": revision,
                                                  "architecture": args.arch,
                                                  "guest_disk": str(args.test_disk) if args.test_disk else None},
                                                 indent=2) + "\n")
    log = output / "serial.log"
    log.write_text("")
    qmp_directory = tempfile.TemporaryDirectory(prefix="paratos-qmp-") if preview else nullcontext()
    with tempfile.TemporaryDirectory(prefix="staging-", dir=output) as temporary, qmp_directory as qmp:
        stage = Path(temporary)
        (stage / "BIN").mkdir()
        if shared:
            runtime = Path("GEMSYS/LIB") / args.arch.upper()
            (stage / runtime).mkdir(parents=True)
            for name in ("LD.SO", "LIBC.SO", "LIBCMPT.SO", "LIBVDI.SO", "LIBFT2.SO"):
                shutil.copyfile(kernel / "obj/ldso/runtime" / runtime / name, stage / runtime / name)
            if args.aes_library:
                shutil.copyfile(args.aes_library, stage / runtime / "LIBAES.SO")
        shutil.copyfile(args.paratos, stage / "BIN/para.tos")
        shutil.copyfile(args.launcher, stage / "EMUCON.TOS")
        # Root-relative interpreter paths resolve on the boot drive. Exercise
        # both accepted separators and keep the emulator out of the disk root.
        (stage / "PTOS.INI").write_bytes(
            b"[binfmt.tos68k]\r\nmagic=601A\r\ninterpreter=/BIN\\para.tos\r\n")
        original = None
        if args.test_disk:
            shutil.copyfile(args.test_disk, output / "disk.img")
            original = subprocess.check_output(["mtype", "-i", str(output / "disk.img") + "@@1048576",
                                                "::RUNTESTS.TOS"])
            if original[:2] != b"\x60\x1a":
                raise ValueError("The disk's RUNTESTS.TOS must be a 68k TOS PRG, not a native ELF")
        elif args.classic_aes:
            shutil.copyfile(args.fixtures / "aes_classic.tos", stage / "AES.TOS")
            if preview:
                (stage / "MOVE.CHK").touch()
            guest = stage / "GUEST"
            guest.mkdir()
            shutil.copyfile(args.fixtures / "aes_classic.tos", guest / "AES.TOS")
            folder = guest / "Long directory name"
            folder.mkdir()
            (folder / ("A" + "x"*250 + ".txt")).write_bytes(b"abc")
            (folder / "Second file.txt").write_bytes(b"def")
            (guest / "AES.FND").write_bytes(b"resource directory marker")
        elif args.pclone:
            prg = args.fixtures / "pclone_guest.tos"
            if prg.read_bytes()[:2] != b"\x60\x1a":
                raise ValueError("The Pclone fixture must be a compiled 68k TOS PRG")
            shutil.copyfile(prg, stage / "PCGUEST.TOS")
            shutil.copyfile(args.native_child, stage / "NATIVE.TOS")
        else:
            shutil.copyfile(args.paratos, stage / "BIN/RENAMED.TOS")
            shutil.copyfile(args.native_child, stage / "NATIVE.TOS")
            shutil.copyfile(args.filesystem_native, stage / "FSNATIVE.TOS")
            for source, target in (("cli", "CLI.TOS"), ("semantics", "SEMANTIC.TOS"),
                                   ("overlay", "OVERLAY.TOS"), ("fault", "FAULT.TOS"),
                                   ("interpreter", "BIN/INTERP.TOS"),
                                   ("filesystem", "FSCOMP.TOS"), ("fs_overlay", "FSOVL.TOS"),
                                   ("vdi", "VDI.TOS"), ("vdi_overlay", "VDIOVL.TOS")):
                shutil.copyfile(args.fixtures / (source + ".tos"), stage / target)
            # The script's 68k interpreter itself needs binfmt redirection.
            # The optional shebang argument is one argument, including quotes.
            (stage / "SCRIPT.SH").write_bytes(
                b"#!/BIN\\INTERP.TOS option with 'quotes'\r\nscript fixture\r\n")
        qemu = [args.qemu]
        if args.qemu_data:
            qemu += ["-L", args.qemu_data]
        if args.arch == "arm":
            qemu += ["-M", "virt,highmem=off", "-cpu", "cortex-a7", "-m", "128",
                     "-global", "virtio-mmio.force-legacy=false",
                     "-kernel", str(kernel / "virt-arm.elf"),
                     "-drive", "if=none,id=disk,format=raw,file=" + str(output / "disk.img"),
                     "-device", "virtio-blk-device,drive=disk"]
            if shared:
                qemu += ["-device", "virtio-gpu-device"]
            if preview:
                qemu += ["-device", "virtio-mouse-device", "-device", "virtio-keyboard-device"]
        else:
            boot = stage / "EFI/BOOT"
            boot.mkdir(parents=True)
            shutil.copyfile(kernel / "pc-x86_64.efi", boot / "BOOTX64.EFI")
            shutil.copyfile(args.ovmf / "OVMF_VARS_4M.fd", output / "vars.fd")
            # The optional kernel boot self-test has its own native fixtures.
            # The recommended test configuration disables it; an already built
            # default kernel is usable too after `make x32test`.
            if enabled("CONF_WITH_X86_64_MEMTEST"):
                fixtures = {"x32hello.elf": "X32HELLO.TOS", "x32reloc.elf": "X32RELOC.TOS",
                            "x32noreloc.elf": "X32NOREL.TOS", "x32big.elf": "X32BIG.TOS",
                            "obj/x32/x32probe.elf": "X32CB.TOS"}
                for source, target in fixtures.items():
                    shutil.copyfile(kernel / source, stage / target)
                shutil.copyfile(stage / "X32CB.TOS", stage / "X32VDI.TOS")
                (stage / "X32TRUNC.TOS").write_bytes((stage / "X32HELLO.TOS").read_bytes()[:2000])
                for source in (kernel / "obj/x32").glob("VDI*.TOS"):
                    shutil.copyfile(source, stage / source.name)
            qemu += ["-machine", "pc", "-cpu", "qemu64,+pdpe1gb", "-m", "256",
                     "-drive", "if=pflash,format=raw,readonly=on,file=" + str(args.ovmf / "OVMF_CODE_4M.fd"),
                     "-drive", "if=pflash,format=raw,file=" + str(output / "vars.fd"),
                     "-drive", "format=raw,file=" + str(output / "disk.img")]
        with (output / "disk.log").open("w") as stream:
            if args.test_disk:
                command = ["mcopy", "-o", "-s", "-i", str(output / "disk.img") + "@@1048576",
                           *map(str, stage.iterdir()), "::"]
            else:
                command = ["sh", str(kernel / "tools/mkhdisk.sh"), str(output / "disk.img"),
                           "33554432", *map(str, stage.iterdir())]
            subprocess.run(command,
                           stdout=stream, stderr=subprocess.STDOUT, check=True)
        if original is not None:
            preserved = subprocess.check_output(["mtype", "-i", str(output / "disk.img") + "@@1048576",
                                                 "::RUNTESTS.TOS"])
            if preserved != original:
                raise RuntimeError("The original 68k test runner was not preserved byte for byte")
        qemu += ["-nic", "none", "-display", "none", "-monitor", "none", "-serial", "file:" + str(log)]
        if preview:
            qmp_path = Path(qmp) / "socket"
            qemu += ["-qmp", "unix:" + str(qmp_path) + ",server=on,wait=off"]
        with (output / "qemu.log").open("w") as stream:
            process = subprocess.Popen(qemu, stdout=stream, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + args.timeout
                checked_pointer = False
                while time.monotonic() < deadline:
                    text = log.read_text(errors="replace")
                    if begin in text:
                        body = text.split(begin, 1)[1]
                        if failed in body or "process fault:" in body:
                            raise RuntimeError("native launch, guest semantics or containment failed")
                        if preview and not checked_pointer and "68k AES selector: READY" in body:
                            check_drag_and_slide(qmp_path, output / "drag.ppm", log,
                                                 min(deadline, time.monotonic() + 10))
                            checked_pointer = True
                        if passed in body:
                            if preview and (not checked_pointer or any(marker not in body for marker in
                                            ("68k AES drag: PASS", "68k AES slidebox: PASS"))):
                                raise RuntimeError("The AES pointer tracking fixtures did not complete")
                            if args.arch == "x32" and text.count("EFI entry reached") != 1:
                                raise RuntimeError("EFI reset/re-entry detected")
                            if args.test_disk and ("All tests passed." not in body or
                                                  not re.search(r"Summary: [1-9][0-9]* passed, 0 failed", body)):
                                raise RuntimeError("The 68k runner did not report a successful test summary")
                            aes_marker = "68k native AES: PASS"
                            if args.classic_aes and aes_marker not in body:
                                raise RuntimeError("The AES fixture did not report success")
                            if args.classic_aes and args.aes_library and "68k native AES object operations: PASS" not in body:
                                raise RuntimeError("The native classic OBJECT fixture did not report success")
                            if args.pclone and any(marker not in body for marker in
                                                   ("Pclone guest modes: PASS", "Pclone shutdown: PASS")):
                                raise RuntimeError("The 68k Pclone guest or its shutdown child did not report success")
                            print(begin + body[:body.index(passed) + len(passed)])
                            return
                    if process.poll() is not None:
                        raise RuntimeError("QEMU stopped before the integration result")
                    time.sleep(0.1)
                raise RuntimeError("timed out waiting for the kernel integration result")
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=("arm", "x32"))
    parser.add_argument("--pclone", action="store_true")
    parser.add_argument("--classic-aes", action="store_true")
    parser.add_argument("--aes-library", type=Path)
    parser.add_argument("--require-opaque-drag", action="store_true")
    for name in ("kernel-dir", "paratos", "launcher", "native-child", "filesystem-native", "fixtures", "output"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--qemu-data", default="")
    parser.add_argument("--ovmf", type=Path, default=Path("/usr/share/OVMF"))
    parser.add_argument("--timeout", type=int, default=90)
    parser.add_argument("--test-disk", type=Path)
    args = parser.parse_args()
    try:
        run(args)
        return 0
    except (OSError, ValueError, RuntimeError, struct.error, subprocess.SubprocessError) as error:
        print("pTOS kernel integration:", error, file=sys.stderr)
        for name in ("serial.log", "qemu.log", "disk.log"):
            path = args.output / name
            if path.exists():
                print("--- " + str(path) + " ---", file=sys.stderr)
                print(path.read_text(errors="replace"), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
