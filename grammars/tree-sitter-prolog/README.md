# tree-sitter-prolog

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Prolog** (ISO
Prolog with SWI-Prolog's operators and syntax), compiled into mep. It is
[foxy/tree-sitter-prolog](https://codeberg.org/foxy/tree-sitter-prolog)
3.0.2's `grammars/prolog` (AGPL-3.0-or-later, Copyright (c) Stefano Volpe;
see `LICENSE`), as nixpkgs packages it (`tree-sitter-grammars.tree-sitter-prolog`).
Upstream's repository holds two grammars; only the ISO one (`grammars/prolog`)
is vendored, not ProbLog's. `grammar.js` and `test/corpus/simple.txt` are
upstream's, with these changes, each marked `mep:` in `grammar.js`:

* SWI-Prolog's default operator table (and library(clpfd)'s) instead of
  ISO's subset: `:` (module qualification), the prefix `-`, `+`, `\` and `?`,
  the declaration operators (`dynamic`, `discontiguous`, `table`,
  `multifile`, `meta_predicate`, ...), `*->`, `|`, `:=`, `=@=`, `>:<`,
  `xor`, `div`, `rdiv`, `#=` and the rest of clpfd's, `=>` and `==>`
  necks. A prefix operator also reads as an atom (`meta_predicate p(+, -)`,
  `maplist(-, ...)`), and the prefix `:-`/`?-` are string tokens, so
  `(:- dynamic(p/1))` parses.
* The `(` of functional notation must follow the name immediately
  (`token.immediate`, ISO 6.3.3), so `-(1)` is a compound and `- (1)` the
  prefix operator applied to `(1)`.
* Upstream's graphic-character class `[...\+-\.]` was the range `+ , - .`,
  which made `+,` a single atom (`p(+, -)` failed); `-` is escaped.
* Any number of list items before the tail (`[A, B|T]`; upstream allowed
  one).
* Character codes `0'c` for any character (upstream only `0''`), SWI's
  escapes `\e \s \z \uXXXX \UXXXXXXXX` and `\c` (skipping the layout after
  it), tabs and non-ASCII (UTF-8) characters in quoted text, digit groups
  (`100_000`), `1e10`, `1.0Inf`, `1.5NaN`, zero-argument compounds (`f()`),
  back-quoted strings (`` `abc` ``, a new `back_quoted_string_notation` node:
  upstream defined the token but never used it), SWI-Prolog 7 dicts
  (`Tag{k: V}`, a `dict` node, and `Dict.key` / `Dict.put(...)`,
  `dict_access` with a `dict_key`).
* A line comment ends before the newline (upstream required a newline or a
  NUL, so a comment on a last line without a newline was an error).

Operators a program declares itself (`:- op(...)`) are not known to the
grammar; mep-prolog-lsp's syntax check runs SWI-Prolog's own reader, which
applies them. Of SWI-Prolog 10's library/*.pl, 120 of 128 files parse
without an error; the rest use their own operators, digit groups written
with spaces, or dict functions on `@` terms.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just prolog-grammar`, checked byte for byte by
`just grammar-generate-check`). All corpus cases pass (`mep-ts-corpus-test
prolog`): upstream's `simple.txt` and mep's `swi.txt`.

`queries/highlights.scm`, `queries/folds.scm` and `queries/structure.scm`
(the structure sidebar's outline) are mep's; upstream's `highlights.scm`
captured every atom alike and used captures mep does not.
