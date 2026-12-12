# minisim tools

One directory per tool, each with a README: what the tool does, how to build
or install it, a quick start, the main options, and its status and known
gaps. The longer manuals stay in `docs/` and each README links to its own.

All tools here are free (Apache-2.0) and at version 0.1.1 (tag `v0.1.1`);
`<tool> -version` prints the version and commit.

| Tool | What it does |
|---|---|
| [msim](msim/README.md) | SystemVerilog / Verilog / VHDL simulator: interpreter or `-compile` to native code, multi-core, UVM, DPI-C, VPI, SVA, coverage, X-propagation, UPF low-power simulation, IEEE 1735 protected IP |
| [mwave](mwave/README.md) | Waveform output from msim: hierarchical VCD and compressed FST for GTKWave and Surfer, memories, class objects, transactions |
| [mcov](mcov/README.md) | Coverage merge and report: line, branch, toggle, condition, FSM, covergroups, assertions; text, HTML, LCOV, UCIS; thresholds, exclusions, test ranking |
| [mregress](mregress/README.md) | Regression runner: test lists, seeds, parallel and farm runs, failure grouping, JUnit and HTML reports |
| [mplan](mplan/README.md) | Verification planning and tracking: features mapped to tests, coverage and assertions, scores, trends, triage, dashboard server |
| [mbug](mbug/README.md) | Files each distinct regression, lint or DFT failure as one GitHub Issues, Redmine or Jira issue |
| [mlint](mlint/README.md) | Lint (179 rules) and clock / reset domain crossing checks, waivers, JSON and HTML reports |
| [mdft](mdft/README.md) | Design-for-test readiness checks and flop counts per clock domain |
| [mdebug](mdebug/README.md) | Source-level debug: drivers, loads, cones, the active driver at a time in a waveform, viewer page |
| [mvplat](mvplat/README.md) | Virtual platform engine: RISC-V, AArch64 and x86-64 processors, devices, JSON platforms, boots Linux |
| [mlsp](mlsp/README.md) | Language server and VS Code extension |
| [mmcp](mmcp/README.md) | The minisim engines as Model Context Protocol tools for AI agents |
| [magent](magent/README.md) | Verification agents (triage, lint fixes, coverage closure) whose results the engines judge |
| [msupport](msupport/README.md) | One AI support agent per product, answering from the manuals |

Which tools are free and which are part of the separately licensed product
is described in [docs/LICENSING.md](../LICENSING.md).
