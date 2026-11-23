# tree-sitter-perl

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Perl 5**,
compiled into mep. It is
[tree-sitter-perl/tree-sitter-perl](https://github.com/tree-sitter-perl/tree-sitter-perl)
2.1.2 (MIT, Copyright (c) 2025 Avishai "Veesh" Goldman; see `LICENSE`).
`grammar.js`, `lib/`, `src/scanner.c`, `src/bsearch.h`, `src/tsp_*.h` and
the corpus are upstream's, unchanged; the corpus files gained a `.txt`
extension (mep's corpus runner reads `test/corpus/*.txt`).

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just perl-grammar`, checked byte for byte by
`just grammar-generate-check`). `grammar.json` is byte-identical to
upstream's and `parser.c` matches upstream's release apart from its header
line, so node names, fields and tree shapes are upstream's and queries and
tools written for it work unchanged. Its 343 corpus cases pass
(`mep-ts-corpus-test perl`; the runner learned upstream's `:error` and
`:skip` case attributes for them).

Before it was compiled in, mep loaded Perl as an optional dynamic grammar
from nixpkgs (a different grammar, ganezdragon's); its highlight query in
`src/treesitter_queries.h` was replaced by the one here.

## Queries

* `queries/highlights.scm` -- mep's own, in the capture names
  `mep.ts_capture_hl` resolves (upstream's is written for Neovim):
  `use`/`package`, control keywords, `sub`/`method`, `my`/`our`/`local`,
  word operators, numbers, strings, heredocs, regexes and their
  modifiers, sub definitions, calls, method calls and class-name invocants,
  builtins, special and `$self` variables, signatures, POD, `__END__` and
  `__DATA__`.
* `queries/folds.scm` -- upstream's: POD, comment runs, heredocs, subs and
  methods, block packages and classes, compound statements, `eval` and
  `try` blocks, anonymous subs, arrays and hashes.
* `queries/structure.scm` -- the outline: `package` (statement and block
  forms), `class`, subs and methods.

`.pl` is also Prolog's extension; the grammar is used for every `.pl`,
`.pm` and `.t` file until a Prolog grammar claims the Prolog ones
(`src/pl_dialect.h` tells them apart).

## Users

* highlighting, folding and the outline for `.pl`, `.pm` and `.t` files
  (`src/treesitter.cpp`); datamunge's generated 76,000-line binding parses
  without an error in about 50 ms, and a screenful's highlights take about
  a millisecond;
* `mep-perl-lsp` (`src/perl_lsp*.cpp`), the Perl language server, for its
  declarations, POD, types and syntax errors;
* the Perl formatter (`src/perl_format.cpp`), which re-indents from the
  tree and checks its output parses to the same tokens.
