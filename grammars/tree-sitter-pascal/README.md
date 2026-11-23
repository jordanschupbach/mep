# tree-sitter-pascal

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Pascal**
(Free Pascal and Delphi), compiled into mep. It is
[Isopod/tree-sitter-pascal](https://github.com/Isopod/tree-sitter-pascal)
0.10.3 (commit 3a274dc; MIT, Copyright (c) 2018 Benjamin Gray; see
`LICENSE`). `grammar.js` and the corpus (`test/corpus/`) are upstream's,
with two changes, each marked `mep:` in `grammar.js`:

* a variable or constant declaration is followed only by the hints a
  variable takes (`cvar`, `external`, `public [name]`, `export`,
  `deprecated`, `experimental`, `platform`, `unimplemented`), not by every
  routine directive: upstream's rule made the next variable's name a
  keyword when it was spelled like one (`Message: String;`, `Name: String;`
  after another variable failed to parse). The hints are still
  `procAttribute` nodes.
* Free Pascal's `is nested` after a procedural type
  (`TCallback = function(A: Double): Double is nested;`), a `kNested`
  token.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just pascal-grammar`, checked byte for byte by
`just grammar-generate-check`). Node names, fields and tree shapes are
upstream's. All corpus cases pass (`mep-ts-corpus-test pascal`).

`queries/highlights.scm`, `queries/folds.scm` and `queries/structure.scm`
(the structure sidebar's outline) are mep's; upstream's `highlights.scm`
captured every identifier last and guessed constants from their spelling.
