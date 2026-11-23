; Document outline for mep's structure sidebar: each pattern tags the whole
; definition @definition.<kind> (its extent, for nesting and the current
; entry) and the node holding its name @name (where a click jumps).
;
; A unit's classes nest their members; the implementation's routines
; (`function TFoo.Bar`) are listed by their qualified name.

(unit (moduleName) @name) @definition.module
(program (moduleName) @name) @definition.module
(library (moduleName) @name) @definition.module

(declType name: (_) @name type: (declClass (kClass))) @definition.class
(declType name: (_) @name type: (declClass (kObject))) @definition.class
(declType name: (_) @name type: (declClass (kRecord))) @definition.struct
(declType name: (_) @name type: (declIntf)) @definition.interface
(declType name: (_) @name type: (declHelper)) @definition.class
(declType name: (_) @name type: (type (declEnum))) @definition.enum
(declType name: (_) @name type: (type (declProcRef))) @definition.type

; A routine declared in a class is a method; elsewhere a function.
(declSection (declProc name: (_) @name) @definition.method)
(declClass (declProc name: (_) @name) @definition.method)
(declIntf (declProc name: (_) @name) @definition.method)
(defProc header: (declProc name: (_) @name)) @definition.function
(interface (declProc name: (_) @name) @definition.function)

(declSection (declProp name: (identifier) @name) @definition.field)
(declClass (declProp name: (identifier) @name) @definition.field)
(declSection (declField name: (identifier) @name) @definition.field)
(declClass (declField name: (identifier) @name) @definition.field)
(declEnumValue name: (identifier) @name) @definition.enummember
