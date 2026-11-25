; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; Every clause is listed by its head's name (a predicate's clauses one after
; another); directives that load or declare things.

(directive_term
  (functional_notation
    function: (atom) @_d
    (arg_list . (atom) @name))
  (#eq? @_d "module")) @definition.module

(directive_term
  (functional_notation
    function: (atom) @_d
    (arg_list . (_) @name))
  (#any-of? @_d "use_module" "ensure_loaded" "consult" "include" "reexport" "autoload")) @definition.namespace

; :- dynamic counter/1. -- the declaration, by its operator.
(directive_term
  (operator_notation operator: (prefix_operator) @name)) @definition.variable

; Facts and rules.
(clause_term (atom) @name) @definition.function
(clause_term (functional_notation function: (atom) @name)) @definition.function
(clause_term
  (operator_notation
    . (functional_notation function: (atom) @name)
    operator: (binary_operator) @_neck)
  (#any-of? @_neck ":-" "-->" "=>" "==>")) @definition.function
(clause_term
  (operator_notation
    . (atom) @name
    operator: (binary_operator) @_neck)
  (#any-of? @_neck ":-" "-->" "=>" "==>")) @definition.function
