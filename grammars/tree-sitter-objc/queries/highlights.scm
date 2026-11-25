; Highlight captures for Objective-C (nvim-treesitter naming), mep's own:
; the C part follows mep's C query (grammars/tree-sitter-c), adapted to the
; tree-sitter-c 0.23.4 base this grammar extends; the Objective-C part
; follows upstream tree-sitter-objc's query, without its `inherits: c` and
; `#has-ancestor?`, which mep's query engine does not have.
;
; Where two patterns capture the same node, mep paints the later one on
; top, so the general patterns come first and the specific ones after.

; ---- names ----------------------------------------------------------------

(identifier) @variable

; ALL_CAPS names read as constants (macros, mostly).
((identifier) @constant
  (#match? @constant "^[A-Z][A-Z\\d_]*$"))

(field_identifier) @property

(statement_identifier) @label

(enumerator name: (identifier) @constant)

[
  (type_identifier)
  (primitive_type)
  (sized_type_specifier)
  (typedefed_specifier)
] @type

(parameter_declaration declarator: (identifier) @variable.parameter)
(parameter_declaration declarator: (pointer_declarator declarator: (identifier) @variable.parameter))
(parameter_declaration
  declarator: (pointer_declarator
    declarator: (pointer_declarator declarator: (identifier) @variable.parameter)))
(parameter_declaration declarator: (array_declarator declarator: (identifier) @variable.parameter))

; ---- functions and macros -------------------------------------------------

(function_declarator declarator: (identifier) @function)
(function_declarator declarator: (parenthesized_declarator (pointer_declarator declarator: (identifier) @function)))

(call_expression function: (identifier) @function.call)
(call_expression function: (field_expression field: (field_identifier) @function.call))

(preproc_def name: (identifier) @constant.macro)
(preproc_function_def name: (identifier) @function.macro)
(preproc_params (identifier) @variable.parameter)

(attribute name: (identifier) @attribute)

; ---- keywords -------------------------------------------------------------

[
  "typedef"
  "struct"
  "union"
  "enum"
  "extern"
  "static"
  "auto"
  "register"
  "inline"
  "__inline"
  "__inline__"
  "__forceinline"
  "thread_local"
  "__thread"
  "const"
  "constexpr"
  "volatile"
  "restrict"
  "__restrict__"
  "_Atomic"
  "_Noreturn"
  "noreturn"
  "__extension__"
  "__attribute__"
  "__declspec"
  "goto"
  "break"
  "continue"
  (ms_call_modifier)
  (gnu_asm_qualifier)
] @keyword

[
  "sizeof"
  "offsetof"
  "_Generic"
  "_Alignof"
  "alignof"
  "__alignof__"
  "__alignof"
  "_alignof"
  "alignas"
  "_Alignas"
] @keyword.operator

"return" @keyword.return

[
  "if"
  "else"
  "switch"
  "case"
  "default"
] @conditional

[
  "for"
  "while"
  "do"
] @repeat

; ---- the preprocessor -----------------------------------------------------

[
  "#define"
  "#if"
  "#ifdef"
  "#ifndef"
  "#elif"
  "#elifdef"
  "#elifndef"
  "#else"
  "#endif"
  "#undef"
  (preproc_directive)
] @preproc

[
  "#include"
  "#import"
  "@import"
] @include

(module_import path: (identifier) @namespace)

"defined" @keyword.operator

; ---- operators and punctuation --------------------------------------------

[
  "="
  "+=" "-=" "*=" "/=" "%=" "&=" "|=" "^=" "<<=" ">>="
  "+" "-" "*" "/" "%"
  "++" "--"
  "==" "!=" "<" ">" "<=" ">="
  "&&" "||" "!"
  "&" "|" "^" "~" "<<" ">>"
  "->"
  "?"
] @operator

(conditional_expression ":" @operator)

[
  "."
  ","
  ";"
  ":"
] @punctuation.delimiter

[
  "("
  ")"
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

; ---- literals and comments ------------------------------------------------

(number_literal) @number

(char_literal) @character

[
  (string_literal)
  (system_lib_string)
] @string

(escape_sequence) @string.escape

[
  (true)
  (false)
] @boolean

(null) @constant.builtin

(comment) @comment
((comment) @comment.documentation
  (#match? @comment.documentation "^(///|/\\*\\*[^/])"))

; ---- Objective-C ------------------------------------------------------------

[
  "@interface"
  "@implementation"
  "@protocol"
  "@end"
  "@property"
  "@synthesize"
  "@dynamic"
  "@compatibility_alias"
  "@defs"
  "@selector"
  "@encode"
  "@available"
  "@autoreleasepool"
  "@synchronized"
  "@optional"
  "@required"
  (visibility_specification)
  (protocol_qualifier)
  (assume_nonnull_marker)
] @keyword

(class_declaration "@" @keyword "class" @keyword)

(method_definition ["+" "-"] @keyword.function)
(method_declaration ["+" "-"] @keyword.function)

[
  "__typeof__"
  "__typeof"
  "typeof"
  "in"
] @keyword.operator

[
  "@try"
  "@catch"
  "@finally"
  "@throw"
  "__try"
  "__finally"
] @exception

((identifier) @variable.builtin
  (#any-of? @variable.builtin "self" "super" "_cmd"))

[
  "@available"
  "__builtin_available"
  "va_arg"
] @function.builtin

; A method's selector parts, where it is declared or defined, and in a
; message send.
(method_definition (identifier) @method)
(method_declaration (identifier) @method)
(method_identifier (identifier)? @method ":" @method (identifier)? @method)
(message_expression method: (identifier) @method.call)
((message_expression method: (identifier) @constructor)
  (#match? @constructor "^(init|new|alloc)"))

(method_parameter (identifier) @variable.parameter)

(availability_attribute_specifier) @attribute

(type_qualifier
  [
    "_Nonnull"
    "_Nullable"
    "_Nullable_result"
    "_Null_unspecified"
    "__autoreleasing"
    "__block"
    "__kindof"
    "__nonnull"
    "__nullable"
    "__strong"
    "__unsafe_unretained"
    "__weak"
  ] @keyword)

(objc_bridge) @keyword.operator

; Classes, protocols and categories by name.
(class_declaration (identifier) @type)
(class_interface "@interface" . (identifier) @type superclass: _? @type category: _? @namespace)
(class_implementation "@implementation" . (identifier) @type superclass: _? @type category: _? @namespace)
(protocol_declaration "@protocol" . (identifier) @type)
(protocol_forward_declaration (identifier) @type)
(protocol_reference_list (identifier) @type)
(parameterized_arguments (type_name (type_identifier) @type))
(message_expression receiver: (identifier) @type
  (#match? @type "^[A-Z]"))

[
  "BOOL"
  "IMP"
  "SEL"
  "Class"
  "id"
] @type.builtin

((type_identifier) @type.builtin
  (#eq? @type.builtin "instancetype"))

((identifier) @constant.builtin
  (#any-of? @constant.builtin "YES" "NO" "nil" "Nil" "NULL"))

(property_attribute (identifier) @attribute)
(property_implementation (identifier) @property)

; @"..." strings, @42 boxed literals and @[...] / @{...} collections.
(string_literal "@" @string)
"@" @punctuation.special

(platform) @string.special
(version_number) @number
