#!/usr/bin/env python3
"""Checks on the repository's generated files (plans/REPO_SIZE_PLAN.md).

    python3 scripts/check_generated.py           # just check-generated
    python3 scripts/check_generated.py --staged  # the pre-commit hook

Default: every committed *.tar.zst unpacks to the one C file it names
(src/<name>.tar.zst -> <name>.c, grammars/*/src/parser.tar.zst -> parser.c),
and no unpacked copy is left beside an archive: the build would use the
copy, and .gitignore keeps it out of commits, so it must be packed
(just pack-generated, or scripts/pack_parser.py) or deleted. Exits 1 on
a problem.

--staged: warns, without failing, when a commit mixes generated files
(linguist-generated in .gitattributes) with hand-written ones other than
their generators, so a regeneration lands in a commit of its own and a
reviewer sees the hand-written change alone.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]

# Hand-written files that legitimately change with generated output: the
# generators themselves and their inputs.
GENERATOR_PREFIXES = ("tools/", "scripts/", "assets/fonts/", "CMakeLists.txt", "justfile",
                      ".gitattributes", ".gitignore")
GENERATOR_SUFFIXES = ("/grammar.js", "/src/scanner.c", "/src/scanner.cc")


def git(*args, stdin=None):
    return subprocess.run(["git", *args], cwd=REPO, input=stdin, capture_output=True,
                          text=True, check=True).stdout


def generated(paths):
    """The subset of paths .gitattributes marks linguist-generated."""
    if not paths:
        return set()
    out = git("check-attr", "--stdin", "-z", "linguist-generated", stdin="\0".join(paths) + "\0")
    fields = out.split("\0")
    return {fields[i] for i in range(0, len(fields) - 2, 3) if fields[i + 2] == "true"}


def check_archives():
    problems = []
    archives = git("ls-files", "-z", "*.tar.zst").split("\0")
    for rel in filter(None, archives):
        archive = REPO / rel
        member = f"{archive.name[:-len('.tar.zst')]}.c"
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run(["cmake", "-E", "tar", "xf", str(archive)], cwd=tmp,
                                    capture_output=True, text=True)
            names = sorted(p.name for p in Path(tmp).iterdir())
            if result.returncode != 0 or names != [member]:
                problems.append(f"{rel}: should unpack to exactly {member}, got {names or result.stderr.strip()}")
        unpacked = archive.with_name(member)
        if unpacked.exists():
            problems.append(f"{unpacked.relative_to(REPO)}: unpacked copy beside {rel}; the build uses it and "
                            "git ignores it -- pack it (just pack-generated) or delete it")
    print(f"checked {len([a for a in archives if a])} archives")
    return problems


def check_staged():
    staged = [p for p in git("diff", "--cached", "--name-only", "-z").split("\0") if p]
    gen = generated(staged)
    other = [p for p in staged if p not in gen
             and not p.startswith(GENERATOR_PREFIXES) and not p.endswith(GENERATOR_SUFFIXES)]
    if gen and other:
        print("warning: this commit mixes generated files with hand-written ones.\n"
              "  Consider committing the regeneration on its own, so review sees the rest alone.\n"
              f"  generated:    {', '.join(sorted(gen)[:5])}{' ...' if len(gen) > 5 else ''}\n"
              f"  hand-written: {', '.join(sorted(other)[:5])}{' ...' if len(other) > 5 else ''}",
              file=sys.stderr)


def main():
    if sys.argv[1:] == ["--staged"]:
        check_staged()
        return 0
    problems = check_archives()
    for p in problems:
        print(p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
