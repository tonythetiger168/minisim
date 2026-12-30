#!/bin/sh
# Register mmcp with an MCP client that has a servers.yaml registry and an
# "mcp add" command (NOCA here), then check that the client can list its tools.
#
#   ./setup.sh                   # mmcp in the agent sandbox, project folder /work
#   ./setup.sh host ~/proj       # mmcp on this machine, project folder ~/proj
#
# CLIENT=<program> (default noca) is run as one program, never through a shell;
# REGISTRY=<file> writes to another registry. Every value is passed as one
# argument, unchanged: nothing here is parsed again as shell syntax.
set -eu
where=${1:-agent}
root=${2:-/work}
client=${CLIENT:-noca}
summary="minisim verification tools: SystemVerilog simulation (msim), lint and CDC (mlint), coverage (mcov), regressions (mregress), debug queries (mdebug), test plan scoring. JSON results with file and line."

case $where in
  agent) # the stock image has no minisim: build ./Dockerfile and create the sandbox from it
         cmd=mmcp ;;
  host)  root=$(cd -- "$root" && pwd)
         cmd=$(command -v mmcp) || { echo "setup.sh: mmcp is not on PATH" >&2; exit 1; } ;;
  *)     echo "usage: $0 [agent|host] [project folder]" >&2; exit 2 ;;
esac

set -- mcp add minisim
if [ -n "${REGISTRY:-}" ]; then set -- "$@" --registry "$REGISTRY"; fi
set -- "$@" --command "$cmd" --execution-host "$where" --cwd "$root" --summary "$summary" -- -root "$root"
"$client" "$@"

if [ "$where" = host ]; then
  set -- mcp check minisim
  if [ -n "${REGISTRY:-}" ]; then set -- "$@" --registry "$REGISTRY"; fi
  "$client" "$@"
fi
