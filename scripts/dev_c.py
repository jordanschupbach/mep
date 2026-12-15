#!/usr/bin/env python3
"""Fast C-only development builds. Ninja owns incremental reconfiguration."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def configure(directory, tcc):
    subprocess.run(["cmake", "--fresh", "-S", ROOT, "-B", directory, "-G", "Ninja",
                    "-DCMAKE_BUILD_TYPE=Dev", "-DMEP_CXX=OFF", "-DCMAKE_C_COMPILER=" + tcc],
                   check=True)


def benchmark(parent, tcc, jobs, trials, targets):
    from statistics import median
    from tempfile import TemporaryDirectory
    from time import perf_counter

    # Never clean the working development tree or touch the source timestamps.
    parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix="bench-c-", dir=parent) as directory:
        start = perf_counter()
        configure(directory, tcc)
        print(f"Configure {perf_counter() - start:.3f}s, {jobs} jobs, {trials} trials", flush=True)
        ninja = ["ninja", "-C", directory]
        scopes = [targets] if targets else [
            ["mep_c"], ["mep_core"], ["mep-unit-tests"], DEFAULT_BUILD,
            [*DEFAULT_BUILD, "mep-unit-tests"],
        ]
        for scope in scopes:
            for clean in (True, False):
                times = []
                for _ in range(trials):
                    if clean:
                        subprocess.run([*ninja, "-t", "clean", *scope], check=True, stdout=subprocess.DEVNULL)
                    start = perf_counter()
                    result = subprocess.run([*ninja, "-j", str(jobs), *scope], stdout=subprocess.PIPE)
                    if result.returncode:
                        sys.stderr.buffer.write(result.stdout)
                        result.check_returncode()
                    times.append(perf_counter() - start)
                label = "clean" if clean else "no-op"
                print(f"{label:5} {median(times):.3f}s median "
                      f"({min(times):.3f}–{max(times):.3f}s)  {' '.join(scope)}", flush=True)


DEFAULT_BUILD = ["mep", "mep-c-objects"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--test", action="store_true", help="run the selected CTest binaries after building")
    parser.add_argument("--benchmark", type=int, metavar="TRIALS", help="time isolated clean and no-op builds")
    parser.add_argument("--clean-first", action="store_true")
    parser.add_argument("-j", "--jobs", type=int, default=os.getenv("JOBS") or None)
    parser.add_argument("targets", nargs="*")
    args = parser.parse_args()
    cpus = len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count() or 1
    jobs = args.jobs if args.jobs is not None else min(cpus, 32)
    if jobs < 1:
        parser.error("jobs must be positive")
    directory = ROOT / "build" / "c-dev"
    stamp = directory / ".dev-configure"
    # A configured tree can still be used from an editor outside the dev shell.
    previous = stamp.read_text().splitlines() if stamp.exists() else []
    tcc = shutil.which(os.environ.get("TCC", "tcc"))
    if not tcc and "TCC" not in os.environ:
        tcc = shutil.which(previous[0] if previous else os.getenv("MEP_CACHED_TCC", ""))
    if not tcc:
        parser.error("TinyCC is required. Enter nix develop or set TCC to the path of tcc.")
    if args.benchmark is not None:
        if args.benchmark < 1 or args.test or args.clean_first:
            parser.error("--benchmark requires a positive trial count and cannot be combined with --test or --clean-first")
        return benchmark(directory.parent, tcc, jobs, args.benchmark, args.targets)
    env = os.environ
    settings = [env.get(k, "") for k in ("NIX_CFLAGS_COMPILE", "NIX_LDFLAGS", "CFLAGS", "LDFLAGS")]
    signature = [tcc, hashlib.sha256(repr(settings).encode()).hexdigest()]
    if previous != signature or not (directory / "build.ninja").exists():
        configure(directory, tcc)
        stamp.write_text("\n".join(signature) + "\n")

    targets = args.targets or (["mep-unit-tests"] if args.test else DEFAULT_BUILD)
    ninja = ["ninja", "-C", directory]
    if args.clean_first:
        subprocess.run([*ninja, "-t", "clean", *targets], check=True)
    subprocess.run([*ninja, "-j", str(jobs), *targets], check=True)
    if targets == ["mep"]:
        remaining = (directory / "cxx_remaining.txt").read_text().splitlines()
        print(f"{len(remaining)} C++ sources remaining in the editor")
    if args.test:
        cmd = ["ctest", "--test-dir", directory, "--output-on-failure", "--no-tests=error",
               "-j", str(args.jobs or min(cpus, 8))]
        if args.targets:
            cmd += ["-R", "^(" + "|".join(map(re.escape, args.targets)) + ")$"]
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
