; Highlight captures for Ada, nvim-treesitter naming. mep's own, over
; tree-sitter-ada's node names: upstream's highlights.scm uses the older
; capture names (@include, @repeat, @conditional, @storageclass), captures
; every identifier as @reference last, and puts @error on ERROR nodes.
;
; Pattern order is load-bearing: two captures over the same bytes resolve
; later-pattern-wins, so the broad rules come first and the narrower ones
; that should override them after. Ada is case-insensitive: the grammar's
; keyword tokens match any case, and the builtin-name patterns below do too.

; ---- Names ------------------------------------------------------------------

(identifier) @variable

(parameter_specification . (identifier) @variable.parameter)
(parameter_specification (identifier) @variable.parameter . ",")
(choice_parameter_specification (identifier) @variable.parameter)
(discriminant_specification . (identifier) @variable.parameter)

(selected_component selector_name: (identifier) @variable.member)
(component_declaration . (identifier) @variable.member)
(component_choice_list (identifier) @variable.member)

(number_declaration . (identifier) @constant)
(enumeration_type_definition (identifier) @constant)
(exception_declaration . (identifier) @type)
(exception_choice (identifier) @type)
(raise_statement (identifier) @type)
(raise_statement (selected_component selector_name: (identifier) @type))

(with_clause (identifier) @module)
(with_clause (selected_component) @module)
(use_clause (identifier) @module)
(use_clause (selected_component) @module)
(package_declaration name: (identifier) @module)
(package_declaration name: (selected_component) @module)
(package_body name: (identifier) @module)
(package_body name: (selected_component) @module)
(generic_instantiation "package" name: (identifier) @module)
(generic_instantiation "package" name: (selected_component) @module)
(package_renaming_declaration name: (identifier) @module)

; ---- Types ------------------------------------------------------------------

(subtype_declaration subtype_mark: (identifier) @type)
(subtype_declaration subtype_mark: (selected_component selector_name: (identifier) @type))
(component_definition subtype_mark: (identifier) @type)
(component_definition subtype_mark: (selected_component selector_name: (identifier) @type))
(object_declaration subtype_mark: (identifier) @type)
(object_declaration subtype_mark: (selected_component selector_name: (identifier) @type))
(parameter_specification subtype_mark: (identifier) @type)
(parameter_specification subtype_mark: (selected_component selector_name: (identifier) @type))
(result_profile subtype_mark: (identifier) @type)
(result_profile subtype_mark: (selected_component selector_name: (identifier) @type))
(access_definition subtype_mark: (identifier) @type)
(access_definition subtype_mark: (selected_component selector_name: (identifier) @type))
(access_to_object_definition subtype_mark: (identifier) @type)
(access_to_object_definition subtype_mark: (selected_component selector_name: (identifier) @type))
(derived_type_definition subtype_mark: (identifier) @type)
(derived_type_definition subtype_mark: (selected_component selector_name: (identifier) @type))
(private_extension_declaration subtype_mark: (identifier) @type)
(private_extension_declaration subtype_mark: (selected_component selector_name: (identifier) @type))
(qualified_expression subtype_name: (identifier) @type)
(allocator subtype_mark: (identifier) @type)

((identifier) @type.builtin
 (#match? @type.builtin "^([iI][nN][tT][eE][gG][eE][rR]|[nN][aA][tT][uU][rR][aA][lL]|[pP][oO][sS][iI][tT][iI][vV][eE]|[lL][oO][nN][gG]_[iI][nN][tT][eE][gG][eE][rR]|[lL][oO][nN][gG]_[lL][oO][nN][gG]_[iI][nN][tT][eE][gG][eE][rR]|[sS][hH][oO][rR][tT]_[iI][nN][tT][eE][gG][eE][rR]|[fF][lL][oO][aA][tT]|[lL][oO][nN][gG]_[fF][lL][oO][aA][tT]|[lL][oO][nN][gG]_[lL][oO][nN][gG]_[fF][lL][oO][aA][tT]|[sS][hH][oO][rR][tT]_[fF][lL][oO][aA][tT]|[bB][oO][oO][lL][eE][aA][nN]|[cC][hH][aA][rR][aA][cC][tT][eE][rR]|[wW][iI][dD][eE]_[cC][hH][aA][rR][aA][cC][tT][eE][rR]|[wW][iI][dD][eE]_[wW][iI][dD][eE]_[cC][hH][aA][rR][aA][cC][tT][eE][rR]|[sS][tT][rR][iI][nN][gG]|[wW][iI][dD][eE]_[sS][tT][rR][iI][nN][gG]|[wW][iI][dD][eE]_[wW][iI][dD][eE]_[sS][tT][rR][iI][nN][gG]|[dD][uU][rR][aA][tT][iI][oO][nN])$"))

(full_type_declaration . (identifier) @type.definition)
(private_type_declaration . (identifier) @type.definition)
(private_extension_declaration . (identifier) @type.definition)
(incomplete_type_declaration . (identifier) @type.definition)
(subtype_declaration . (identifier) @type.definition)
(task_type_declaration . (identifier) @type.definition)
(protected_type_declaration . (identifier) @type.definition)
(formal_complete_type_declaration . (identifier) @type.definition)
(formal_incomplete_type_declaration . (identifier) @type.definition)

; ---- Subprograms ------------------------------------------------------------

(procedure_specification name: (identifier) @function)
(procedure_specification name: (selected_component selector_name: (identifier) @function))
(function_specification name: (identifier) @function)
(function_specification name: (selected_component selector_name: (identifier) @function))
(function_specification name: (string_literal) @function)
(entry_declaration . (identifier) @function)
(generic_instantiation "procedure" name: (identifier) @function)
(generic_instantiation "function" name: (identifier) @function)

; A call: a procedure call statement, a function call with arguments, and
; their selected (Pkg.Proc / Obj.Method) forms.
(procedure_call_statement name: (identifier) @function.call)
(procedure_call_statement name: (selected_component selector_name: (identifier) @function.method.call))
(function_call name: (identifier) @function.call)
(function_call name: (selected_component selector_name: (identifier) @function.method.call))

((procedure_call_statement name: (identifier) @function.builtin)
 (#match? @function.builtin "^([pP][uU][tT]|[pP][uU][tT]_[lL][iI][nN][eE]|[nN][eE][wW]_[lL][iI][nN][eE]|[gG][eE][tT]|[gG][eE][tT]_[lL][iI][nN][eE]|[sS][kK][iI][pP]_[lL][iI][nN][eE])$"))

; An attribute (X'Image, T'First, Obj'Access).
(attribute_designator (identifier) @attribute)
(range_attribute_designator "range" @attribute)
(tick) @punctuation.special

(pragma_g "pragma" @keyword.directive)
(pragma_g . "pragma" . (identifier) @keyword.directive)
(aspect_association . (identifier) @attribute)

(loop_label (identifier) @label)
(label (identifier) @label)

; ---- Literals ---------------------------------------------------------------

(numeric_literal) @number
(string_literal) @string
(character_literal) @character

((identifier) @boolean
 (#match? @boolean "^([tT][rR][uU][eE]|[fF][aA][lL][sS][eE])$"))

(primary_null) @constant.builtin

; ---- Keywords ---------------------------------------------------------------

[
  "abort"
  "abstract"
  "accept"
  "access"
  "aliased"
  "all"
  "array"
  "at"
  "begin"
  "body"
  "declare"
  "delay"
  "delta"
  "digits"
  "do"
  "end"
  "entry"
  "generic"
  "interface"
  "is"
  "limited"
  "null"
  "of"
  "others"
  "out"
  "overriding"
  "parallel"
  "pragma"
  "private"
  "protected"
  "range"
  "renames"
  "requeue"
  "separate"
  "synchronized"
  "tagged"
  "task"
  "terminate"
  "until"
  "when"
  "with"
  "constant"
  "goto"
  "select"
  "use"
] @keyword

[
  "function"
  "procedure"
  "package"
] @keyword.function

[
  "type"
  "subtype"
  "record"
  "new"
] @keyword.type

(with_clause "with" @keyword.import)
(with_clause "limited" @keyword.import)
(with_clause "private" @keyword.import)
(use_clause "use" @keyword.import)
(use_clause "type" @keyword.import)
(use_clause "all" @keyword.import)

[
  "and"
  "or"
  "xor"
  "not"
  "abs"
  "mod"
  "rem"
  "in"
  "some"
] @keyword.operator

[
  "while"
  "loop"
  "for"
  "reverse"
  "exit"
] @keyword.repeat

(loop_statement "end" @keyword.repeat)

"return" @keyword.return

[
  "if"
  "then"
  "else"
  "elsif"
  "case"
] @keyword.conditional

(if_statement "end" @keyword.conditional)
(case_statement "end" @keyword.conditional)

[
  "exception"
  "raise"
] @keyword.exception

(raise_statement "with" @keyword.exception)

[
  "#if"
  "#elsif"
  "#else"
  "#end"
] @keyword.directive

; ---- Operators and punctuation ----------------------------------------------

[
  ":="
  "=>"
  ".."
  "<>"
  "&"
  "+"
  "-"
  "*"
  "**"
  "/"
  "="
  "/="
  "<"
  "<="
  ">"
  ">="
  "|"
] @operator

["(" ")" "[" "]" "<<" ">>"] @punctuation.bracket
["," ";" ":" "."] @punctuation.delimiter

; ---- Comments ---------------------------------------------------------------

(comment) @comment

; GNATdoc: the comment right after a declaration documents it.
((subprogram_declaration) . (comment) @comment.documentation)
((full_type_declaration) . (comment) @comment.documentation)
((private_type_declaration) . (comment) @comment.documentation)
((private_extension_declaration) . (comment) @comment.documentation)
((subtype_declaration) . (comment) @comment.documentation)
((object_declaration) . (comment) @comment.documentation)
((number_declaration) . (comment) @comment.documentation)
((exception_declaration) . (comment) @comment.documentation)
((component_declaration) . (comment) @comment.documentation)
((expression_function_declaration) . (comment) @comment.documentation)
((null_procedure_declaration) . (comment) @comment.documentation)
((generic_instantiation) . (comment) @comment.documentation)
