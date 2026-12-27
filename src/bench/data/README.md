Frozen inputs for the benchmark suite (`just bench`). They are copies of files from this
repository taken on 2026-12-27, kept apart from the originals so that editing those does not
move benchmark results. Do not update them: a changed input makes old results incomparable.
If one has to change, bump `BENCH_FIXTURES` in `src/bench_util.c` and `FIXTURES` in
`tools/bench_common.py`. The `.txt` suffix keeps formatters, linters and search away.
