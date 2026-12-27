#!/usr/bin/env python3
"""The language-server tier of mep's benchmark suite (plans/PERFORMANCE_PLAN.md).

Replays what the editor sends each bundled server while someone types in a file of about
2,000 lines, over the real stdio transport:

  lsp/<lang>/start              spawn -> initialize answered
  lsp/<lang>/open               didOpen -> first documentSymbol answer
  lsp/<lang>/edit               full-text didChange -> documentSymbol answer (what each keystroke queues)
  lsp/<lang>/edit_complete      full-text didChange -> completion answer (what a typed word waits for)
  lsp/<lang>/<request>          one request on an unchanged document
  lsp/<lang>/memory_mb          the server's VmRSS after all of it (Linux)

  tools/bench_lsp.py [--list] [--filter PAT]... [--quick] [--no-record] [--json PATH] [--build-dir DIR] [--jobs N]

--jobs runs N servers at once: good for a smoke run, too noisy for results worth keeping.
"""

import argparse
import concurrent.futures
import json
import os
import re
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench_common as bc  # noqa: E402

BINARY = "lsp_bench"
LINES = 2000
EX, FX, DATA = "examples/language/", "test/fixtures/", "src/bench/data/"
# server -> (languageId, extension, source file)
SERVERS = {
    "ada": ("ada", "adb", FX + "ada/example.adb"), "apl": ("apl", "apl", None),
    "bash": ("sh", "sh", EX + "bash_example.sh"), "c": ("c", "c", DATA + "sample.c.txt"),
    "clojure": ("clojure", "clj", EX + "clojure_example.clj"), "cobol": ("cobol", "cob", None),
    "cpp": ("cpp", "cpp", EX + "cpp_example.cpp"), "crystal": ("crystal", "cr", EX + "crystal_example.cr"),
    "csharp": ("csharp", "cs", EX + "csharp_example.cs"), "d": ("d", "d", EX + "d_example.d"),
    "dart": ("dart", "dart", EX + "dart_example.dart"), "fish": ("fish", "fish", EX + "fish_example.fish"),
    "fortran": ("fortran", "f90", EX + "fortran_example.f90"), "gap": ("gap", "g", EX + "gap_example.g"),
    "go": ("go", "go", EX + "go_example.go"), "haskell": ("haskell", "hs", EX + "haskell_example.hs"),
    "java": ("java", "java", EX + "java_example.java"), "js": ("javascript", "js", EX + "javascript_example.js"),
    "julia": ("julia", "jl", EX + "julia_example.jl"), "kotlin": ("kotlin", "kt", EX + "kotlin_example.kt"),
    "lisp": ("lisp", "lisp", EX + "common_lisp_example.lisp"), "lua": ("lua", "lua", DATA + "sample.lua.txt"),
    "maxima": ("maxima", "mac", EX + "maxima_example.mac"), "mepml": ("mepml", "mepml", DATA + "sample.mepml.txt"),
    "nim": ("nim", "nim", EX + "nim_example.nim"), "nix": ("nix", "nix", EX + "nix_example.nix"),
    "objc": ("objective-c", "m", FX + "objc/Shapes.m"), "ocaml": ("ocaml", "ml", EX + "ocaml_example.ml"),
    "octave": ("octave", "m", EX + "octave_example.m"), "org": ("org", "org", DATA + "sample.org.txt"),
    "pascal": ("pascal", "pas", FX + "pascal/example.pas"), "perl": ("perl", "pl", EX + "perl_example.pl"),
    "php": ("php", "php", EX + "php_example.php"), "prolog": ("prolog", "pl", FX + "prolog/example.pl"),
    "python": ("python", "py", DATA + "sample.py.txt"), "r": ("r", "r", EX + "r_example.r"),
    "ruby": ("ruby", "rb", EX + "ruby_example.rb"), "rust": ("rust", "rs", EX + "rust_example.rs"),
    "scheme": ("scheme", "scm", EX + "scheme_example.scm"), "sql": ("sql", "sql", EX + "sql_example.sql"),
    "swift": ("swift", "swift", FX + "swift/example.swift"), "tcl": ("tcl", "tcl", EX + "tcl_example.tcl"),
    "vb": ("vb", "vb", FX + "vb/Kitchen.vb"), "zig": ("zig", "zig", EX + "zig_example.zig"),
}
# The two languages without a sample file in the repository.
INLINE = {
    "apl": "⍝ mean and deviation of a sample\nmean←{(+/⍵)÷≢⍵}\ndev←{(mean(⍵-mean ⍵)*2)*0.5}\ndata←3 1 4 1 5 9 2 6\n"
           "total←+/data\nmean data\ndev data\n",
    "cobol": "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. PAYROLL.\n       DATA DIVISION.\n"
             "       WORKING-STORAGE SECTION.\n       01  WS-HOURS      PIC 9(3) VALUE 40.\n"
             "       01  WS-RATE       PIC 9(3) VALUE 25.\n       01  WS-GROSS      PIC 9(6).\n"
             "       PROCEDURE DIVISION.\n       MAIN-PARA.\n           MULTIPLY WS-HOURS BY WS-RATE GIVING WS-GROSS.\n"
             "           DISPLAY \"GROSS: \" WS-GROSS.\n           STOP RUN.\n",
}
REQUESTS = [("documentSymbol", "documentSymbolProvider"), ("foldingRange", "foldingRangeProvider"),
            ("hover", "hoverProvider"), ("completion", "completionProvider"), ("definition", "definitionProvider"),
            ("references", "referencesProvider"), ("documentHighlight", "documentHighlightProvider"),
            ("signatureHelp", "signatureHelpProvider"), ("formatting", "documentFormattingProvider"),
            ("semanticTokens/full", "semanticTokensProvider")]


def source(lang):
    """The language's sample repeated to about LINES lines, in whole copies so blocks stay closed."""
    path = SERVERS[lang][2]
    text = INLINE[lang] if path is None else open(os.path.join(bc.REPO, path), encoding="utf-8").read()
    if not text.endswith("\n"):
        text += "\n"
    return text * max(1, round(LINES / text.count("\n")))


def probe_position(text):
    """The middle of the longest identifier near the middle of the file: something every request can chew on."""
    lines = text.split("\n")
    mid = len(lines) // 2
    best = (0, mid, 0)
    for row in range(mid, min(len(lines), mid + 60)):
        for m in re.finditer(r"[A-Za-z_]\w*", lines[row]):
            if len(m[0]) > best[0]:
                best = (len(m[0]), row, m.start() + len(m[0]) // 2)
    return {"line": best[1], "character": len(lines[best[1]][:best[2]].encode("utf-16-le")) // 2}


class Server:
    def __init__(self, binary, cwd):
        self.p = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  cwd=cwd)
        self.buf = b""
        self.next_id = 0

    def send(self, method, params, request=False):
        m = {"jsonrpc": "2.0", "method": method, "params": params}
        if request:
            self.next_id += 1
            m["id"] = self.next_id
        body = json.dumps(m).encode()
        self.p.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.p.stdin.flush()
        return self.next_id

    def _message(self, deadline):
        while True:
            head, sep, rest = self.buf.partition(b"\r\n\r\n")
            if sep:
                n = int(re.search(rb"Content-Length: *(\d+)", head, re.I)[1])
                if len(rest) >= n:
                    self.buf = rest[n:]
                    return rest[:n]
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.p.stdout], [], [], left)[0]:
                raise TimeoutError
            chunk = os.read(self.p.stdout.fileno(), 1 << 20)
            if not chunk:
                raise EOFError("server exited with status %s" % self.p.wait(5))
            self.buf += chunk

    def call(self, method, params, timeout=20.0):
        want = b'"id":%d' % self.send(method, params, True)
        deadline = time.monotonic() + timeout
        while True:
            m = self._message(deadline)
            # Parsing a big answer here must not count as server time: look at its edges first.
            if want in m[:60].replace(b" ", b"") or want in m[-60:].replace(b" ", b""):
                return m
            if b'"method"' not in m[:200] and json.loads(m).get("id") == self.next_id:
                return m

    def memory_mb(self):
        try:
            with open("/proc/%d/status" % self.p.pid) as f:
                return next(int(line.split()[1]) / 1024.0 for line in f if line.startswith("VmRSS:"))
        except (OSError, StopIteration):
            return 0.0

    def close(self):
        self.p.kill()
        self.p.wait()
        self.p.stdin.close()
        self.p.stdout.close()


def run_server(lang, build_dir, quick, wanted):
    """[(scenario, n, ms, extra)] for one server; a failed scenario is reported and ends the run."""
    language_id, ext, _ = SERVERS[lang]
    binary = os.path.join(os.path.abspath(build_dir), "mep-%s-lsp" % lang)
    text = source(lang)
    n = text.count("\n")
    out = []

    def timed(scenario, step, reps, budget):
        if scenario not in ("start", "open") and not wanted(scenario):
            return
        times = []
        started = time.monotonic()
        while len(times) < reps and (len(times) < 3 or time.monotonic() - started < budget):
            t = time.perf_counter()
            step()
            times.append((time.perf_counter() - t) * 1000.0)
        times.sort()
        out.append((scenario, n, times[len(times) // 2],
                    {"min_ms": times[0], "p95_ms": times[max(0, -(-len(times) * 95 // 100) - 1)], "reps": len(times)}))

    with tempfile.TemporaryDirectory(prefix="mep-lsp-bench-") as root:
        uri = "file://%s/bench.%s" % (root, ext)
        with open(os.path.join(root, "bench." + ext), "w", encoding="utf-8") as f:
            f.write(text)
        doc = {"uri": uri}
        servers = []
        where = "start"
        try:
            def start():
                s = Server(binary, root)
                servers.append(s)
                s.caps = json.loads(s.call("initialize", {"processId": None, "rootUri": "file://" + root,
                                                          "capabilities": {}}))["result"]["capabilities"]
                s.send("initialized", {})

            timed("start", start, 3 if quick else 9, 3.0)
            s = servers[-1]
            for extra in servers[:-1]:
                extra.close()
            where = "open"

            def opened(srv):
                srv.send("textDocument/didOpen", {"textDocument": dict(doc, languageId=language_id, version=1, text=text)})
                srv.call("textDocument/documentSymbol", {"textDocument": doc})

            timed("open", lambda: opened(s), 1, 0)
            out[-1] = out[-1][:3] + ({},)
            pos = probe_position(text)
            at = {"textDocument": doc, "position": pos}
            lines = text.split("\n")
            row = pos["line"]
            state = {"v": 1}

            def change():
                state["v"] += 1
                k = state["v"] % 8
                edited = lines[:row] + [lines[row] + " " * k] + lines[row + 1:]
                s.send("textDocument/didChange", {"textDocument": dict(doc, version=state["v"]),
                                                  "contentChanges": [{"text": "\n".join(edited)}]})

            def edit():
                change()
                s.call("textDocument/documentSymbol", {"textDocument": doc})

            def edit_complete():
                change()
                s.call("textDocument/completion", at)

            reps, budget = (5, 0.5) if quick else (25, 2.0)
            where = "edit"
            timed("edit", edit, reps, budget)
            where = "edit_complete"
            timed("edit_complete", edit_complete, reps, budget)
            for name, cap in REQUESTS:
                if not s.caps.get(cap):
                    continue
                where = name.split("/")[0]
                params = dict(at)
                if name == "references":
                    params["context"] = {"includeDeclaration": True}
                elif name == "formatting":
                    params = {"textDocument": doc, "options": {"tabSize": 4, "insertSpaces": True}}
                elif name in ("documentSymbol", "foldingRange", "semanticTokens/full"):
                    params = {"textDocument": doc}
                timed(where, lambda: s.call("textDocument/" + name, params), reps, budget)
            mem = s.memory_mb()
            if mem and wanted("memory_mb"):
                out.append(("memory_mb", int(mem), 0.0, {"memory_mb": mem}))
        except (TimeoutError, EOFError, BrokenPipeError) as e:
            print("bench_lsp: %s failed in '%s': %s" % (lang, where, e or type(e).__name__), file=sys.stderr)
        finally:
            for s in servers:
                if s.p.returncode is None or not s.p.stdin.closed:
                    s.close()
    return [r for r in out if wanted(r[0])]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--filter", action="append", default=[])
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--no-record", action="store_true")
    ap.add_argument("--json", default="")
    ap.add_argument("--build-dir", default=os.path.join(bc.REPO, "build/native"))
    ap.add_argument("--jobs", type=int, default=1)
    args = ap.parse_args()
    langs = [l for l in SERVERS if os.path.exists(os.path.join(args.build_dir, "mep-%s-lsp" % l))]
    if args.list:
        print("\n".join("lsp/" + l for l in langs))
        return 0
    chosen = [l for l in langs if bc.entry_wanted(args.filter, "lsp/" + l)]
    if not chosen:
        print("bench_lsp: no benchmark matches the filter", file=sys.stderr)
        return 0

    def run(lang):
        def wanted(scenario):
            return bc.wanted(args.filter, "lsp/%s/%s" % (lang, scenario)) or bc.wanted(args.filter, "lsp/" + lang)
        return lang, run_server(lang, args.build_dir, args.quick, wanted)

    records = []
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        for lang, results in pool.map(run, chosen):
            for scenario, n, ms, extra in results:
                ident = "lsp/%s/%s" % (lang, scenario)
                print("%-56s n=%-9d %10.3f %s" % (ident, n, extra.get("memory_mb", ms),
                                                  "MB" if scenario == "memory_mb" else "ms"), flush=True)
                records.append(bc.make_record(BINARY, "%s/%s" % (lang, scenario), ident, n, ms, **extra))
    if not args.no_record:
        bc.append_records(bc.HISTORY, records)
    if args.json:
        bc.append_records(args.json, records)
    return 0


if __name__ == "__main__":
    sys.exit(main())
