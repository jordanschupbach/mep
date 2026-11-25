; Dart highlight captures (nvim-treesitter naming), after tree-sitter-dart's
; own queries/highlights.scm. Later patterns win, so the general ones
; ((identifier), (type_identifier)) come first and the specific ones after
; them. The grammar has no call node: a call is a name followed by a
; `selector` holding an `argument_part`.

; Identifiers

(identifier) @variable
(type_identifier) @type

((identifier) @type
 (#match? @type "^_?[A-Z][A-Za-z0-9_$]*[a-z][A-Za-z0-9_$]*$"))

((type_identifier) @type.builtin
 (#match? @type.builtin "^(int|double|num|bool|String|Object|dynamic|Never|Null|List|Set|Map|Iterable|Future|FutureOr|Stream|Record|Symbol|Type|Runes|Enum)$"))

[
  (this)
  (super)
] @variable.builtin

; Declarations

(class_definition name: (identifier) @type.definition)
(enum_declaration name: (identifier) @type.definition)
(mixin_declaration (identifier) @type.definition)
(extension_declaration name: (identifier) @type.definition)
(extension_type_declaration name: (identifier) @type.definition)
(type_alias (type_identifier) @type.definition)
(type_parameter (type_identifier) @type.parameter)

(function_signature name: (identifier) @function)
(method_signature (function_signature name: (identifier) @function.method))
(declaration (function_signature name: (identifier) @function.method))
(getter_signature name: (identifier) @function.method)
(setter_signature name: (identifier) @function.method)
(constructor_signature name: (identifier) @constructor)
(factory_constructor_signature (identifier) @constructor)
(redirecting_factory_constructor_signature (identifier) @constructor)
(constant_constructor_signature (identifier) @constructor)

(formal_parameter name: (identifier) @variable.parameter)
(constructor_param (identifier) @variable.member)
(super_formal_parameter (identifier) @variable.parameter)

(enum_constant name: (identifier) @constant)
(representation_declaration name: (identifier) @variable.member)

; Members and calls

(unconditional_assignable_selector (identifier) @variable.member)
(conditional_assignable_selector (identifier) @variable.member)
(cascade_selector (identifier) @variable.member)
(named_argument (label (identifier) @variable.parameter))

((identifier) @function.call
 .
 (selector . (argument_part)))

((selector (unconditional_assignable_selector (identifier) @function.method.call))
 .
 (selector . (argument_part)))

((selector (conditional_assignable_selector (identifier) @function.method.call))
 .
 (selector . (argument_part)))

(cascade_section
  (cascade_selector (identifier) @function.method.call)
  .
  (argument_part))

((identifier) @constructor
 .
 (selector . (argument_part))
 (#match? @constructor "^_?[A-Z]"))

; Annotations

(annotation "@" @attribute name: (identifier) @attribute)

; Keywords

[
  "class"
  "enum"
  "extension"
  "mixin"
  "typedef"
  "type"
] @keyword.type

[
  "abstract"
  "base"
  "covariant"
  "external"
  "final"
  "interface"
  "late"
  "required"
  "sealed"
  "static"
  (const_builtin)
  (final_builtin)
  (abstract)
  (base)
  (sealed)
  (interface)
  (mixin)
] @keyword.modifier

[
  "as"
  "deferred"
  "extends"
  "factory"
  "get"
  "hide"
  "implements"
  "in"
  "is"
  "new"
  "on"
  "operator"
  "set"
  "show"
  "var"
  "with"
  (inferred_type)
  (void_type)
] @keyword

[
  "import"
  "export"
  "library"
  "part"
  (part_of_builtin)
] @keyword.import

[
  "async"
  "async*"
  "await"
  "sync*"
  "yield"
] @keyword.coroutine

[
  "if"
  "else"
  "switch"
  "case"
  "default"
  "when"
] @keyword.conditional

[
  "for"
  "while"
  "do"
  "continue"
  (break_builtin)
] @keyword.repeat

"return" @keyword.return

[
  "try"
  "catch"
  "finally"
  "throw"
  (rethrow_builtin)
] @keyword.exception

[
  (assert_builtin)
  (case_builtin)
] @keyword

(conditional_expression ["?" ":"] @keyword.conditional.ternary)

"Function" @type.builtin

; Literals

(string_literal) @string
(escape_sequence) @string.escape

(template_substitution "$" @punctuation.special)
(template_substitution "{" @punctuation.special)
(template_substitution "}" @punctuation.special)
(template_substitution (identifier_dollar_escaped) @variable)

[
  (hex_integer_literal)
  (decimal_integer_literal)
] @number
(decimal_floating_point_literal) @number.float

[
  (true)
  (false)
] @boolean

(null_literal) @constant.builtin
(symbol_literal) @string.special.symbol

; Operators and punctuation

[
  (additive_operator)
  (multiplicative_operator)
  (relational_operator)
  (equality_operator)
  (shift_operator)
  (bitwise_operator)
  (logical_and_operator)
  (logical_or_operator)
  (increment_operator)
  (minus_operator)
  (negation_operator)
  (tilde_operator)
  (is_operator)
  (as_operator)
  (prefix_operator)
  (postfix_operator)
  "="
  "+="
  "-="
  "*="
  "/="
  "%="
  "~/="
  "<<="
  ">>="
  ">>>="
  "&="
  "^="
  "|="
  "??="
  "=>"
  "??"
  "!"
  "..."
  ".."
  "?.."
  "?."
] @operator

["." ";" ":" ","] @punctuation.delimiter
["(" ")" "[" "]" "{" "}"] @punctuation.bracket
(type_arguments ["<" ">"] @punctuation.bracket)
(type_parameters ["<" ">"] @punctuation.bracket)

; Comments (last: `///` and `/** */` are doc comments)

(comment) @comment
(documentation_comment) @comment.documentation
(script_tag) @keyword.directive
