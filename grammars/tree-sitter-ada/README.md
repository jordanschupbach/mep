# tree-sitter-ada

A [tree-sitter](https://tree-sitter.github.io/) grammar for **Ada** (Ada
2012 and the Ada 2022 additions: `[...]` aggregates, `'Reduce`,
declare expressions), compiled into mep. It is
[briot/tree-sitter-ada](https://github.com/briot/tree-sitter-ada) 0.9.0
(commit 0a4c27d, as packaged in nixpkgs; MIT, Copyright (c) 2023 Emmanuel
Briot; see `LICENSE`). `grammar.js` and the corpus (`test/corpus/`) are
upstream's, unchanged. `tree-sitter.json` (file types .adb, .ads, .ada) is
mep's, so that the generator writes an ABI 15 parser.

`src/parser.c`, `src/grammar.json` and `src/node-types.json` are generated
by mep's own generator (`just ada-grammar`, checked byte for byte by
`just grammar-generate-check`); `grammar.json` and `node-types.json` are
identical to upstream's. All corpus cases pass (`mep-ts-corpus-test ada`).
The generator's warning about unnecessary conflicts (`slice`,
`_discrete_range`) is upstream's grammar, not an error.

`queries/highlights.scm`, `queries/folds.scm` and `queries/structure.scm`
(the structure sidebar's outline) are mep's, written for mep's capture
names. Ada is case-insensitive: the builtin types, `True`/`False` and the
like are matched with case-insensitive regexes.
