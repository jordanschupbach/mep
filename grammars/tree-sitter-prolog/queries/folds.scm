; Blocks worth collapsing: clauses and directives (a module's export list),
; lists, bracketed terms and argument lists spanning lines, and block
; comments. mep folds only the captures that span more than one row.
[
  (clause_term)
  (directive_term)
  (list_notation)
  (curly_bracketed_notation)
  (arg_list)
  (dict)
  (comment)
] @fold
