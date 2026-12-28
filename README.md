# ParaTos

Userspace TOS and MiNT compatibility runtime for pt/OS, Linux and macOS.

This is an emulator that instead of emulating ST hardware, it translates system calls into native OS calls.

This should allow running clean MiNT and TOS command line tools that don't do
direct HW access or attempt to patch the OS trap vectors.

ParaTos uses the Mushashi m68000 emulator in order to emulate the CPU and is
originally inspired by Vincent Riviere's 68kemu, which allows running applications compiled for m68020 CPU on TOS machines featuring a different physical CPU.

The Linux, macOS and native ARM/x32 pt/OS builds emulate a 68881 alongside the
68020. The software FPU covers binary data transfers, arithmetic, conversions,
comparisons, conditional instructions and idle save/restore frames. Packed
decimal, transcendental instructions and enabled floating-point exception
delivery are outside this model.

# Building and running

ParaTos uses cmake to build the project. The following should work:

	mkdir build
	cd build
	cmake ..
	make

You should now be able to run the generated `para.tos` executable on simple Tos executables:

	./para.tos hello.tos

Currently, only a handful of trap #1 functions have been implemented, so you should get a lot of unimplemented function call errors.

# Source layout and testing

Linux and macOS share [host/posix](host/posix/README.md). It owns native
startup, executable discovery, memory mapping and protection, filesystem/path
translation, processes, signals, errno mapping and syscall adapters.

`gemdos/` retains guest ABI structures, trap decoding, PRG loading and
relocation, arguments, basepages, guest allocation, cookies and 8.3 names.
`memory.c`, `memory.i`, `byteorder.h` and `runtime.c` provide guest memory
access, endian conversion and CPU setup/diagnostics. These use standard C
and the CPU interface without POSIX headers. `mushashi/` contains the CPU.

The default build selects the POSIX backend and produces `build/para.tos`.
The pt/OS toolchain file selects the ARM, x32 or native m68k backend. All three
produce `para.tos`.

ParaTOS uses a 2,500-opcode interpreter slice by default. Configure with
`-DM68K_EMULATE_TIMING=ON` to use Musashi's cycle accounting and a
10,000-cycle slice. `-DM68K_THREADED_DISPATCH=ON` selects computed-goto dispatch
with GCC or Clang. It is independent of timing and defaults to `OFF`.
See [Musashi build options and measurements](docs/mushashi.md) for the slice
API and benchmark results. On native m68k, this interpreter runs during virtual
supervisor intervals. Ordinary PRG instructions execute directly in user mode.

Run all CTest checks, or one POSIX integration check:

```sh
ctest --test-dir build --output-on-failure
ctest --test-dir build -R '^posix_launch$' --output-on-failure
ctest --test-dir build -R '^mushashi_execution$' --output-on-failure
```

The POSIX tests cover guest byte order and basepage state. With Python 3
available at configuration time, generated 68000 PRGs also test startup,
arguments, environment, relocation and nested execution on Linux and macOS.
The pt/OS contract test runs on Linux. The compiled POSIX syscall suite needs
the m68k-atari-mintelf toolchain:

```sh
make -C test_programs -j4
test_programs/run_syscalls.sh --no-build
```

# pt/OS port

ARM and x32 use Musashi with the native pt/OS GEMDOS and graphics adapters.
Build commands and real-kernel tests are in [host/ptos/README.txt](host/ptos/README.txt).

# License

ParaTos is distributed under the GNU General Public License, except for Mushashi, which is licensed under
a MIT-like license.

The function definitions for the emulated system calls contain documentation comments extracted from
http://toshyp.atari.org/en/index.html, which is also licensed under the GNU GPL.

## Native m68k pt/OS

The former OrthoTOS backend runs classic PRG code on the m68k CPU inside its
process. Build the first-stage ELF with the pt/OS SDK and the matched m68k
pt/libc build and ELF interpreter from the kernel tree. Build the m68k
`obj/ldso/ld.so` target before configuring ParaTOS. An out-of-tree interpreter
can be selected with `-DPTOS_LDSO=/path/to/ld.so`. The kernel must provide the low-address
mapping changes in [pt/OS #1109](https://github.com/kelihlodversson/pt/OS/pull/1109).

```sh
cmake -S . -B build-m68k -DCMAKE_TOOLCHAIN_FILE=cmake/ptos-m68k.cmake \
    -DPTOS_KERNEL_DIR=/path/to/ptos \
    -DPTOS_LIBC_BUILD_DIR=/path/to/ptos/obj/pt-libc-build
cmake --build build-m68k --target paratos
tests/orthotos/boot.sh /path/to/ptos build-m68k/host/orthotos/para.tos \
    /path/to/ptos/obj/pt-libc-build/cmpt/m68k-unknown-ptos-prgelf/libcmpt.so \
    /path/to/ptos/obj/pt-libc-build/shared/m68k-unknown-ptos-prgelf/libc.so
```

The m68k backend defaults to the stack-based C ABI and links
`libc.so` and `libcmpt.so`. Set `-DORTHOTOS_FASTCALL=ON` to compile with register arguments.
That build links `libcf.so` and `libcmptf.so` with the SDK's matching fastcall
startup object. The pt/OS target builds and boots either pair
with `make ORTHOTOS_FASTCALL=OFF orthotos-boot-test` or
`make ORTHOTOS_FASTCALL=ON orthotos-boot-test`. Both work on either kernel ABI.
PRGs use the same WORD-aligned GEMDOS stack in all four combinations.

Install the ELF as `BIN/para.tos` and put `LD.SO` and its required
`LIBC.SO` and `LIBCMPT.SO` (fastcall builds use `LIBCF.SO` and `LIBCMPTF.SO`) in `GEMSYS/LIB/M68K`. Put this rule in
`PTOS.INI` on the boot drive.

```ini
[binfmt.tos68k]
magic=601a
interpreter=/BIN/para.tos
```

The interpreter reserves the page at 0x6000, places the basepage at 0x6f00
and enters TEXT at 0x7000 with the basepage at 4(SP) and A0 clear. Image
pages are private. It reads a final partial file page into zero-filled
memory and applies relocations. Complete TEXT pages are write-protected.
If TEXT ends on a page that also contains DATA or BSS, that page is
published with the native m68k `Mprot(PROT_M68K_TEXTDATA)` selector and
stays writable. The stack is separately writable.
Arguments use the original binfmt vectors when supplied. Loader errors after
ELF startup terminate the interpreter process with a diagnostic.

ParaTOS registers the GEMDOS fallback with `Psetunimpl` before entering
the guest. The retired directory traps reach this handler through the ordinary missing-call path. The handler runs in the calling PRG's address space and reads
arguments directly from its WORD-aligned user stack. It dispatches `Fsetdta`,
`Fgetdta`, `Fsfirst`, `Fsnext`, `Dopendir`, `Dreaddir`, `Dxreaddir`,
`Drewinddir`, `Dclosedir`, `Fpoll` and `Fselect` to the matching compatibility library. Each staged PRG supplies
its own basepage and search cursors. A raw `Pfork()` inherits each active
wildcard search at the parent's next entry, with an independent cursor.
Staged launches use `CLONE_COPY_ALL_HANDLES | CLONE_CLOSE_ON_EXEC` so the
kernel skips these close-on-exec cursors before allocating child cursors.
The parent can continue its search even after launching with a full system
file table. A raw shared-VM child uses its own
userspace runtime record for DTA selection and subsequent searches. Directory
results are written directly to the PRG’s buffers. An inaccessible destination
faults in the calling process, as it would in an ordinary library call.

When the kernel provides typed callbacks and libvdi is installed, ParaTOS
registers a process-owned callback stack before starting the PRG. VDI timer
and pointer vectors keep the classic register and packed-stack conventions.
An image replacement retires the old callback stack and registrations.

The native m68k backend also claims the Atari A0 instruction group when the matching
libvdi is installed. A000 returns PRG-local variables, font headers and
callable routines. A graphical launcher can grant an inherited CDIS surface
descriptor through `PTOS_VDI_SURFACE=<fd>`. The interpreter reads the
current environment at each launch and binds the descriptor before PRG entry.
The Line-A tables and delegated surface mapping follow the staged child.
The loader and VDI workstations use the enclosing ELF's shared allocation
scope. A001/A002 read and write RGB565 pixels and A003–A005 draw clipped
lines and fills there. Unbound drawing returns EACCDN. Scoped GEM desktop
integration, sprites and additional historical operations are still pending.

ParaTOS handles the following historical `Pexec` modes locally. Launch
and staging modes accept a null command tail or the full 128-byte GEMDOS
tail buffer, including bytes after the declared command length.

| Modes | Operation | Ownership and result |
| --- | --- | --- |
| 0, 100, 200 | Launch by path through native `Pexecve` using the ParaTOS option codec. | Wait for the exit word, return the child PID, or replace the current image. |
| 3 | Load and relocate a PRG. | The caller owns the returned basepage and environment. |
| 5, 7 | Allocate a TPA and environment. | Mode 7 records the supplied flags. A loader can fill the basepage and its TEXT. |
| 4, 104 | Start a distinct child sharing the address space. | The caller keeps both blocks and can free them after the child exits. Mode 4 waits and 104 returns the PID. |
| 6, 106 | Start a child with a private snapshot. | Successful publication consumes both source blocks. Mode 6 waits and 106 returns the PID. These modes require kernel private-clone support. |

The native boot test runs all ten modes from actual PRGs, including the
MiNTLib `tfork` entry convention, live-child reclamation checks, and
`Mshrink` after switching to a guest stack. It also checks the child entry
registers, a relocation across two pages, writable DATA on the last TEXT
page, and PID preservation on replacement. Companion CI runs the fixture
on standard and fastcall virt-m68k kernels.

Accessory entry and release-image qualification are tracked in [pt/OS #1104](https://github.com/kelihlodversson/pt/OS/issues/1104).

### Virtual supervisor mode

The pt/OS kernel must support the `PTOS_TRAP_VIRTUAL_SUPER` binding to run
`Super()` and `Supexec()` under Musashi on native m68k. Entering a virtual
supervisor interval transfers the saved integer registers, stack pointer,
condition codes and continuation PC into a 68020 CPU context. The same
application mappings remain visible. GEMDOS and BIOS calls are reissued
from the runtime's user stack, where the normal kernel permissions apply.
The native AES, VDI and Line-A adapters continue to use the PRG's original
buffers.

`Super(1)` reports the virtual mode. `Super(0)` enters on the current stack,
and `Super(old)` ends the interval and restores a native continuation.
`Supexec()` uses a virtual return gate, preserves the caller context, and
returns the callback's D0. Nested callbacks may use up to 16 return frames.
Native resume restores only the guest condition codes to the physical
CPU status register. The kernel retains physical supervisor privileges.

Exception vectors, the cookie jar and selected low-memory fields are
guest data. The virtual VBR persists across supervisor intervals for each
loaded PRG. Native and emulated Ssystem cookie queries use the same per-image
jar. The 200 Hz tick is read through the host's checked Ssystem call.
The idle IKBD model and the external FPU bus-error probe are supported.
68020 short bus-error frames support a handler that unwinds the frame or
changes the saved PC. Hardware restart cycles, additional MMIO devices,
FPU instructions and hardware interrupts are outside the current model.
Native signal handlers and host graphics callbacks run in user mode.
While Musashi owns its CPU context, native signal delivery is deferred.
The scope for a supervisor interval is reclaimed on normal return, process
termination or image replacement.

CI boots the same supervisor and missing-device regression on native m68k
and on emulated x32 and ARM. The native m68k matrix also exercises staged
PRG launches, GEMDOS, AES/VDI and Line-A on the standard and fastcall ABIs.
