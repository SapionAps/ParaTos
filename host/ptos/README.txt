pTOS backend (issue #7)
======================

Status
------
This is a native pTOS backend for ARM and x32. The optional shared libvdi
adapter on both platforms is documented in ../../vdi/README.md. Native builds
can also enable the classic guest AES image described below.
Architecture-specific syscall implementations live in host/ptos/arm/ and
host/ptos/x32/; loading, guest memory and process emulation are shared.

Requires pTOS #946's high-image/low-RAM support. Direct 68k execution and
the real-kernel tests also require pTOS #944's binfmt/shebang support,
merged as fc3148179494f1b507ed38ee4c328ad52624fecf:
https://github.com/kelihlodversson/pTOS/pull/949
The native backend is boot-tested on both ARM and x32.

For direct execution, place the native emulator at BIN/para.tos on the
boot drive and add this section to PTOS.INI in that drive's root:

  [binfmt.tos68k]
  magic=601A
  interpreter=/BIN\para.tos

The kernel reads PTOS.INI at boot. Both path separators are accepted;
the root-relative interpreter path uses the boot drive even when a caller
changes its working directory. Native ELF programs retain native dispatch.

In particular, linking high is insufficient: the native basepage,
environment and startup mappings must also leave guest RAM available.
There is deliberately no fallback to a low native image or relocated guest
RAM. main() refuses low relocation, and guest mapping uses FIXED_NOREPLACE.

Build
-----
Requires CMake >= 3.13, pt/libc, and GCC/binutils for the
selected target: x32-capable native GCC or arm-none-eabi-gcc for ARM.
Set PT_LIBC to an absolute path. The startup and archive must match the
target architecture.
The pt/libc build changes its ignored .config; do not build different
pt/libc architectures concurrently in one checkout. Library outputs stay
in separate directories below build/.

  PT_LIBC=/absolute/path/to/pt-libc
  mkdir -p build/ptos/pt-libc
  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/pt-libc" \
      CROSSPREFIX= ptos_x86_64_defconfig
  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/pt-libc" \
      CROSSPREFIX= ARCH_CFLAGS="-march=x86-64 -fno-pie -fno-stack-protector -fcf-protection=none -fno-unwind-tables -fno-asynchronous-unwind-tables" \
      -j4 dirs libs startups
  cmake -S . -B build/ptos/native \
      -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/ptos-x32.cmake" \
      -DPTOS_LIBCMINI_ROOT="$PT_LIBC" \
      -DPTOS_LIBCMINI_ARCHIVE="$PWD/build/ptos/pt-libc/libc.a" \
      -DPTOS_ELF_CRT0="$PWD/build/ptos/pt-libc/objs/elfcrt0.o" \
      -DCMAKE_BUILD_TYPE=Release
  cmake --build build/ptos/native -j4
  readelf -h -l build/ptos/native/host/ptos/para.tos

This builds an ELFCLASS32 / EM_X86_64 executable using the x32 ABI.
The explicit x86-64 instruction baseline is required even when the build
host compiler defaults to x86-64-v3: pTOS preserves x87/SSE, not AVX state.
The library must also disable host stack-protector/TLS instrumentation.
Use fresh build directories when changing compiler or ABI flags.

For ARM, use a separate pt/libc build and the ARM toolchain file:

  mkdir -p build/ptos/arm-pt-libc
  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/arm-pt-libc" \
      ptos_arm_defconfig
  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/arm-pt-libc" \
      -j4 dirs libs startups
  cmake -S . -B build/ptos/arm-native \
      -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/ptos-arm.cmake" \
      -DPTOS_LIBCMINI_ROOT="$PT_LIBC" \
      -DPTOS_LIBCMINI_ARCHIVE="$PWD/build/ptos/arm-pt-libc/libc.a" \
      -DPTOS_ELF_CRT0="$PWD/build/ptos/arm-pt-libc/objs/elfcrt0.o" \
      -DCMAKE_BUILD_TYPE=Release
  cmake --build build/ptos/arm-native -j4
  arm-none-eabi-readelf -h -l build/ptos/arm-native/host/ptos/para.tos

The ARM result is ELFCLASS32 / EM_ARM, EABI5, VFP hard-float, compiled for
ARMv6 in ARM mode (Pi 1 and newer ARM targets). It uses word relocations
rather than MOVW/MOVT relocation pairs. The GEMDOS bridge passes the function
in r0 and up to six arguments in r1-r6 through SVC #1.

Both executables have PT_LOAD segments starting at 0x41000000, above 1 GiB.
Relocations are retained for the native pTOS ELF loader; this does not
authorize relocating the native program into guest RAM.

Invoke it on pTOS as:

  para.tos program.prg [arguments...]

Boot-configured binfmt/shebang dispatch is a separate feature:
https://github.com/kelihlodversson/pTOS/issues/944

Classic GEM applications
------------------------
Set PARATOS_GUEST_AES=ON with the pTOS shared VDI build options
(PTOS_KERNEL_DIR, PTOS_VDI_LIBRARY and PTOS_SHARED_LIBC). Build the
matching ARM or x32 kernel with CONF_WITH_LIBAES and CONF_WITH_CDIS_SURFACES.
Use the pTOS m68k SDK or m68k-atari-mintelf-gcc on PATH, or set
PARATOS_M68K_CC explicitly. Use a fresh build directory when switching
guest compilers.
The ParaTOS native CI pins the tested pTOS revision in the build workflow.
Enable the binfmt rule above to start an ordinary 601A GEM PRG from pTOS.

Guest Mxalloc() accepts the MiNT global selector and ignores reserved bit
3. The allocation belongs to the guest arena and is accessible to tasks
sharing that arena. Preferred TT-RAM requests fall back to ordinary guest
RAM.

The build makes host/ptos/guest-aes/libaes.img in the CMake build directory.
ParaTOS embeds it in para.tos, so all runtime files follow the ordinary
native VDI installation. A standalone libaes.img on the boot disk is
unnecessary. The guest uses the classic stack-based m68000 ABI. TRAP #2
selector 200 saves the guest A7 and continuation in the emulator, then runs
the linker-recorded entry on a dedicated stack. The image returns through an
internal trap that restores A7 and the continuation. Each live invocation,
including nested AES from USERDEF, has its own stack across task switches.
A USERDEF callback may temporarily use an application stack and must restore
its AES stack before returning. MiNT Psigreturn handles signal frames only.
The AESPB, objects, resource relocation and callbacks
all execute on the emulated CPU. Selector 115 still uses the shared VDI
marshaller and can open a workstation on the current application's
native CDIS redraw context.

With the image enabled, membot is 0x00020100 and memtop is
0x00e00000. The image is placed at memtop, with a separate read-only
TEXT/RODATA mapping and writable space for DATA/BSS and the stack pool. Its
mappings are non-executable on the native CPU. AES stacks are outside the
guest heap. The top 64 KiB below memtop is reserved for allocations from
the embedded AES image when the ordinary guest heap is exhausted. The emulator checks their bounds, keeps them in place while
switching tasks and releases them on return or image teardown. It saves
writable image data by guest basepage on task switches and frees transient
VDI and CUIS resources when a guest leaves. Nested staged launches running as
separate native PROCESSes receive independent CUIS endpoints. A legacy
in-place overlay shares the native PROCESS and cannot open a second
GUI endpoint while the parent's default endpoint is active. Private CDIS
backing descriptors are closed on fork and exec. CUIS converts marked AES
messages to big-endian words when queuing them for a classic endpoint.
Application byte streams retain their contents across short reads.

Run the classic AES boot fixture against a configured native build with:

  ctest --test-dir build/ptos/native -R '^ptos_kernel_aes_image$' --output-on-failure

The test covers the guest allocation ceiling, RSC and TEDINFO relocation,
preservation of live data below A7, an embedded USERDEF callback with nested
AES and VDI traps, a concurrent guest AES call on Pclone-enabled builds,
timers, workstation drawing, partial appl_read, shell and window settings storage,
a staged child with a separate endpoint, and a native Pexecve launch
initiated by shel_write with a classic environment.
Headless and POSIX builds can omit the image.

Guest memory and privileges
---------------------------
  00000000..0000ffff  private emulated low-memory shadow, not host address 0
  00010000..00ffffff  private identity-mapped guest RAM with no native execution
                      (with libaes.img, guest RAM stops at 0x00e00000)
  41000000 upward    native emulator image (native heap/stack follow host ABI)

The first 64 KiB of mapped guest RAM (00010000..0001ffff) is reserved for
the emulated supervisor stack, so Supexec callbacks can pass stack buffers
to native file and console calls. Address 00020000 holds a synthetic
launcher basepage for the first guest, with an empty environment and no parent
of its own. Later guest launches use the calling guest's basepage. The guest
heap starts at 00020100, also reported by membot.

Calamus LE 2015 on virt-arm
--------------------------

Use the embedded AES image built from a current pTOS checkout. Set
PARATOS_CALAMUS_IOREC=ON at CMake configure time to expose an empty IKBD
Iorec(1) ring in guest low memory. This dummy ring does not deliver input.
PARATOS_TRACE_VDI=ON logs guest VDI calls and return values.

The temporary packed 32-bit VDI readback fallback supplies white pixels
when libvdi reports EACCDN for a screen-to-bitmap copy.

The diagnostic run also used a local pTOS libaes workaround. In the
OBJC_DRAW dispatch case in lib/aes/aespb.c, it called
mt_form_dial(FMD_START,0,0,0,0,in[2],in[3],in[4],in[5],g)
before drawing ROOT when aes_app_context(g)->windows.redraw_scopes was zero.
This made the startup dialogs visible. It is an experiment against the
pTOS checkout and requires rebuilding the embedded AES image.

The new document rendered into its backing, but scanout stayed stale while
Calamus held the display lock without a CUIS overlay. A temporary compositor
bypass revealed the page and the fatal dialog. The 68020 trace showed vector
4 at guest PC 0x00075290, where execution encountered 0x00ff just after a
BSR. The compositor bypass was reverted. pTOS issue #1150 tracks exposed
window drawing separately.

No TT-RAM or Atari hardware/MMIO mapping is supplied. Unavailable guest
ranges fault rather than falling through into native image/heap/stack
memory. A fatal guest fault ends the emulation run with status 255.

Live scalar low-memory fields use native Ssystem() on every read, including
byte/word reads within a wider field and reads crossing field boundaries.
Native Ssystem read-mode support is checked during initialization. The known
32-bit counters preserve every bit pattern, including values that coincide
with negative error codes at wraparound; narrow read errors remain errors.
Guest memory limits, vectors and the cookie jar are guest-local. Native
kernel pointers and native CPU cookies are not exposed. Exact-width writes
to live fields use Ssystem and honor its access checks; partial live writes
are refused. The guest S_GET*VAL/S_SET*VAL calls use the same memory layer.
S_OSFEATURES describes the flat guest, without advertising native MMU/ELF
services. Sysconf physical-page totals describe guest RAM; guest free-page
accounting is unavailable (ENOSYS), rather than reporting host free pages.
S_GETCOOKIE supports tag lookup, jar capacity and one-based tag enumeration.

Super(), Supexec() and the Setexc() cookie/vector convention operate only
on guest CPU/memory state. Supexec uses a guest return gate to restore the
calling mode and stack. No native supervisor call executes guest code.

Implemented initial call surface
--------------------------------
Console GEMDOS/BIOS operations; ordinary file open/create/read/write/seek,
close/delete/rename, attributes and date/time (with endian conversion);
directory get/set/create/delete; guest Malloc/Mfree/Mshrink and ST-RAM
Mxalloc; guest basepages, PRG loading/relocation, Sysconf and selected Ssystem calls.
BIOS device calls use native BIOS traps and bypass GEMDOS stream redirection.
CLI filesystem forwarding also covers Fsfirst/Fsnext, Dfree, Dgetcwd,
Dpathconf, Dlock, Dchroot, links/readlink, chmod/chown, Fxattr, Sync and Fsync.
Additional process calls forward effective/audit IDs, audit-ID setting,
priority queries/updates, nice/umask and Prusage.

Native output structures are marshalled into the 68k ABI: the 48-byte
native DTA becomes a 44-byte guest DTA, the 56-byte native XATTR becomes
52 bytes, and disk information/resource usage use big-endian 32-bit values.
On ARM and x32, ParaTOS implements guest Fsfirst/Fsnext with pt/libc's
DOS search cursor. It opens a native directory in short-name mode and
reads the DOS attributes, timestamp and size with each matching alias.
Fsfirst stores an opaque search reference in the guest DTA's reserved bytes.
Fsnext through a byte-for-byte copy advances the same cursor and writes only
the selected DTA. A new Fsfirst on the copy starts an independent search.
Replacing the originating search, reaching EOF or terminating the guest
retires the reference for every copy. A stale copy returns ENMFIL. Each
guest has its own search registry. A failed search leaves the DTA untouched.
The native PROCESS reclaims its handles when it exits.

The ARM and x32 backends translate the five guest MiNT directory calls through
pt/libc’s cmpt functions. These enumerate native directory descriptors with Dreadents.
Mode 0 supplies the native filesystem name and a four-byte big-endian guest
index. Mode 1 supplies the short alias. Dxreaddir converts the XATTR fields
and metadata status to the guest layout. An overlay owns its own handles.

Dopendir, Dreaddir, Dxreaddir, Drewinddir, Dclosedir and classic Fsfirst/Fsnext
require Dreadents, managed process descriptors and FO_CLOFORK support in Fopen.
ParaTOS passes FO_CLOFORK when opening its private cursors, so the descriptor
is close-on-fork from the moment it becomes visible. Fcntl can set FD_CLOFORK
on an already-open descriptor. Opening the cursor atomically lets a staged
child start even when the parent has filled the system file table. An older
kernel can launch ParaTOS and return an error when the guest opens a cursor.
For a matching kernel and SDK, use the pTOS revision in the native kernel job
of ../../.github/workflows/build.yml and its lib/pt-libc submodule.

Forwarding does not require a kernel implementation of the syscall. Native
errors, including ENOSYS, return unchanged in guest D0. Signed non-positive
Dgetcwd/Freadlink lengths use a native scratch buffer and still reach the kernel,
so native ERANGE/ENOSYS is preserved. Converted output is
committed only on success. Unknown structure/command ABIs still need explicit
adapters. Stat64 and networking remain follow-ups.
Full MiNT libc startup is not yet supported.

Fpipe writes two guest-order WORD handles. Fpoll and Fpoll_time64 translate the
guest descriptors and event masks into native records while the guest CPU is
parked. Fpoll_time64 also supports the pTOS binding-token form. Pkill uses the
kernel's PROCESS IDs. Signal masks and waits use native pTOS syscalls while
Psignal and Psigaction register a native notification routine for caught
signals. It queues the signal for the receiving PID. ParaTOS enters the 68k
handler at a CPU slice or deferred trap boundary and Psigreturn restores its
emulator-owned frame. The native kernel needs XFS for Fpipe and its supported
signal and poll configurations. Legacy in-place overlays return ENOSYS for
the signal calls.

Guest Pexec(0/100/200) decodes the classic command tail or explicit
marker-127 ARGV block into owned argv and envp vectors for native Pexecve.
ParaTOS reads the target's magic. For a PRG it starts its own native ELF
image through Pexecve, using the executable pathname resolved at startup.
It supplies options for the guest pathname, all 128 tail bytes, and any
explicit raw environment, followed by `--`, the guest argv[0], and the
remaining guest arguments.

  paratos --guest-prg PATH --guest-tail BASE64 [ENV_OPTION BASE64] -- ARG0 [ARGS...]

`--guest-env` carries the original double-NUL environment block.
`--guest-argv-env` carries the prefix through the ARGV marker, followed by
one NUL-terminated record per argument. An empty record reuses the argument
after `--` so large argument lists fit within Pexecve's vector budget.
The shared decoder also accepts consecutive options of the same environment
type and concatenates their Base64-decoded chunks. POSIX uses this form for
large environments within its host argument budget.
An inherited environment supplies its ordinary variables through envp.
ARGV from the previous launch is discarded.

If the launch options and forwarded vectors would exceed Pexecve's
1,024-entry or 65,536-byte limits, ParaTOS uses `--guest-env` with the full
guest environment and leaves the suffix after `--` empty. For an inherited
environment, ParaTOS builds a fresh ARGV block before encoding it. This
allows a PRG with 1,024 guest arguments to use the same native syscall.

Native ELF and other formats go through Pexecve with their original vectors,
including kernel shebang handling. When a native caller uses binfmt to start
a PRG through ParaTOS, the interpreter reads the original argv[0] from the
kernel's launch-vector snapshot. A synthesized
tail can use the classic count when argv[0] is empty and its operands fit
losslessly. A supplied name or an operand that needs extended encoding
uses marker 127 so strict PRG runtimes recognize ARGV. Shebang chains use
the interpreter's own argument list. A guest cannot replace the
shared native process while it has outstanding cloned guests, from
within a cloned guest, or from an in-place overlay.

Guest Pexec(3) loads a 68k PRG into guest RAM and Pexec(5/7) creates a
guest basepage. Modes 4/6 start it and return the child's exit code.
Modes 104/106 start it and return a guest PID for Pwait, Pwait3 or Pwaitpid.
Modes 6/106 transfer ownership of the basepage and environment. All four
start modes share guest RAM, as in the POSIX backend. Native load-only
images from guest code remain unsupported.

The four start modes need the pTOS scheduling epic and its descriptor-only
Pclone flag (pTOS #1040, PR #1045). ParaTOS requests CLONE_VM,
CLONE_COPY_ALL_HANDLES and CLONE_COPY_CWD. Pclone writes the guest's native
PROCESS ID to child_pid. Pgetpid, Pgetppid and Pwaitpid use the kernel's IDs
and relationships, including Pexec(100) children. The synchronous GO modes
return the full Pterm word. Native Pexecve(0) supplies a managed child.
Kernels without Pclone retain the legacy in-place modes 4/6.

Each cloned PROCESS inherits descriptor numbers and shares the underlying
open-file positions. Later close, duplicate and rebind operations affect
that PROCESS. pTOS owns their cleanup at native exit. ParaTOS serializes
Musashi and the shared guest allocator across CPU slices and releases the
CPU lock while blocking in Pwaitpid. Shared guest allocations and the native
startup stack remain valid through orphan and parent-first exit. The initial
emulator process drains its surviving guests before releasing shared RAM.

PE_LOAD/PE_BASEPAGE capture the child's standard streams and directories at
creation time. The newly cloned PROCESS installs that context once. Freeing
an unstarted image, abandoning it at parent termination, or failing a load
releases its saved references. Staged search cursors are not inherited.
Arguments use the basepage command tail and the ARGV extension for empty or
long arguments.

With Pclone, PROCESS-local files and native scheduling enabled, CTest adds
`ptos_kernel_pclone`. Run it against a kernel with #1040 to exercise the four
start modes, native PIDs and waits, inherited files and independent search
continuation through a real 68k guest.

Validation
----------
The real-kernel tests build native Paratos and a native test launcher, plus
ordinary 68k PRGs compiled against pt/libc. They boot pTOS under QEMU,
using a real FAT disk image and boot-drive PTOS.INI, and run 48 top-level
launches per architecture:

- Direct 68k execution and split Pexec 3->4/6 through binfmt, repeated with image/basepage/
  environment cleanup and high native load addresses checked.
- Dfree, interleaved searches with distinct DTAs, nested-overlay search isolation
  under native cursor-table pressure,
  classic DTA field offsets and byte order, and native/guest status comparison
  for Fxattr, Dpathconf and Ssync, including host ENOSYS.
- ARM and x32 VDI array and MFDB translation, drawing, justified text, inquiries, font and
  drawing attributes, raster byte order and workstation cleanup after retained
  and transferred overlays. Classic font load/unload calls may omit the font
  selector, which ParaTOS supplies as zero when calling native VDI.
- Quoted/empty arguments, environment, console and file I/O, status 37.
- Guest Super/Supexec, live Ssystem-backed low memory, guest CPU cookies,
  denied writes and unsupported calls. All native execution stays in userspace.
- Repeated 68k overlays, including a child Supexec inside a parent's
  active supervisor callback; retained/transferred image ownership,
  file cleanup, inherited handles, stream and directory restoration.
- BIOS output remains on the console while GEMDOS stdout is redirected.
- Native Pexecve with inherited handles, working directory and environment,
  including same-PID mode 200 on a kernel with replacement enabled.
- Guest-to-guest Pexec(0/100) through the running ParaTOS executable, with
  short tails overriding inherited ARGV and byte-exact classic/extended
  tails, explicit environments and caller-chosen argv[0]. Guests also verify
  same-PID PRG replacement on kernels with Pexecve mode 200 enabled.
- Shebang scripts with a 68k interpreter (shebang followed by binfmt), an
  optional argument containing spaces/quotes, empty arguments, CRLF and
  propagated status 42, launched from native and guest callers.
- Explicit CLI launch and nested PRG execution through a renamed ParaTOS
  executable while the registered binfmt target is unavailable.
- Invalid guest access to the native image and a partial live low-memory
  write terminate emulation with status 255; later launches still succeed.

Install the native/CMake/Python tools, kconfiglib, a m68k-atari-mintelf
toolchain, mtools, dosfstools and QEMU. ARM also needs arm-none-eabi-gcc;
x32 needs an x32-capable GCC and OVMF. Use a pTOS checkout with its submodules
and install its native SDK for the kernel, native pt/libc and shared runtime.
Set PTOS_GUEST_SOURCE to a separate pTOS last-non-mmu checkout with its
submodules to build the classic Atari PRG disk. The script uses the same
m68k compiler for the PRG fixtures and the AES image. Set PTOS_USE_SDK=1
to select the SDK compilers for ParaTOS and the guest fixtures too.
From the Paratos checkout:

  sh tests/ptos/build_kernel_test.sh arm /absolute/path/to/pTOS
  sh tests/ptos/build_kernel_test.sh x32 /absolute/path/to/pTOS

The kernel must include native Pexecve and ELF vector startup from pTOS #1065.
The kernel pins pt/libc for both the native CRT and the guest fixtures.
Set PTOS_NATIVE_LIBCMINI_ROOT to override the source checkout for local testing.
The guest fixture exercises the m68k Pexecve fallback through emulated Pexec.

These commands select and build the kernel configuration, build guest and
native pt/libc archives in separate output directories, and run CTest.
They change the kernel and pt/libc ignored configurations: run architectures
sequentially and finish testing one before selecting the next kernel.
OVMF_DIR and QEMU_DATA_DIR override firmware locations when needed.

They also build pTOS's actual m68k test-hd.img with a CLI selection of its
unmodified regression sources: cookie_values, fseek_rewind,
open_unlink, process_calls and sysconf. Full crt0.o produces a TOS PRG instead of a native m68k ELF. The
additional ptos_m68k_disk test boots a copy of that image: RUNTESTS.TOS stays
in place, preserved byte for byte, and a native wrapper replaces EMUCON.TOS.
It launches RUNTESTS.TOS directly through native Pexecve and the boot-configured
binfmt handler. The other disk files remain
in place. CTest requires both a successful upstream test summary and exit
status 0 from the guest; failures are not filtered into a passing result.
GUI/VDI, hardware, native-MMU and unimplemented MiNT ABI suites are outside
this initial CLI selection. To try another m68k PRG test disk, configure
PTOS_M68K_TEST_DISK with its path and run:

  ctest --test-dir build/ptos/arm-native -R '^ptos_m68k_disk$' --output-on-failure

The input image is never modified. serial.log, disk.log, kernel.json and the
adapted disk.img remain in host/ptos/m68k-disk-test for inspection.

To use an already built kernel instead, configure the native Paratos build
with PTOS_KERNEL_DIR and PTOS_GUEST_LIBCMINI_DIR (a m68k pt/libc directory
containing libc.a and objs/crt0.o). The native boot drivers use
PTOS_ELF_CRT0 and require a kernel with vector-based AUTO startup.
Then build and run just the boot test:

  cmake --build build/ptos/arm-native -j4
  ctest --test-dir build/ptos/arm-native -R '^ptos_kernel$' --output-on-failure

The prepared kernel needs Mmap, the ELF loader, binfmt and an external CLI. ARM uses
virt-arm-aspace; x32 uses pc-x86_64 with Mmap enabled. The build script
disables the x32 kernel's own boot self-test to keep this test independent
of its fixtures. An already built default x32 kernel additionally needs
`make CROSS_COMPILE= x32test x32-vdi-import-test` and its test files.
Logs, the tested kernel revision and the disk image remain in the native
build's host/ptos/kernel-test directory. For separate kernel artifact
directories, preserve the image, obj/autoconf.h, tools/mkhdisk.sh and an
optional SOURCE_REVISION file, so changing the source checkout's active
configuration does not invalidate an earlier architecture's test setup.

GitHub Actions runs Linux/macOS POSIX builds and ARM/x32 real-kernel
tests against the pinned merged kernel. The pTOS job also runs the ARM
bridge test. Use an MMU build of pTOS #1040 for `ptos_kernel_pclone`.

On Linux, the regular CMake build adds a separate Musashi instance using
the pTOS memory callbacks and an injected native-call backend. This maps
real private RAM at the guest virtual addresses but never issues pTOS
syscalls on Linux. It is not an end-to-end pTOS boot test.

  cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
  cmake --build build -j4
  ctest --test-dir build --output-on-failure
  ctest --test-dir build -R '^ptos_contract$' --output-on-failure

The contract test executes real 68k instructions for Supexec and overlays,
checks low-memory byte order/live updates, identity pointers, host launch
delegation, guest/native address separation, ownership and malformed PRG
cleanup. It also checks 100 nested overlay file-lifetime cycles against real
host descriptors. Filesystem contract cases check unaligned guest outputs,
DTA/XATTR/disk/usage byte order, DTA and guest ownership, bounded native cursor
slots, retained-image termination, restoration retries, bounded allocations across
256 completed/failed searches on distinct DTAs, signed sizes, exact errors,
and unchanged converted output on error. Fixtures are generated at runtime; no cross compiler is required.
Unstarted-image tests also verify descriptor counts through 100 load/free
cycles, snapshot/load failures, failed-start retry and allocator cleanup.
Assertions stay enabled in Release builds too. This test currently uses
Linux MAP_FIXED_NOREPLACE and is not enabled on macOS.

ARM native syscall transport is additionally tested under QEMU. With
qemu-system-arm available during configuration and BUILD_TESTING enabled
(the default), the ARM build registers:

  ctest --test-dir build/ptos/arm-native --output-on-failure
  ctest --test-dir build/ptos/arm-native -R '^ptos_arm_abi$' --output-on-failure

This links the actual ARM syscall bridge and runs it in USR mode on QEMU's
virt/Cortex-A7. A minimal SVC monitor checks argument registers (including
Mmap's fifth/sixth arguments), negative returns and register clobber handling.
It does not simulate the pTOS loader, memory services or a complete kernel
boot; the separate ptos_kernel test covers the real kernel boundary.

Optional compiled 68k CLI integration (m68k-atari-mintelf toolchain required):

  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/guest-pt-libc" \
      mintelf_defconfig
  make -C "$PT_LIBC" BUILDDIR="$PWD/build/ptos/guest-pt-libc" \
      ONLY_68K=y -j4 dirs libs startups
  m68k-atari-mintelf-gcc -std=c11 -m68000 -Os -nostdlib \
      -I"$PT_LIBC/include" build/ptos/guest-pt-libc/objs/crt0.o \
      tests/ptos/cli.c build/ptos/guest-pt-libc/libc.a -lgcc \
      -o build/ptos/cli.tos
  (cd build/tests/ptos && ./ptos_contract ../../ptos/cli.tos)

This verifies spaced/empty arguments, environment, file I/O, console output
and status 37 through the pTOS backend. The kernel boundary is injected.
Run the existing POSIX regression suite separately:

  make -C test_programs -j4
  test_programs/run_syscalls.sh --no-build

Native OrthoTOS GEM graphics

Before entering the first native m68k PRG, OrthoTOS checks the boot
volume's GEMSYS/LIB/M68K directory for libvdi.so (libvdif.so for a fastcall
interpreter). It uses the running LD.SO to open the graphics library and
resolve vdi and vdi_linea once per enclosing ELF process. The loaded
code and its workstation registry live in the enclosing address space.
A missing installation leaves text programs runnable.

Each staged launch installs the PROCESS TRAP #2 handler. D0=115 selects VDI
and D1 points to the original GEM parameter block. The adapter checks array
ranges, including the bitmap MFDB and its writable storage, then calls the
library using its native C ABI. A successful VDI call returns zero in D0.
Other integer registers and CCR are preserved across the adapter. D0=200
uses the legacy AES parameter block in D1. The per-image handler calls
aes_prg() in libaes.so (libaesf.so for fastcall) with the parameter block
and that PRG's command, tail, environment and entry role. The library
checks the arrays and executes the AES operation in the caller's address
space. A staged PRG supplies its own startup data even when it shares its
parent's address space. Unsupported
selectors and calls without the corresponding graphics library return -1.
A redirected accessory retains the ELF launch role and receives its classic
basepage in A0. Ordinary PRGs receive the basepage at 4(SP) with A0 cleared.
ParaTOS emulated guest traps use their own guest-memory interface. ARM and
x32 builds with native VDI expose a per-image Line-A table and 68k entry
stubs. The bridge handles initialization, pixel reads and writes, solid lines with
standard endpoints, solid spans and rectangles, mouse visibility, and raster copies. The
font table is empty, and unsupported Line-A operations return ENOSYS.
A target geometry outside the classic table fields returns ERANGE.
Drawing with reversed Line-A clip bounds leaves the target untouched.

The OrthoTOS CI matrix boots the staged PRG fixture both with and without
the graphics installation, against standard and fastcall interpreters.

FreeMiNT socket calls 0x160 through 0x16e are available to emulated m68k
programs on a pTOS kernel with local sockets. ParaTOS converts WORD
descriptors and address families, LONG lengths and option values, and
the pointers, lengths and opt-in rights array in the FreeMiNT message
header. Payload bytes are passed unchanged. Native m68k programs under
OrthoTOS use the same trap numbers and structures directly in GEMDOS.
