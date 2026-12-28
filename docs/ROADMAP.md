# minisim roadmap

Plan agreed on 2026-12-28. It replaces the release table in
[`PRODUCT.md`](PRODUCT.md) as the plan of record; that table now records how
0.1 was reached. Free tools are in this repository; the implementation and
signoff tools named below are the separate paid product described in
[`LICENSING.md`](LICENSING.md).

Four lines of work, in order of priority:

1. [v1.0.0: faster than Verilator on every design](#1-v100-faster-than-verilator-on-every-design)
2. [An AI closed loop from RTL to tapeout](#2-an-ai-closed-loop-from-rtl-to-tapeout)
3. [Gaps being filled for that flow](#3-gaps-being-filled-for-that-flow)
4. [After v1.0.0](#4-after-v100)

## 1. v1.0.0: faster than Verilator on every design

v1.0.0 is the finished version of the simulator. It is tagged when all of
the following hold on `main`:

- `msim -compile` runs faster than Verilator on **every** design in the speed
  table, measured on the same host with the same stimulus and the same
  result checked:
  - the current designs: PicoRV32, Ibex, OpenTitan Earl Grey, Rocket, BOOM,
    OpenC910, NVDLA, OpenPiton, XiangShan;
  - the designs being added, using Verilator's RTLMeter setups where they
    exist: CVA6, VeeR EH1 and EL2, Vortex, BlackParrot, Caliptra,
    NaxRiscv / VexRiscv, Snitch / Occamy.
- The new designs are ahead too, not only the original ones: the tag waits
  for them.
- The full test suite passes.

How the gap is being closed: a pure 2-state compiled back end
(`-2state-only`, the same semantics as Verilator), smaller per-signal storage
so hot data stays in cache, and cheaper scheduling of clocked logic. Each
change is measured with `bench/` and on the big designs before it lands.
Numbers are published in the speed table once a full re-measure is done; this
page carries no numbers of its own.

## 2. An AI closed loop from RTL to tapeout

An agent drives every tool, reads what failed, changes the design, constraints
or scripts, and runs again until every check passes. The tools, not the
model, decide whether a step passed: a change is kept only when a tool
measures it as better, as `magent` already does for lint and coverage
([`AGENTS.md`](AGENTS.md)).

The model is pluggable. Our own model, HeliosLM, is to be built into all
the tools, so each tool can explain its own failures and propose fixes;
other models work through the same interface.

The loop converges in three stages. A stage starts only when the one before
it is clean.

### Stage 1: front end (RTL is correct)

| Step | Tools |
|---|---|
| Simulation and regression | msim, mregress, mbug |
| Lint, clock- and reset-domain crossings | mlint |
| Coverage closure | mcov, mplan |
| Formal properties and equivalence | mformal, mequiv |
| Low-power intent (UPF) | msim -upf, mlint -upf |
| Timing constraints (SDC) | msdc |
| Analog and mixed-signal simulation | mspice with msim co-simulation, real-number models in msim |

### Stage 2: synthesis to timing and power closure

| Step | Tools |
|---|---|
| Logic synthesis | msynth |
| Timing closure across corners and modes | msta |
| Power at every corner, power optimization | mpower, mpopt |
| FPGA synthesis | mfpga |
| FPGA prototype simulation and regression | msim, mregress on the FPGA netlist |
| Gate-level netlist simulation | msim |
| Equivalence RTL to netlist | mequiv |
| Scan, boundary scan, memory BIST | mdft, mdfti |
| ATPG and fault coverage | matpg |

### Stage 3: physical implementation to GDS

| Step | Tools |
|---|---|
| Floorplan, IO pad ring, placement, clock tree, routing | mpnr |
| Parasitic extraction | mrcx |
| Signoff timing, multi-corner multi-mode, hold, signal integrity | msta |
| IR drop and electromigration | mpower |
| Timing and functional ECO, then equivalence again | meco, mequiv |
| Gate-level simulation with SDF delays | msim |
| DRC, LVS, antenna, density fill | mpv |
| GDS out | mpnr, mpv |

The work is done in the tools themselves (an agent-facing command per tool
through `mmcp`) and in `magent` (one agent per stage, and one that walks all
three).

## 3. Gaps being filled for that flow

- **IO pad ring** in place and route, with pad cells in the mini45 library.
- **Real-number modelling (RNM)** in SystemVerilog: `real` ports, user-defined
  nettypes with resolution functions, ADC and DAC models, so analog blocks
  run at close to digital speed in a full-chip regression. This is the
  mixed-signal path for now; full Verilog-AMS is not scheduled.

## 4. After v1.0.0

- **AI HDL generation**: generate RTL from a description or a specification,
  then check and repair it with our own lint, simulation and formal tools in
  the same closed loop.
- **FIRRTL / CIRCT input**: read Chisel's intermediate form directly, with
  source locations mapped back to the Scala source for debug.

Decided against: a new hardware description language of our own. Chisel,
SpinalHDL, Amaranth and others already cover that; our work is making the
Verilog they produce simulate and implement better.
