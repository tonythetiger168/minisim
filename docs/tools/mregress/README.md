# mregress — regression runner

`mregress` runs a test list in parallel, with seeds, and writes
`results.json`, `junit.xml` (for CI) and `report.html`, with failures grouped
by their first error line. It drives `msim` by default and can run the same
list on other installed simulators (`-sim iverilog`, and commercial ones) to
compare results.

Free tool, Apache-2.0. Version 0.1.1 (`mregress -version`). Python 3,
standard library only.

## Install

`cmake --install` puts it on the path as `mregress`; from a source tree run
`python3 tools/mregress.py`.

## Quick start

```sh
mregress tests.list -j 8 -seeds 3              # every logical CPU by default
mregress tests.list -rerun                     # repeat only the failures
mregress tests.list -compile                   # msim -compile, one build per design (shared by seeds and plusarg-only variants)
mregress tests.list -cov -plan uart.mplan      # collect coverage, then score a plan (mplan)
mregress tests.list -farm slurm                # on a farm: lsf, slurm, sge, ssh:hosts, cmd:TEMPLATE
mregress -spec tests/spec -sim iverilog        # the clause-by-clause spec suite on another simulator
```

## Test lists

One test per line, `name: <simulator arguments>`, with optional settings:

```
%sim msim                         # default simulator (-sim wins)
%common +define+FAST              # arguments for every test
%fork                             # tests share their start (below)
-f more.list                      # include another list
adder: rtl/adder.sv tb/adder_tb.sv -top adder_tb @seeds=4 @timeout=60
smoke: tb.sv @expect=inline @pass=TEST PASSED
```

Settings: `@seeds=N`, `@seed=S`, `@timeout=SEC`, `@expect=inline|<file>`,
`@pass=<regex>`, `@fail=<regex>`, `@skip=<sim>`, `@exit=N`, `@xfail=<reason>`.
A run fails on a non-zero exit, a UVM_ERROR / UVM_FATAL count above zero, a
simulator error line, `$fatal`, or a failed `@pass` / `@expect` check. An
`@xfail` test that passes fails the regression, so stale markers get removed.

### Shared start (`%fork`)

Most tests of a design repeat the same reset or boot. With `%fork` in the
list, its testbenches end that shared start with a `$save` and read their
test plusargs after it; mregress then runs the tests and seeds of one design
(same arguments but for run-time plusargs) as one `msim -fork-runs`
([docs/CHECKPOINT.md](../../CHECKPOINT.md)). The start runs once, and each
run forks from it in memory into its own run directory with its own seed
and plusargs. A run's `sim.log` is the shared start's output followed by its
own; verdict, coverage and result are per run, and the group's command is
in `<o>/fork/`. `@fork=0` keeps a test out. A testbench that never reaches a
`$save` fails its runs with that reason. Not used with `-farm`.

8 tests with a 30M-cycle reset on 4 cores: 13.3 s without, 5.8 s with
`%fork`; the gain grows with the number of tests per design.

## Main options

| Option | Meaning |
|---|---|
| `-j N` | Runs in flight (default: every logical CPU; each msim run gets a share of the physical cores as `-threads`) |
| `-seeds N`, `-seed S` | Seeds per test, or one fixed seed |
| `-o DIR` | Output directory (default `regress.d`), one run directory per test and seed with `cmd.sh` and `sim.log` |
| `-filter REGEX` | Only matching tests |
| `-rerun` | Only the tests that failed last time |
| `-runs FILE` | Only the runs in FILE: names, `NAME SEED`, or run paths from `mcov rank -o` / `mplan rank -keep` (keep the runs that add coverage). A line naming no test, or no run at all, is an error (status 2); results.json marks the selection as not a full regression |
| `-compile` | Run with `msim -compile`, one build per design under `<o>/build`: seeds and tests that differ only in run-time plusargs share it |
| `-cov`, `-plan FILE` | Coverage per run, merged; then `mplan report` |
| `-farm KIND`, `-farm-opts=...`, `-farm-cpus N`, `-farm-retries N` | Send runs to LSF, Slurm, Grid Engine, ssh hosts or a custom launcher |
| `-spec DIR`, `-chapters`, `-md FILE` | Run the `tests/spec` suite and print a per-chapter table |

## Exit status

`0` all passed, `1` some failed, `2` bad usage.

## Status and known gaps

- Farm dispatch is tested in CI against a one-node Slurm; it has not been run on a large production LSF or Slurm cluster.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- The engine of the AI closed loop: every fix an agent proposes is rerun
  through mregress, and a change is kept only when the regression passes.

## More

- Source: `tools/mregress.py`; example list: `tests/regress/smoke.list`
- Tests: `tests/regress/`, `tests/mregress*.cmake`
- Works with [mplan](../mplan/README.md), [mcov](../mcov/README.md) and [mbug](../mbug/README.md)
