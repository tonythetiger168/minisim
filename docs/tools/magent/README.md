# magent — verification agents judged by the engines

`magent` runs AI agents on the minisim engines. A model proposes; msim,
mlint, mcov, mdebug and mregress decide. Nothing the model writes is kept
unless an engine measures it as better, and every run reports those
measurements, so a run can be scored without reading the model's prose.

Free tool, Apache-2.0. Version 0.1.1 (`magent -version`). Python 3; the
default model needs the Anthropic SDK (`pip install anthropic`).

## Install

`cmake --install` puts it on the path as `magent`; from a source tree run
`python3 tools/magent.py`.

## Quick start

```sh
magent ask "why does tb.sv fail?" -show                      # the general agent, read-only
magent chat -write                                           # a conversation that may edit files
magent triage   -results regress.d                           # explain every failure group
magent lintfix  rtl/*.sv -top core -only LAT001,W001 -regress tests.list
magent covclose rtl/*.sv -top core -tb tb/tb.sv -goal line=95,branch=90
```

## Agents

| Agent | What it measures |
|---|---|
| `ask`, `chat` | General agent: every `mmcp` tool plus file search, manual search and the three agents below as sub-jobs. Read-only unless `-write`; every change is reported as a patch |
| `triage` | Failure groups explained, cited locations that exist, tests that pass again after a suggested fix (`-verify`) |
| `lintfix` | Findings removed, findings added (must be 0), still compiles, regression (and equivalence, when available) on every accepted patch |
| `covclose` | Coverage before and after per metric; a new test is kept only if it passes and adds coverage |

## Models

Default `-model claude-opus-5-5` through the Anthropic SDK (`ANTHROPIC_API_KEY`
or `ant auth login`), `-effort` (default `high`). Any OpenAI-compatible
endpoint (DeepSeek, Qwen, vLLM, Ollama, a local server) with
`-api openai -base-url URL -model NAME` and `$MAGENT_API_KEY`.
`-max-steps` bounds the model turns (default 40).

## Safety

The agents never run a shell: they call the engines with argument lists,
inside `-root`, with a time limit per call. Hosted models cost money per turn.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- From three agents to the full AI closed loop: front end (regression,
  lint and CDC, coverage, formal, UPF, SDC), synthesis to timing and power
  closure, then physical implementation to a DRC/LVS-clean GDS. Each stage
  starts only when the one before it is clean.
- HeliosLM as a built-in model, beside Claude and other OpenAI-compatible
  endpoints.
- After v1.0.0: AI-generated HDL, checked by our own lint, simulation and
  formal tools.

## More

- Manual: [docs/AGENTS.md](../../AGENTS.md); tool layer: [mmcp](../mmcp/README.md)
- Source: `tools/magent.py`
- Tests: `tests/magent_test.py`
