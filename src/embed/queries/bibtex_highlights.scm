
[
  (string_type)
  (preamble_type)
  (entry_type)
] @keyword

[
  (junk)
  (comment)
] @comment

(command) @function

(number) @number

(field
  name: (identifier) @attribute)

[
  (brace_word)
  (quote_word)
] @string

[
  (key_brace)
  (key_paren)
] @text.reference

(string
  name: (identifier) @constant)
