; Highlight captures for Prolog (ISO and SWI-Prolog), nvim-treesitter
; naming. mep's own, over tree-sitter-prolog's node names (upstream's
; highlights.scm captured every atom as a constant and every operator alike).
;
; Pattern order is load-bearing: two captures over the same bytes resolve
; later-pattern-wins, so the broad rules come first and the narrower ones
; that should override them after.

; ---- Terms ------------------------------------------------------------------

(atom) @constant
(variable_term) @variable
((variable_term) @variable.builtin
 (#eq? @variable.builtin "_"))

(integer) @number
((integer) @character
 (#match? @character "^[+-]?0'"))
(float_number) @number.float
(double_quoted_list_notation) @string
(back_quoted_string_notation) @string.special

((atom) @boolean
 (#any-of? @boolean "true" "false" "fail"))
((atom) @keyword
 (#eq? @keyword "!"))

; ---- Calls and clause heads -------------------------------------------------

(functional_notation function: (atom) @function.call)

; A fact: name or name(Args).
(clause_term (atom) @function)
(clause_term (functional_notation function: (atom) @function))
; A rule: Head :- Body, Head --> Body, Head => Body.
(clause_term
  (operator_notation
    . (functional_notation function: (atom) @function)
    operator: (binary_operator) @_neck)
  (#any-of? @_neck ":-" "-->" "=>" "==>"))
(clause_term
  (operator_notation
    . (atom) @function
    operator: (binary_operator) @_neck)
  (#any-of? @_neck ":-" "-->" "=>" "==>"))

; Module:Goal -- the module.
(operator_notation
  . (atom) @module
  operator: (binary_operator) @_colon
  (#eq? @_colon ":"))

; ---- Dicts ------------------------------------------------------------------

(dict tag: (atom) @type)
(dict tag: (variable_term) @type)
(dict_key) @property

; ---- Operators --------------------------------------------------------------

(binary_operator) @operator
(prefix_operator) @operator
(operator_notation operator: (semicolon) @operator)
(operator_notation operator: (comma) @operator)

((binary_operator) @keyword.operator
 (#any-of? @keyword.operator "is" "mod" "rem" "xor" "div" "rdiv" "as" "in" "ins" "divmod"))
((prefix_operator) @keyword
 (#any-of? @keyword "dynamic" "discontiguous" "initialization" "meta_predicate" "module_transparent"
  "multifile" "public" "thread_local" "table" "volatile"))

; ---- Directives -------------------------------------------------------------

(directive_term (directive_head) @keyword.directive)
(directive_term (functional_notation function: (atom) @keyword.directive))
(directive_term (operator_notation operator: (prefix_operator) @keyword.directive))

; ---- Punctuation ------------------------------------------------------------

[
  (open)
  (open_ct)
  (close)
  (open_list)
  (close_list)
  (open_curly)
  (close_curly)
] @punctuation.bracket

[
  (arg_list_separator)
  (list_notation_separator)
  (end)
  "|"
] @punctuation.delimiter

; ---- Comments ---------------------------------------------------------------

(comment) @comment
((comment) @comment.documentation
 (#match? @comment.documentation "^(%!|%%[^%]|/\\*\\*)"))
