# VDI marshalling

`vdi.c` translates the classic 68k VDI parameter block into the native pTOS
userspace libvdi ABI. It uses Musashi memory accessors and a host range/call
adapter; it contains no privileged display access or AES parameter decoding.

The guest parameter block contains five big-endian 32-bit pointers. Its control
array is twelve 16-bit words: raster pointers start at byte 14. The native
control block has a padding word and starts its pointer union at byte 16.
Guest PBs, control arrays and MFDBs need only two-byte alignment. Native
temporary structures have the native pointer alignment.

Supported operations match the existing pTOS userspace client:

- Virtual workstation open/close, polyline, text, rectangular bars and ellipses.
- Character height, line type/width/colour, text colour, fill attributes,
  writing mode, text-attribute queries and user-defined line patterns.
- Single-plane 16-by-16 user-defined fill patterns (`vsf_udpat`).
- Extended workstation inquiry, pixel queries, filled rectangles and clipping.
- Line, marker and fill attribute inquiries, cursor show/hide, mouse position
  and button queries, and keyboard modifier queries.
- MFDB raster copy, transformation and monochrome transparent copy, subject
  to the native client's existing format/operation restrictions.

Counts and output sizes come from each operation, not from the input values of
`contrl[2]` and `contrl[4]`. Polylines and text are bounded to 256 points/words.
All input and writable output ranges are checked before the native call.
Outputs are staged and committed only after success and valid returned counts.
Only the defined control outputs (counts and handle) are written back, preserving
other output buffers that overlap input or filler words. Unused classic subcodes
are normalized only in the native temporary; GDP and unsupported Bezier selectors
retain their distinct meaning. TRAP #2 uses D0's low word, as on m68k TOS.
Native errors, including ENOSYS, reach guest D0 unchanged. Invalid guest pointers
return EIMBA; malformed counts return EINVAL. Unsupported operations return ENOSYS.

Classic `vs_clip` and `v_show_c` read the first INTIN word even if the caller
reports zero input words. The adapter reads the actual flag and passes it to
native VDI. Disabling clipping can omit the rectangle.

MFDB fields are converted separately from their bitmap data. Each non-screen
bitmap is limited to 1 MiB. Planar words, packed RGB565 pixels and packed 32-bit
pixels are converted into native byte order in separate source/destination
snapshots, preserving overlapping guest buffers. Only the destination bitmap
and `fd_stand` for a successful transformation are written back. Descriptor
addresses and all other guest pointer fields retain their guest values.
Screen forms (`fd_addr == 0`) have no userspace bitmap. The screen form addresses the delegated CDIS surface. libvdi clips reads
and writes to that mapping. A blit cannot access another surface or scanout.

Font chains and VDI vector exchanges are unsupported. A 68k function pointer
must never be installed as a native callback, and a returned native callback
must never become guest executable code. These operations need a separate
emulated callback/chaining contract.

## Native pTOS integration

`host/ptos/vdi.c` tracks workstation handles by guest basepage, rejects use by
other internal guests, and closes a terminating guest's workstations even when
Pexec(4) retains its image. Failed closes retain a retired entry and are retried before subsequent calls
or emulator cleanup. The process address space owns native mappings.

Build ParaTOS with `PTOS_VDI_LIBRARY` pointing to the built `libvdi.so` and
`PTOS_SHARED_LIBC` pointing to its matching `libc.so`. `PTOS_KERNEL_DIR`
provides the SDK headers and ELF interpreter. Stage LD.SO, LIBC.SO, LIBCMPT.SO,
LIBVDI.SO and LIBFT2.SO in `GEMSYS/LIB/X32` or `GEMSYS/LIB/ARM` on the boot drive.
ParaTOS uses the same native adapter on both architectures. Builds without
`PTOS_VDI_LIBRARY` return ENOSYS for VDI workstation creation.

For graphics, the launcher must create a CDIS surface, explicitly delegate
its descriptor across exec, and pass the descriptor number to ParaTOS in
`PTOS_VDI_SURFACE`. Each guest workstation keeps an independent mapping
reference. The launcher retains responsibility for binding that surface to
its GUI scene. With no delegated surface, VDI workstation creation returns
ENOSYS and the emulator runs headless.

The POSIX executable retains its preliminary GEM trap handling. This marshaller
is ready for a future POSIX graphics adapter; none is supplied by this change.
AES bindings, the planned 68k AES image and AESPB dispatch are unchanged.

## Validation

The Linux contract test injects native calls and checks aligned native versus
two-byte aligned guest structures, word/long byte order, bounded arrays,
native errors, unchanged outputs on failure, malformed output counts, rejected
guest callback/font pointers, bitmap spans and internal guest ownership/cleanup.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
ctest --test-dir build -R '^ptos_contract$' --output-on-failure
```

The real-kernel test runs ordinary 68k TRAP #2 callers on both ARM and x32.
The launcher delegates a CDIS surface for the native libvdi run. The fixture
checks text and line drawing, inquiries, planar copies, MFDB transformation,
invalid pointers and cleanup of 64 unclosed guest workstations. A separate
headless build runs the no-VDI case. The ARM SVC ABI test continues to cover
GEMDOS and BIOS calls independently of the graphics path.

```sh
sh tests/ptos/build_kernel_test.sh x32 /path/to/pTOS
sh tests/ptos/build_kernel_test.sh arm /path/to/pTOS
```

Run architectures sequentially: these scripts change ignored kernel and pt/libc
configurations. The script enables CDIS and links the ABI-matched shared libvdi.
