; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; tree-sitter-dart keeps a function's signature and body as siblings, so a
; function or method entry spans its signature; classes, mixins, extensions
; and enums span their bodies and nest their members.

(class_definition name: (identifier) @name) @definition.class
(mixin_declaration . (mixin) . (identifier) @name) @definition.class
(extension_declaration name: (identifier) @name) @definition.class
(extension_type_declaration name: (identifier) @name) @definition.struct
(enum_declaration name: (identifier) @name) @definition.enum
(enum_constant name: (identifier) @name) @definition.enummember
(type_alias . (type_identifier) @name) @definition.type

; Top-level functions, getters and setters.
(program (function_signature name: (identifier) @name) @definition.function)
(program (getter_signature name: (identifier) @name) @definition.function)
(program (setter_signature name: (identifier) @name) @definition.function)

; Members: methods (with or without a body), accessors, constructors, fields.
(method_signature (function_signature name: (identifier) @name)) @definition.method
(method_signature (getter_signature name: (identifier) @name)) @definition.method
(method_signature (setter_signature name: (identifier) @name)) @definition.method
(method_signature (constructor_signature . (identifier) @name)) @definition.constructor
(method_signature (factory_constructor_signature . (identifier) @name)) @definition.constructor
(declaration (function_signature name: (identifier) @name)) @definition.method
(declaration (getter_signature name: (identifier) @name)) @definition.method
(declaration (setter_signature name: (identifier) @name)) @definition.method
(declaration (constructor_signature . (identifier) @name)) @definition.constructor
(declaration (constant_constructor_signature . (identifier) @name)) @definition.constructor
(declaration (factory_constructor_signature . (identifier) @name)) @definition.constructor
(declaration (redirecting_factory_constructor_signature . (identifier) @name)) @definition.constructor
(declaration (initialized_identifier_list (initialized_identifier . (identifier) @name) @definition.field))
(declaration (static_final_declaration_list (static_final_declaration . (identifier) @name) @definition.field))

; Top-level variables and constants.
(program (static_final_declaration_list (static_final_declaration . (identifier) @name) @definition.variable))
(program (initialized_identifier_list (initialized_identifier . (identifier) @name) @definition.variable))
