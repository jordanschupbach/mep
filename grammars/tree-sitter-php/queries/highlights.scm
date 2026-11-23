; PHP highlight captures (nvim-treesitter naming), after tree-sitter-php's
; own queries/highlights.scm. Later patterns win, so the general ones
; ((name), (variable_name)) come first and the specific ones after them.

; Names and variables

(name) @variable
(variable_name) @variable
((variable_name (name) @variable.builtin)
 (#eq? @variable.builtin "this"))
(relative_scope) @variable.builtin

((name) @constant
 (#match? @constant "^_?[A-Z][A-Z0-9_]+$"))
((name) @constant.builtin
 (#match? @constant.builtin "^__[A-Z][A-Z0-9_]+__$"))
(const_declaration (const_element (name) @constant))
(class_constant_access_expression (_) (name) @constant)
(enum_case name: (name) @constant)

; Namespaces

(namespace_name (name) @module)
(relative_name "namespace" @module.builtin)

(namespace_use_clause
  [
    (name) @type
    (qualified_name (name) @type)
    alias: (name) @type
  ])
(namespace_use_clause
  type: "function"
  [
    (name) @function
    (qualified_name (name) @function)
    alias: (name) @function
  ])
(namespace_use_clause
  type: "const"
  [
    (name) @constant
    (qualified_name (name) @constant)
    alias: (name) @constant
  ])

; Types

(primitive_type) @type.builtin
(cast_type) @type.builtin
(named_type [
  (name) @type
  (qualified_name (name) @type)
  (relative_name (name) @type)
])
(named_type (name) @type.builtin
  (#any-of? @type.builtin "static" "self" "parent"))
(class_declaration name: (name) @type.definition)
(interface_declaration name: (name) @type.definition)
(trait_declaration name: (name) @type.definition)
(enum_declaration name: (name) @type.definition)
(base_clause [(name) (qualified_name)] @type)
(class_interface_clause [(name) (qualified_name)] @type)
(scoped_call_expression
  scope: [
    (name) @type
    (qualified_name (name) @type)
    (relative_name (name) @type)
  ])
(class_constant_access_expression . [(name) (qualified_name)] @type)
(scoped_property_access_expression
  scope: [(name) (qualified_name)] @type)
(binary_expression operator: "instanceof" right: [(name) (qualified_name)] @type)
(catch_clause type: (type_list (named_type) @type))
(object_creation_expression [
  (name) @constructor
  (qualified_name (name) @constructor)
  (relative_name (name) @constructor)
])

; Functions

(function_definition name: (name) @function)
(method_declaration name: (name) @function.method)
(method_declaration name: (name) @constructor
  (#eq? @constructor "__construct"))
(function_call_expression
  function: [
    (qualified_name (name))
    (relative_name (name))
    (name)
  ] @function.call)
(scoped_call_expression name: (name) @function.method.call)
(member_call_expression name: (name) @function.method.call)
(nullsafe_member_call_expression name: (name) @function.method.call)
(array_creation_expression "array" @function.builtin)
(list_literal "list" @function.builtin)
(exit_statement "exit" @function.builtin)
(simple_parameter name: (variable_name) @variable.parameter)
(variadic_parameter name: (variable_name) @variable.parameter)
(property_promotion_parameter name: (variable_name) @variable.parameter)
(argument name: (name) @variable.parameter)

; Members

(property_element (variable_name) @property)
(member_access_expression name: (name) @property)
(member_access_expression name: (variable_name (name)) @property)
(nullsafe_member_access_expression name: (name) @property)
(attribute (name) @attribute)
(attribute (qualified_name) @attribute)

; Keywords

[
  "and"
  "as"
  "break"
  "case"
  "catch"
  "class"
  "clone"
  "const"
  "continue"
  "declare"
  "default"
  "do"
  "echo"
  "else"
  "elseif"
  "enddeclare"
  "endfor"
  "endforeach"
  "endif"
  "endswitch"
  "endwhile"
  "enum"
  "exit"
  "extends"
  "finally"
  "fn"
  "for"
  "foreach"
  "function"
  "global"
  "goto"
  "if"
  "implements"
  "include"
  "include_once"
  "instanceof"
  "insteadof"
  "interface"
  "match"
  "namespace"
  "new"
  "or"
  "print"
  "require"
  "require_once"
  "return"
  "switch"
  "throw"
  "trait"
  "try"
  "unset"
  "use"
  "while"
  "xor"
  "yield"
  "yield from"
  (abstract_modifier)
  (final_modifier)
  (readonly_modifier)
  (static_modifier)
  (visibility_modifier)
  (var_modifier)
] @keyword
(function_static_declaration "static" @keyword)

; Literals

[
  (string)
  (string_content)
  (encapsed_string)
  (heredoc)
  (heredoc_body)
  (nowdoc)
  (nowdoc_body)
  (shell_command_expression)
] @string
(escape_sequence) @string.escape
[
  (heredoc_start)
  (heredoc_end)
] @label
(boolean) @boolean
(null) @constant.builtin
(integer) @number
(float) @number.float

(comment) @comment
((comment) @comment.documentation
 (#match? @comment.documentation "^/\\*\\*"))

[
  (php_tag)
  (php_end_tag)
] @tag

; Operators and punctuation

[
  "="
  "+="
  "-="
  "*="
  "/="
  ".="
  "%="
  "**="
  "??="
  "|="
  "&="
  "^="
  "<<="
  ">>="
  "+"
  "-"
  "*"
  "/"
  "%"
  "**"
  "."
  "=="
  "==="
  "!="
  "!=="
  "<>"
  "<"
  ">"
  "<="
  ">="
  "<=>"
  "&&"
  "||"
  "!"
  "??"
  "?"
  ":"
  "->"
  "?->"
  "=>"
  "::"
  "++"
  "--"
  "&"
  "|"
  "^"
  "~"
  "<<"
  ">>"
  "..."
  "@"
] @operator
["(" ")" "[" "]" "{" "}" "#["] @punctuation.bracket
["," ";" "\\"] @punctuation.delimiter
