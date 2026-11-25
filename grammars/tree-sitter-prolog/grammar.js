/*
 * All section numbers refer to: "ISO/IEC 13211: Information technology –
 * Programming languages – Prolog. International Organization for
 * Standardization, Geneva."
 */

const fields = {
    function: "function",
    operator: "operator",
  },
  // 6.5.1 Graphic character
  // mep: `-` escaped; upstream's `\+-\.` was the range + , - . and made
  // `+,` one graphic token.
  graphic_char = /[#\$\&\*\+\-\.\/:<=>\?@\^~]/,
  // 6.5.2 Alphanumeric characters
  small_letter_char = /[a-z]/,
  capital_letter_char = /[A-Z]/,
  decimal_digit_char = /[0-9]/,
  binary_digit_char = /[01]/,
  octal_digit_char = /[0-7]/,
  hexadecimal_digit_char = /[0-9A-Fa-f]/,
  underscore_char = "_",
  letter_char = choice(
    capital_letter_char,
    small_letter_char,
  ),
  alpha_char = choice(
    underscore_char,
    letter_char,
  ),
  alphanumeric_char = choice(
    alpha_char,
    decimal_digit_char,
  ),
  // 6.5.3 Solo characters
  cut_char = "!",
  open_char = "(",
  close_char = ")",
  comma_char = ",",
  semicolon_char = ";",
  open_list_char = "[",
  close_list_char = "]",
  open_curly_char = "{",
  close_curly_char = "}",
  head_tail_separator_char = "|",
  end_line_comment_char = "%",
  solo_char = choice(
    cut_char,
    open_char,
    close_char,
    comma_char,
    semicolon_char,
    open_list_char,
    close_list_char,
    open_curly_char,
    close_curly_char,
    head_tail_separator_char,
    end_line_comment_char,
  ),
  // 6.5.4 Layout characters
  space_char = " ",
  horizontal_tab_char = "\t",
  new_line_char = "\n",
  /* reasonable assumption: there are no NULL characters within the file. Use
   * eof() instead once https://github.com/tree-sitter/tree-sitter/pull/2488 is
   * in production (tree-sitter v0.23). The ISO specification does not deal with
   * these, as it does not accept single line comments on the last line.
   */
  end_of_file_char = "\0",
  layout_char = choice(
    space_char,
    horizontal_tab_char,
    new_line_char,
    end_of_file_char,
  ),
  // 6.5.5 Meta characters
  backslash_char = "\\",
  single_quote_char = "'",
  double_quote_char = "\"",
  back_quote_char = "`",
  meta_char = choice(
    backslash_char,
    single_quote_char,
    double_quote_char,
    back_quote_char,
  ),
  // 6.4.1 Layout text
  // mep: the newline is not part of the comment, so a comment on a last
  // line without one parses (upstream matched a NUL there).
  single_line_comment = seq(
    end_line_comment_char,
    /[^\n]*/,
  ),
  bracketed_comment = seq(
    '/*',
    /[^*]*\*+([^/*][^*]*\*+)*/,
    '/',
  ),
  // 6.4.2.1 Quoted characters
  meta_escape_sequence = seq(
    backslash_char,
    meta_char,
  ),
  symbolic_alert_char = "a",
  symbolic_backspace_char = "b",
  symbolic_carriage_return_char = "r",
  symbolic_form_feed_char = "f",
  symbolic_horizontal_tab_char = "t",
  symbolic_new_line_char = "n",
  symbolic_vertical_tab_char = "v",
  symbolic_control_char = choice(
    symbolic_alert_char,
    symbolic_backspace_char,
    symbolic_carriage_return_char,
    symbolic_form_feed_char,
    symbolic_horizontal_tab_char,
    symbolic_new_line_char,
    symbolic_vertical_tab_char,
    // mep: SWI-Prolog's \e (escape), \s (space) and \z (end of file).
    "e",
    "s",
    "z",
  ),
  control_escape_sequence = seq(
    backslash_char,
    symbolic_control_char,
  ),
  octal_escape_sequence = seq(
    backslash_char,
    repeat1(octal_digit_char),
    backslash_char,
  ),
  symbolic_hexadecimal_char = "x",
  hexadecimal_escape_sequence = seq(
    backslash_char,
    symbolic_hexadecimal_char,
    repeat1(hexadecimal_digit_char),
    backslash_char,
  ),
  non_quote_char = choice(
    graphic_char,
    alphanumeric_char,
    solo_char,
    space_char,
    meta_escape_sequence,
    control_escape_sequence,
    octal_escape_sequence,
    hexadecimal_escape_sequence,
    // mep: a tab, any non-ASCII character (UTF-8 text in strings and quoted
    // atoms) and SWI-Prolog's \uXXXX and \UXXXXXXXX escapes.
    horizontal_tab_char,
    /[^\x00-\x7f]/,
    seq(backslash_char, "u", hexadecimal_digit_char, hexadecimal_digit_char, hexadecimal_digit_char,
      hexadecimal_digit_char),
    seq(backslash_char, "U", hexadecimal_digit_char, hexadecimal_digit_char, hexadecimal_digit_char,
      hexadecimal_digit_char, hexadecimal_digit_char, hexadecimal_digit_char, hexadecimal_digit_char,
      hexadecimal_digit_char),
  ),
  single_quoted_character = choice(
    non_quote_char,
    seq(
      single_quote_char,
      single_quote_char,
    ),
    double_quote_char,
    back_quote_char,
  ),
  double_quoted_character = choice(
    non_quote_char,
    single_quote_char,
    seq(
      double_quote_char,
      double_quote_char,
    ),
    back_quote_char,
  ),
  back_quoted_character = choice(
    non_quote_char,
    single_quote_char,
    double_quote_char,
    seq(
      back_quote_char,
      back_quote_char,
    ),
  ),
  // 6.4.2 Names
  semicolon_token = semicolon_char,
  cut_token = cut_char,
  letter_digit_token = seq(
    small_letter_char,
    repeat(alphanumeric_char),
  ),
  graphic_token_char = choice(
    graphic_char,
    backslash_char,
  ),
  graphic_token = repeat1(graphic_token_char),
  // mep: also SWI-Prolog's \c, which skips the layout after it.
  continuation_escape_sequence = choice(
    seq(
      backslash_char,
      new_line_char,
    ),
    seq(
      backslash_char,
      "c",
      repeat(choice(space_char, horizontal_tab_char, new_line_char)),
    ),
  ),
  single_quoted_item = choice(
    single_quoted_character,
    continuation_escape_sequence,
  ),
  quoted_token = seq(
    single_quote_char,
    repeat(single_quoted_item),
    single_quote_char,
  ),
  name_token = choice(
    letter_digit_token,
    graphic_token,
    quoted_token,
    semicolon_token,
    cut_token,
  ),
  // 6.4.3 Variables
  variable_indicator_char = underscore_char,
  anonymous_variable = variable_indicator_char,
  named_variable = choice(
    seq(
      variable_indicator_char,
      repeat1(alphanumeric_char),
    ),
    seq(
      capital_letter_char,
      repeat(alphanumeric_char),
    ),
  ),
  variable_token = choice(
    anonymous_variable,
    named_variable,
  ),
  // 6.4.4 Integer numbers
  // w.r.t. ISO, sign is now part of the token
  positive_sign_char = "+",
  negative_sign_char = "-",
  sign = choice(
    negative_sign_char,
    optional(positive_sign_char),
  ),
  // mep: SWI-Prolog's digit groups (100_000).
  integer_constant = seq(
    repeat1(decimal_digit_char),
    repeat(seq(underscore_char, repeat1(decimal_digit_char))),
  ),
  // mep: 0'c for any quoted character c (0'a, 0' , 0'\n, 0''' and 0''),
  // not only ISO's 0''.
  character_code_constant = seq(
    "0",
    single_quote_char,
    choice(
      single_quoted_character,
      single_quote_char,
    ),
  ),
  binary_constant_indicator = "0b",
  binary_constant = seq(
    binary_constant_indicator,
    repeat1(binary_digit_char),
  ),
  octal_constant_indicator = "0o",
  octal_constant = seq(
    octal_constant_indicator,
    repeat1(octal_digit_char),
  ),
  hexadecimal_constant_indicator = "0x",
  hexadecimal_constant = seq(
    hexadecimal_constant_indicator,
    repeat1(hexadecimal_digit_char),
  ),
  integer_token = seq(
    sign,
    choice(
      integer_constant,
      character_code_constant,
      binary_constant,
      octal_constant,
      hexadecimal_constant,
    ),
  ),
  // 6.4.5 Floating point numbers
  // w.r.t. ISO, sign is now part of the token
  decimal_point_char = ".",
  exponent_char = choice("e", "E"),
  fraction = seq(
    decimal_point_char,
    repeat1(decimal_digit_char),
  ),
  exponent = seq(
    exponent_char,
    optional(sign),
    integer_constant,
  ),
  // mep: SWI-Prolog's 1e10 (an exponent without a fraction), 1.0Inf and
  // 1.5NaN.
  float_number_token = seq(
    sign,
    integer_constant,
    choice(
      seq(
        fraction,
        optional(choice(exponent, "Inf", "NaN")),
      ),
      exponent,
    ),
  ),
  // 6.4.6 Double quoted lists
  double_quoted_item = choice(
    double_quoted_character,
    continuation_escape_sequence,
  ),
  double_quoted_list_token = seq(
    double_quote_char,
    repeat(double_quoted_item),
    double_quote_char,
  ),
  // 6.4.7 Back quoted strings
  back_quoted_string = seq(
    back_quote_char,
    repeat(choice(
      back_quoted_character,
      continuation_escape_sequence,
    )),
    back_quote_char,
  ),
  // 6.4.8 Other tokens
  open_token = open_char,
  close_token = close_char,
  open_list_token = open_list_char,
  close_list_token = close_list_char,
  open_curly_token = open_curly_char,
  close_curly_token = close_curly_char,
  head_tail_separator_token = head_tail_separator_char,
  comma_token = comma_char,
  end_char = ".",
  end_token = end_char,
  // 6.4 Tokens
  name = token(name_token),
  variable = token(variable_token),
  double_quoted_list = token(double_quoted_list_token),
  ht_sep = token(head_tail_separator_token);

// mep: SWI-Prolog's default operator table (`current_op/3` in a fresh
// swipl, plus library(clpfd)'s), as [ISO priority, type, operators]. ISO
// priorities are inverted for Tree-sitter (1201 - priority: a higher
// Tree-sitter precedence binds tighter); xfx operators are made
// left-associative, as upstream does. Upstream knew only ISO's operators
// and lacked `:` (module qualification), the prefix `-`, `+` and `\`, and
// SWI's `*->`, `=@=`, `|`, `:=`, `>:<`, `div`, `xor`, ... .
const binary_operators = [
    [1105, "xfy", ["|"]],
    [1050, "xfy", ["->", "*->"]],
    [990, "xfx", [":="]],
    [760, "yfx", ["#<==>"]],
    [750, "xfy", ["#==>"]],
    [750, "yfx", ["#<=="]],
    [740, "yfx", ["#\\/"]],
    [730, "yfx", ["#\\"]],
    [720, "yfx", ["#/\\"]],
    [700, "xfx", [
      "=", "\\=", "==", "\\==", "@<", "@=<", "@>", "@>=", "=..", "is", "=:=", "=\\=", "<", "=<", ">", ">=",
      "=@=", "\\=@=", ">:<", ":<", "as", "#=", "#\\=", "#<", "#>", "#=<", "#>=", "in", "ins",
    ]],
    [600, "xfy", [":"]],
    [500, "yfx", ["+", "-", "/\\", "\\/", "xor"]],
    [500, "xfx", [".."]],
    [400, "yfx", ["*", "/", "//", "rem", "mod", "div", "rdiv", "divmod", "<<", ">>"]],
    [200, "xfx", ["**"]],
    [200, "xfy", ["^"]],
  ],
  // mep: prefix operators other than upstream's `:-`/`?-`. Each may also
  // stand alone as an atom (`maplist(-, ...)`, `meta_predicate p(+, -)`).
  // The declaration operators (dynamic, table, ...) are SWI's fx 1150 ones.
  prefix_operators = [
    [1150, "fx", [
      "dynamic", "discontiguous", "initialization", "meta_predicate", "module_transparent", "multifile",
      "public", "thread_local", "table", "volatile",
    ]],
    [900, "fy", ["\\+"]],
    [500, "fx", ["?"]],
    [200, "fy", ["-", "+", "\\"]],
  ],
  prefix_operator_names = prefix_operators.flatMap(([, , ops]) => ops);

module.exports = grammar({
  name: "prolog",
  extras: $ => [
    layout_char,
    $.comment,
  ],
  superTypes: $ => [
    $._term,
  ],
  rules: {
    // 6.2 Prolog text and data
    // 6.2.1 Prolog text
    source_file: $ =>
      repeat(
        choice(
          $.directive_term,
          $.clause_term,
        ),
      ),
    end: _ => token(end_token),
    // 6.2.1.1 Directives
    // mep: preferred to the prefix operator `:-` (now the same token) at the
    // start of a clause.
    directive_head: _ => prec(2000, ":-"),
    directive_term: $ =>
      seq(
        $.directive_head,
        $._term,
        $.end,
      ),
    // 6.2.1.2 Clauses
    clause_term: $ =>
      prec(
        1201,
        seq(
          $._term,
          $.end,
        ),
      ),
    // 6.3 Terms
    _term: $ =>
      choice(
        $._atomic_term,
        $.variable_term,
        $._compound_term,
      ),
    _compound_term: $ =>
      choice(
        $.functional_notation,
        $.operator_notation,
        $.list_notation,
        $.curly_bracketed_notation,
        $.double_quoted_list_notation,
        $.back_quoted_string_notation,
        $.dict,
        $.dict_access,
      ),
    // mep: SWI-Prolog 7 dicts, Tag{Key: Value, ...} (the `{` right after
    // the tag), and functional notation on dicts, Dict.key and
    // Dict.put(New).
    dict: $ =>
      seq(
        field("tag", choice($.atom, $.variable_term)),
        alias(token.immediate(open_curly_token), $.open_curly),
        optional($.arg_list),
        $.close_curly,
      ),
    dict_access: $ =>
      prec.left(seq(
        field("dict", choice($.variable_term, $.dict, $.dict_access)),
        field("key", alias(token.immediate(/\.[a-z][a-zA-Z0-9_]*/), $.dict_key)),
        optional(seq($.open_ct, $.arg_list, $.close)),
      )),
    // 6.3.1 Atomic terms
    _atomic_term: $ =>
      choice(
        $._number,
        $.atom,
      ),
    // 6.3.1.1 Numbers
    // w.r.t. ISO, sign is now part of the token
    _number: $ =>
      choice(
        $.integer,
        $.float_number,
      ),
    // 6.3.1.3 Atoms
    atom: $ =>
      choice(
        name,
        $.empty_list,
        $.empty_curly_brackets,
        // mep: a prefix operator as an atom.
        ...prefix_operator_names,
        ":-",
        "?-",
      ),
    empty_list: $ => seq($.open_list, $.close_list),
    empty_curly_brackets: $ => seq($.open_curly, $.close_curly),
    // 6.3.2 Variables
    variable_term: _ => variable,
    // 6.3.3 Compound terms - functional notation
    functional_notation: $ =>
      seq(
        field(fields.function, $.atom),
        $.open_ct,
        // mep: optional, for SWI-Prolog 7's zero-argument compounds (foo()).
        optional($.arg_list),
        $.close,
      ),
    arg_list: $ =>
      prec.right(seq(
        $._arg,
        repeat(seq(
          $.arg_list_separator,
          $._arg,
        )),
      )),
    arg_list_separator: $ => $.comma,
    // 6.3.3.1 Arguments
    _arg: $ =>
      prec(
        999,
        choice(
          $.atom,
          $._term,
        ),
      ),
    // 6.3.4 Compound terms - operator notation
    // 6.3.4.1 Operand
    // 6.3.4.2 Operators as functors
    operator_notation: $ =>
      choice(
        seq(
          $.open,
          $._term,
          $.close,
        ),
        // ISO rule removed to prevent ambiguity:
        // seq(
        //  $.open_ct,
        //  $._term,
        //  $.close,
        // ),
        // Treesitter/Prolog ISO precedences are inverted.
        // Non-associative operators are set to left-associative
        prec.left(
          1,
          seq(
            $._term,
            field(fields.operator, alias(/(:\-)|(\-\->)|(=>)|(==>)/, $.binary_operator)),
            $._term,
          ),
        ),
        prec.left(
          1,
          seq(
            // mep: strings, so `(:- dynamic(p/1))` is not lexed as a
            // graphic atom.
            field(fields.operator, choice(alias(":-", $.prefix_operator), alias("?-", $.prefix_operator))),
            $._term,
          ),
        ),
        prec.right(
          101,
          seq(
            $._term,
            field(fields.operator, alias(";", $.semicolon)),
            $._term,
          ),
        ),
        prec.right(
          201,
          seq(
            $._term,
            field(fields.operator, choice(alias("`,`", $.comma), $.comma)),
            $._term,
          ),
        ),
        // mep: the rest of SWI-Prolog's operators (binary_operators and
        // prefix_operators above).
        ...binary_operators.map(([priority, type, ops]) =>
          (type == "xfy" ? prec.right : prec.left)(
            1201 - priority,
            seq(
              $._term,
              field(fields.operator, choice(...ops.map(op => alias(op, $.binary_operator)))),
              $._term,
            ),
          )
        ),
        ...prefix_operators.map(([priority, , ops]) =>
          prec.right(
            1201 - priority,
            seq(
              field(fields.operator, choice(...ops.map(op => alias(op, $.prefix_operator)))),
              $._term,
            ),
          )
        ),
      ),
    // 6.3.5 Compound terms - list notation
    list_notation: $ =>
      seq(
        $.open_list,
        $._list_notation_items,
        $.close_list,
      ),
    // mep: any number of items before the `|` tail ([A, B|T]); upstream
    // allowed only one.
    _list_notation_items: $ =>
      seq(
        $._arg,
        repeat(seq(
          $.list_notation_separator,
          $._arg,
        )),
        optional(seq(ht_sep, $._arg)),
      ),
    list_notation_separator: $ => $.comma,
    // 6.3.6 Compound terms - curly bracketed forms
    curly_bracketed_notation: $ =>
      seq(
        $.open_curly,
        $._term,
        $.close_curly,
      ),
    // 6.3.7 Double quoted list notation
    double_quoted_list_notation: _ => double_quoted_list,
    // mep: ISO 6.4.7's back quoted strings (`abc`: a code list in SWI-Prolog
    // 7), which upstream defined but never used.
    back_quoted_string_notation: _ => token(back_quoted_string),
    // 6.4 Tokens
    open: _ => token(open_token),
    // mep: the `(` of functional notation follows its name immediately
    // (ISO 6.3.3): `-(1)` is the term -(1), `- (1)` the prefix operator
    // applied to (1).
    open_ct: _ => token.immediate(prec(1, open_token)),
    close: _ => token(close_token),
    open_list: _ => token(open_list_token),
    close_list: _ => token(close_list_token),
    open_curly: _ => token(open_curly_token),
    close_curly: _ => token(close_curly_token),
    comma: _ => token(comma_token),
    integer: _ => token(integer_token),
    float_number: _ => token(float_number_token),
    // 6.4.1 Layout text
    comment: _ => token(choice(single_line_comment, bracketed_comment)),
  },
});
