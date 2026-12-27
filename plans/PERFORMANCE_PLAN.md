# Performance

What mep's speed work of December 2026 measured, changed and left alone. The
suite itself is described in `tools/bench.py`; the recipes are `just bench`,
`bench-compare`, `bench-ab`, `bench-noise` and `bench-smoke`.

Results: `bench_results/baselines/linux-c-before.jsonl` and
`linux-c-after.jsonl`. One machine (Ryzen 9 9955HX, NixOS, Clang 21 Release).
The live tier draws in software on a private Xvfb display, so drawing costs
more there than on a GPU.

## Which build you run matters most

`packages.default` on Linux is the TinyCC build: quick to install, but
unoptimized and drawn in software. `packages.release` is Clang, with
link-time optimization, and took 52 s to build here.

Frame work while typing with real keys, 25 a second:

| file | default package, older version (p50 / p95) | optimized build of this branch (p50 / p95) |
|---|---|---|
| C++, 60,000 lines | 16.7 / 48 ms | 0.5 / 5.7 ms |
| Org, 20,000 lines | 152 / 299 ms | 0.6 / 11.8 ms |
| Markdown, 20,000 lines | 23 / 77 ms | 0.5 / 6.1 ms |

(The two columns differ in version as well as compiler.)

## Findings, by how much they are felt

Target: frames under 8.3 ms at p95. Both columns are optimized Clang builds.

| what | before | after | change |
|---|---|---|---|
| key press to screen, mepml 20k lines | 868 ms | 9 ms | parse and maths reused between edits; old parses freed on a thread |
| key press to screen, Org 20k lines | 60 ms | 8 ms | src-block captures cached, highlighting kept in compact rows |
| key press to screen, a 1 MB line | 60 ms | 18 ms | off-screen text of the line is skipped |
| cursor move, Markdown 20k lines | 13.3 ms | 1.7 ms | two rows patched instead of a rescan |
| worst frame opening C++ 60k lines | 577 ms | 14 ms | first highlight runs in the background |
| startup | 167 ms | 146 ms | built-in Lua compiled on threads while the window opens |
| CPU beside a 10 Hz terminal spinner | 7.4 cores | 0.31 cores | one or two frames per update, not 0.2 s flat out |
| `:g/pat/d`, 60k lines | 5.9 s | 1.1 s | one buffer comparison per undo checkpoint |
| project search, no literal in the pattern | 1005 ms | 104 ms | first-byte filter, loops for single-character repeats |
| vector PDF page, 4x | 2.7 s | 1.0 s | solid insides of shapes filled at once |
| JS Map/Set, 10k keys | 841 ms | 6.5 ms | indexed instead of scanned |
| restyle 5k blocks, 300 CSS rules | 254 ms | 19 ms | rules bucketed by what they can match |
| xlsx save, 20k rows | 237 ms | 138 ms | faster deflate and CRC |

Smaller, everywhere: the tiny string helpers are inlined (about 8% over 112
benchmarks, 2x for most edits of a large buffer).

## Still over target, or not improved

- **Typing in 20k-line Org and mepml files**: frame work at p95 is around
  10 and 15-20 ms, and one key press in twenty takes about 40 ms to show (the
  key-press figures above are medians; Markdown is alike). What is
  left are hooks that rescan the file after a pause: spelling, Org links and
  emphasis, the mepml scan, and the polyglot resync.
- **Opening a 20k-line mepml file** still has a frame of about 0.2 s.
- **Scripted typing in Markdown** (`live/md_20k/frame_typing`) did not improve.
- **First highlight of a large file** takes as long as before. Over 128 KB it
  runs in the background, so text is briefly uncoloured.
- **Idle CPU** did not improve and varies by file, from about 3% to 12% of a
  core. The aim that it not depend on the file is not met.
- **Two row-highlighting steps** (Org, mepml) are about 0.07 ms slower.

## Tried or considered, and not done

- **LTO for development builds**: about 7% faster on top of the inlining, but a
  one-file rebuild takes 30 s instead of 1 s. `MEP_LTO`, on for the release
  package only.
- **PGO**: not tried. It needs a recorded profile kept in step with the code.
- **One undo step for `:g`**: would be faster still, but changes what `u` does.
- **`-march=native`**: ruled out, shipped builds must run elsewhere.

## Reading the numbers

- `compute/fem/*hex8*` cannot be compared across the two baselines: their mesh
  was made coarser in between, to finish in reasonable time.
- `idle_cpu_ms_per_s` and `live/startup` in `linux-c-before` came from timers
  too coarse to use (1 s and 20 ms steps). The startup figures above were taken
  again with finer ones, alternating the builds.
- Another program using the CPU is easily mistaken for a regression. Compare
  with `just bench-ab`, which alternates the builds. Quiet-machine noise has a
  median of 2.7%; `bench_results/noise.json` has it per benchmark.
- `live/cpp_2k/frame_typing` rose from 0.7 to 2.3 ms while typing with real keys
  did not change. The likely reason is that frames are further apart now, so
  periodic hooks land inside the measured ones.

## Checks behind the changes

- The 192 checks of the `just test` list pass.
- Regex: 400,000 random patterns match as before. Rasterizer: 5,868 renders of
  real PDF and SVG files are identical pixel for pixel. JS Map: 12,000 random
  operations agree. CSS: 12,941 rule matches agree with testing every rule.

## Not covered

TeX compiles, Org export, 3D model loading, AAC, macros, visual block and
reload have no benchmark yet. Nothing was measured on a GPU.

## Found on the way

CAD: a second hole in a plate, or a hole through a longer one, fails with "not
a valid solid". That is a bug rather than a speed problem; not fixed here.
