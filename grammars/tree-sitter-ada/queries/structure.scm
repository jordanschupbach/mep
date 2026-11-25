; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; A package's types, subprograms, nested packages and objects nest under
; it; a record type's components under the type.

(package_declaration name: (_) @name) @definition.module
(package_body name: (_) @name) @definition.module
(generic_package_declaration (package_declaration name: (_) @name)) @definition.module
(generic_instantiation "package" name: (_) @name) @definition.module
(package_renaming_declaration name: (_) @name) @definition.module

(subprogram_declaration (procedure_specification name: (_) @name)) @definition.function
(subprogram_declaration (function_specification name: (_) @name)) @definition.function
(subprogram_body (procedure_specification name: (_) @name)) @definition.function
(subprogram_body (function_specification name: (_) @name)) @definition.function
(expression_function_declaration (function_specification name: (_) @name)) @definition.function
(null_procedure_declaration (procedure_specification name: (_) @name)) @definition.function
(generic_subprogram_declaration (procedure_specification name: (_) @name)) @definition.function
(generic_subprogram_declaration (function_specification name: (_) @name)) @definition.function
(generic_instantiation "procedure" name: (_) @name) @definition.function
(generic_instantiation "function" name: (_) @name) @definition.function
(entry_declaration . (identifier) @name) @definition.method

(full_type_declaration . (identifier) @name (record_type_definition)) @definition.struct
(full_type_declaration . (identifier) @name (derived_type_definition)) @definition.class
(full_type_declaration . (identifier) @name (enumeration_type_definition)) @definition.enum
(full_type_declaration . (identifier) @name (interface_type_definition)) @definition.interface
(full_type_declaration . (identifier) @name (access_to_object_definition)) @definition.type
(full_type_declaration . (identifier) @name (access_to_subprogram_definition)) @definition.type
(full_type_declaration . (identifier) @name (array_type_definition)) @definition.type
(private_type_declaration . (identifier) @name) @definition.class
(private_extension_declaration . (identifier) @name) @definition.class
(subtype_declaration . (identifier) @name) @definition.type
(task_type_declaration . (identifier) @name) @definition.class
(protected_type_declaration . (identifier) @name) @definition.class
(single_task_declaration . (identifier) @name) @definition.class
(single_protected_declaration . (identifier) @name) @definition.class

(component_declaration . (identifier) @name) @definition.field
(enumeration_type_definition (identifier) @name @definition.enummember)
(exception_declaration . (identifier) @name) @definition.constant
(number_declaration . (identifier) @name) @definition.constant
