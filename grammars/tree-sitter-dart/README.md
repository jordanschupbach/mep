# tree-sitter-dart

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Dart**,
compiled into mep. It is
[UserNobody14/tree-sitter-dart](https://github.com/UserNobody14/tree-sitter-dart)
at commit 0fc19c3 (`0fc19c3a57b1109802af41d2b8f60d8835c5da3a`, packaged in
nixpkgs as 0-unstable-2026-03-14; MIT, Copyright (c) 2020-2023
UserNobody14 and others; see `LICENSE`). `grammar.js`, `src/scanner.c` and
the corpus (`test/corpus/`) are upstream's, with three changes, each marked
`mep:` in `grammar.js`:

* `library;` without a name (Dart 2.19's unnamed library directive, which
  generated bindings such as datamunge's start with) parses: the name in
  `library_name` is optional.
* `Function()` as an object pattern (`case Function() => ...` in a switch
  expression) parses: upstream only allowed a type identifier there, and
  `Function` is a keyword token of its own. It comes out as an
  `object_pattern` like any other.
* Labeled statements (`outer: for (...) { ... break outer; }`), which
  upstream had commented out, are a `labeled_statement` node.

Two conflict entries were added for the last two. `test/corpus/mep.txt`
covers all three.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just dart-grammar`, checked byte for byte by
`just grammar-generate-check`; the output is also byte-identical to the
tree-sitter 0.25.10 CLI's). Node names, fields and tree shapes are
upstream's. All corpus cases pass (`mep-ts-corpus-test dart`).

`queries/highlights.scm`, `queries/folds.scm` and `queries/structure.scm`
(the structure sidebar's outline) are mep's, with nvim-treesitter's
capture names. The grammar has no call node and keeps a function's
signature and body as siblings, so calls are captured as a name followed
by a `selector` holding an `argument_part`.

Known misparses that remain (valid code with ERROR nodes): 18 of the 469
files in the Dart 3.13 SDK's own `lib/` (among them
`async/stream_controller.dart`, `collection/splay_tree.dart`,
`io/socket.dart`, `_http/http.dart` and some of the SDK's internal patch
files). datamunge's binding and examples parse clean. mep-dart-lsp leaves
syntax diagnostics to `dart analyze` when it is on PATH.
