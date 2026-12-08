
; Comments
[
  (line_comment)
  (block_comment)
  (comment_environment)
] @comment

; Every \command gets the function color as the baseline; more specific
; patterns below (sectioning, includes, begin/end) paint over it. TeX
; conditionals are excluded here rather than just recaptured by the
; @keyword patterns at the bottom: both captures would cover the exact
; same span, and TreesitterHighlight's widest-first paint order breaks
; equal-length ties arbitrarily -- excluding them from the baseline is
; what makes the keyword color deterministic.
((command_name) @function
  (#not-match? @function "^\\\\(if[a-zA-Z@]*|fi|else)$"))

; \begin{env} / \end{env}
(begin
  command: _ @keyword
  name: (curly_group_text
    (text) @type))
(end
  command: _ @keyword
  name: (curly_group_text
    (text) @type))

; Sectioning: same hottest-to-coolest-by-depth text.title.N progression
; markdown headings use, so the sidebar/structure colors match the buffer.
(part
  command: _ @keyword
  text: (curly_group
    (_) @text.title.1))
(chapter
  command: _ @keyword
  text: (curly_group
    (_) @text.title.1))
(section
  command: _ @keyword
  text: (curly_group
    (_) @text.title.2))
(subsection
  command: _ @keyword
  text: (curly_group
    (_) @text.title.3))
(subsubsection
  command: _ @keyword
  text: (curly_group
    (_) @text.title.4))
(paragraph
  command: _ @keyword
  text: (curly_group
    (_) @text.title.5))
(subparagraph
  command: _ @keyword
  text: (curly_group
    (_) @text.title.6))
(title_declaration
  command: _ @keyword
  text: (curly_group
    (_) @text.title.1))
(author_declaration
  command: _ @keyword)

; Math zones: a flat wash over the whole formula; commands/delimiters
; inside repaint themselves via narrower captures.
[
  (displayed_equation)
  (inline_formula)
] @text.math
(math_environment) @text.math

; Preamble / file inclusion
(class_include
  command: _ @include
  path: (curly_group_path) @string)
(package_include
  command: _ @include
  paths: (curly_group_path_list) @string)
(latex_include
  command: _ @include
  path: (curly_group_path) @string)
(bibtex_include
  command: _ @include
  paths: (curly_group_path_list) @string)
(biblatex_include
  glob: (curly_group_glob_pattern) @string)
(graphics_include
  command: _ @include
  path: (curly_group_path) @string)

; Labels, references, citations
(label_definition
  command: _ @function
  name: (curly_group_label
    (_) @text.reference))
(label_reference
  command: _ @function
  names: (curly_group_label_list
    (_) @text.reference))
(citation
  command: _ @function
  keys: (curly_group_text_list
    (_) @text.reference))
(hyperlink
  command: _ @function
  uri: (curly_group_uri
    (_) @text.uri))

; Command/environment definitions
(new_command_definition
  command: _ @function.macro)
(old_command_definition
  command: _ @function.macro)
(environment_definition
  command: _ @function.macro
  name: (curly_group_text
    (_) @type))

; Key-value options ([width=0.5\textwidth, ...])
(key_value_pair
  key: (_) @attribute)

; Inline emphasis, mirroring markdown's text.strong/text.emphasis colors
((generic_command
  command: (command_name) @_cmd
  arg: (curly_group
    (_) @text.emphasis))
  (#any-of? @_cmd "\\emph" "\\textit" "\\itshape"))
((generic_command
  command: (command_name) @_cmd
  arg: (curly_group
    (_) @text.strong))
  (#any-of? @_cmd "\\textbf" "\\bfseries"))

; Verbatim bodies render literal-green, like markdown code spans
(verbatim_environment) @text.literal

; TeX conditionals (\ifdefined ... \else ... \fi)
((generic_command
  command: (command_name) @keyword)
  (#match? @keyword "^\\\\if[a-zA-Z@]*$"))
((generic_command
  command: (command_name) @keyword)
  (#any-of? @keyword "\\fi" "\\else"))

; \todo{...} and friends stand out as warnings
(todo
  command: _ @warn)
