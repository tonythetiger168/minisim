# mcov — coverage merge and report

`mcov` merges the coverage databases that `msim -cov` writes and reports
them: line, branch, toggle, condition and FSM coverage, covergroups and
assertions, per file, per module instance and in total.

Free tool, Apache-2.0. Version 0.1.1 (`mcov -version`). Python 3, standard
library only.

## Install

`cmake --install` puts it on the path as `mcov`; from a source tree run
`python3 tools/mcov.py`.

## Quick start

```sh
msim rtl.sv tb.sv -top tb -cov run1.json +SEED=1
msim rtl.sv tb.sv -top tb -cov run2.json +SEED=2
mcov merge run1.json run2.json -o all.json
mcov report all.json                         # summary per file and in total
mcov report all.json -html cov_html          # annotated sources
mcov report all.json -lcov all.info          # for genhtml, IDEs, CI services
mcov report all.json -min-line 90            # exit 1 below 90% line coverage
mcov rank run*.json                          # which tests add coverage, which are redundant
```

## Commands

| Command | What it does |
|---|---|
| `merge DB... -o OUT` | Add hit counts and OR toggle masks, matched by file and line and by signal name |
| `report DB` | Summary; `-html DIR`, `-lcov FILE`, `-detail` (every condition vector, FSM state and transition), `-instances`, `-uncovered`, `-min-line / -min-branch / ... P` thresholds |
| `exclude DB -o FILE.el` | Draft exclusion file, one entry per item not covered; `-formal r.json` turns what `mformal` proved unreachable into exclusions |
| `rank DB...` | Order tests by the coverage each adds; `-item file:line` lists the tests that cover an item |

Exclusions are applied with `report -elfile FILE.el`; `-el-review` flags
stale or unjustified ones and `-el-strict` makes them fail the run.
A database ending in `.xml` is read and written as UCIS XML (Accellera UCIS
1.0), the open interchange format.

## Exit status

`0`, or `1` when a `-min-*` threshold is not met (or `-el-strict` finds a problem).

## Status and known gaps

- Proprietary binary coverage databases are not read; UCIS XML is the exchange format.
- Capacity on very large designs has not been measured yet.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Coverage closure as a stage of the AI closed loop: an agent writes tests
  until the goals are met, and mcov decides whether each test is kept.

## More

- The [top-level README](../../../README.md#coverage-msim--cov-and-mcov) has the metric
  definitions, exclusion file format and covergroup details; `mcov -h` and `mcov <command> -h` list every option
- Source: `tools/mcov.py`
- Tests: `tests/cov/`, `tests/msim_cov*.cmake`, `tests/mcov_*.cmake`
