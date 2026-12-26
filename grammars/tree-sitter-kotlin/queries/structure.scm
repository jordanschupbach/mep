; The structure sidebar's outline for mep's Kotlin grammar: each pattern
; tags the whole definition @definition.<kind> (its extent, for nesting and
; the current entry) and the node holding its name @name (where a click
; jumps). The grammar has no fields, so a declaration's name is its only
; direct type_identifier / simple_identifier child.
;
; `enum class` and `class` are both class_declaration with a "class" token;
; the class pattern leaves out declarations whose header (the text before
; the first `(` or `{`) says `enum class`.
(class_declaration "interface" (type_identifier) @name) @definition.interface
(class_declaration "enum" (type_identifier) @name) @definition.enum
((class_declaration "class" (type_identifier) @name) @definition.class
  (#not-match? @definition.class "^[^({]*\\benum\\s+class\\b"))
(object_declaration (type_identifier) @name) @definition.class
(companion_object (type_identifier) @name) @definition.class
(enum_entry (simple_identifier) @name) @definition.enummember
(type_alias (type_identifier) @name) @definition.type
(function_declaration (simple_identifier) @name) @definition.function
(secondary_constructor "constructor" @name) @definition.constructor
(class_body
  (property_declaration (variable_declaration (simple_identifier) @name)) @definition.field)
(enum_class_body
  (property_declaration (variable_declaration (simple_identifier) @name)) @definition.field)
(source_file
  (property_declaration (variable_declaration (simple_identifier) @name)) @definition.variable)
