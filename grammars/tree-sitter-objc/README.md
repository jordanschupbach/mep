# tree-sitter-objc

A [tree-sitter](https://tree-sitter.github.io/) grammar for
**Objective-C**, compiled into mep. It is
[tree-sitter-grammars/tree-sitter-objc](https://github.com/tree-sitter-grammars/tree-sitter-objc)
3.0.2 (MIT, Copyright (c) 2023 Amaan Qureshi; see `LICENSE`), as packaged
in nixpkgs.

Upstream's `grammar.js` extends tree-sitter-c's (`require('tree-sitter-c/grammar')`,
`"tree-sitter-c": "^0.23.4"`). mep's own C grammar (`../tree-sitter-c`)
cannot be that base: it is a rewrite with the same public node names but
different internals (it exports no `PREC`, which upstream reads as
`C.PREC.CAST`, and its hidden rules, conflicts and precedences are its
own). So the base is vendored beside this grammar instead:
`c/grammar.js` is [tree-sitter/tree-sitter-c](https://github.com/tree-sitter/tree-sitter-c)
0.23.4's (commit 3efee11; MIT, Copyright (c) 2014 Max Brunsfeld; see
`c/LICENSE`), the version upstream 3.0.2 was generated from: with it,
`mep-ts-generate` reproduces upstream's `src/grammar.json` exactly (save
the empty `reserved` table newer generators write). tree-sitter-c 0.24.1
(nixpkgs' current) does not: one `REPEAT1` becomes a `REPEAT`.

mep's changes, each marked `mep:` in `grammar.js`:

* `require('./c/grammar.js')` for the base, as above.
* `NS_ASSUME_NONNULL_BEGIN` / `_END` (and `CF_`'s) as items of their own
  (`assume_nonnull_marker`), at the top level and inside `#if` blocks.
  Upstream read the bare macro as the start of a declaration, so the
  declaration after it -- and, inside a header's include guard, the whole
  file -- failed to parse.
* `typedef NS_ENUM(Type, Name) { ... };` and `NS_OPTIONS`,
  `NS_CLOSED_ENUM`, `NS_ERROR_ENUM`, `CF_ENUM`, `CF_OPTIONS`,
  `CF_CLOSED_ENUM`: a `type_definition` with no declarator whose type is an
  `enum_specifier` with `macro`, `underlying_type`, `name` and `body`
  fields. Upstream had no rule for them.

With those, every file of datamunge's Objective-C binding (`DM.h`, 37k
lines, and `DM.m`) and its examples parses without an error. Headers that
lean on attribute macros the grammar cannot know (GNUstep's own
`GS_EXPORT_CLASS`, `GS_UNUSED_IVAR`, ...) still do not, as with any grammar
that reads unpreprocessed C.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just objc-grammar`, checked byte for byte by
`just grammar-generate-check`). Node names, fields and tree shapes are
upstream's. The corpus is upstream's C corpus (`test/corpus/c-*.txt`, run
against this grammar, as upstream does) plus mep's `objc.txt`; all cases
pass (`mep-ts-corpus-test objc`).

`queries/highlights.scm`, `queries/folds.scm` and `queries/structure.scm`
(the structure sidebar's outline) are mep's: the highlights are mep's C
query adapted to this base plus upstream's Objective-C captures, without
the `; inherits: c` and `#has-ancestor?` mep's query engine lacks.

mep highlights `.m` files that read as Objective-C (`src/m_dialect.h`;
the rest are Octave's), `.mm` files, and `.h` headers that read as
Objective-C with this grammar.
