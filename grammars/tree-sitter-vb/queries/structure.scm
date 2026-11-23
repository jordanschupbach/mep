; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; Namespaces nest their types, and types their members and nested types.

(namespace_block name: (namespace_name) @name) @definition.namespace

(class_block name: (identifier) @name) @definition.class
(module_block name: (identifier) @name) @definition.module
(structure_block name: (identifier) @name) @definition.struct
(interface_block name: (identifier) @name) @definition.interface
(enum_block name: (identifier) @name) @definition.enum
(delegate_declaration name: (identifier) @name) @definition.type

; Members with code: Subs, Functions, constructors (`New`), operators, the
; Declare'd externals and abstract/interface signatures.
(method_block name: _ @name) @definition.method
(method_declaration name: _ @name) @definition.method
(declare_statement name: (identifier) @name) @definition.function
(operator_block operator: _ @name) @definition.method

; Data members: properties, events, fields (one entry per declared name),
; and an enum's members.
(property_block name: (identifier) @name) @definition.variable
(property_declaration name: (identifier) @name) @definition.variable
(event_declaration name: (identifier) @name) @definition.variable
(event_block name: (identifier) @name) @definition.variable
(field_declaration (variable_declarator name: (identifier) @name) @definition.variable)
(enum_member name: (identifier) @name) @definition.variable
