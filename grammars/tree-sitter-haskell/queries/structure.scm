; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; The module first; data types nest their constructors and record fields,
; classes their method signatures. A top-level function is listed once, at
; its type signature when it has one (equations of a signed function are
; not repeated), otherwise at its first equation.

(header module: (module) @name) @definition.module

(data_type name: (name) @name) @definition.struct
(newtype name: (name) @name) @definition.struct
(type_synomym name: (name) @name) @definition.type
(type_family name: (name) @name) @definition.type
(data_family name: (name) @name) @definition.type
(class name: (name) @name) @definition.interface
(instance name: (name) @name) @definition.impl
(instance name: (qualified) @name) @definition.impl

(data_constructor constructor: (prefix name: (constructor) @name)) @definition.enummember
(data_constructor constructor: (record name: (constructor) @name)) @definition.enummember
(data_constructor constructor: (infix operator: (constructor_operator) @name)) @definition.enummember
(gadt_constructor name: (constructor) @name) @definition.enummember
(newtype_constructor name: (constructor) @name) @definition.enummember
(field name: (field_name (variable) @name)) @definition.field

(class_declarations (signature name: (variable) @name) @definition.method)

(declarations (signature name: (variable) @name) @definition.function)
(declarations (signature names: (binding_list (variable) @name)) @definition.function)
(declarations (signature name: (prefix_id) @name) @definition.function)
(foreign_import (signature name: (variable) @name)) @definition.function
(pattern_synonym (signature synonym: (constructor) @name)) @definition.constant
