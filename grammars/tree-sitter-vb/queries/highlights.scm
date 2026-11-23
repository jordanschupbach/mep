; Highlight captures for mep's Visual Basic grammar (nvim-treesitter naming).
;
; Pattern order is load-bearing: two captures over the same bytes resolve
; later-pattern-wins, so the broad rules come first and the narrower ones
; that should override them come after. Keywords are matched by their
; canonical spelling: the grammar aliases every case-insensitive keyword
; to it, so `end sub` and `END SUB` highlight like `End Sub`.

; ---- Names ------------------------------------------------------------------

(identifier) @variable

(parameter name: (identifier) @variable.parameter)

[
  (me)
  (my_base)
  (my_class)
] @variable.builtin

(global) @module

(member_access member: (identifier) @variable.member)

(field_declaration (variable_declarator name: (identifier) @variable.member))
(property_block name: (identifier) @property)
(property_declaration name: (identifier) @property)
(event_declaration name: (identifier) @property)
(event_block name: (identifier) @property)
(field_initializer name: (identifier) @property)
(enum_member name: (identifier) @constant)
(argument name: (identifier) @variable.parameter)

; ---- Types ------------------------------------------------------------------

(primitive_type) @type.builtin

(type_name (identifier) @type)
(type_parameter name: (identifier) @type.definition)

[
  (class_block name: (identifier) @type.definition)
  (structure_block name: (identifier) @type.definition)
  (interface_block name: (identifier) @type.definition)
  (enum_block name: (identifier) @type.definition)
  (module_block name: (identifier) @type.definition)
  (delegate_declaration name: (identifier) @type.definition)
]

(namespace_name (identifier) @module)
(imports_statement namespace: (type_name (identifier) @module))
(imports_statement alias: (identifier) @module)

; ---- Functions --------------------------------------------------------------

(method_block name: (identifier) @function.method)
(method_declaration name: (identifier) @function.method)
(declare_statement name: (identifier) @function)
(method_block name: "New" @constructor)
(method_declaration name: "New" @constructor)

(invocation function: (identifier) @function.call)
(invocation function: (member_access member: (identifier) @function.method.call))
(generic_name name: (identifier) @function.call)
(generic_name name: (member_access member: (identifier) @function.method.call))
(new_expression type: (type_name (identifier) @constructor))
(raise_event_statement name: (identifier) @function.call)

(attribute name: (type_name (identifier) @attribute))

; ---- Literals ---------------------------------------------------------------

[
  (string_literal)
  (character_literal)
  (interpolated_string)
] @string

(date_literal) @string.special

[
  (integer_literal)
  (float_literal)
] @number

(boolean_literal) @boolean

(nothing) @constant.builtin

; ---- Keywords ---------------------------------------------------------------

(modifier) @keyword.modifier

[
  "Option" "Strict" "Explicit" "Infer" "Compare" "Binary" "Text" "On" "Off"
  "Imports"
] @keyword.import

[
  "Namespace" "Class" "Structure" "Module" "Interface" "Enum" "Delegate" "Event" "Custom"
  "Property" "Operator" "Declare" "Lib" "Alias" "Ansi" "Unicode" "Auto"
  "Inherits" "Implements" "Handles" "In" "Out" "As" "End" "Assembly"
  "Dim" "Const" "Static" "Optional" "ByVal" "ByRef" "ParamArray"
  "Get" "Set" "AddHandler" "RemoveHandler" "RaiseEvent"
  "With" "From" "Key" "Using" "SyncLock" "Call" "ReDim" "Preserve" "Erase"
  "GoTo" "Error" "Resume" "Stop"
] @keyword

[
  "Sub"
  "Function"
] @keyword.function

[
  "Return"
  "Yield"
  "Exit"
  "Continue"
] @keyword.return

[
  "If" "Then" "Else" "ElseIf" "Select" "Case"
] @keyword.conditional

[
  "For" "Each" "To" "Step" "Next" "While" "Do" "Loop" "Until"
] @keyword.repeat

[
  "Try" "Catch" "Finally" "Throw" "When"
] @keyword.exception

[
  "Async" "Await" "Iterator"
] @keyword.coroutine

[
  "Aggregate" "Where" "Order" "By" "Ascending" "Descending" "Group" "Into" "Join" "Equals"
  "Let" "Take" "Skip" "Distinct"
] @keyword

[
  "New"
  "Not" "And" "AndAlso" "Or" "OrElse" "Xor" "Mod" "Is" "IsNot" "Like" "TypeOf"
  "AddressOf" "GetType" "NameOf" "IsTrue" "IsFalse"
] @keyword.operator

[
  "CType" "DirectCast" "TryCast"
  "CBool" "CByte" "CChar" "CDate" "CDbl" "CDec" "CInt" "CLng" "CObj" "CSByte" "CShort"
  "CSng" "CStr" "CUInt" "CULng" "CUShort"
] @function.builtin

(ternary_expression "If" @function.builtin)

[
  "=" "<>" "<" ">" "<=" ">=" "+" "-" "*" "/" "\\" "^" "&" "<<" ">>"
  "+=" "-=" "*=" "/=" "\\=" "^=" "&=" "<<=" ">>=" ":="
] @operator

[
  "(" ")" "{" "}" "(Of"
] @punctuation.bracket

[
  "," "." "?." ":"
] @punctuation.delimiter

(attribute_block ["<" ">"] @punctuation.special)
(attribute_statement ["<" ">"] @punctuation.special)

; ---- Comments and directives ------------------------------------------------

(comment) @comment

((comment) @comment.documentation
  (#match? @comment.documentation "^'''"))

(preprocessor_directive) @keyword.directive

(line_continuation) @punctuation.special
