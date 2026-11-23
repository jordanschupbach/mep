; Swift highlight captures (nvim-treesitter naming), after tree-sitter-swift's
; own queries/highlights.scm. Later patterns win, so the general ones
; ((simple_identifier), (type_identifier)) come first and the specific ones
; after them.

; Identifiers

(simple_identifier) @variable
(type_identifier) @type

[
  (self_expression)
  (super_expression)
] @variable.builtin

((type_identifier) @type.builtin
 (#match? @type.builtin "^(Int|Int8|Int16|Int32|Int64|UInt|UInt8|UInt16|UInt32|UInt64|Float|Double|Bool|String|Character|Void|Never|Any|AnyObject|Self|Optional|Array|Dictionary|Set|Error)$"))

; Declarations

(class_declaration name: (type_identifier) @type.definition)
(protocol_declaration name: (type_identifier) @type.definition)
(typealias_declaration name: (type_identifier) @type.definition)
(associatedtype_declaration name: (type_identifier) @type.definition)

(function_declaration name: (simple_identifier) @function.method)
(protocol_function_declaration name: (simple_identifier) @function.method)
(macro_declaration (simple_identifier) @function.macro)

(init_declaration "init" @constructor)
(deinit_declaration "deinit" @constructor)

(parameter external_name: (simple_identifier) @variable.parameter)
(parameter name: (simple_identifier) @variable.parameter)
(type_parameter (type_identifier) @type.parameter)

(class_body
  (property_declaration
    (pattern (simple_identifier) @variable.member)))
(protocol_property_declaration
  (pattern (simple_identifier) @variable.member))
(enum_entry name: (simple_identifier) @constant)

(navigation_expression
  (navigation_suffix (simple_identifier) @variable.member))

(value_argument
  name: (value_argument_label (simple_identifier) @variable.member))

((navigation_expression
  (simple_identifier) @type)
 (#match? @type "^[A-Z]"))

; Calls

(call_expression (simple_identifier) @function.call)
(call_expression
  (navigation_expression
    (navigation_suffix (simple_identifier) @function.method.call)))
(call_expression
  (prefix_expression (simple_identifier) @function.call))
((call_expression (simple_identifier) @constructor)
 (#match? @constructor "^[A-Z]"))

; Attributes

(attribute "@" @attribute (user_type (type_identifier) @attribute))

; Keywords

[
  "func"
  "deinit"
] @keyword.function

[
  (visibility_modifier)
  (member_modifier)
  (function_modifier)
  (property_modifier)
  (parameter_modifier)
  (inheritance_modifier)
  (mutation_modifier)
] @keyword.modifier

[
  "protocol"
  "extension"
  "indirect"
  "nonisolated"
  "override"
  "convenience"
  "required"
  "some"
  "any"
  "weak"
  "unowned"
  "didSet"
  "willSet"
  "subscript"
  "let"
  "var"
  (throws)
  (where_keyword)
  (getter_specifier)
  (setter_specifier)
  (modify_specifier)
  (else)
  (as_operator)
] @keyword

[
  "enum"
  "struct"
  "class"
  "actor"
  "typealias"
  "associatedtype"
] @keyword.type

[
  "async"
  "await"
] @keyword.coroutine

(unsafe_expression "unsafe" @keyword)
(shebang_line) @keyword.directive
(import_declaration "import" @keyword.import)
(enum_entry "case" @keyword)
(directive) @keyword.directive

[
  (diagnostic)
  (availability_condition)
  (playground_literal)
  (key_path_string_expression)
  (selector_expression)
  (external_macro_definition)
] @function.macro

(special_literal) @constant.macro

(for_statement "for" @keyword.repeat)
(for_statement "in" @keyword.repeat)
[
  "while"
  "repeat"
  "continue"
  "break"
] @keyword.repeat

(guard_statement "guard" @keyword.conditional)
(if_statement "if" @keyword.conditional)
(switch_statement "switch" @keyword.conditional)
(switch_entry "case" @keyword)
(switch_entry "fallthrough" @keyword)
(switch_entry (default_keyword) @keyword)

"return" @keyword.return

(ternary_expression ["?" ":"] @keyword.conditional.ternary)

[
  (try_operator)
  "do"
  (throw_keyword)
  (catch_keyword)
] @keyword.exception

(statement_label) @label

(lambda_literal "in" @keyword.operator)

; Literals

(line_str_text) @string
(multi_line_str_text) @string
(raw_str_part) @string
(raw_str_end_part) @string
["\"" "\"\"\""] @string
(str_escaped_char) @string.escape

(line_string_literal ["\\(" ")"] @punctuation.special)
(multi_line_string_literal ["\\(" ")"] @punctuation.special)
(raw_str_interpolation [(raw_str_interpolation_start) ")"] @punctuation.special)

[
  (integer_literal)
  (hex_literal)
  (oct_literal)
  (bin_literal)
] @number
(real_literal) @number.float
(boolean_literal) @boolean
(nil_literal) @constant.builtin
(wildcard_pattern) @character.special
(regex_literal) @string.regexp

; Operators and punctuation

(custom_operator) @operator
[
  "+"
  "-"
  "*"
  "/"
  "%"
  "="
  "+="
  "-="
  "*="
  "/="
  "<"
  ">"
  "<<"
  ">>"
  "<="
  ">="
  "++"
  "--"
  "^"
  "&"
  "&&"
  "|"
  "||"
  "~"
  "%="
  "!="
  "!=="
  "=="
  "==="
  "?"
  "??"
  "->"
  "..<"
  "..."
  (bang)
] @operator

["." ";" ":" ","] @punctuation.delimiter
["(" ")" "[" "]" "{" "}"] @punctuation.bracket
(type_arguments ["<" ">"] @punctuation.bracket)

; Comments (last: a doc comment is `///` or `/** */`)

[
  (comment)
  (multiline_comment)
] @comment

((comment) @comment.documentation
 (#match? @comment.documentation "^///([^/]|$)"))
((multiline_comment) @comment.documentation
 (#match? @comment.documentation "^/[*][*][^*]"))
