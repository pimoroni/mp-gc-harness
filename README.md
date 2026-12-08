# mp-gc-harness

Out-of-tree tests for MicroPython's garbage collector (`py/gc.c`).

The harness compiles the real `py/gc.c` from each ref with a small host config and stubs for the rest of the runtime, so it runs without building any port. Each ref is built for every port GC profile on every architecture, then checked for accuracy and measured for performance.

## What it covers

- **Refs** (`refs.toml`): the state before the GC work started, merged and open GC PRs, current master, and the open PRs merged together. PRs are compared against their own merge base and against master. Master is compared against the pre-campaign state.
- **Profiles** (`profiles.toml`): the GC-relevant settings of each port (ROM level, finaliser, weakref, scan table, split heap, auto heap growth, object representation, GC block size, mark stack size). Profiles can also give a `heap_layout_kb`: the sizes of the board's heap regions in the order the port adds them, e.g. SRAM then PSRAM or SDRAM.
- **Architectures**: x86_64, i686, armhf (Thumb), aarch64, riscv64, mips (32-bit big-endian), s390x (64-bit big-endian). Non-native ones run under `qemu-user`.

## Accuracy

Tests check behaviour the GC API promises, not implementation choices:

- allocations stay inside the heap, are block aligned and writable;
- `gc_info` is consistent with itself, with `gc_info_fast`, and with what can actually be allocated;
- collection keeps everything reachable (including through mark-stack overflow) and frees everything else;
- finalisers run exactly once, never for `gc_free`d blocks;
- `gc_realloc` keeps contents, with and without moving;
- weakref, scan-table, lock and split-heap behaviour;
- on profiles with a heap layout, a mixed workload filled to 85% stays inside the regions and collects correctly; live bytes per region are reported as metrics;
- auto heap growth succeeds when the system heap has room, and never asks for more than is available.

Design choices such as the minimum new area size or where blocks are placed are reported as metrics, not pass/fail.

The suite catches deliberately injected bugs (off-by-one in `gc_info`, short realloc copy, pool overrun, double finaliser, lost mark-stack overflow, heap area overrunning its region).

## Performance

Benchmarks cover allocation churn, multi-block search in a fragmented heap, `gc_info` scans, marking pointer-dense and data-heavy heaps, finaliser sweeps, heap growth and realloc. Workload benchmarks model per-frame allocation in OpenMV (`openmv_*`) and Badgeware (`bw_*`) apps, with sizes taken from their firmware and examples. On profiles with a heap layout, benchmarks run on that layout instead of their default heap size. CI counts instructions with callgrind on x86_64 and i686, so results are deterministic. Locally, without valgrind, it falls back to wall-clock medians.

Instruction counts are a proxy. They don't capture cache, flash (XIP) or PSRAM effects on real hardware.

## Not covered

- Port-level changes outside `py/gc.c`, such as rp2 linker scripts or heap placement.
- The rest of the runtime: allocations made by real Python objects, `micropython.buf_contains_ptrs()`, threads running concurrently.
- 16-bit targets (pic16bit) and Xtensa, which has no `qemu-user` target. esp32 and esp8266 profiles run on the other 32-bit architectures.

## Running locally

Needs Python 3.11+, git and a C compiler. Cross architectures need Linux with the packages in `tools/ci-packages.txt`.

```sh
python3 tools/gcharness.py prepare
python3 tools/gcharness.py run --arch host --suite all
python3 tools/gcharness.py report .work/results/*.json --output report.md
```

Test an unpushed branch with `prepare --ref mybranch=local:/path/to/micropython`, or any PR with `--ref name=pr:12345`. The GitHub workflow accepts the same refs as a manual run input.

In CI, only accuracy regressions in open PRs against their own merge base fail the run. Other comparisons, such as master against the pre-campaign state, and refs with `gate = false` in `refs.toml`, are reported without failing. The run page shows a summary table; the full report is in the `report` artifact.
