; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
; `package NAME;` covers only its own line (Perl's packages run to the next
; one), so the subroutines after it are listed beside it, not inside it.

(package_statement name: (package) @name) @definition.namespace
(class_statement name: (package) @name) @definition.class
(subroutine_declaration_statement name: (bareword) @name) @definition.function
(method_declaration_statement name: (bareword) @name) @definition.method
