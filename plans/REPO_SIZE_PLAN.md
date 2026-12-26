# Repository size plan

Generated files are ~84% of all lines ever changed in this repository, and the
largest commits ("Add language tooling", "Add language support", ...) are 95%+
generated. Three groups dominate the working tree:

| Group | Tracked size |
|---|---|
| Tree-sitter `grammars/*/src/parser.c` (24 not yet packed) | ~38 MB |
| Embedded fonts `src/*font_data*.h` | ~40 MB |
| LSP vocabulary tables `src/*_lsp_*` (16 files > 200 KB) | ~24 MB |

## Steps

- [x] 1. Mark generated files `linguist-generated` in `.gitattributes`, so
      GitHub collapses them in PR diffs.
- [x] 2. Pack every remaining tree-sitter `parser.c` as `parser.tar.zst`
      (drop the 5 MB threshold in `scripts/pack_parser.py`).
- [x] 3. Pack the large generated LSP vocabulary sources the same way and
      unpack them at build time.
- [x] 4. Commit fonts as binary `.ttf`/`.otf` and generate the C arrays at
      build time instead of committing hex headers.
- [x] 5. Keep regenerated output in its own commits: `just install-hooks`
      enables a pre-commit hook that warns when a commit mixes generated
      files with hand-written ones; `just check-generated` checks every
      archive unpacks and no stray unpacked copy is left (no CI yet to run
      it; `just grammar-generate-check` covers the grammars' generator).
- [ ] 6. (Destructive, needs sign-off) Rewrite history with `git filter-repo`
      to drop old uncompressed blobs; force-push. Until then, clone with
      `git clone --filter=blob:none`.

Each step lands as its own commit and must build (`cmake --build`) and pass
the affected tests before the next starts.
