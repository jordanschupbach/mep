# tree-sitter-vb

mep's own [tree-sitter](https://tree-sitter.github.io/) grammar for **Visual
Basic** (VB.NET), compiled into mep for `.vb` files (highlighting, folds and
the structure sidebar) and read by `mep-vb-lsp` (syntax errors, the outline).
The VB.NET grammars on GitHub (govindbanura/tree-sitter-vbnet,
CodeAnt-AI/tree-sitter-vb-dotnet, gabriel-gubert/tree-sitter-vbnet) each
failed on hundreds of lines of ordinary generated VB, so this one was written
for mep (MIT, like mep).

* Newlines end statements only where a statement may end: the external
  scanner (`src/scanner.c`) returns `_newline` only when the parser can use
  it, and the grammar's extras skip it everywhere else, which is VB's implicit
  line continuation (after `,`, `(`, `{`, an operator, `=`...). ` _` at the end
  of a line is an explicit continuation (`line_continuation`).
* A LINQ query continues on the next line when that line starts with a query
  keyword: the scanner looks past the newline and returns `_query_newline`.
* Keywords are case-insensitive and aliased to their canonical spelling
  (`end sub` is `"End" "Sub"`), so queries match one spelling; contextual
  keywords (`Get`, `Key`, `Off`, `From`...) stay usable as names.
* `(Of` is one token: after a name, `(` alone cannot tell type arguments
  from an argument list.
* Blocks: `namespace_block`, `class_block`, `structure_block`, `module_block`,
  `interface_block`, `enum_block`, `method_block` (Sub/Function/`New`),
  `method_declaration` (MustOverride and interface signatures), `operator_block`,
  `property_block` (with `accessor_block`s) and `property_declaration`
  (auto-implemented), `event_block` (Custom) and `event_declaration`,
  `field_declaration`; statements `if_block`, `single_line_if`, `select_block`,
  `for_block`, `for_each_block`, `while_block`, `do_block`, `try_block`,
  `using_block`, `with_block`, `synclock_block` and the simple statements.
* Comments (`'`, `REM`, `'''` XML doc comments), `#If`/`#Region`/`#Disable`
  directives and line continuations are extras: a directive is skipped, so
  both branches of an `#If` are parsed.

Regenerate with `just vb-grammar` (mep's own generator, no tree-sitter CLI).
