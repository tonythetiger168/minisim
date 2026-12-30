# msim — SystemVerilog / Verilog / VHDL simulator

`msim` compiles, elaborates and simulates a design in one command. It reads
SystemVerilog and Verilog through the [slang](https://github.com/MikePopoloski/slang)
front end and VHDL through minisim's own front end (the two languages
instantiate each other), lowers every process to a flat instruction list, and
runs it on a 4-state event-driven kernel: in the interpreter, or compiled to
native C++ with `-compile`.

Free tool, Apache-2.0. Version 0.1.1 (`msim -version`).

## Build

```sh
CXX=g++ cmake -B build -DMINISIM_WITH_SLANG=ON
cmake --build build -j --target msim
```

Or install a release package (`.deb` / `.tar.gz`) from the
[Releases](https://github.com/tonythetiger168/minisim/releases) page.

## Quick start

```sh
msim examples/cli/adder.sv examples/cli/adder_tb.sv -top adder_tb -vcd adder.vcd
msim -f files.f -top tb -compile -o build.d          # compiled mode: builds and runs build.d/simv
msim -uvm tb_pkg.sv tb_top.sv -top tb_top +UVM_TESTNAME=smoke
msim rtl.sv tb.sv -top tb -cov cov.json               # coverage database for mcov
```

## Main options

| Option | Meaning |
|---|---|
| `<files>`, `-f <file>` | Sources (`.sv`, `.v`, `.vhd`, DPI `.c`/`.cpp`/`.so`) or a command file |
| `-top <name>` | Top module (repeatable); default: the uninstantiated modules |
| `+define+N[=V]`, `+incdir+<dir>`, `-D`, `-I` | Preprocessor defines and include directories |
| `-vcd [<file>]`, `-fst [<file>]` | Waveforms (see [mwave](../mwave/README.md)) |
| `-cov [<file>]`, `-cov_metrics=<m>` | Line / branch / toggle / condition / FSM coverage plus covergroups and assertions (see [mcov](../mcov/README.md)) |
| `-maxtime <t>` | Stop at a simulation time (`500ns`, `3ms`) |
| `-compile`, `-o <dir>` | Generate C++ for the design, build `<dir>/simv` and run it |
| `-threads <n>` | Worker threads (default: every hardware thread, at most 8) |
| `-pgo-gen`, `-pgo-use` | Profile-guided `-compile` build |
| `-x-assign 0`, `-x-initial 0` | Treat literal X as 0 and start variables at 0 (2-state style runs) |
| `-xprop[=merge\|pessimistic\|off]` | X-propagation on unknown conditions and clock edges |
| `-uvm` | Compile and run with the Accellera UVM library (IEEE 1800.2-2020) |
| `-sv_lib`, `-sv_root`, `-vpi <lib>` | DPI-C and VPI libraries |
| `-upf <file>` | Power-aware simulation with IEEE 1801 power intent |
| `-keyfile <priv.pem>` | Decrypt IEEE 1735 / clause 34 protected IP |
| `-profile [<file>]` | Time and activations per process, instance and file |
| `-restore <checkpoint>` | Continue from a `$save` checkpoint |
| `-fork-runs <file>` | Run the shared start once, then fork one run per test at the first `$save` |
| `-i`, `-do <file>` | Interactive Tcl shell / command script (breakpoints, `run`, `force`, values) |
| `-result <file>` | Write the run verdict as JSON |

`msim -help` lists every option. The full table with details is in the
top-level [README](../../../README.md#simulating-your-own-design-msim).

## Exit status

`0` ran to `$finish` or ran out of events, `1` compile / elaboration error or
`$fatal`, `2` bad command line, `3` UVM error (with `-uvm-error-status`),
`4` stopped by `-maxtime` with events pending (with `-maxtime-status`).

## Status and known gaps

- Language coverage, clause by clause against IEEE 1800-2023: [docs/COVERAGE.md](../../COVERAGE.md);
  UVM: [docs/UVM.md](../../UVM.md); VPI: [docs/VPI.md](../../VPI.md); VHDL: [docs/VHDL.md](../../VHDL.md).
- Compiled-mode run speed on large designs (OpenTitan, XiangShan, OpenPiton,
  C910, NVDLA) is still behind Verilator and is the main open work item; the
  scripts are in [bench/bigdesigns](../../../bench/bigdesigns/README.md).
- FSDB waveforms are not written (proprietary format); VCD and FST are.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- v1.0.0 is tagged once `-compile` is faster than Verilator on every design
  in the speed table, the newly added RTLMeter designs included. The work is a
  pure 2-state compiled back end, smaller per-signal storage and cheaper
  scheduling of clocked logic.
- Real-number modelling for mixed-signal regressions: `real` ports,
  user-defined nettypes, ADC and DAC models.
- In the AI closed loop, msim runs RTL, gate-level and SDF-annotated netlist
  simulation; HeliosLM explains failures and proposes fixes.
- After v1.0.0: FIRRTL / CIRCT input with debug mapped back to the Scala source.

## More

- Manuals: [XPROP](../../XPROP.md), [LOWPOWER](../../LOWPOWER.md),
  [PROTECT](../../PROTECT.md), [PROFILE](../../PROFILE.md), [CHECKPOINT](../../CHECKPOINT.md), [DEBUG](../../DEBUG.md)
- Source: `src/msim.cpp` (command line), `src/lower.hpp` (lowering),
  `src/minisim.cpp` (kernel), `src/codegen.hpp` (compiled mode)
- Tests: `tests/spec/` (one test per clause, also run on Icarus Verilog), `tests/msim_*.cmake`
