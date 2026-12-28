# minisim product line

minisim is heading toward a complete IEEE 1800-2023 SystemVerilog
verification flow that is free, scriptable, and runs the same command lines
as VCS and Xcelium. This page lists the products, how they fit together, and
the roadmap to 1.0. Release mechanics are in [`RELEASING.md`](RELEASING.md).

## Products

| Product | What it is | Status |
|---|---|---|
| **msim** | Simulator: slang front end, event-driven 4-state kernel, interpreter by default, `-compile` to native C++, multi-core, VCD. irun / vcs -R style command line | Shipping in 0.1 |
| **msimprotect** | IEEE 1735 IP protection: encrypt source with `msimprotect`, simulate it with `msim -keyfile` | PR #29, planned for 0.2 |
| **nocgen** | UVM testbench and memory-profile generator for AXI NoC meshes ([SoC-tb-regress-builder](https://github.com/tonythetiger168/SoC-tb-regress-builder)) | Separate repo; runs on msim once classes and UVM land |
| **mpss** | Portable stimulus: solves scenarios from an Accellera PSS model and writes each as a UVM sequence and as a bare-metal C test (`docs/MPSS.md`) | Shipping next |
| **mregress** | Regression runner: test lists, seeds, parallel jobs on msim / VCS / Xcelium / Questa / Icarus, failure grouping, JUnit and HTML reports | Shipping in 0.2 |
| **mbug** | Bug reports: each distinct mregress / mlint / mdft failure becomes one issue in GitHub Issues, Redmine or Jira (deduplicated by signature, a comment per repeat), with repro command, logs and the CI build link; syncs GitHub issues into Jira / Redmine | Shipping in 0.2 |
| **mlint** | Lint and clock-domain checks on the elaborated design: about 80 rules (latches, combinational loops, widths, synthesizability, unused signals, connections, clocks, resets, naming, clock- and reset-domain crossings), each with a severity; configuration files, waivers in files and in the source, JSON report, multi-core. See `docs/LINT.md`, `docs/CDC.md` | Shipping next |
| **msdc** | Timing constraint checks: reads the design and its SDC file and reports bad or missing constraints (clocks, I/O delays, exceptions with no path, undeclared clock crossings), 32 rules, multithreaded. Shares the SDC reader and Tcl interpreter with timing and synthesis | Shipping next |
| **mvp** | Virtual prototypes: an AXI4-Lite bridge from the design to C, C++ or SystemC/TLM-2.0 models, with a memory map, interrupt lines and timed callbacks; a memory and a UART bundled | Shipping next |
| **mdft** | Design-for-test: scan-readiness checks (gated clocks, logic-driven resets, latches, mixed edges, combinational loops) and a per-domain flop count for chain planning | Shipping next |
| **mformal** | Formal property checking: proves or falsifies `assert`, constrains with `assume`, reaches `cover`, for every input sequence; bounded model checking and k-induction on CaDiCaL, counterexample waveforms and replay testbenches, one job per property on every core (`docs/FORMAL.md`) | Shipping next |
| **mdft** | Design-for-test: scan-readiness checks (gated clocks, logic-driven resets, latches, mixed edges, combinational loops) and a per-domain flop count for chain planning; scan insertion on gate netlists (`-insert_scan`) and March memory BIST generation with fault coverage (`-mbist`) | Shipping next |
| **mpopt** | RTL power optimization: clock gating from enables, sequential clock gating, memory gating and operand isolation, written back into the RTL source and co-simulated against the original | Shipping next |
| **mequiv** | Logic equivalence checking: RTL vs netlist, netlist vs netlist, RTL vs RTL; name-based matching of flops and latches, SAT proof of every output and next-state function on all cores, counterexamples (`docs/EQUIV.md`) | Shipping next |
| **meco** | Functional ECO: smallest netlist patch for a late RTL change, from the old netlist and a re-synthesis of the new RTL; edit script; result proved equivalent (`docs/ECO.md`) | Shipping next |
| **mdebug** | Source-level debug: drivers and loads with their conditions, fan-in cones, the active driver at a time in a waveform traced back through time, and a one-file viewer (hierarchy, source, schematic, waves) | Shipping next |
| **mpower** | Power analysis: average and peak power from SAIF / VCD / FST activity and Liberty power tables, at gate level or as an RTL estimate, per group, instance, cell and UPF power domain (`docs/POWER.md`) | Shipping next |
| **matpg** | Test pattern generation on a scan netlist: stuck-at and launch-on-capture transition faults, PODEM with a 64-pattern parallel fault simulator on every core, fault classes and coverage, STIL and a self-checking Verilog testbench, grading of existing patterns ([docs/ATPG.md](ATPG.md)) | Shipping next |
| **memu** | Emulation and FPGA prototyping: a gate-level netlist onto a board of FPGAs (clock conversion, memory mapping, partitioning, pin multiplexing, probes), transactors to `msim -mvp` models and testbench classes, and a testbench that checks the emulation against the netlist in simulation | Shipping next |
| **mcov** | Code coverage (line, branch, toggle) merged across a regression, text / HTML / LCOV reports and gates; covergroups with the spec work | Code coverage shipping in 0.2 |
| **mpnr** | Place and route: gate netlist + LEF to placed and routed DEF (floorplan, analytic placement, legalization, negotiated detailed routing), with a built-in opens / shorts / spacing check; multithreaded, deterministic | Shipping next |
| **mcov** | Coverage merged across a regression: code coverage (line, branch, toggle), covergroups and assertion statistics; text / HTML / LCOV reports and gates | Shipping in 0.2 |
| **mplan** | Verification planning and tracking: a plan maps features to tests, coverage and assertions; scores per feature, history and trend, failure triage (new / recurring / flaky / fixed), HTML report and CI gates | Shipping next |
| **mrcx** | Parasitic extraction: routed DEF + LEF in, SPEF out. Distributed RC per net with coupling capacitance, process stack and temperature, open and short checks, multi-core | Shipping next |
| **mwave** | Waveforms for GTKWave / Surfer: hierarchical VCD and compressed FST (shipping in 0.2); `$dumpfile` / `$dumpvars` scoping and transaction views next | Partly shipping in 0.2 |
| **mhls** | High-level synthesis: C/C++ functions to SystemVerilog (FSM with datapath or pipeline), with a self-checking testbench and a host-compiler check of the same vectors | Shipping next |
| **mspice** | SPICE circuit simulator: DC, AC, transient, noise, transfer-function, sensitivity and Fourier analysis, diodes, level-1 and BSIM4 MOSFETs, bipolar transistors, behavioral sources and switches, subcircuits and parameters, `.measure`, `.step`, `.lib` corners, `.alter` and Monte Carlo, CSV, VCD and raw-file output, multi-threaded; see [`SPICE.md`](SPICE.md). Mixed-signal co-simulation with msim comes next | Shipping next |
| **mchar** | Cell library characterization on mspice: NLDM delay and transition, setup / hold / recovery / removal, internal power and pin capacitance from transistor netlists into Liberty, with the stimulus found from the Liberty functions; see [`CHAR.md`](CHAR.md) | Shipping next |
| **msupport** | Support agents: one AI agent per product that answers users from that product's documentation, runs a short example in a sandbox and files a ticket when the documentation does not answer (`docs/SUPPORT.md`) | Built and tested; online when the products are complete |
| **mlsp** | Editor support: a language server (LSP) for SystemVerilog and Verilog on slang, the msim front end (errors as you type, go to definition, references, hover, outline, completion, mlint findings on save), and a VS Code extension that runs msim, opens waveforms in mdebug, shows mcov coverage and offers the minisim MCP server to agents (`docs/LSP.md`) | Built and tested; not on the Marketplace yet |

All of them install from one package (`minisim_x.y.z_amd64.deb` /
`.tar.gz`) and share one version number.

## Editions

- **minisim (free, Apache-2.0)**: the verification flow - simulator,
  waveforms, coverage, regression runner, planning, lint and CDC,
  scan-readiness checks and debug. No seat count, no key, no time limit.
- **Paid tools (closed source)**: implementation and signoff - synthesis,
  place and route, timing, extraction, equivalence, formal, ATPG, emulation,
  HLS, SPICE and characterization, physical verification, power, constraints
  and IP protection, together with portable stimulus and virtual prototypes.
  Same file formats and command lines, so the two mix in one flow.
- **Enterprise** (support contract, long-term-support branches, validated
  platform builds, key management for encrypted IP): an option once 1.0 is
  out, on top of either edition.

The split per tool, and what it costs to make it, is in
[`LICENSING.md`](LICENSING.md); it is a proposal until Tony confirms it, and
until then every tool is built from this repository under Apache-2.0.

## Roadmap

The current plan is the Roadmap section of the [README](../README.md#roadmap)
(2026-12-28). The table below is the original plan toward 0.1 and is kept
for history.

| Release | Language and features | Product work |
|---|---|---|
| **0.1** | Everything to spec round 5: arrays, generate, events, fork/join, packed structs, real, string, dynamic arrays / queues / associative arrays; `-compile`, multi-core, 2-state | Versioning, packages, release workflow |
| **0.2** | Round 6: packages, interfaces, modports. Fix every wrong-answer row in the spec gap table (severity tasks, net delays, wand/wor, alias, `%p`, `$writememh`). `$test$plusargs` / `$value$plusargs` | msimprotect, mregress, FST waveforms, mcov code coverage |
| **0.3** | Classes, inheritance, virtual methods, parameterized classes; constrained randomization and `std::randomize` | mwave `$dumpvars` scoping, mlint |
| **0.4** | SVA (immediate and concurrent assertions), covergroups, clocking blocks, unpacked structs | mcov |
| **0.5** | DPI-C, UVM 1.2 / IEEE 1800.2 base classes running unmodified | Native Windows build, nocgen testbenches on msim |
| **1.0** | Per-clause suite covers all of IEEE 1800-2023 and passes; faster than Verilator on `bench/`; stable command line | LTS branch |

Speed and compliance are tracked in their own work streams; the roadmap only
schedules them into releases.

## Positioning

| | minisim | Commercial (VCS, Xcelium, Questa, UniVista UVS) | Verilator | Icarus |
|---|---|---|---|---|
| Price | Free, Apache-2.0 (paid implementation tools beside it) | Per-seat licenses | Free | Free |
| SystemVerilog testbench (classes, randomization, UVM) | Roadmap 0.3 to 0.5 | Yes | Partial (UVM support in progress) | Partial |
| 4-state, event-driven semantics | Yes | Yes | 2-state; `--timing` for delays | Yes |
| VCS / irun command line | Yes (`msim`) | Native to each | No | No |
| Interpreter (no C++ build step) | Yes, default | Yes | No | Yes |
| Compiled, multi-core | `-compile`, threads by default | Yes | Yes | No |

Where minisim differs: a free 4-state, event-driven simulator that takes VCS
command lines, starts instantly in interpreter mode, and compiles to native
code when speed matters, with every supported feature tied to an IEEE
1800-2023 clause test that is cross-checked against a second simulator.
