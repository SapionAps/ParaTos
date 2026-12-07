#!/usr/bin/env python3
"""Exercise split PRG execution, shared memory and asynchronous lifetimes."""
from pathlib import Path
from itertools import product
import struct
import subprocess
import sys
import tempfile
import unittest
import os
import resource
import termios
import time
import signal
import shutil

PARATOS = Path(sys.argv.pop(1)).resolve()


class Program:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []

    def emit(self, code):
        self.code += bytes.fromhex(code)

    def address(self, label):
        self.fixups.append((len(self.code), label))
        self.code += bytes(4)

    def label(self, name, data=b""):
        if len(self.code) & 1:
            self.emit("00")
        self.labels[name] = len(self.code)
        self.code += data

    def push(self, label):
        self.emit("4879")
        self.address(label)

    def pexec(self, mode, basepage=False, env=None):
        if env:
            self.push(env)
        else:
            self.emit("42a7")  # inherited environment
        if basepage:
            self.emit("2f0c42a7")  # arg2=A4, ignored arg1=NULL
        else:
            self.push("tail")
            self.push("child")
        self.emit("3f3c" + struct.pack(">H", mode).hex() + "3f3c004b4e414fef0010")

    def report(self, tag=None):
        if tag is not None:
            self.emit("2f002f3c" + struct.pack(">I", tag).hex()
                      + "204f2f082f3c000000083f3c00013f3c00404e414fef0014")
            return
        # Fwrite(stdout, 4, &saved_D0), preserving A4/A5.
        self.emit("2f00204f2f082f3c000000043f3c00013f3c00404e414fef0010")

    def shrink(self):
        self.emit("2a6f00042f3c000100002f0d42673f3c004a4e414fef000c")
        self.emit("200d06800000fffc2e40")  # move stack into the retained TPA

    def finish(self, status=0):
        self.emit("3f3c" + struct.pack(">H", status).hex() + "3f3c004c4e41")

    def wait(self, flags=0, any_child=False):
        # Pwaitpid(D6, 0, NULL).
        self.emit("42a73f3c" + struct.pack(">H", flags).hex())
        self.emit("3f3cffff" if any_child else "3f06")
        self.emit("3f3c013a4e414fef000a")

    def fork(self, destination, vfork=False):
        self.emit(("3f3c0113" if vfork else "3f3c011b") + "4e41548f4a8066064ef9")
        self.address(destination)

    def free(self, environment=False):
        self.emit("2f2c002c" if environment else "2f0c")
        self.emit("3f3c00494e414fef0006")
        self.report()

    def image(self):
        relocations = []
        for offset, label in self.fixups:
            struct.pack_into(">I", self.code, offset, self.labels[label])
            relocations.append(offset)
        records = bytearray(struct.pack(">I", relocations[0] if relocations else 0))
        for previous, current in zip(relocations, relocations[1:]):
            distance = current - previous
            while distance > 254:
                records.append(1)
                distance -= 254
            records.append(distance)
        if relocations:
            records.append(0)
        return struct.pack(">H6IH", 0x601a, len(self.code), 0, 0, 0, 0, 0, 0) + self.code + records


def child(wait_gate=False, read_input=False, output=False):
    p = Program()
    if wait_gate:
        p.emit("4ab90000100467f8")  # wait for parent to open shared gate
    if read_input:
        # Fread(stdin, 1, scratch).
        p.emit("4879000010082f3c000000013f3c00003f3c003f4e414fef000c")
    p.emit("23fc1234567800001000")
    if output:
        p.emit("203c76543210")
        p.report()
    p.finish(37)
    return p.image()


def parent(mode, asynchronous=False, created=False, parent_exits=False):
    p = Program()
    p.shrink()
    p.emit("2e3c55aa33cc")  # D7 sentinel must survive child CPU initialization
    p.pexec(5 if created else 3)
    p.emit("2840")  # A4=basepage
    if created:
        p.emit("297c")
        p.address("entry")
        p.emit("0008")  # basepage->p_tbase = embedded entry point
    p.pexec(mode, basepage=True)
    if asynchronous:
        p.emit("2c00")  # D6=thread ID
        p.emit("23fc0000000100001004")
        if parent_exits:
            p.finish(23)
        else:
            p.wait()
            # Keep just the child's exit status (the ID is platform independent).
            p.emit("0280000000ff")
            p.report()
    else:
        p.report()
    p.emit("203900001000")
    p.report()
    p.emit("2007")
    p.report()
    if mode == 4:
        # Caller-owned image may be run again, then explicitly freed.
        p.pexec(4, basepage=True)
        p.report()
        p.free(environment=True)
        p.free()
    elif mode == 6:
        p.free()  # mode 6 already released its image
    p.finish(23)
    p.label("child", b"CHILD.TOS\0")
    p.label("tail", bytes(128))
    if created:
        p.label("entry")
        p.emit("23fc1234567800001000")
        p.finish(37)
    return p.image()


class PexecTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="paratos pexec ")
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)

    def run_pair(self, parent_image, child_image, env=None):
        (self.directory / "PARENT.TOS").write_bytes(parent_image)
        (self.directory / "CHILD.TOS").write_bytes(child_image)
        return subprocess.run([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                              capture_output=True, timeout=5, env=env)

    def fault_env(self, fault):
        library = os.environ.get("PARATOS_TEST_INTERPOSER")
        if not library:
            self.skipTest("requires the Linux mmap/fork fault interposer")
        return dict(os.environ, LD_PRELOAD=library, PARATOS_TEST_FAULT=fault)

    def assert_words(self, result, expected):
        self.assertEqual(result.returncode, 23, result.stderr)
        self.assertEqual(result.stderr, b"")
        self.assertEqual(result.stdout, b"".join(struct.pack(">I", x & 0xffffffff) for x in expected))

    def test_copied_dta_shares_search_until_retired(self):
        directory = self.directory / "SEARCH"
        directory.mkdir()
        for name in ("ONE.TXT", "TWO.TXT"):
            (directory / name).touch()
        (directory / "GONE").symlink_to("absent")  # no metadata, skip this entry
        p = Program()

        def select(label):
            p.push(label)
            p.emit("3f3c001a4e415c8f")  # Fsetdta(label)

        def first():
            p.emit("4267")
            p.push("pattern")
            p.emit("3f3c004e4e41508f")  # Fsfirst(pattern, 0)
            p.report()

        def advance(label):
            select(label)
            p.emit("3f3c004f4e41548f")  # Fsnext()
            p.report()

        select("original")
        first()
        p.emit("41f9")
        p.address("original")
        p.emit("43f9")
        p.address("copy")
        p.emit("22d8" * 11)  # memcpy the 44-byte guest DTA
        advance("copy")
        advance("original")
        first()
        advance("copy")  # expired reference survives in the copied DTA
        advance("original")
        advance("original")
        p.finish(23)
        p.label("pattern", b"SEARCH\\*.*\0")
        p.label("original", bytes(44))
        p.label("copy", bytes(44))
        self.assert_words(self.run_pair(p.image(), child()), [0, 0, -49, 0, -49, 0, -49])

    def test_wildcard_skips_unresolvable_symlinks(self):
        directory = self.directory / "SEARCH"
        directory.mkdir()
        (directory / "LOOP").symlink_to("LOOP")
        (directory / ".LOOP").symlink_to(".LOOP")
        (directory / "BAD").symlink_to("FILE/subdir")
        (directory / "FILE").touch()
        (directory / "GOOD").symlink_to("FILE")
        (directory / ".HIDDEN").touch()
        p = Program()
        p.push("dta")
        p.emit("3f3c001a4e415c8f")  # Fsetdta

        def first(label, attr):
            p.emit(f"3f3c{attr:04x}")
            p.push(label)
            p.emit("3f3c004e4e41508f")
            p.report()

        expected = []
        for attr, matches in ((0, 2), (2, 3)):
            first("wildcard", attr)
            for _ in range(matches):
                p.emit("3f3c004f4e41548f")  # Fsnext through EOF
                p.report()
            expected.extend([0] * matches + [-49])
        first("loop", 0)
        first("bad", 0)
        p.finish(23)
        p.label("wildcard", b"SEARCH\\*.*\0")
        p.label("loop", b"SEARCH\\LOOP\0")
        p.label("bad", b"SEARCH\\BAD\0")
        p.label("dta", bytes(44))
        self.assert_words(self.run_pair(p.image(), child()), expected + [-80, -34])

    def test_search_keeps_private_fd_out_of_guest_standard_handles(self):
        p = Program()
        p.emit("3f3c00013f3c00454e41588f2c00")  # D6 = Fdup(1), next free fd
        p.emit("3f063f3c003e4e41588f")  # close it
        p.emit("42673f3c003e4e41588f")  # leave stdin available
        p.push("dta")
        p.emit("3f3c001a4e415c8f")
        def first():
            p.emit("4267")
            p.push("pattern")
            p.emit("3f3c004e4e41508f")
            p.report()
        first()
        p.emit("42673f3c00454e41588f")  # Fdup(0) still sees closed stdin
        p.report()
        p.emit("3f063f3c003e4e41588f")  # Fclose(private backing)
        p.report()
        p.emit("3f3c00013f063f3c00464e415c8f")  # Fforce(private backing, 1)
        p.report()
        p.emit("3f3c000142673f3c00464e415c8f")  # Fforce(0, 1)
        p.report()
        first()  # retiring the search must preserve reassigned stdin
        p.emit("42673f3c003e4e41588f")
        p.report()
        p.finish(23)
        p.label("pattern", b"*.*\0")
        p.label("dta", bytes(44))
        self.assert_words(self.run_pair(p.image(), child()), [0, -37, -37, -37, 0, 0, 0])

    def test_search_reports_descriptor_exhaustion(self):
        p = Program()
        p.push("dta")
        p.emit("3f3c001a4e415c8f")  # Fsetdta
        p.emit("3f3c00013f3c00454e41588f4a806b042c0060ec")  # Fdup(1) until full, D6 = last fd
        p.report()

        def first(pattern):
            p.emit("4267")
            p.push(pattern)
            p.emit("3f3c004e4e41508f")
            p.report()

        first("wildcard")
        first("literal")
        p.emit("42673f3c003e4e41588f")  # release stdin only
        first("wildcard")
        p.emit("42673f3c00454e41588f")  # guest stdin must still be closed
        p.report()
        p.emit("3f063f3c003e4e41588f")  # free a usable descriptor
        first("wildcard")
        first("absent")
        first("bad_path")
        p.finish(23)
        p.label("wildcard", b"*.*\0")
        p.label("literal", b"SEARCH.TOS\0")
        p.label("absent", b"ABSENT.TOS\0")
        p.label("bad_path", b"MISSING\\*.*\0")
        p.label("dta", bytes(44))
        path = self.directory / "SEARCH.TOS"
        path.write_bytes(p.image())
        result = subprocess.run([str(PARATOS), path.name], cwd=self.directory,
                                capture_output=True, timeout=5,
                                preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_NOFILE, (32, 32)))
        self.assert_words(result, [-35, -35, -35, -35, -37, 0, -33, -34])

    def test_staged_child_releases_parent_search_handle(self):
        directory = self.directory / "SEARCH"
        directory.mkdir()
        for name in ("ONE.TXT", "TWO.TXT"):
            (directory / name).touch()
        for mode in (4, 6):
            with self.subTest(mode=mode):
                parent = Program()
                parent.shrink()
                parent.pexec(3)
                parent.emit("2840")  # A4 = staged basepage
                duplicate_stdout = "3f3c00013f3c00454e41588f"
                parent.emit(duplicate_stdout + "2c00")  # D6 = next free descriptor
                parent.report()
                parent.emit("3f063f3c003e4e41588f")  # release it for Fsfirst
                parent.push("dta")
                parent.emit("3f3c001a4e415c8f4267")
                parent.push("pattern")
                parent.emit("3f3c004e4e41508f")
                parent.report()
                parent.pexec(mode, basepage=True)
                parent.report()
                parent.emit("3f3c004f4e41548f")  # parent still owns its search
                parent.report()
                parent.finish(23)
                parent.label("child", b"CHILD.TOS\0")
                parent.label("tail", bytes(128))
                parent.label("pattern", b"SEARCH\\*.*\0")
                parent.label("dta", bytes(44))

                child = Program()
                child.emit(duplicate_stdout)  # can reuse the parent's private fd
                child.report()
                child.finish(37)
                result = self.run_pair(parent.image(), child.image())
                self.assertEqual(result.returncode, 23, result.stderr)
                before, first, available, status, following = struct.unpack(">5i", result.stdout)
                self.assertGreaterEqual(before, 3)
                self.assertEqual((first, available, status, following), (0, before, 37, 0))

    def test_load_go_retains_image(self):
        self.assert_words(self.run_pair(parent(4), child()),
                          [37, 0x12345678, 0x55aa33cc, 37, 0, 0])

    def test_retained_image_rejects_previous_search_cookie(self):
        parent = Program()
        parent.shrink()
        parent.pexec(3)
        parent.emit("2840")  # A4 = the same basepage for both launches
        for _ in range(2):
            parent.pexec(4, basepage=True)
            parent.report()
        parent.finish(23)
        parent.label("child", b"CHILD.TOS\0")
        parent.label("tail", bytes(128))

        child = Program()
        child.push("current")
        child.emit("3f3c001a4e415c8f4267")  # Fsetdta, push Fsfirst attributes
        child.push("pattern")
        child.emit("3f3c004e4e41508f")
        child.report()
        for dta in ("saved", "current"):
            child.push(dta)
            child.emit("3f3c001a4e415c8f3f3c004f4e41548f")  # Fsetdta, Fsnext
            child.report()
        child.emit("41f9")
        child.address("current")
        child.emit("43f9")
        child.address("saved")
        child.emit("22d8" * 11)  # save the DTA for the next launch
        child.finish(37)
        child.label("pattern", b"*.*\0")  # PARENT.TOS and CHILD.TOS
        child.label("current", bytes(44))
        child.label("saved", bytes(44))

        env = self.fault_env("reuse-stage-pid") if os.environ.get("PARATOS_TEST_INTERPOSER") else None
        self.assert_words(self.run_pair(parent.image(), child.image(), env),
                          [0, -49, 0, 37, 0, -49, 0, 37])

    def test_guest_observes_inherited_ignored_signal(self):
        probe = Program()
        probe.emit("2f3c000000003f3c001d3f3c01124e414fef0008")  # Psignal(SIGUSR1, SIG_DFL)
        probe.report()
        probe.finish(23)
        path = self.directory / "SIGIGN.TOS"
        path.write_bytes(probe.image())
        result = subprocess.run([str(PARATOS), str(path)], cwd=self.directory,
                                capture_output=True, timeout=5,
                                preexec_fn=lambda: signal.signal(signal.SIGUSR1, signal.SIG_IGN))
        self.assert_words(result, [1])

    def test_guest_ignored_child_and_pipe_signals_survive_exec(self):
        for mode in (0, 100, 200):
            with self.subTest(mode=mode):
                parent = Program()
                parent.shrink()
                probe = Program()
                for number in (13, 20):
                    parent.emit(f"2f3c000000013f3c{number:04x}3f3c01124e414fef0008")
                    probe.emit(f"2f3c000000003f3c{number:04x}3f3c01124e414fef0008")
                    probe.report()
                parent.pexec(mode)
                if mode == 100:
                    parent.emit("2c00")
                    parent.wait()
                parent.finish(23)
                parent.label("child", b"CHILD.TOS\0")
                parent.label("tail", bytes(128))
                probe.finish(23)
                self.assert_words(self.run_pair(parent.image(), probe.image()), [1, 1])

    def test_virtual_ignore_discards_blocked_notifications(self):
        for number in (13, 20):
            with self.subTest(signal=number):
                probe = Program()
                probe.emit(f"2f3c000000013f3c{number:04x}3f3c01124e414fef0008")  # IGN
                probe.emit(f"2f3c{1 << number:08x}3f3c01164e415c8f")  # block
                send = f"3f3c{number:04x}42673f3c01114e415c8f"  # Pkill(self, signal)
                probe.emit(send)
                probe.emit("3f3c01234e41548f")  # Psigpending()
                probe.report()
                probe.push("handler")
                probe.emit(f"3f3c{number:04x}3f3c01124e414fef0008")
                probe.emit("203900001090")
                probe.report()
                probe.emit(send)
                probe.emit("203900001090")
                probe.report()
                probe.finish(23)
                probe.label("handler")
                probe.emit("52b9000010904e75")
                self.assert_words(self.run_pair(probe.image(), child()), [0, 0, 1])

    def test_staged_child_completion_notifies_before_supervisor_exit(self):
        grandchild = Program()
        grandchild.emit("4ab90000100467f8")  # The root releases this gate after Pause.
        grandchild.finish()
        (self.directory / "GRAND.TOS").write_bytes(grandchild.image())
        child = Program()
        child.shrink()
        child.pexec(3)
        child.emit("2840")
        child.pexec(106, basepage=True)
        child.finish(37)
        child.label("child", b"GRAND.TOS\0")
        child.label("tail", bytes(128))

        parent = Program()
        parent.shrink()
        parent.push("sigchld")
        parent.emit("3f3c00143f3c01124e414fef0008")  # Psignal(SIGCHLD, handler)
        parent.emit("2f3c001000003f3c01164e415c8f")  # Block SIGCHLD before launch.
        parent.pexec(3)
        parent.emit("2840")
        parent.pexec(106, basepage=True)
        parent.emit("2c00")
        parent.emit("42a73f3c01364e415c8f")  # Psigpause(0)
        parent.emit("203900001090")
        parent.report()
        parent.wait()
        parent.emit("0280000000ff")
        parent.report()
        parent.emit("42a73f3c01174e415c8f")  # Psigsetmask(0)
        parent.emit("23fc0000000100001004")  # Let the grandchild exit.
        parent.emit("2f3c000000c842a742a742a73f3c01944e414fef0012")  # Fpoll_time64(NULL,0,200)
        parent.emit("203900001090")
        parent.report()
        parent.finish(23)
        parent.label("sigchld")
        parent.emit("52b9000010904e75")
        parent.label("child", b"CHILD.TOS\0")
        parent.label("tail", bytes(128))
        self.assert_words(self.run_pair(parent.image(), child.image()), [1, 37, 1])

    def test_killed_staged_child_notifies_blocked_parent_without_consuming_status(self):
        parent = Program()
        parent.shrink()
        parent.push("sigchld")
        parent.emit("3f3c00143f3c01124e414fef0008")
        parent.emit("2f3c001000003f3c01164e415c8f")
        parent.pexec(3)
        parent.emit("2840")
        parent.pexec(106, basepage=True)
        parent.emit("2c003f3c00093f063f3c01114e415c8f")  # Pkill(D6, SIGKILL)
        parent.emit("42a73f3c01364e415c8f")  # Psigpause(0)
        parent.emit("203900001090")
        parent.report()
        parent.wait()
        parent.emit("02800000ffff")
        parent.report()
        parent.finish(23)
        parent.label("sigchld")
        parent.emit("52b9000010904e75")
        parent.label("child", b"CHILD.TOS\0")
        parent.label("tail", bytes(128))
        self.assert_words(self.run_pair(parent.image(), child(wait_gate=True)), [1, 9 << 8])

    def test_bios_console_signal_unwinds_raw_terminal_before_delivery(self):
        probe = Program()
        probe.push("sigusr1")
        probe.emit("3f3c001d3f3c01124e414fef0008")
        probe.emit("3f3c00023f3c00024e4d588f")  # Bconin(2)
        probe.report()
        probe.emit("203900001090")
        probe.report()
        probe.finish(23)
        probe.label("sigusr1")
        probe.emit("52b9000010904e75")
        (self.directory / "BIOS.TOS").write_bytes(probe.image())
        master, slave = os.openpty()
        try:
            saved = termios.tcgetattr(slave)
            self.assertTrue(saved[3] & termios.ICANON)
            with subprocess.Popen([str(PARATOS), "BIOS.TOS"], cwd=self.directory,
                                  stdin=slave, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) as process:
                try:
                    deadline = time.monotonic() + 2
                    while termios.tcgetattr(slave)[3] & termios.ICANON:
                        self.assertLess(time.monotonic(), deadline)
                        time.sleep(0.005)
                    process.send_signal(signal.SIGUSR1)
                    stdout, stderr = process.communicate(timeout=3)
                    self.assert_words(subprocess.CompletedProcess(process.args, process.returncode,
                                                                   stdout, stderr), [-128, 1])
                    restored = termios.tcgetattr(slave)
                    # Darwin sets PENDIN when returning to canonical mode.
                    # This transient line-discipline flag is kernel-owned.
                    restored[3] &= ~getattr(termios, "PENDIN", 0)
                    saved[3] &= ~getattr(termios, "PENDIN", 0)
                    self.assertEqual(restored, saved)
                finally:
                    if process.poll() is None:
                        process.kill()
        finally:
            os.close(slave)
            os.close(master)

    def test_guest_terminal_read_preserves_native_interbyte_timer(self):
        probe = Program()
        probe.push("sigusr1")
        probe.emit("3f3c001d3f3c01124e414fef0008")
        probe.emit("4879000010082f3c000000043f3c00003f3c003f4e414fef000c")
        probe.report()
        probe.finish(23)
        probe.label("sigusr1")
        probe.emit("4e75")
        (self.directory / "TIMED.TOS").write_bytes(probe.image())
        master, slave = os.openpty()
        try:
            settings = termios.tcgetattr(slave)
            settings[3] &= ~termios.ICANON
            settings[6][termios.VMIN] = 0
            settings[6][termios.VTIME] = 1
            termios.tcsetattr(slave, termios.TCSANOW, settings)
            start = time.monotonic()
            result = subprocess.run([str(PARATOS), "TIMED.TOS"], cwd=self.directory,
                                    stdin=slave, capture_output=True, timeout=3)
            self.assert_words(result, [0])
            self.assertGreaterEqual(time.monotonic() - start, 0.075)
        finally:
            os.close(slave)
            os.close(master)

    def test_ignored_sigchld_replace_preserves_owned_wait_status(self):
        native = self.directory / "CHILD.SH"
        native.write_text("#!/bin/sh\nexit 7\n")
        native.chmod(0o755)
        parent = Program()
        parent.shrink()
        parent.emit("2f3c000000013f3c00143f3c01124e414fef0008")
        parent.pexec(100)
        parent.emit("2c0042a7")
        parent.push("tail")
        parent.push("missing")
        parent.emit("3f3c00c83f3c004b4e414fef0010")
        parent.report()
        parent.wait()
        parent.emit("02800000ffff")
        parent.report()
        parent.finish(23)
        parent.label("child", b"CHILD.SH\0")
        parent.label("missing", b"MISSING.TOS\0")
        parent.label("tail", bytes(128))
        self.assert_words(self.run_pair(parent.image(), child()), [-32, 7])

    def test_exec_fifo_probe_does_not_block_peer_guest(self):
        for mode in (0, 3, 100, 200):
            with self.subTest(mode=mode):
                fifo = self.directory / "EXECFIFO"
                if fifo.exists():
                    fifo.unlink()
                os.mkfifo(fifo, 0o700)
                c = Program()
                c.emit("3f3c0001")
                c.push("fifo")
                c.emit("3f3c003d4e41508f")  # peer blocks opening the writer
                c.finish(37)
                c.label("fifo", b"EXECFIFO\0")
                p = Program()
                p.shrink()
                p.pexec(3)
                p.emit("2840")
                p.pexec(104, basepage=True)
                p.emit("2c00")
                p.push("tail")  # Pexec(mode, EXECFIFO, tail, inherited env)
                p.push("tail")
                p.push("fifo")
                p.emit("3f3c" + struct.pack(">H", mode).hex() + "3f3c004b4e414fef0010")
                p.report()
                # Only the ordinary file open should rendezvous with the peer.
                p.emit("4267")
                p.push("fifo")
                p.emit("3f3c003d4e41508f")
                p.wait()
                p.emit("0280000000ff")
                p.report()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                p.label("fifo", b"EXECFIFO\0")
                self.assert_words(self.run_pair(p.image(), c.image()),
                                  [-32 if mode == 200 else -66 if mode == 3 else -36, 37])

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("stdbuf"),
                         "requires Linux stdbuf to force diagnostic backpressure")
    def test_fault_diagnostics_allow_peer_to_drain_full_output_pipe(self):
        reader, writer = os.pipe()
        self.addCleanup(os.close, reader)
        os.set_blocking(writer, False)
        filled = 0
        while True:
            try:
                filled += os.write(writer, b"P" * 4096)
            except BlockingIOError:
                break
        os.set_blocking(writer, True)
        c = Program()
        c.emit("4ab900fffffc67f8")  # flag written by the instruction that faults
        c.emit("4879002000002f3c" + struct.pack(">I", filled).hex())
        c.emit("3f3c" + struct.pack(">H", reader).hex() + "3f3c003f4e414fef000c")
        c.emit("2f00204f2f082f3c000000043f3c00023f3c00404e414fef0010")
        c.finish(37)
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("28402f3c000100002f0c42673f3c004a4e414fef000c42b900fffffc")
        p.pexec(104, basepage=True)
        # MOVEM writes D0 to the last mapped longword, then faults writing D1.
        # No guest scheduling point exists between setting the flag and fault.
        p.emit("7001720248f9000300fffffc")
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        (self.directory / "CHILD.TOS").write_bytes(c.image())
        proc = subprocess.Popen([shutil.which("stdbuf"), "-o0", str(PARATOS), "PARENT.TOS"],
                                cwd=self.directory, stdout=writer, stderr=subprocess.PIPE,
                                pass_fds=(reader,))
        os.close(writer)
        try:
            import select
            self.assertTrue(select.select([proc.stderr], [], [], 3)[0],
                            "fault diagnostics held the execution mutex while output blocked")
            self.assertEqual(proc.stderr.read(4), struct.pack(">I", filled))
            output = bytearray()
            deadline = time.monotonic() + 3
            while True:
                self.assertLess(time.monotonic(), deadline)
                if select.select([reader], [], [], 0.05)[0]:
                    data = os.read(reader, 4096)
                    if not data:
                        break
                    output += data
            proc.communicate(timeout=3)
            self.assertEqual(proc.returncode, 255)
            self.assertIn(b"Caught SEGV", output)
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.communicate(timeout=3)

    def test_guest_broken_pipe_does_not_terminate_other_guests(self):
        for failed_replace in (False, True):
            with self.subTest(failed_replace=failed_replace):
                c = Program()
                if failed_replace:
                    c.pexec(200)
                    c.report()
                c.emit("4879000011082f3c000000013f39000011023f3c00404e414fef000c")
                c.report()
                # Console output must also report a TOS pipe error. Preserve
                # a reporting stream while redirecting only the child's stdout.
                c.emit("3f3c00013f3c00454e41588f2800")
                c.emit("3f39000011023f3c00013f3c00464e415c8f")
                c.emit("3f3c00413f3c00024e41588f2a00")
                c.emit("3f043f3c00013f3c00464e415c8f2005")
                c.report()
                c.emit("3f043f3c003e4e41588f")
                c.finish(37)
                c.label("child", b"MISSING.TOS\0")
                c.label("tail", bytes(128))
                p = Program()
                p.shrink()
                p.emit("2e3c55aa33cc4879000011003f3c01004e415c8f")
                p.emit("3f39000011003f3c003e4e41588f")  # close the only reader
                p.pexec(3)
                p.emit("2840")
                p.pexec(6, basepage=True)
                p.report()
                p.emit("2007")
                p.report()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                expected = ([-32] if failed_replace else []) + [-81, -81, 37, 0x55aa33cc]
                self.assert_words(self.run_pair(p.image(), c.image()), expected)

    def test_replacement_is_rejected_until_guest_threads_are_reaped(self):
        for caller in ("root", "worker"):
            for missing in (False, True):
                with self.subTest(caller=caller, missing=missing):
                    native = self.directory / "NATIVE.SH"
                    native.write_text("#!/bin/sh\nprintf 'replacement\\n'\nexit 23\n")
                    native.chmod(0o755)
                    target = b"MISSING.TOS\0" if missing else b"NATIVE.SH\0"
                    c = Program()
                    if caller == "worker":
                        # Redirect only the worker. Its failed replacement must
                        # neither export this mapping nor terminate the root.
                        c.emit("4267")
                        c.push("output")
                        c.emit("3f3c003c4e41508f3f003f3c00013f3c00464e415c8f")
                        c.pexec(200)
                        c.report()
                    else:
                        c.emit("4ab90000100467f8")  # keep a peer live
                    c.finish(37)
                    c.label("output", b"WORKER.OUT\0")
                    c.label("child", target)
                    c.label("tail", bytes(128))
                    p = Program()
                    p.shrink()
                    p.pexec(3)
                    p.emit("2840")
                    p.pexec(104, basepage=True)
                    p.emit("2c00")
                    if caller == "root":
                        p.emit("42a7")
                        p.push("tail")
                        p.push("replace")
                        p.emit("3f3c00c83f3c004b4e414fef0010")
                        p.report()
                        p.emit("23fc0000000100001004")
                    p.wait()
                    p.emit("0280000000ff")
                    p.report()
                    # Once reaped, the root can replace itself normally.
                    p.emit("42a7")
                    p.push("tail")
                    p.push("native")
                    p.emit("3f3c00c83f3c004b4e414fef0010")
                    p.finish(99)
                    p.label("child", b"CHILD.TOS\0")
                    p.label("replace", target)
                    p.label("native", b"NATIVE.SH\0")
                    p.label("tail", bytes(128))
                    r = self.run_pair(p.image(), c.image())
                    self.assertEqual(r.returncode, 23, r.stderr)
                    self.assertEqual(r.stderr, b"")
                    words = [-32, 37] if caller == "root" else [37]
                    self.assertEqual(r.stdout, b"".join(struct.pack(">I", x & 0xffffffff)
                                                       for x in words) + b"replacement\n")
                    if caller == "worker":
                        self.assertEqual((self.directory / "WORKER.OUT").read_bytes(),
                                         struct.pack(">i", -32))

    def test_replacement_waits_for_final_host_exit(self):
        env = self.fault_env("stage-exit")
        native = self.directory / "NATIVE.SH"
        native.write_text("#!/bin/sh\nexit 23\n")
        native.chmod(0o755)
        for mode in (6, 106):
            with self.subTest(mode=mode):
                p = Program()
                p.shrink()
                p.pexec(3)
                p.emit("2840")
                p.pexec(mode, basepage=True)
                if mode >= 100:
                    p.emit("2c00")
                    p.wait()
                p.emit("42a7")
                p.push("tail")
                p.push("native")
                p.emit("3f3c00c83f3c004b4e414fef0010")
                p.finish(99)
                p.label("child", b"CHILD.TOS\0")
                p.label("native", b"NATIVE.SH\0")
                p.label("tail", bytes(128))
                self.assert_words(self.run_pair(p.image(), child(), env=env), [])

    def test_broken_host_diagnostic_pipe_does_not_terminate_runtime(self):
        p = Program()
        p.emit("4879000011082f3c000000013f3c00003f3c003f4e414fef000c")
        p.emit("4ef902000000")  # fault diagnostics will write to closed stdout
        (self.directory / "FAULT.TOS").write_bytes(p.image())
        proc = subprocess.Popen([str(PARATOS), "FAULT.TOS"], cwd=self.directory,
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        try:
            proc.stdout.close()
            proc.stdout = None
            _, stderr = proc.communicate(b"x", timeout=3)
            self.assertEqual(proc.returncode, 255, stderr)
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.communicate(timeout=3)

    def test_native_exec_keeps_default_sigpipe_behavior(self):
        for mode in (0, 100, 200):
            with self.subTest(mode=mode):
                native = self.directory / "NATIVE.SH"
                native.write_text("#!/bin/sh\nkill -s PIPE $$\nexit 99\n")
                native.chmod(0o755)
                p = Program()
                p.shrink()
                p.pexec(mode)
                if mode == 100:
                    p.emit("2c00")
                    p.wait()
                    p.emit("02800000ffff")
                p.report()
                p.finish(23)
                p.label("child", b"NATIVE.SH\0")
                p.label("tail", bytes(128))
                (self.directory / "PARENT.TOS").write_bytes(p.image())
                r = subprocess.run([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                                   capture_output=True, timeout=5)
                if mode == 200:
                    self.assertEqual(r.returncode, -signal.SIGPIPE, r.stderr)
                else:
                    self.assert_words(r, [signal.SIGPIPE << 8 if mode == 100 else -1])

    def test_worker_cannot_restart_the_active_initial_guest(self):
        c = Program()
        c.emit("206f000428680024")  # A4 = initial guest's basepage
        for mode in (4, 6, 104):
            c.pexec(mode, basepage=True)
            c.report()
        c.finish(37)
        self.assert_words(self.run_pair(parent(6), c.image()),
                          [-36, -36, -36, 37, 0, 0x55aa33cc, -40])

    def test_root_exit_closes_redirected_writer_before_waiting_for_child(self):
        c = Program()
        # Give the child the read end as stdin, then close its inherited writer.
        c.emit("3f390000110042673f3c00464e415c8f")
        c.emit("3f3c00013f3c003e4e41588f")
        c.emit("4879000011082f3c000000013f3c00003f3c003f4e414fef000c")
        # Report EOF on stderr: stdout was deliberately closed above.
        c.emit("2f00204f2f082f3c000000043f3c00023f3c00404e414fef0010")
        c.finish(37)
        p = Program()
        p.shrink()
        p.emit("4879000011003f3c01004e415c8f")  # Fpipe
        p.emit("3f39000011023f3c00013f3c00464e415c8f")  # Fforce(stdout, writer)
        p.emit("3f39000011023f3c003e4e41588f")  # close original writer
        p.pexec(3)
        p.emit("2840")
        p.pexec(104, basepage=True)
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        r = self.run_pair(p.image(), c.image())
        self.assertEqual(r.returncode, 23, r.stderr)
        self.assertEqual(r.stdout, b"")
        self.assertEqual(r.stderr, struct.pack(">I", 0))

    def test_negative_fcntl_dupfd_minimum_is_rejected_without_allocating(self):
        p = Program()
        p.shrink()
        p.emit("3f3c00013f3c00454e41588f2c003f063f3c003e4e41588f")
        p.emit("42672f3cffffffff3f3c00013f3c01044e414fef000a")
        p.report()
        p.emit("3f3c00013f3c00454e41588f9086")
        p.report()
        p.finish(23)
        self.assert_words(self.run_pair(p.image(), child()), [-25, 0])

    def test_absolute_prg_accepts_complete_declared_symbols(self):
        c = Program()
        c.finish(37)
        image = (struct.pack(">H6IH", 0x601a, len(c.code), 0, 0, 16, 0, 0, 1)
                 + c.code + bytes(16))
        self.assert_words(self.run_pair(parent(6), image),
                          [37, 0, 0x55aa33cc, -40])

    def test_shrink_does_not_treat_application_self_pointer_as_basepage(self):
        p = Program()
        p.shrink()
        p.emit("2f3c000004003f3c00484e415c8f2840288c297c112233440004")
        p.emit("2f3c000002002f0c42673f3c004a4e414fef000c202c0004")
        p.report()
        p.finish(23)
        self.assert_words(self.run_pair(p.image(), child()), [0x11223344])

    def test_fault_in_diagnostics_does_not_hang_other_guests(self):
        c = Program()
        c.emit("4ef902000000")  # inaccessible guest PC, also unsafe to disassemble
        r = self.run_pair(parent(6), c.image())
        self.assertEqual(r.returncode, 23, r.stderr)
        self.assertLess(len(r.stdout), 32768)
        self.assertIn(struct.pack(">4I", 255, 0, 0x55aa33cc, 0xffffffd8), r.stdout)

    def test_unterminated_explicit_and_inherited_environments(self):
        for inherited in (False, True):
            with self.subTest(inherited=inherited):
                p = Program()
                p.shrink()
                p.emit("33fc414100fffffe")
                if inherited:
                    p.emit("2b7c00fffffe002c42a7")
                else:
                    p.emit("2f3c00fffffe")
                p.push("tail")
                p.push("child")
                p.emit("3f3c00643f3c004b4e414fef0010")
                p.report()
                p.finish(23)
                p.label("child", b"/bin/true\0")
                p.label("tail", bytes(128))
                self.assert_words(self.run_pair(p.image(), child()), [-25])

    def test_failed_exec_reports_tos_error_without_child_id(self):
        for mode in (0, 100):
            for missing in (False, True):
                with self.subTest(mode=mode, missing=missing):
                    p = Program()
                    p.shrink()
                    p.pexec(mode)
                    p.report()
                    p.wait(any_child=True)
                    p.report()
                    p.finish(23)
                    p.label("child", b"MISSING.TOS\0" if missing else b"CHILD.TOS\0")
                    p.label("tail", bytes(128))
                    self.assert_words(self.run_pair(p.image(), b"not executable"),
                                      [-33 if missing else -36, -21])

    def test_successful_native_exit_127_is_not_launch_failure(self):
        p = Program()
        p.shrink()
        p.pexec(0)
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        native = self.directory / "CHILD.TOS"
        native.write_bytes(b"#!/bin/sh\nexit 127\n")
        native.chmod(0o755)
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        r = subprocess.run([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                           capture_output=True, timeout=5)
        self.assert_words(r, [127])

    def test_pfork_propagates_reserved_identity_to_child(self):
        p = Program()
        p.shrink()
        p.emit("3f3c010b4e41548f")
        p.report()
        p.emit("3f3c011b4e41548f4a8066064ef9")
        p.address("fork_child")
        p.emit("2c00")
        p.report(1)
        p.wait()
        p.emit("0280000000ff")
        p.report(4)
        p.finish(23)
        p.label("fork_child")
        for tag, opcode in ((2, 267), (3, 268)):
            p.emit("3f3c" + struct.pack(">H", opcode).hex() + "4e41548f")
            p.report(tag)
        p.pexec(3)
        p.emit("2840")
        p.pexec(6, basepage=True)
        p.report(6)
        p.finish(37)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        c = Program()
        c.emit("3f3c010c4e41548f")  # Pgetppid()
        c.report(5)
        c.finish(42)
        r = self.run_pair(p.image(), c.image())
        self.assertEqual(r.returncode, 23, r.stderr)
        owner = struct.unpack(">I", r.stdout[:4])[0]
        records = dict(struct.unpack(">II", r.stdout[i:i + 8])
                       for i in range(4, len(r.stdout), 8))
        self.assertEqual(set(records), {1, 2, 3, 4, 5, 6})
        self.assertGreater(records[1], 0)
        self.assertEqual(records[1], records[2])
        self.assertEqual(records[3], owner)
        self.assertEqual(records[4], 37)
        self.assertEqual(records[5], records[2])
        self.assertEqual(records[6], 42)

    def test_pfork_and_pvfork_after_staged_pexec(self):
        c = Program()
        c.emit("4ab90000100467f8")  # parent opens its own mapping's gate
        c.emit("203900001000")
        c.report(1)
        c.emit("23fc0000033300001000")
        c.finish(37)

        for mode, vfork in product((4, 104, 106), (False, True)):
            with self.subTest(mode=mode, vfork=vfork):
                asynchronous = mode >= 100
                p = Program()
                p.shrink()
                p.emit("23fc000001110000100042b900001004")
                p.pexec(3)
                p.emit("28402f3c000100002f0c42673f3c004a4e414fef000c")
                if not asynchronous:
                    p.emit("23fc0000000100001004")
                p.pexec(mode, basepage=True)
                if asynchronous:
                    p.emit("2c00")
                else:
                    p.report(9)
                p.fork("snapshot", vfork=vfork)
                p.emit("2a00")  # fork PID in D5, staged PID in D6
                p.emit("23fc0000022200001000")
                if asynchronous:
                    p.emit("23fc0000000100001004")
                    p.wait()
                p.emit("203900001000")
                p.report(2)
                p.emit("2c05")
                p.wait()
                p.emit("0280000000ff")
                p.report(8)
                p.emit("203900001000")
                p.report(10)  # the fork child's final write also stayed private
                p.finish(23)

                p.label("snapshot")
                p.emit("203900001000")
                p.report(3)  # fork copied the memory before the original parent wrote
                p.emit("23fc0000044400001000")
                p.fork("cow")
                p.emit("2c0023fc0000055500001000")
                p.wait()
                p.emit("203900001000")
                p.report(5)  # a subsequent Pfork of this private guest used COW
                p.emit("23fc0000000100001004")
                p.pexec(3)
                p.emit("2840")
                p.pexec(6, basepage=True)
                p.report(6)
                p.emit("203900001000")
                p.report(7)  # staged execution enabled sharing in this new family
                p.emit("23fc0000077700001000")
                p.finish(42)

                p.label("cow")
                p.emit("203900001000")
                p.report(4)
                p.emit("23fc0000066600001000")
                p.finish()
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                result = self.run_pair(p.image(), c.image())
                self.assertEqual(result.returncode, 23, result.stderr)
                self.assertEqual(result.stderr, b"")
                parent_value = 0x333 if asynchronous else 0x222
                expected = [(1, 0x222 if asynchronous else 0x111), (1, 0x555),
                            (2, parent_value), (3, 0x111 if asynchronous else 0x333),
                            (4, 0x444), (5, 0x555), (6, 37), (7, 0x333), (8, 42),
                            (10, parent_value)]
                if not asynchronous:
                    expected.append((9, 37))
                self.assertCountEqual(struct.iter_unpack(">II", result.stdout), expected)

    def test_staged_child_closing_an_explicit_handle_keeps_parents_copy(self):
        c = Program()
        c.emit("3f39000011023f3c003e4e41588f")  # close inherited pipe writer
        c.emit("203900001000528023c000001000")  # increment the parent's value
        c.finish(37)
        for mode in (4, 6, 104, 106):
            with self.subTest(mode=mode):
                p = Program()
                p.shrink()
                p.emit("23fc0000002900001000")
                p.emit("4879000011003f3c01004e415c8f13fc005a00001104")
                p.pexec(3)
                p.emit("2840")
                p.pexec(mode, basepage=True)
                if mode >= 100:
                    p.emit("2c00")
                    p.wait()
                    p.emit("0280000000ff")
                p.report()
                p.emit("203900001000")
                p.report()
                p.emit("4879000011042f3c000000013f39000011023f3c00404e414fef000c")
                p.report()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                self.assert_words(self.run_pair(p.image(), c.image()), [37, 42, 1])

    def test_staged_family_lock_leaves_standard_channels_available(self):
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(6, basepage=True)
        p.report()
        for channel in (3, 4, 5):
            p.emit("3f3c00013f3c" + struct.pack(">H", channel).hex() + "3f3c00464e415c8f")
            p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), child()), [37, 0, 0, 0])

    def test_staged_launch_rollback_after_mapping_or_fork_failure(self):
        for fault, error in (("shared-map", -39), ("fork", -326)):
            with self.subTest(fault=fault):
                p = Program()
                p.shrink()
                p.emit("23fc1122334400001000")
                p.pexec(3)
                p.emit("2840")
                p.pexec(6, basepage=True)
                p.report()
                p.emit("203900001000")
                p.report()
                p.wait(flags=1, any_child=True)
                p.report()
                p.pexec(4, basepage=True)
                p.report()
                p.free(environment=True)
                p.free()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                self.assert_words(self.run_pair(p.image(), child(), self.fault_env(fault)),
                                  [error, 0x11223344, -21, 37, 0, 0])

    def test_failed_shared_pfork_snapshot_preserves_the_live_family(self):
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(106, basepage=True)
        p.emit("2c00")
        p.fork("unexpected")
        p.report()
        p.emit("23fc0000000100001004")
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.wait(flags=1, any_child=True)
        p.report()
        p.finish(23)
        p.label("unexpected")
        p.finish(99)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), child(wait_gate=True), self.fault_env("snapshot")),
                          [-39, 37, -21])

    def test_exec_modes_start_fresh_after_shared_ram(self):
        c = Program()
        c.emit("203900001000")
        c.report()
        c.finish(23)
        (self.directory / "FRESH.TOS").write_bytes(c.image())
        for mode in (0, 100, 200):
            with self.subTest(mode=mode):
                p = Program()
                p.shrink()
                p.pexec(3)
                p.emit("2840")
                p.pexec(6, basepage=True)
                p.report()
                for operation, label in ((200, "missing"), (mode, "fresh")):
                    p.emit("42a7")
                    p.push("tail")
                    p.push(label)
                    p.emit("3f3c" + struct.pack(">H", operation).hex() + "3f3c004b4e414fef0010")
                    if operation == 100:
                        p.emit("2c00")
                        p.wait()
                        p.emit("0280000000ff")
                    p.report()
                    p.emit("203900001000")
                    p.report()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("fresh", b"FRESH.TOS\0")
                p.label("missing", b"MISSING.TOS\0")
                p.label("tail", bytes(128))
                expected = [37, -33, 0x12345678, 0]
                if mode != 200:
                    expected += [23, 0x12345678]
                self.assert_words(self.run_pair(p.image(), child()), expected)

    def test_exec_child_receives_reserved_identity(self):
        c = Program()
        for tag, opcode in ((2, 267), (3, 268)):
            c.emit("3f3c" + struct.pack(">H", opcode).hex() + "4e41548f")
            c.report(tag)
        c.finish(37)
        p = Program()
        p.shrink()
        p.emit("3f3c010b4e41548f")
        p.report()
        p.pexec(100)
        p.emit("2c00")
        p.report(1)
        p.wait()
        p.emit("0280000000ff")
        p.report(4)
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        r = self.run_pair(p.image(), c.image())
        self.assertEqual(r.returncode, 23, r.stderr)
        owner = struct.unpack(">I", r.stdout[:4])[0]
        records = dict(struct.unpack(">II", r.stdout[i:i + 8])
                       for i in range(4, len(r.stdout), 8))
        self.assertEqual(set(records), {1, 2, 3, 4})
        self.assertGreater(records[1], 0)
        self.assertEqual(records[1], records[2])
        self.assertEqual(records[3], owner)
        self.assertEqual(records[4], 37)

    def test_exec_root_identity_stays_reserved_through_nested_threads(self):
        for depth in range(4):
            p = Program()
            p.shrink()
            p.emit("3f3c010b4e41548f")
            p.report()
            if depth < 3:
                p.pexec(3)
                p.emit("2840")
                p.pexec(4, basepage=True)
            p.finish(23 if depth == 0 else 37)
            p.label("child", ("LEVEL%d.TOS" % (depth + 1)).encode() + b"\0")
            p.label("tail", bytes(128))
            (self.directory / ("LEVEL%d.TOS" % depth)).write_bytes(p.image())
        r = subprocess.run([str(PARATOS), "--paratos-child", "1", "9", "LEVEL0.TOS"],
                           cwd=self.directory, capture_output=True, timeout=5)
        self.assertEqual(r.returncode, 23, r.stderr)
        ids = struct.unpack(">4I", r.stdout)
        self.assertEqual(ids[0], 1)
        self.assertEqual(len(set(ids)), 4)
        self.assertTrue(all(0 < pid <= 32767 for pid in ids))

    def test_orphan_native_child_is_reaped_while_root_blocks_on_input(self):
        native = self.directory / "ORPHAN.SH"
        native.write_text("#!/bin/sh\necho $$ > PIDFILE\n"
                          "while [ ! -e GO ]; do sleep 0.01; done\nexit 0\n")
        native.chmod(0o755)
        replacement = self.directory / "REPLACE.SH"
        replacement.write_text("#!/bin/sh\nexit 99\n")
        replacement.chmod(0o755)
        c = Program()
        c.pexec(100)
        c.finish(37)
        c.label("child", b"ORPHAN.SH\0")
        c.label("tail", bytes(128))
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(6, basepage=True)
        p.report()
        p.emit("42a7")
        p.push("tail")
        p.push("replacement")
        p.emit("3f3c00c83f3c004b4e414fef0010")
        p.report()
        p.emit("4879000011002f3c000000013f3c00003f3c003f4e414fef000c")
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("replacement", b"REPLACE.SH\0")
        p.label("tail", bytes(128))
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        (self.directory / "CHILD.TOS").write_bytes(c.image())
        proc = subprocess.Popen([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        try:
            import select
            self.assertTrue(select.select([proc.stdout], [], [], 3)[0])
            self.assertEqual(proc.stdout.read(8), struct.pack(">Ii", 37, -32))
            deadline = time.monotonic() + 3
            pidfile = self.directory / "PIDFILE"
            while not pidfile.exists() or not pidfile.read_text().strip():
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.01)
            native_pid = int(pidfile.read_text())
            (self.directory / "GO").touch()
            while True:
                try:
                    os.kill(native_pid, 0)
                except ProcessLookupError:
                    break
                self.assertLess(time.monotonic(), deadline, "orphan native child was not reaped")
                time.sleep(0.01)
            self.assertIsNone(proc.poll(), "root must remain blocked while orphan is collected")
            stdout, stderr = proc.communicate(b"x", timeout=3)
            self.assertEqual(proc.returncode, 23, stderr)
            self.assertEqual(stdout, b"")
        finally:
            (self.directory / "GO").touch()
            if proc.poll() is None:
                proc.kill()
            proc.communicate(timeout=3)

    def test_blocking_fifo_open_allows_peer_guest_to_open_other_end(self):
        os.mkfifo(self.directory / "CHANNEL")
        c = Program()
        c.emit("3f3c0001")
        c.push("fifo")
        c.emit("3f3c003d4e41508f2800")
        c.push("data")
        c.emit("2f3c000000013f043f3c00404e414fef000c")
        c.finish(37)
        c.label("fifo", b"CHANNEL\0")
        c.label("data", b"Z")
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(104, basepage=True)
        p.emit("2c004267")
        p.push("fifo")
        p.emit("3f3c003d4e41508f2800")
        p.emit("4879000011052f3c000000013f043f3c003f4e414fef000c")
        p.report()
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.emit("7000103900001105")
        p.report()
        p.finish(23)
        p.label("fifo", b"CHANNEL\0")
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), c.image()), [1, 37, ord("Z")])

    def test_load_go_free(self):
        self.assert_words(self.run_pair(parent(6), child()),
                          [37, 0x12345678, 0x55aa33cc, -40])

    def test_create_go(self):
        self.assert_words(self.run_pair(parent(4, created=True), child()),
                          [37, 0x12345678, 0x55aa33cc, 37, 0, 0])

    def test_go_without_wait(self):
        self.assert_words(self.run_pair(parent(104, asynchronous=True), child(wait_gate=True)),
                          [37, 0x12345678, 0x55aa33cc])

    def test_parent_pterm_does_not_kill_thread(self):
        result = self.run_pair(parent(104, asynchronous=True, parent_exits=True),
                               child(wait_gate=True, output=True))
        self.assert_words(result, [0x76543210])

    def test_pterm0_only_ends_child(self):
        p = Program()
        p.emit("3f3c00004e41")
        self.assert_words(self.run_pair(parent(6), p.image()),
                          [0, 0, 0x55aa33cc, -40])

    def test_child_closing_standard_streams_does_not_close_parent_streams(self):
        p = Program()
        for fd in (0, 1, 2):
            p.emit("3f3c" + struct.pack(">H", fd).hex() + "3f3c003e4e41588f")
        p.finish(37)
        self.assert_words(self.run_pair(parent(6), p.image()),
                          [37, 0, 0x55aa33cc, -40])

    def test_overlapping_console_reads_restore_terminal(self):
        self.check_overlapping_console_reads(bios=False)

    def test_overlapping_bconin_reads_restore_terminal(self):
        self.check_overlapping_console_reads(bios=True)

    def test_redirected_bconin_read_does_not_lock_out_other_input(self):
        c = Program()
        # Worker redirects stdin to the empty pipe, announces readiness, then
        # blocks in Bconin until the root reads its own input and writes it.
        c.emit("3f39000011003f3c00003f3c00464e415c8f")
        c.emit("23fc0000000100001004")
        c.emit("3f3c00023f3c00024e4d588f")
        c.report()
        c.finish(37)
        p = Program()
        p.shrink()
        p.emit("4879000011003f3c01004e415c8f")  # Fpipe
        p.pexec(3)
        p.emit("2840")
        p.pexec(104, basepage=True)
        p.emit("2c004ab90000100467f8")
        # Give the announced worker a chance to enter its blocking read.
        p.emit("223c000186a0538166fc")  # span multiple CPU scheduling slices
        p.emit("3f3c00023f3c00024e4d588f")
        p.emit("23c00000110848790000110b2f3c000000013f39000011023f3c00404e414fef000c")
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        (self.directory / "CHILD.TOS").write_bytes(c.image())
        r = subprocess.run([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                           input=b"Z", capture_output=True, timeout=5)
        self.assert_words(r, [ord("Z"), 37])

    def check_overlapping_console_reads(self, bios):
        c = Program()
        c.emit("3f3c00023f3c00024e4d588f" if bios else "3f3c00074e41548f")
        c.report()
        c.finish(37)
        p = Program()
        p.shrink()
        for register in ("2c00", "2a00"):
            p.pexec(3)
            p.emit("28402f3c000100002f0c42673f3c004a4e414fef000c")
            p.pexec(104, basepage=True)
            p.emit(register)
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.emit("2c05")
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        (self.directory / "CHILD.TOS").write_bytes(c.image())
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        saved = termios.tcgetattr(slave)
        proc = subprocess.Popen([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                                stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 3
            while termios.tcgetattr(slave)[3] & termios.ICANON:
                self.assertIsNone(proc.poll())
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.01)
            time.sleep(0.05)  # let the second guest attempt its terminal session
            os.write(master, b"x")
            time.sleep(0.05)
            os.write(master, b"y")
            stdout, stderr = proc.communicate(timeout=5)
            self.assertEqual(proc.returncode, 23, stderr)
            self.assertCountEqual(struct.unpack(">4I", stdout), [ord("x"), ord("y"), 37, 37])
            restored = termios.tcgetattr(slave)
            # Darwin marks input for reprocessing when canonical mode is
            # restored. PENDIN is kernel-maintained queue state, not a raw-mode
            # setting; all other flags and control characters must match.
            pending = getattr(termios, "PENDIN", 0)
            restored[3] &= ~pending
            saved[3] &= ~pending
            self.assertEqual(restored, saved)
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.communicate()

    def test_nonblocking_wait_and_wait_any(self):
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(104, basepage=True)
        p.emit("2c00")
        p.wait(flags=1)
        p.report()
        p.emit("23fc0000000100001004")
        p.wait(any_child=True)
        p.emit("0280000000ff")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), child(wait_gate=True)), [0, 37])

    def test_bad_images_do_not_consume_guest_memory(self):
        header = lambda text: struct.pack(">H6IH", 0x601a, text, 0, 0, 0, 0, 0, 0)
        for image in (b"\x7fELF", header(8) + b"short", header(0x7fffffff),
                      struct.pack(">H6IH", 0x601a, 8, 0, 0, 16, 0, 0, 1) + bytes(8),
                      struct.pack(">H6IH", 0x601a, 8, 0, 0, 16, 0, 0, 1) + bytes(23),
                      header(8) + bytes(8) + struct.pack(">I", 10)):
            with self.subTest(image=image[:32]):
                p = Program()
                p.shrink()
                p.emit("2f3cffffffff3f3c00484e415c8f")
                p.report()
                p.pexec(3)
                p.report()
                p.emit("2f3cffffffff3f3c00484e415c8f")
                p.report()
                p.finish(23)
                p.label("child", b"CHILD.TOS\0")
                p.label("tail", bytes(128))
                r = self.run_pair(p.image(), image)
                self.assertEqual(r.returncode, 23, r.stderr)
                before, error, after = struct.unpack(">IiI", r.stdout)
                self.assertEqual(error, -66)
                self.assertEqual(before, after)

    def test_child_basepage_environment_and_dta(self):
        c = Program()
        c.emit("206f00042028002423c000001020")  # parent basepage
        c.emit("2028002c2040201023c000001018")  # copied environment bytes
        c.emit("206f00042028008023c00000101c")  # copied command tail
        c.emit("3f3c002f4e41548f23c000001010")  # child Fgetdta
        c.finish(37)
        p = Program()
        p.shrink()
        p.pexec(3, env="env")
        p.emit("2840")
        p.report()
        p.pexec(4, basepage=True)
        p.report()
        for address in (0x1010, 0x1018, 0x101c, 0x1020):
            p.emit("2039" + struct.pack(">I", address).hex())
            p.report()
        p.emit("200d")  # parent's basepage from A5
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", b"\x04 xyz" + bytes(123))
        p.label("env", b"TEST=child\0\0")
        r = self.run_pair(p.image(), c.image())
        self.assertEqual(r.returncode, 23, r.stderr)
        bp, status, dta, env, tail, caller, parent_bp = struct.unpack(">7I", r.stdout)
        self.assertEqual((status, dta, env, tail, caller),
                         (37, bp + 128, 0x54455354, 0x04207879, parent_bp))

    def test_repeated_go_free_reclaims_environment_and_image(self):
        p = Program()
        p.shrink()
        p.emit("2f3cffffffff3f3c00484e415c8f")
        p.report()
        for _ in range(20):
            p.pexec(3)
            p.emit("2840")
            p.pexec(6, basepage=True)
        p.emit("2f3cffffffff3f3c00484e415c8f")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        r = self.run_pair(p.image(), child())
        self.assertEqual(r.returncode, 23, r.stderr)
        before, after = struct.unpack(">II", r.stdout)
        self.assertEqual(before, after)

    def test_blocking_pipe_read_allows_child_thread_to_write(self):
        c = Program()
        c.emit("4879000011042f3c000000013f39000011023f3c00404e414fef000c")
        c.finish(37)
        p = Program()
        p.shrink()
        p.emit("4879000011003f3c01004e415c8f13fc005a00001104")
        p.pexec(3)
        p.emit("2840")
        p.pexec(104, basepage=True)
        p.emit("2c00")
        p.emit("4879000011052f3c000000013f39000011003f3c003f4e414fef000c")
        p.report()
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.emit("7000103900001105")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), c.image()), [1, 37, ord("Z")])

    def test_nested_async_child_keeps_terminated_parent_image_alive(self):
        c = Program()
        c.shrink()
        c.pexec(5)
        c.emit("2840")
        c.emit("297c")
        c.address("entry")
        c.emit("0008")
        # Leave room for the root to allocate after this worker terminates.
        c.emit("2f3c000100002f0c42673f3c004a4e414fef000c")
        c.pexec(104, basepage=True)
        c.finish(37)
        c.label("entry")
        c.emit("4ab90000100467f8203c76543210")
        c.report()
        c.finish(0)
        c.label("child", b"ignored\0")
        c.label("tail", bytes(128))
        p = Program()
        p.shrink()
        p.pexec(3)
        p.emit("2840")
        p.pexec(6, basepage=True)
        # If the worker image was prematurely freed, this allocation reuses
        # and overwrites code still needed by its asynchronous child.
        p.pexec(4, basepage=True)  # retired basepage must remain unavailable
        p.report()
        p.emit("2f3c000100003f3c00484e415c8f2040")
        p.emit("323c3fff429851c9fffc")  # clear 64 KiB
        p.emit("23fc0000000100001004")
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        self.assert_words(self.run_pair(p.image(), c.image()), [-36, 0x76543210])

    def test_load_without_wait_native_process(self):
        p = Program()
        p.shrink()
        p.pexec(100)
        p.emit("2c00")
        p.report()  # Python must see this before unblocking the child.
        p.wait()
        p.emit("0280000000ff")
        p.report()
        p.finish(23)
        p.label("child", b"CHILD.TOS\0")
        p.label("tail", bytes(128))
        (self.directory / "PARENT.TOS").write_bytes(p.image())
        (self.directory / "CHILD.TOS").write_bytes(child(read_input=True))
        proc = subprocess.Popen([str(PARATOS), "PARENT.TOS"], cwd=self.directory,
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        try:
            import select
            self.assertTrue(select.select([proc.stdout], [], [], 3)[0], "mode 100 waited")
            pid = struct.unpack(">I", proc.stdout.read(4))[0]
            self.assertGreater(pid, 0)
            stdout, stderr = proc.communicate(b"x", timeout=5)
            self.assertEqual(proc.returncode, 23, stderr)
            self.assertEqual(stdout, struct.pack(">I", 37))
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.communicate()


if __name__ == "__main__":
    unittest.main()
