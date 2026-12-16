#!/bin/sh
# Dependency audit (plans/DEPENDENCY_REMOVAL_PLAN.md, Phase 0): lists the
# libraries the mep binary links and the programs mep's own code runs, and
# fails on anything scripts/deps-allowlist.txt does not account for.
#
#   scripts/deps-audit.sh [path/to/mep]     (default build/c-dev/mep)
#
# The program scan is a heuristic over src/: argv literals handed to
# job_start/RunProcess/Spawn/posix_spawnp/execvp (and their wrappers), and
# Lua/C/C++ tables that look like an argv (a word followed by a '-flag').
# Tests, smoke drivers and benchmarks are skipped, and so are the language
# servers' vocabulary tables (*_vocab.*, *_core_names.*), whose
# `{"read", "-r", ...}` rows document a builtin's options (or a var's
# arglist) rather than run anything.
set -eu
cd "$(dirname "$0")/.."
bin=${1:-build/c-dev/mep}
allow=scripts/deps-allowlist.txt
status=0

# kind_of TYPE NAME -> prints the kind of the first matching allowlist line, or nothing.
kind_of() {
    while read -r type pattern kind _rest; do
        case "$type" in lib|prog) ;; *) continue ;; esac
        [ "$type" = "$1" ] || continue
        # shellcheck disable=SC2254
        case "$2" in $pattern) echo "$kind"; return ;; esac
    done < "$allow"
}

report() {  # report TYPE NAME
    kind=$(kind_of "$1" "$2")
    if [ -z "$kind" ]; then
        printf '  %-8s %s\n' "UNKNOWN" "$2"
        status=1
    elif [ "$kind" != os ]; then
        printf '  %-8s %s\n' "$kind" "$2"
    fi
}

echo "Linked libraries ($bin):"
if [ ! -f "$bin" ]; then
    echo "deps-audit: missing executable $bin" >&2
    exit 1
else
    case "$(uname -s)" in
        Darwin) listing=$(otool -L "$bin"); libs=$(printf '%s\n' "$listing" | tail -n +2 | awk '{print $1}') ;;
        *) listing=$(ldd "$bin"); libs=$(printf '%s\n' "$listing" | awk '{print $1}') ;;
    esac
    for l in $libs; do
        case "${l##*/}" in
            libstdc++.*|libc++.*|libc++abi.*)
                echo "deps-audit: C++ runtime in mep (mep is C): $l" >&2
                status=1
                continue ;;
        esac
        report lib "$l"
    done
fi

echo "Programs mep's own code runs:"
# src/embed/ holds the Lua chunks and helper scripts (any extension) that
# used to be raw string literals in the .h/.cpp files.
progs=$( { find src -name '*.c' -o -name '*.cpp' -o -name '*.mm' -o -name '*.h'; find src/embed -type f; } | sort -u |
    grep -Ev '(_test|_smoke_main|_vocab|_core_names|prolog_lsp_builtins)\.(c|cpp)$|bench' |
    xargs grep -hvE '^[[:space:]]*//' |
    grep -oE "(job_start|_run|Spawn|SpawnTask|RunProcess|_action|_cmd)\(\s*\{\s*['\"][a-zA-Z0-9_.+/-]+['\"]|\{\s*'[a-z][a-zA-Z0-9_.+-]*'\s*,\s*'-|\{\s*\"[a-z][a-zA-Z0-9_.+-]*\"\s*,\s*\"-|(posix_spawnp|execvp)\([^,\"]*,?\s*\"[a-z][^\"]*\"" |
    grep -oE "['\"][a-zA-Z0-9_.+/-]+['\"]" | tr -d "'\"" | sort -u)
for p in $progs; do report prog "$p"; done

if [ "$status" -ne 0 ]; then
    echo "deps-audit: failed (see the reported dependencies above)"
else
    echo "deps-audit: ok (os entries not listed)"
fi
exit "$status"
