# Verification agents: `magent`

`magent ask` and `magent chat` are the general minisim agent: a request in
plain language, in any language, and the agent drives the engines itself
(next section). `magent` also runs three single-purpose agents on the minisim
engines. In each, a model proposes
and an engine decides: nothing the model writes is kept unless msim, mlint,
mcov or mregress measures it as better, and the report gives those
measurements, so a run can be scored without reading the model's prose.

```sh
magent triage   -results regress.d                          # explain each failure group
magent lintfix  rtl/*.sv -top core -only LAT001,W001 -regress tests.list
magent covclose rtl/*.sv -tb tb/tb.sv -tb-top tb -goal line=100,branch=95
magent fix      rtl/*.sv -top core -regress tests.list -cov-goal line=95   # the closed loop
```

The model calls the same tools as any MCP client of `mmcp` (docs/MCP.md),
plus a few of the agent's own (`submit_triage`, `edit_file`, `add_test`,
`finish`). Files are read and written only under `-root` (default `.`).
Every run writes its work under `<root>/.mmcp/`; `-o report.json` saves the
report and prints its metrics, `-log turns.jsonl` records each model turn.

## Models

| Option | Model |
|---|---|
| (default) `-model claude-opus-5-5` | Claude through the Anthropic SDK (`pip install anthropic`); credentials from `ANTHROPIC_API_KEY` or `ant auth login` |
| `-api openai -base-url URL -model NAME` | any OpenAI-compatible endpoint: DeepSeek, Qwen, vLLM, Ollama, a local HeliosLM server; key from `MAGENT_API_KEY` |
| `-model helioslm` | HeliosLM on an OpenAI-compatible server (llama-server `--jinja`, vLLM): `http://127.0.0.1:8080/v1` unless `HELIOSLM_URL` says otherwise; `HELIOSLM_MODEL`, `HELIOSLM_API_KEY` |

`-effort` sets the Claude effort level (default `high`), `-max-steps` the
number of model turns (default 40).

A plug-in can name models: `magent_models()` returns `{name: {api,
base_url, model, key_env}}`, and `-model name` then needs no `-api` or
`-base-url` (the key comes from the variable `key_env` names when
`MAGENT_API_KEY` is not set).

## ask and chat: the general agent

```sh
magent ask "這個 testbench 為什麼失敗? tb/top_tb.sv" -show
magent ask -write "lint rtl/ and fix what is safe, then rerun tests/smoke.list" -o run.json
echo "summarise the coverage of cov/*.db" | magent ask -
magent chat -write -api openai -base-url http://localhost:8000/v1 -model helioslm
```

One request (`ask`) or a conversation (`chat`, one line per request; `/patch`
shows the changes so far, `/tools` the tools, `/exit` leaves). The model
gets:

- every tool `mmcp` lists in this installation: `msim_run`, `mlint_check`,
  `mcov_report`, `mdebug_query`, `mregress_run`, `mplan_report`, `read_file`,
  `minisim_info`, and plug-in tools such as the paid sign-off tools when they
  are installed (each program checks its own licence);
- `find_files`: glob plus an optional regex on the contents;
- `search_docs`: BM25 over the minisim manuals (the msupport index), from
  `docs/` in a source tree or `share/minisim/manuals` when installed; more
  with `-docs DIR` or `$MINISIM_DOCS`;
- `run_agent`: `triage`, `lintfix` or `covclose` below, as a sub-job with
  its own model conversation, returning that agent's JSON report;
- with `-write` only: `write_file` and `edit_file` (exact, unique
  replacement), and `lintfix` sub-jobs apply their accepted edits.

Without `-write` the agent cannot change a file; it shows a change as a diff
in its answer. With `-write` every file it touches is remembered before the
first change, and the report has the unified diff (`patch`), the files
`changed` and each sub-job's metrics. `ask` prints the answer; `-o` saves the
report; `-show` prints each tool call on stderr as it happens. The agent
answers in the language of the request. It never runs a shell, and every
path stays under `-root`.

## triage

Input: an mregress output directory. For each failure group (most runs
first, `-max-groups`, default 10) the model reads the logs and sources, may
query mdebug, and submits a category (`design_bug`, `testbench_bug`,
`tool_bug`, `environment`, `flaky`, `unknown`), the root cause, the file and
line with the quoted text, the evidence and a suggested fix.

Measured: groups diagnosed; cited locations that exist and whose quote is
at that line (`locations_valid`). With `-labels known.json`
(`{"<group signature>": {"category": ..., "file": ..., "line": N}}`), also
`category_correct` and `location_correct` (within 3 lines): run it on a set
of known bugs to compare models or prompts.

## lintfix

Input: design files and top; `-only` narrows the rules. The agent works on a
copy of the root. Each `edit_file` (an exact old / new replacement) is
checked at once and undone unless all of these hold:

- mlint: at least one of the original findings is gone and no new one appears
- msim: the design still elaborates
- `-regress LIST`: the test list fails no more tests than before the edits
  (paths in the list relative to the root, so they work in the copy)
- mequiv, when installed and not `-no-equiv`: the edited RTL is equivalent to
  the original, unless the edit says `functional_change` (a real bug fix,
  such as a latch or a truncation)

Output: `lintfix.patch` (unified diff) and the accepted and rejected edits
with each verdict; `-apply` copies the accepted files back. Measured:
findings before, removed, added (always 0 for accepted edits), compiles,
regression and equivalence, edits accepted / rejected.

## covclose

Input: design files, an existing passing testbench (`-tb`, top `-tb-top`)
and a goal (`-goal line=100,branch=100`). The model gets the coverage and
the uncovered lines and branch outcomes, and writes whole new testbenches
with `add_test` (at most `-rounds`). Each is simulated with coverage and kept
only when it passes and covers something new; the rest are deleted.

Output: the kept tests under the work directory, the merged coverage
database, and what the model says is unreachable. Measured: coverage before
and after (line, branch, condition, FSM, functional, assertion), tests kept
and dropped. Toggle coverage is not scored: it is named by hierarchy, so a
new testbench top would count as new toggles. The testbenches themselves are
left out of the score (`-exclude` to change that).

## fix: the closed loop

`magent fix` changes the design until every gate passes. A gate is one
engine's verdict on the whole design, measured in a fixed order:

| gate | passes when | engine |
|---|---|---|
| `regress` | every test of the `-regress` lists passes | mregress, msim |
| `lint` | no mlint error or warning (lint, CDC / RDC; the UPF rules with `-upf FILE`) | mlint |
| `coverage` | merged coverage of the regression meets `-cov-goal` (only with it) | mcov |

Installed add-ons add more gates after these (synthesis, gate-level
simulation, timing and power in every corner, FPGA, analog, DFT, place and
route, physical checks); `magent fix -h` lists their options, and the
report names every gate that ran. All gates whose tools are installed run;
`-stages regress,lint` keeps only those named.

The agent works on a copy of the root. It gets the state of every gate and
the failures of the first one that fails (failure groups with the log tail,
findings, uncovered items), studies them with the engines, and changes the
design with `edit_files` (exact old / new replacements in the design files,
applied together). The coverage gate also offers `add_test`, which adds a
new testbench to the first list. Each change is measured by every gate, in
order, and kept only when

- no gate that passed before fails now,
- no functional gate (the regression, and the add-ons' simulation,
  equivalence and physical checks) fails more than before, and
- the first gate whose score changed went up (the regression fails fewer
  runs, lint has fewer findings, coverage is closer to the goal ...).

Otherwise it is undone; measuring stops at the first gate that loses, so a
bad change costs only the gates before it. Only the design files (and tests
the agent added) can be changed: tests, lists, constraints and waivers
cannot, so a gate cannot be passed by weakening it. The loop ends when every
gate passes (a design that already passes costs no model call), when the
model calls `finish` with what is left and why, or after `-max-steps` turns
(default 80).

Output: `fix.patch`, every gate before and after (status `pass`, `fail`,
`skipped` or `not_run`), the accepted and rejected changes with each
measurement, and a manifest (the gates, design files, lists and the number
of runs of the first regression); `-apply` copies the changed files back.

`closed` is true only when every gate of the run has status `pass` (a gate
that cannot run here is `skipped`, never passed), every run of the first
regression still runs, and no file other than the design files and the
tests the agent added changed (sha256 of each, before and after; a list may
only grow). A gate that ran may not become skipped through a change.
`scope` says what `closed` covers: `stages`, `skipped`, `not_included`
(gates the installed add-ons know but this run left out, for want of an
input such as a coverage goal or constraints, or by `-stages`), and
`full_flow`, true only when nothing was left out. Exit status 0 when closed,
1 when not.

### Gates from plug-ins

An mmcp plug-in (docs/MCP.md) can add gates: beside `register(srv)` it
defines `magent_gates(ctx, a)`, returning gate objects, and optionally
`magent_args(parser)` for its options and `magent_gate_names()`, every gate
it can add (so a run that leaves one out is not a full flow). A gate has a `name`, `strict` (its score may never go down), the mmcp `tools`
the model may call to study it, and `measure(ctx)`, returning `pass`,
`score` (higher is better), `summary` and `failures`, or `skipped` with a
reason when it cannot run here (a gate whose program is not installed should
be returned as skipped, not left out, so the run cannot close without it). `local_tools(ctx)` may give the model tools
of the gate's own that change something through `ctx.attempt(apply, undo,
reason, what)`, so the change is judged like an edit. `ctx` has the copy's
server (`ctx.srv`), the design files, the top, the lists, a cache shared by
the gates of one measurement (`ctx.cache["regress"]` holds the regression
result) and `ctx.derive_list(files, extra_args)`, which rewrites the lists to
run the same tests on another view of the design, such as a netlist and its
cell models.

## improve: self-improvement (RSI)

Every agent (`ask`/`chat`, `triage`, `lintfix`, `covclose`, `fix`, and the
msupport desks) reads a **playbook**: lessons from earlier runs, appended to
its instructions. Playbooks live in the playbook directory (`-playbooks`,
`$MAGENT_PLAYBOOKS`, default `~/.minisim/magent/playbooks`): `<agent>.md`,
and `support-<product>.md` or `support.md` for msupport. Each run appends a
line to `history.jsonl` there (agent, model, score, metrics, which playbook);
`-no-playbook` and `-no-history` turn either off for one run.

```
magent improve [-agent fix,lintfix] [-bench tasks.json] [-tasks REGEX] [-rounds 3] [-holdout 0.34]
               [-repeats 3] [-min-holdout 1] [-max-model-calls 500] [-max-seconds 3600] [-jobs 4] [-apply]
```

`magent improve` changes playbooks only when the engines say they help. It
is shadow by default: without `-apply` it writes nothing.

1. Each agent's tasks are split by a stable hash into learning and held-out
   tasks. Every task runs in a fresh copy of its tree with the current
   playbook, `-repeats` times (a task's score is its worst run, and each
   fix gate's status its worst too). The score, 0 to 1, comes from the
   engines' report (fix: closed, or half the share of passing gates;
   lintfix: findings removed, 0 if any was added; covclose: the goal, or how
   near; triage: labels right, or groups diagnosed; ask and support: the
   task's `expect` and `reject` patterns). The gates themselves (regression,
   lint, coverage, and the add-ons' synthesis, timing, DRC, LVS ...) are the
   task's own and never change; a playbook only changes what the agent
   tries.
2. The improver model (the coach) reads the learning runs (score, metrics,
   the end of each log) and proposes a whole new playbook, at most
   `-max-playbook` characters, without naming tasks or answers.
3. The tasks run again. A proposal is adopted only if **no task scores lower
   and no gate that passed stops passing**, on the learning and the held-out
   tasks alike (a gain on one task never pays for a loss on another), the
   learning tasks do better (more solved, then a higher mean score, then
   fewer model calls), and the agent has at least `-min-holdout` held-out
   tasks. Without enough held-out tasks a proposal that passes everything
   else is written as `<agent>.candidate.md`, a candidate for a person to
   look at, and not adopted.
4. This repeats `-rounds` times per agent, stopping early once every task
   is solved at the lowest cost, or when the run's budget is spent:
   `-max-model-calls` (default 500) and `-max-seconds` (default 3600) count
   every task, repeat and proposal together, and nothing is adopted once
   either is reached.

The coach has a playbook of its own (`improve.md`). After a run it reads
every proposal it made, with whether each was adopted and why not, and
writes `improve.candidate.md`. The next run A/B tests it: for the first
round, the current and the candidate coach each propose, both proposals go
through the same check, and the candidate becomes `improve.md` only if its
proposal is adopted where the current coach's is not, or does better with
no task worse. Either way the candidate file is then removed.

The report records, for every task, a hash of its definition and of every
file of its tree, the playbook hash of each proposal, and the model calls
and seconds spent.

Tasks are JSON lists: `{"id", "agent", "dir"` (a tree copied for each run),
`"args"` (the agent's arguments; `{root}` is the copy), optional `"expect"` /
`"reject"` regexes, `"plugins"`, and for msupport `"product"` and
`"question"`}. With no `-bench` it uses the tasks that ship with magent
(`share/minisim/agent/bench`; `tests/agent_bench` in the source tree): two
fix bugs, two lint findings, one coverage goal and three questions on the
manuals. A plug-in adds its own with `magent_bench()`.

The model is never trusted to grade itself. Only the engines' measurements
decide what is kept, and the held-out tasks catch a playbook that fits only
the tasks it learned from. Benchmark runs do not go into `history.jsonl`.

## Cost and safety

Each model turn is a paid request when the model is a hosted one. The agents
never run a shell: they call the engines with argument lists, inside the
root, with the time limit of `-timeout` per call.
