; mep's highlight query for tree-sitter-perl (2.1.2). Upstream's
; queries/highlights.scm is written for Neovim (@variable.scalar,
; @string.regex, @text, ...); this one uses the capture names
; mep.ts_capture_hl resolves, and drops the patterns mep would paint plain
; anyway. Later patterns win over earlier ones on the same span.

; --- Comments, POD, data ---------------------------------------------------

(comment) @comment
(pod) @comment.documentation
(data_section) @comment
(eof_marker) @preproc

((source_file . (comment) @preproc)
  (#match? @preproc "^#!"))

; --- Keywords ----------------------------------------------------------------

[ "use" "no" "require" ] @include

[ "package" "class" "role" ] @include

[ "if" "elsif" "unless" "else" ] @conditional

(conditional_expression [ "?" ":" ] @conditional)

[ "while" "until" "for" "foreach" ] @repeat

[ "try" "catch" "finally" ] @exception

"return" @keyword.return

[ "sub" "method" "async" ] @keyword.function

[
  "defer"
  "do" "eval"
  "my" "our" "local" "state" "field"
  "last" "next" "redo" "goto"
  "undef" "await"
] @keyword

[
  "or" "xor" "and" "not"
  "eq" "ne" "cmp" "lt" "le" "ge" "gt"
  "isa"
] @keyword.operator

(yadayada) @exception

(phaser_statement phase: _ @keyword)
(class_phaser_statement phase: _ @keyword)

[ "map" "grep" "sort" ] @function.builtin

; --- Literals ----------------------------------------------------------------

[
  (number)
  (version)
] @number

[
  (string_literal)
  (interpolated_string_literal)
  (quoted_word_list)
  (command_string)
  (heredoc_content)
  (replacement)
  (transliteration_content)
] @string

[
  (heredoc_token)
  (command_heredoc_token)
  (heredoc_end)
] @label

[ (escape_sequence) (escaped_delimiter) ] @string.escape

[
  (quoted_regexp)
  (match_regexp)
  (regexp_content)
] @string.special

[
  (quoted_regexp_modifiers)
  (match_regexp_modifiers)
  (substitution_regexp_modifiers)
  (transliteration_modifiers)
] @character

(autoquoted_bareword) @string.special

; --- Packages, subroutines, calls --------------------------------------------

(use_statement (package) @module)
(package_statement (package) @module)
(class_statement (package) @module)
(require_expression (bareword) @module)

(subroutine_declaration_statement name: (bareword) @function)
(method_declaration_statement name: (bareword) @function.method)
(attribute_name) @attribute
(attribute_value) @string

(label) @label
(statement_label label: _ @label)

(relational_expression operator: "isa" right: (bareword) @type)

(function) @function.call

(method_call_expression (method) @method.call)
(method_call_expression invocant: (bareword) @type)

(func0op_call_expression function: _ @function.builtin)
(func1op_call_expression function: _ @function.builtin)

((function) @function.builtin
  (#match? @function.builtin "^(accept|atan2|bind|binmode|bless|crypt|chmod|chown|connect|die|dbmopen|exec|fcntl|flock|getpriority|getprotobynumber|gethostbyaddr|getnetbyaddr|getservbyname|getservbyport|getsockopt|glob|index|ioctl|join|kill|link|listen|mkdir|msgctl|msgget|msgrcv|msgsend|opendir|print|printf|push|pack|pipe|return|rename|rindex|read|recv|reverse|say|select|seek|semctl|semget|semop|send|setpgrp|setpriority|seekdir|setsockopt|shmctl|shmread|shmwrite|shutdown|socket|socketpair|split|sprintf|splice|substr|system|symlink|syscall|sysopen|sysseek|sysread|syswrite|tie|truncate|unlink|unpack|utime|unshift|vec|warn|waitpid|formline|open|sort)$"))

; --- Variables ---------------------------------------------------------------

[ (scalar) (array) (arraylen) (hash) ] @variable

(glob) @variable.builtin

([ (varname) (filehandle) ] @variable.builtin
  (#match? @variable.builtin "^((ENV|ARGV|INC|ARGVOUT|SIG|STDIN|STDOUT|STDERR)|[_ab]|\\W|\\d+|\\^.*)$"))

((scalar) @variable.builtin
  (#match? @variable.builtin "^\\$(self|class)$"))

(signature (mandatory_parameter (scalar) @variable.parameter))
(signature (optional_parameter (scalar) @variable.parameter))

; --- Operators and punctuation -----------------------------------------------

(_ operator: _ @operator)
"\\" @operator

[ "=>" "," ";" "->" ] @punctuation.delimiter

[ "[" "]" "{" "}" "(" ")" ] @punctuation.bracket

((_ (autoquoted_bareword) (bareword) @constant))

