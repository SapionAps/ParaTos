# Musashi build options

These CMake options apply to the POSIX and pTOS interpreters. On native m68k
pTOS they select how Musashi runs virtual supervisor code. Ordinary legacy
instructions run directly on the CPU in user mode.

| Option | Default | Effect |
| --- | --- | --- |
| `M68K_EMULATE_TIMING` | `OFF` | Budget in instructions. `ON` enables the original per-CPU cycle tables and dynamic timing adjustments. |
| `M68K_THREADED_DISPATCH` | `OFF` | Dispatch by an indirect function call. `ON` enables computed goto with a compiler that supports labels as values. |

Both modes generate their opcode handlers and use the same decoder from
`mushashi/m68k_in.c`. In a threaded build, the generated handlers are blocks
inside the execution function. Each has a local dispatch epilogue, and early
returns go through that epilogue. CMake reports a configuration error if
threaded dispatch is requested with an unsupported compiler. Timing and
dispatch can be selected independently.

## Slice budget

`m68k_execute(budget)` returns the consumed budget. With timing enabled the
argument and result are clock cycles. An opcode can overrun a timed slice,
and a stopped CPU still consumes simulated time. With timing disabled the
units are dispatched opcodes, including opcodes that take a synchronous
exception. An interrupt or a fetch fault alone consumes no instruction
budget. A stopped or halted CPU with no dispatched opcode returns zero in
an untimed build. Nonpositive budgets dispatch no opcodes.

`m68k_cycles_run()`, `m68k_cycles_remaining()` and
`m68k_modify_timeslice(delta)` use the same units as `m68k_execute()`. A
negative remaining count can report a timed overrun. `m68k_end_timeslice()`
lets the current opcode finish, makes the remaining budget report zero and
ignores further adjustments until the next slice. The returned consumption
includes the current opcode. When called by an instruction hook before the
fetch, it ends the slice before dispatching that opcode.

Both backends use 2,500 opcodes or 10,000 emulated cycles per slice. The host
retains its slice boundaries for signal delivery, deferred traps, AES
callbacks and guest context switching.

## Regression tests

Run the CTest suite for each combination of `ON` and `OFF`:

```sh
for timing in ON OFF; do
  for threaded in ON OFF; do
    build="build/musashi-$timing-$threaded"
    cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release \
      -DM68K_EMULATE_TIMING="$timing" -DM68K_THREADED_DISPATCH="$threaded"
    cmake --build "$build" -j
    ctest --test-dir "$build" --output-on-failure
  done
done
```

Add the same options to the pTOS cross-build command in
[host/ptos/README.txt](../host/ptos/README.txt) to run the real-kernel suite
on x32 and ARM. The POSIX `mushashi_execution` test checks guest registers,
memory, 68020 indexed addressing and exception frames. It also checks
68000 timing against the original core. The trace, instruction hook and
address-error paths can be exercised with a separate Debug build using
`-DCMAKE_C_FLAGS='-DM68K_EMULATE_TRACE=1 -DM68K_INSTRUCTION_HOOK=1 -DM68K_EMULATE_ADDRESS_ERROR=1'`.
Build the `mushashi_execution` target and run
`ctest --test-dir <build> -R '^mushashi_execution$' --output-on-failure`.

## Native pTOS binary size

The measurements below are from the dispatch change at `4c4be2c`, before
the 68020 indexed-address fix. Native pTOS release builds used SDK GCC
16.2.0. The baseline is ParaTOS `4f92dbb`. Sizes are bytes. The file size
includes symbol and ELF metadata.

| Platform | Dispatch | Timing | File | .text | .bss |
| --- | --- | --- | ---: | ---: | ---: |
| x32 | Baseline | Cycles | 625,220 | 487,673 | 663,520 |
| x32 | Calls | Cycles | 625,256 | 487,625 | 663,520 |
| x32 | Calls | Instructions | 604,168 | 477,013 | 466,848 |
| x32 | Threaded | Cycles | 593,812 | 516,436 | 663,520 |
| x32 | Threaded | Instructions | 527,632 | 459,705 | 466,848 |
| virt-arm | Baseline | Cycles | 675,260 | 466,684 | 663,296 |
| virt-arm | Calls | Cycles | 675,292 | 466,684 | 663,300 |
| virt-arm | Calls | Instructions | 650,244 | 450,504 | 466,644 |
| virt-arm | Threaded | Cycles | 596,688 | 508,828 | 663,300 |
| virt-arm | Threaded | Instructions | 539,352 | 460,556 | 466,644 |

The untimed binaries omit the 192 KiB per-CPU opcode cycle table and the
exception and indexed effective-address timing tables. Disassembly of the
portable loop shows an indirect call to the handler for each opcode.
GCC's threaded execution function has 1,965 indirect jumps on x32 and
1,963 on ARM, including any other indirect jumps generated for the handler
bodies. Clang 19 on x86-64 merged most of the handler dispatch sites into
five indirect jumps. Both threaded builds dispatch by jumps. These are
static disassembly counts.

## Linux x86-64 instruction loop

For a CPU-only comparison, ParaTOS ran as a Linux x86-64 process and a
68020 guest repeated six instructions five million times. The loop increments a
register, stores and reloads it, rotates the loaded value, decrements a
counter and branches. The harness checked the stored value and exit counter.
These are median millions of dispatched opcodes per second across six runs
after one warm-up. The emulator was pinned to one CPU.

| Dispatch | Timing | GCC 14 | Clang 19 |
| --- | --- | ---: | ---: |
| Baseline | Cycles | 210.0 | 213.7 |
| Calls | Cycles | 203.2 | 252.9 |
| Calls | Instructions | 203.7 | 244.7 |
| Threaded | Cycles | 213.2 | 259.8 |
| Threaded | Instructions | 217.5 | 275.0 |

## GEMBench

GEMBench 6.08 build 31, identified as 6.31 in its window, was started from
EmuDesk at 1280 × 800 and run with **Test → All Tests**. QEMU 10.0.13 used a PC
with 256 MiB for x32 and a Cortex-A7 with 128 MiB for virt-arm. The pTOS kernel
and shared libraries came from `9d8989ff3`. Each platform used a fixed disk
layout, desktop and native AES runtime throughout. Each run started a
fresh machine with its QEMU process pinned to one host CPU.

Times are seconds, and lower is better. CPU total is the sum of Integer
Division, RAM Access and ROM Access. GEMBench skipped the FPU and alternate
RAM tests on both platforms.

| Platform | Build | Division | RAM | ROM | CPU total | GEM dialog | GEM window |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| x32 | Baseline | 0.980 | 14.680 | 16.340 | 32.000 | 1.145 | 6.005 |
| x32 | Baseline (repeat) | 0.870 | 13.900 | 15.410 | 30.180 | 0.985 | 5.035 |
| x32 | Calls, cycles | 0.880 | 14.635 | 15.455 | 30.970 | 1.015 | 5.315 |
| x32 | Calls, cycles (repeat) | 0.910 | 13.805 | 15.065 | 29.780 | 0.960 | 5.150 |
| x32 | Calls, instructions | 0.895 | 14.230 | 15.605 | 30.730 | 1.040 | 5.405 |
| x32 | Threaded, cycles | 1.295 | 21.785 | 22.630 | 45.710 | 0.965 | 5.190 |
| x32 | Threaded, instructions | 0.740 | 13.955 | 18.905 | 33.600 | 1.110 | 5.135 |
| virt-arm | Baseline | 1.720 | 16.795 | 29.165 | 47.680 | 3.565 | 14.850 |
| virt-arm | Baseline (repeat) | 1.155 | 12.560 | 20.220 | 33.935 | 1.650 | 9.045 |
| virt-arm | Calls, cycles | 1.115 | 13.005 | 21.550 | 35.670 | 1.590 | 9.445 |
| virt-arm | Calls, cycles (repeat) | 1.160 | 12.750 | 20.165 | 34.075 | 1.685 | 10.100 |
| virt-arm | Calls, instructions | 1.090 | 13.355 | 17.060 | 31.505 | 2.515 | 10.470 |
| virt-arm | Threaded, cycles | 1.205 | 13.855 | 21.980 | 37.040 | 1.680 | 9.860 |
| virt-arm | Threaded, instructions | 1.215 | 13.435 | 19.285 | 33.935 | 1.640 | 8.945 |

The baseline and timed call-dispatch builds were repeated after the other
build and test jobs finished. The repeated timed call builds were within
1.4% of the repeated baselines on both platforms. Against those baselines,
the new default measured 1.8% more CPU time on x32 and 7.2% less on virt-arm.
The x32 difference was smaller than the variation between its baseline runs.
Each other configuration was measured once.

Call dispatch remains the default. Its CPU total was lower in GEMBench on
both platforms at both timing settings. Threaded dispatch improved the
fixed Linux instruction loop and remains available as a build option.

All four combinations passed Linux CTest with GCC 14 and Clang 19, as well
as the real pTOS kernel suite on x32 and virt-arm. Two kernel tests reached
their timeout during concurrent builds and passed when rerun.
