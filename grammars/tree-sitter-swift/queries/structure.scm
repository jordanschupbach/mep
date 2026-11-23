; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).

(class_declaration declaration_kind: "class" name: (_) @name) @definition.class
(class_declaration declaration_kind: "actor" name: (_) @name) @definition.class
(class_declaration declaration_kind: "struct" name: (_) @name) @definition.struct
(class_declaration declaration_kind: "enum" name: (_) @name) @definition.enum
(class_declaration declaration_kind: "extension" name: (_) @name) @definition.impl
(protocol_declaration name: (_) @name) @definition.interface
(typealias_declaration name: (_) @name) @definition.type
; A func in a type's body is a method; at the top level or in a body of statements, a function.
(class_body (function_declaration name: (_) @name) @definition.method)
(enum_class_body (function_declaration name: (_) @name) @definition.method)
(source_file (function_declaration name: (_) @name) @definition.function)
(statements (function_declaration name: (_) @name) @definition.function)
(protocol_function_declaration name: (_) @name) @definition.method
(init_declaration "init" @name) @definition.constructor
(subscript_declaration "subscript" @name) @definition.method
(enum_entry name: (simple_identifier) @name) @definition.enummember
(class_body (property_declaration name: (pattern) @name) @definition.field)
(protocol_property_declaration name: (pattern) @name) @definition.field
