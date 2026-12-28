# mplan — verification planning and tracking

`mplan` tracks a verification plan against the regressions: which features
are proven, by which tests, coverage and assertions, how that moves over
time, and what the failures are. `mplan serve` is a shared dashboard for many
plans and many people; CI uploads to it with `mplan push`.

Free tool, Apache-2.0. Version 0.1.1 (`mplan -version`). Python 3, standard
library only.

## Install

`cmake --install` puts `mplan` and `mplan_serve` on the path; from a source
tree run `python3 tools/mplan.py`.

## The plan file

```
plan uart "UART verification plan"
  owner: tony
  goal: 100
  feature tx "Transmit path" weight=2 owner=alice
    test   uart_tx_*                # mregress test names
    line   rtl/uart_tx.sv goal=95   # code coverage (also branch, toggle, cond, fsm)
    cover  tb.cg_tx                 # a covergroup type, or type.item
    assert tb.dut.u_tx              # the assertions in that scope
    feature parity "Parity"
      test uart_parity_*
```

## Quick start

```sh
mregress tests.list -cov -plan uart.mplan        # regress, then score the plan
mplan report uart.mplan -results regress.d -cov cov.json -o plan.d -gate
mplan triage -results regress.d -plan uart.mplan # only the failure buckets
mplan trend  plan.d/history.jsonl                # score, tests and coverage per snapshot
mplan init   -results regress.d -o draft.mplan   # a starting plan from an existing regression
mplan rank   -results regress.d -keep keep.list  # what each test adds; the redundant ones
mplan serve  -root /srv/mplan -users users.txt   # dashboard
mplan push   http://host:8080 plan.d -project uart
```

## Commands

| Command | What it does |
|---|---|
| `check` | Read and validate a plan |
| `report` | Score every feature (weighted, goal per metric), write `plan.json` and one `plan.html`, append to `history.jsonl`; `-gate`, `-min-score`, `-fail-on-new` make it a CI gate; `-reqs` / `-trace` for requirement traceability |
| `triage` | Bucket failures by signature: new, recurring, flaky, fixed; rules files mark buckets known or waived and attach bug ids |
| `trend` | Progress over the snapshots |
| `init` | Draft a plan from a regression or a requirements CSV |
| `rank` | Coverage each test adds; redundant tests |
| `serve`, `push` | The dashboard server (token users with read / write / admin roles) and the upload from CI |

## Status and known gaps

- Farm dispatch (through mregress) has not been run on a large production cluster.
- The dashboard server has not yet been used by a team in production.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- The plan becomes the goal of the AI closed loop: an agent works until
  every feature in the plan is covered and passing.

## More

- Manual: [docs/MPLAN.md](../../MPLAN.md)
- Source: `tools/mplan.py`, `tools/mplan_serve.py`
- Tests: `tests/plan/`, `tests/mplan.cmake`
