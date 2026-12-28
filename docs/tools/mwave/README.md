# mwave — waveform output

mwave is the waveform side of `msim`: it is not a separate program but the
writers and readers that `msim -vcd` / `-fst`, the `$dump*` system tasks and
`mdebug` share. The files open in GTKWave and Surfer.

Free tool, Apache-2.0. Version 0.1.1 (ships with `msim`).

## Quick start

```sh
msim rtl.sv tb.sv -top tb -vcd wave.vcd          # value change dump
msim rtl.sv tb.sv -top tb -fst wave.fst          # compressed FST, about 7x smaller
gtkwave wave.fst
```

## What it writes

| Option / task | Effect |
|---|---|
| `-vcd [<file>]`, `+vcd` | Hierarchical VCD, one scope per instance (default `dump.vcd`) |
| `-fst [<file>]`, `+fst` | FST (default `dump.fst`); `-vcd x.fst` also picks FST by extension |
| `$dumpfile`, `$dumpvars`, `$dumpon` / `$dumpoff`, `$dumpall`, `$dumpflush`, `$dumplimit` | The IEEE 1800 dump tasks, including `$dumpvars(level, scope)` scoping |
| `-vcd-arrays [N]` | Also dump unpacked array (memory) elements with at most N elements (default 1024), as `mem[3]` |
| `-vcd-class [N]` | Also dump the properties of the class objects that handle variables point to, N levels deep |
| `-tr <file>` | Transactions recorded by `$begin_transaction` and UVM recording, for `mdebug -tr` |

FST blocks are compressed on a writer thread of their own, so FST dumping
costs the simulation little. With `-compile`, the generated `simv` can be
rerun with `-vcd` as well.

## Reading waveforms back

`src/wave_reader.hpp` reads VCD (in parallel, memory-mapped) and FST into
memory, using several threads. `mdebug -vcd` uses it, and so can other tools.

## Status and known gaps

- FSDB is not written or read: it is a proprietary format.
- Without `-vcd-arrays`, memories are left out, as `$dumpvars` does by default.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Waveforms an agent can read back: summaries of what changed around a
  failure, so the AI closed loop can locate a bug without a viewer.

## More

- [docs/DEBUG.md](../../DEBUG.md) (waveforms in the debugger: memories, class objects, transactions)
- Source: `src/minisim.cpp` (VCD / FST writer), `src/wave_reader.hpp` (reader)
- Tests: `tests/msim_vcd*.cmake`, `tests/msim_fst.cmake`, `tests/msim_tr.cmake`, `tests/test_vcd.cpp`, `tests/test_fst.cpp`
