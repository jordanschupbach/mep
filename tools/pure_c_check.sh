#!/usr/bin/env bash
# Compiles (to /dev/null) C files of the pure-C core (plans/PURE_C_SPRINT_PLAN.md S3)
# with the pure-C build's exact flags, without building anything else:
#   tools/pure_c_check.sh src/pure_c/foo.c [more.c ...]
# Needs a configured build/c-dev (`just build-c`, or its cmake line).
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
build=${PURE_C_BUILD:-$repo/build/c-dev}
db=$build/compile_commands.json
[ -f "$db" ] || { echo "no $db: configure build/c-dev first" >&2; exit 2; }
# Borrow the command of a C file in mep_core (lua_env.c) or mep (agent_ui_input.c).
template_core=$(python3 -c '
import json,sys
for e in json.load(open(sys.argv[1])):
    if e["file"].endswith("/src/lua_env.c"): print(e["command"]); break
' "$db")
template_exe=$(python3 -c '
import json,sys
for e in json.load(open(sys.argv[1])):
    if e["file"].endswith("/src/agent_ui_input.c"): print(e["command"]); break
' "$db")
status=0
for f in "$@"; do
    abs=$(cd "$(dirname "$f")" && pwd)/$(basename "$f")
    case $(basename "$f") in main.c|ui_*.c) t=$template_exe ;; *) t=$template_core ;; esac
    cmd=$(printf '%s' "$t" | sed -E "s# -o [^ ]+# -o /dev/null#; s# -c [^ ]+# -c $abs#; s# -MD -MT [^ ]+ -MF [^ ]+# #; s#(ccache )##")
    (cd "$build" && env NIX_HARDENING_ENABLE="$(printf '%s' "${NIX_HARDENING_ENABLE:-}" | tr ' ' '\n' | grep -v fortify | tr '\n' ' ')" bash -c "$cmd") || status=1
done
exit $status
