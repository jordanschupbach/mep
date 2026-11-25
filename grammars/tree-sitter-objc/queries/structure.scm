; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; Classes, categories and protocols nest their methods and properties; an
; @implementation nests the methods it defines.

(class_interface "@interface" . (identifier) @name) @definition.class
(class_implementation "@implementation" . (identifier) @name) @definition.impl
(protocol_declaration "@protocol" . (identifier) @name) @definition.interface

; The selector's first part: the name right after the return type.
(method_declaration (method_type) . (identifier) @name) @definition.method
(method_definition (method_type) . (identifier) @name) @definition.method

(property_declaration
  (struct_declaration (struct_declarator (identifier) @name))) @definition.field
(property_declaration
  (struct_declaration (struct_declarator (pointer_declarator declarator: (identifier) @name)))) @definition.field
(property_declaration
  (struct_declaration
    (struct_declarator (pointer_declarator declarator: (pointer_declarator declarator: (identifier) @name))))) @definition.field

; C: named structs, unions and enums (NS_ENUM / NS_OPTIONS too), typedefs
; of anonymous ones, and functions however many `*` the return type has.
(struct_specifier name: (type_identifier) @name body: (_)) @definition.struct
(union_specifier name: (type_identifier) @name body: (_)) @definition.union
(enum_specifier name: (type_identifier) @name body: (_)) @definition.enum
(type_definition type: (struct_specifier !name) declarator: (type_identifier) @name) @definition.struct
(type_definition type: (enum_specifier !name) declarator: (type_identifier) @name) @definition.enum

(function_definition declarator: (function_declarator declarator: (identifier) @name)) @definition.function
(function_definition
  declarator: (pointer_declarator declarator: (function_declarator declarator: (identifier) @name))) @definition.function
(function_definition
  declarator: (pointer_declarator
    declarator: (pointer_declarator declarator: (function_declarator declarator: (identifier) @name)))) @definition.function
