#!/bin/sh
# Register mmcp with an MCP client that has a servers.yaml registry and an
# "mcp add" command (NOCA here), then check that the client can list its tools.
#
#   ./setup.sh                   # mmcp in the agent sandbox, project folder /work
#   ./setup.sh host ~/proj       # mmcp on this machine, project folder ~/proj
#
# CLIENT=noca by default; REGISTRY=<file> writes to another registry.
set -eu
where=${1:-agent}
root=${2:-/work}
client=${CLIENT:-noca}
reg=${REGISTRY:+--registry "$REGISTRY"}
summary="minisim verification tools: SystemVerilog simulation (msim), lint and CDC (mlint), coverage (mcov), regressions (mregress), debug queries (mdebug), test plan scoring. JSON results with file and line."
case $where in
  agent) # the stock image has no minisim: build ./Dockerfile and create the sandbox from it
         eval "$client mcp add minisim $reg --command mmcp --execution-host agent --cwd \"$root\" --summary \"\$summary\" -- -root \"$root\"" ;;
  host)  root=$(cd "$root" && pwd)
         eval "$client mcp add minisim $reg --command \"\$(command -v mmcp)\" --execution-host host --cwd \"$root\" --summary \"\$summary\" -- -root \"$root\""
         eval "$client mcp check minisim $reg" ;;
  *) echo "usage: $0 [agent|host] [project folder]" >&2; exit 2 ;;
esac
