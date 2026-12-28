# mdebug — source-level debug and viewer

`mdebug` answers "where does this value come from?" on the msim front end:
the drivers and loads of a signal with the condition on each assignment,
fan-in cones, and, with a waveform, the assignment that gave a signal its
value at a given time and what caused that, step by step back through time.
It also writes a one-file viewer page (hierarchy, clickable source, schematic
of the cone, waves annotated in the source) or serves it for large designs.

Free tool, Apache-2.0. Version 0.1.1 (`mdebug -version`).

## Build

```sh
CXX=g++ cmake -B build -DMINISIM_WITH_SLANG=ON
cmake --build build -j --target mdebug
```

## Quick start

```sh
mdebug tb.sv dut.sv -top tb -drivers tb.u0.y
mdebug tb.sv dut.sv -top tb -vcd waves.fst -active tb.sum -at 70 -depth 3
mdebug tb.sv dut.sv -top tb -vcd waves.fst -html debug.html     # one-file viewer
mdebug tb.sv dut.sv -top tb -vcd waves.fst -serve               # viewer on 127.0.0.1:8765
```

## Main options

| Option | Meaning |
|---|---|
| `-drivers SIG`, `-loads SIG` | Every assignment that can write / reads SIG, with its condition |
| `-trace SIG [-depth N]` | The fan-in cone of SIG |
| `-active SIG -vcd FILE [-at T]` | The assignment that gave SIG its value at time T, then what caused it |
| `-fsm [NAME]` | State machines: states, transitions, lines; with `-vcd`, transitions taken and never taken |
| `-assert [NAME] -log LOG` | For each assertion failure, what the assertion sampled and what drove each signal |
| `-cov FILE`, `-uncovered [INST]` | Coverage from `msim -cov` on the source lines; assignments that never ran |
| `-lint FILE` | `mlint -json` findings marked on the source |
| `-upf FILE`, `-power [DOMAIN]` | Power domains and their states; why a value is x when its domain was off |
| `-tr FILE`, `-trans [STREAM]` | UVM-recorded transactions as streams under the waves |
| `-blocks INST`, `-scopes`, `-signals` | Structure of the design |
| `-html FILE`, `-json FILE`, `-serve [PORT]` | Viewer page, its database, or a local server that streams waves per signal |
| `-script FILE` | Batch queries, one JSON answer per line (for scripts and agents) |
| `-threads N` | Threads for parsing and reading the waveform (output is the same for any N) |

`msim -i` (interactive simulation: breakpoints, stepping, `force`, values)
belongs to the same debug flow; see [docs/DEBUG.md](../../DEBUG.md#interactive-simulation-msim--i).

## Status and known gaps

- FSDB waveforms are not read (proprietary format); VCD and FST are.
- In the page a condition that reads x or z is shown as undecided; the
  command line evaluates all four states. More in [docs/DEBUG.md](../../DEBUG.md#limits).

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Source-level queries (drivers, loads, cones, active driver) as tools the
  AI closed loop uses to trace a failure to its cause.

## More

- Manual: [docs/DEBUG.md](../../DEBUG.md); Python API: `tools/mdebug_api.py`
- Source: `src/mdebug.cpp`, `src/mdebug_view.inc`
- Tests: `tests/debug/`, `tests/mdebug*.cmake`, `tests/mdebug_view_test.js`
