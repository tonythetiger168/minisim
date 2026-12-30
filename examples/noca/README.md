# minisim with a computer-use agent (NOCA)

`mmcp` works with any MCP client, including computer-use agents such as
[NOCA](https://github.com/NVIDIA/NOCA), which run in a sandbox and drive a
Linux desktop, a browser and a terminal. This folder has:

| File | What it is |
|---|---|
| `servers.yaml` | the registry entry for mmcp, as such a client stores it |
| `setup.sh` | registers mmcp with the client's `mcp add` and checks it |
| `Dockerfile` | the client's agent image with minisim installed, so mmcp can run in the sandbox |
| `task.md` | a sample task to give the agent |
| `gui_smoke.py` | GUI smoke test of the mdebug viewer and its waves, through the agent's browser service |

NOCA is a separate project under its own licences, and its agent image
contains other projects' packages. Use it as an outside program: nothing here
copies or ships any of it, and an image built from `Dockerfile` is for your
own machine only, not to push or hand out.

## mmcp as the agent's tool server

Where mmcp runs decides the setup.

**In the agent's sandbox** (the client's default for a stdio server). The
stock agent image has no minisim, so build one that has:

```sh
docker build -t minisim-agent --build-arg BASE=ghcr.io/nvidia/noca:latest examples/noca
noca sandbox create --name eda --agent-image minisim-agent --pull-policy never --skip-image-verification
examples/noca/setup.sh agent /work        # mmcp -root /work in the sandbox
noca sandbox mcp sync eda
```

**On this machine** (`--execution-host host`). The stock image is enough, the
project stays here, and the client asks you to approve each tool call:

```sh
examples/noca/setup.sh host ~/proj        # registers, then runs "noca mcp check minisim"
```

`noca mcp check minisim` starts mmcp, lists its tools and stops it, with no
agent and no model; it should report `transport: stdio` and 11 tools
(more with add-on tools installed, see [docs/MCP.md](../../docs/MCP.md#add-on-tools)).

Then give the agent a task, for example the one in `task.md`:

```sh
noca task start eda --task-id lint-sim --query "$(cat examples/noca/task.md)"
```

## GUI smoke test

`gui_smoke.py` checks the mdebug viewer the way a user would, by clicking it
in a real browser through the agent's browser service. It needs no model.
It simulates a small counter with `msim -fst`, serves it with
`mdebug -fst -serve`, then checks that:

- the page shows the hierarchy and the signal list;
- clicking `q` selects it, shows its active driver `q <= q + 1` at
  `cnt.sv:2` and its driver list, and adds it to the waves;
- `◀ change` and `change ▶` in the waves move the cursor to 205, 195 and
  205, the times `q` changes;
- the page renders (a screenshot is saved).

The browser service has no key-press call, so inputs that act on Enter (the
waves' "find value") are not covered here.

Run it where the browser runs (the sandbox, or a machine with the browser
service started on its own, see the client's controller documentation):

```sh
python3 examples/noca/gui_smoke.py -url https://127.0.0.1:8001 \
    -token-file $NOCA_SERVICE_AUTH_TOKEN_FILE -ca $NOCA_SERVICE_TLS_CA_FILE -out results/
```

It writes `gui_smoke.json` (each check, pass or fail, the error if any, and
whether the cleanup finished) and `mdebug_waves.png` to `-out`, and exits 0
on pass, 1 on fail, 77 when no browser service is given (a skip is not a
run). Every wait is bounded: mdebug must start serving within
`-startup-timeout` seconds (default 30), and each page state within 20.
Whatever happens, the browser session is closed, mdebug is stopped and the
work folder is removed, and the report is still written.

Tested so far: `noca mcp check` (11 tools) and this GUI test against the
browser controller run from NOCA's source with headless Chromium (13 of 13).
Not run yet: the whole flow in a NOCA sandbox with a model, which needs a
machine that can pull the agent image (trinity's WSL or a cloud pod).
