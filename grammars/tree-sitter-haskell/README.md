# tree-sitter-haskell

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Haskell**
(GHC Haskell with its common extensions), compiled into mep. It is
[tree-sitter/tree-sitter-haskell](https://github.com/tree-sitter/tree-sitter-haskell)
0.23.1 (MIT, Copyright (c) 2014 Max Brunsfeld; see `LICENSE`), taken from
the nixpkgs source of `tree-sitter-grammars.tree-sitter-haskell`.
`grammar.js`, the modules it requires (`grammar/*.js`), the external
scanner (`src/scanner.c` with `src/unicode.h`) and the corpus
(`test/corpus/`) are upstream's, unchanged.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just haskell-grammar`, checked byte for byte by
`just grammar-generate-check`); mep's JS engine runs upstream's
`grammar.js` as is. The parse tables match upstream's (12862 states, 537
symbols); the only differences from upstream's committed `src/` are the
ABI (15 rather than 14) and the matching `"reserved"`/`"extra"` keys that
tree-sitter 0.25 writes. Node names, fields and tree shapes are
upstream's.

`queries/highlights.scm` is nvim-treesitter's Haskell query (the one mep
used with the dynamically loaded grammar) adapted to mep's captures: four
of its patterns are impossible for this grammar (fields on the `decl`
supertype, a field written outside its node), which made tree-sitter reject
the whole query, so they are rewritten or dropped, and type variables are
`(type/variable) @type` rather than every variable;
`queries/folds.scm` and `queries/structure.scm` (the structure sidebar's
outline) are mep's.
