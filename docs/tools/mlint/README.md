# mlint — lint and clock / reset domain crossing checks

`mlint` runs the same front end as `msim` (SystemVerilog, Verilog and VHDL)
and then checks the elaborated design: 179 rules in groups (latches,
combinational loops, widths, synthesizability, unused and floating signals,
clocks and resets, naming and style, FSMs, formal checks by enumeration,
SoC block abstracts, text-level rules, the slang-tidy checks) plus clock- and
reset-domain crossing analysis (16 CDC / RDC rules). Findings are
deterministic for any thread count.

Free tool, Apache-2.0. Version 0.1.1 (`mlint -version`).

## Build

```sh
CXX=g++ cmake -B build -DMINISIM_WITH_SLANG=ON
cmake --build build -j --target mlint
```

## Quick start

```sh
mlint rtl/*.sv -top soc_top                       # findings, then a summary
mlint rtl/*.sv -top soc_top -Werror               # exit 1 on any warning (for CI)
mlint rtl/*.sv -top soc_top -cdc-report           # clock domains, resets, every crossing
mlint rtl/*.sv -config mlint.cfg -waivers waivers.cfg -json lint.json -html lint.html
mlint -list                                       # every rule: id, severity, on/off, group
mlint -explain RST003                             # what a rule means and how to fix it
```

## Main options

| Option | Meaning |
|---|---|
| `-enable X`, `-disable X`, `-only X[,Y]` | Turn rules or whole groups on and off |
| `-goal NAME` | Run one methodology goal (`rtl`, `starc`, ...); `-list-goals` |
| `-severity R=L`, `-set NAME=VALUE` | Re-grade a rule; set a parameter such as a naming pattern |
| `-config FILE`, `-waivers FILE`, `-show-waived` | Directive and waiver files |
| `-json FILE`, `-html FILE` | Machine-readable findings; a self-contained report page |
| `-abstract-out F`, `-abstract F`, `-bbox PATTERN` | SoC flow: block abstracts and black boxes |
| `-cdc-report`, `-cdc-html FILE` | List / browse every clock domain and crossing |
| `-sdc FILE`, `-clock-group a,b`, `-static SIG` | Clock relations from SDC or the command line; quasi-static signals |
| `-cdc-sva FILE` | Write assertions for the synchronized crossings |
| `-upf FILE` | Check IEEE 1801 power intent against the design |
| `-threads N` | Worker threads (default: every logical CPU) |
| `-Werror`, `-quiet`, `-stats` | Exit status, output and timing control |

Waivers in the source: `// mlint: waive RULE reason`, or
`// mlint: off RULE` ... `// mlint: on RULE`. Stale waivers are reported.

## Exit status

`0` no error findings, `1` an error finding (or any warning with `-Werror`), `2` a usage error.

## Status and known gaps

- The rule set is much smaller than the largest commercial rule decks; new
  rules go in through the "Adding a rule" steps in [docs/LINT.md](../../LINT.md).
- CDC limits (how vectors, clock muxes and black boxes are modelled) are in [docs/CDC.md](../../CDC.md#limits).

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Lint and CDC/RDC as the first stage of the AI closed loop: an agent fixes
  findings, and a fix is kept only when it removes findings, adds none and
  the regression still passes.

## More

- Rule table, configuration and waiver format: [docs/LINT.md](../../LINT.md); CDC / RDC: [docs/CDC.md](../../CDC.md)
- Source: `src/mlint.cpp`, `src/lintrules.hpp`, `src/lintir.hpp`, `src/cdc*.hpp`, `src/lintcfg.hpp`
- Tests: `tests/lint/`, `tests/mlint*.cmake`
