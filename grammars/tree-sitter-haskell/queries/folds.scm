; Blocks worth collapsing: the module's export and import lists, data and
; class declarations with their bodies, instances, function equations and
; signatures spanning lines, where/let bindings, do blocks, case
; alternatives and any bracketed list spanning lines. mep folds only the
; captures that span more than one row.
[
  (exports)
  (import_list)
  (data_type)
  (newtype)
  (type_family)
  (data_family)
  (class)
  (instance)
  (function)
  (bind)
  (signature)
  (local_binds)
  (do)
  (alternatives)
  (record)
  (fields)
  (list)
  (tuple)
  (comment)
  (haddock)
] @fold
