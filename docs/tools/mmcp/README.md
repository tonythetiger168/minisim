# mmcp — the minisim engines as MCP tools

`mmcp` is a [Model Context Protocol](https://modelcontextprotocol.io) server.
Any agent that speaks MCP (Claude Code, Claude Desktop, Cursor, VS Code, or
an agent on another model through an MCP client) can run msim, mlint, mcov,
mdebug, mregress and mplan through it and read each result as one JSON
object instead of scraping logs.

Free tool, Apache-2.0. Version 0.1.1 (`mmcp -version`). Python 3, standard
library only.

## Install

`cmake --install` puts it on the path as `mmcp`; from a source tree run
`python3 tools/mmcp.py`.

## Quick start

```sh
claude mcp add minisim -- mmcp -root .          # Claude Code, from the project directory
mmcp -list                                      # every tool and its input schema
mmcp -call msim_run '{"files": ["rtl/alu.sv", "tb/tb.sv"], "top": "tb"}'   # one call, no agent
```

Other clients take a server entry such as
`{"mcpServers": {"minisim": {"command": "mmcp", "args": ["-root", "/path/to/project"]}}}`.

## Tools

| Tool | Runs |
|---|---|
| `minisim_info` | Which programs were found, the msim version, the root |
| `msim_run` | `msim`: status, error lines with file and line, UVM counts, log tail, coverage / waveform paths |
| `mlint_check` | `mlint -json`: every finding |
| `mcov_report` | `mcov`: coverage per metric |
| `mdebug_query` | `mdebug -script`: drivers, loads, values, traces |
| `mregress_run` | `mregress`: pass / fail counts and failure groups |
| `mplan_report` | `mplan`: feature scores |
| `read_file` | A range of lines of a log or report |

Add-on tool packages register more tools as plug-ins (Python files in
`<prefix>/share/minisim/mcp/`, `$MINISIM_MCP_PLUGINS` or `-plugin DIR`); each
plug-in program checks its own licence.

## Safety

Every path is relative to `-root` (default: the current directory) and must
stay inside it. Commands run without a shell, one argument per list item.
Outputs go under `<root>/.mmcp/` unless a call names them.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Every minisim tool, free and licensed, exposed as an MCP tool, so one
  agent can drive the whole flow from RTL to GDS.

## More

- Manual: [docs/MCP.md](../../MCP.md); agents built on it: [magent](../magent/README.md)
- Source: `tools/mmcp.py`
- Tests: `tests/mmcp_test.py`
