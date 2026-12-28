# mdft — design-for-test readiness checks

`mdft` checks on the RTL, before any test logic is added, that a design can
be scan-tested, and prints the flop count per clock domain and edge, which is
what a scan chain plan is built from. It shares `mlint`'s model of the
elaborated design, so one clock passed down through several modules stays
one domain.

Free tool, Apache-2.0. Version 0.1.1 (`mdft -version`).

## Build

```sh
CXX=g++ cmake -B build -DMINISIM_WITH_SLANG=ON
cmake --build build -j --target mdft
```

## Quick start

```sh
mdft rtl/*.sv -top soc_top
mdft rtl/*.sv -top soc_top -Werror      # exit non-zero on any finding (for CI)
mdft -list
```

```
mdft: 5 flops in 3 clock domains
  t.clk: 3 flops (2 rising, 1 falling)
```

## Rules

| Rule | What it finds |
|---|---|
| `DFT001` | A gated or unreachable clock: the tester cannot drive the flop in shift mode |
| `DFT002` | An asynchronous set or reset built from logic, which scan shift cannot hold inactive |
| `DFT003` | A latch: not scannable without a transparency control |
| `DFT004` | Both edges of one clock: the two halves need separate chains with a lockup latch |
| `DFT005` | A combinational loop |
| `DFT006` | A ripple or divided clock (a flop drives the clock) |

## Options

`-top M`, `-f FILE`, `+define+`, `+incdir+`, `-I`, `-D` as for `msim`;
`-disable RULE` (repeatable), `-list`, `-Werror`, `-quiet`, `-version`,
`--help-slang`, and `-keyfile` for IEEE 1735 protected IP.

Findings can be filed as issues with `mbug lint dft.log -tool mdft`.

## Status and known gaps

- This is the checking half only. Changing a design for test (scan
  insertion, memory BIST, boundary scan, IJTAG, compression, logic BIST,
  diagnosis) is not in this repository; see [docs/LICENSING.md](../../LICENSING.md).
- Validated on small designs so far.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Scan-readiness checks feed the DFT stage of the AI closed loop, before
  scan insertion and ATPG.

## More

- Section "Design for test" of the [top-level README](../../../README.md#design-for-test-mdft)
- Source: `src/mdft.cpp`, `src/lintir.hpp`
- Tests: `tests/dft/`, `tests/mdft.cmake`
