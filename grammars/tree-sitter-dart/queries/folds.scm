; Blocks worth collapsing: class, mixin, extension and enum bodies, function
; bodies and blocks, switches, collection literals and argument lists that
; span lines, and block comments. mep folds only the captures that span
; more than one row.
[
  (class_body)
  (extension_body)
  (enum_body)
  (block)
  (function_body)
  (switch_block)
  (switch_expression)
  (list_literal)
  (set_or_map_literal)
  (record_literal)
  (arguments)
  (formal_parameter_list)
  (initializers)
  (comment)
  (documentation_comment)
] @fold
