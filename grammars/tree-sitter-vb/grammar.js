/**
 * @file Visual Basic (VB.NET) grammar for tree-sitter -- mep's own.
 * @license MIT
 *
 * VB is line-oriented: a newline ends a statement unless the line ends
 * with ` _` (explicit continuation) or the statement cannot end there
 * (after `,`, `(`, an operator, `=`, ...: implicit continuation). The
 * newline is a token only where a statement may end; everywhere else the
 * lexer skips it as whitespace, which gives implicit continuation for free.
 * Keywords are case-insensitive (`ci`), and contextual ones (`Get`, `Key`,
 * `Off`, `From`...) stay usable as names because tree-sitter only takes a
 * keyword where the parser can use it.
 */

const PREC = {
  lambda: -1,
  xor: 1,
  or: 2,
  and: 3,
  not: 4,
  compare: 5,
  shift: 6,
  concat: 7,
  add: 8,
  mod: 9,
  intdiv: 10,
  mul: 11,
  unary: 12,
  pow: 13,
  await: 14,
  primary: 16,
};

/** A case-insensitive keyword, aliased to its canonical spelling. */
function ci(word) {
  const pattern = word
    .split('')
    .map(c => (c.toLowerCase() !== c.toUpperCase() ? `[${c.toLowerCase()}${c.toUpperCase()}]` : c))
    .join('');
  return alias(new RegExp(pattern), word);
}

function sep1(rule, separator) {
  return seq(rule, repeat(seq(separator, rule)));
}

function commaSep1(rule) {
  return sep1(rule, ',');
}

const MODIFIERS = [
  'Public', 'Private', 'Protected', 'Friend', 'Shared', 'Shadows', 'Overloads', 'Overrides',
  'Overridable', 'NotOverridable', 'MustInherit', 'NotInheritable', 'Partial', 'ReadOnly',
  'WriteOnly', 'WithEvents', 'Widening', 'Narrowing', 'Default', 'Async', 'Iterator', 'Static',
];

const PRIMITIVE_TYPES = [
  'Boolean', 'Byte', 'Char', 'Date', 'Decimal', 'Double', 'Integer', 'Long', 'Object', 'SByte',
  'Short', 'Single', 'String', 'UInteger', 'ULong', 'UShort',
];

const CAST_FUNCTIONS = [
  'CBool', 'CByte', 'CChar', 'CDate', 'CDbl', 'CDec', 'CInt', 'CLng', 'CObj', 'CSByte', 'CShort',
  'CSng', 'CStr', 'CUInt', 'CULng', 'CUShort',
];

const OVERLOADABLE_OPERATORS = [
  '+', '-', '*', '/', '\\', '&', '^', '<<', '>>', '=', '<>', '<', '>', '<=', '>=',
];

module.exports = grammar({
  name: 'vb',

  word: $ => $.identifier,

  externals: $ => [$._newline, $._query_newline],

  extras: $ => [
    /[ \t\f\r\n ﻿]/,
    $.comment,
    $.line_continuation,
    $.preprocessor_directive,
  ],

  conflicts: $ => [
    [$.property_declaration, $.property_block],
  ],

  rules: {
    source_file: $ => seq(
      repeat(choice(seq($._top_item, $._terminator), $._terminator)),
      optional($._top_item),
    ),

    _top_item: $ => choice(
      $.option_statement,
      $.imports_statement,
      $.attribute_statement,
      $._namespace_member,
    ),

    _terminator: $ => choice($._newline, ':'),

    // --- Comments, continuations, directives ------------------------------------

    comment: _ => token(choice(
      /'[^\r\n]*/,
      /‘[^\r\n]*/,
      /’[^\r\n]*/,
      /[rR][eE][mM]([ \t][^\r\n]*)?/,
    )),

    line_continuation: _ => token(seq('_', /[ \t]*/, optional(/'[^\r\n]*/), /\r?\n/)),

    preprocessor_directive: _ => token(seq(
      '#',
      /[ \t]*/,
      choice(
        /[iI][fF]/, /[eE][lL][sS][eE][iI][fF]/, /[eE][lL][sS][eE]/, /[eE][nN][dD]/,
        /[rR][eE][gG][iI][oO][nN]/, /[cC][oO][nN][sS][tT]/, /[dD][iI][sS][aA][bB][lL][eE]/,
        /[eE][nN][aA][bB][lL][eE]/, /[eE][xX][tT][eE][rR][nN][aA][lL][a-zA-Z]*/,
      ),
      /[^\r\n]*/,
    )),

    // --- File-level statements ----------------------------------------------------

    option_statement: $ => seq(
      ci('Option'),
      field('name', choice(ci('Strict'), ci('Explicit'), ci('Infer'), ci('Compare'))),
      optional(field('value', choice(ci('On'), ci('Off'), ci('Binary'), ci('Text')))),
    ),

    imports_statement: $ => seq(
      ci('Imports'),
      commaSep1(choice(
        seq(field('alias', $.identifier), '=', field('namespace', $.type_name)),
        field('namespace', $.type_name),
        $.xml_namespace,
      )),
    ),

    xml_namespace: _ => token(seq('<', /[^>\r\n]*/, '>')),

    attribute_statement: $ => seq(
      '<',
      field('target', choice(ci('Assembly'), ci('Module'))),
      ':',
      commaSep1($.attribute),
      '>',
    ),

    namespace_block: $ => seq(
      ci('Namespace'),
      field('name', $.namespace_name),
      $._terminator,
      field('body', optional($.namespace_body)),
      ci('End'),
      ci('Namespace'),
    ),

    namespace_name: $ => choice(
      seq(ci('Global'), repeat1(seq('.', $.identifier))),
      ci('Global'),
      sep1($.identifier, '.'),
    ),

    namespace_body: $ => repeat1(choice(seq($._namespace_member, $._terminator), $._terminator)),

    _namespace_member: $ => choice(
      $.namespace_block,
      $.class_block,
      $.structure_block,
      $.module_block,
      $.interface_block,
      $.enum_block,
      $.delegate_declaration,
    ),

    // --- Types -------------------------------------------------------------------

    _attributes: $ => repeat1($.attribute_block),

    attribute_block: $ => seq('<', commaSep1($.attribute), '>', optional($._newline)),

    attribute: $ => seq(field('name', $.type_name), optional(field('arguments', $.argument_list))),

    _modifiers: $ => repeat1($.modifier),

    modifier: _ => choice(...MODIFIERS.map(ci)),

    class_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Class'),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameter_list)),
      $._terminator,
      optional(field('body', $.type_body)),
      ci('End'),
      ci('Class'),
    ),

    structure_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Structure'),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameter_list)),
      $._terminator,
      optional(field('body', $.type_body)),
      ci('End'),
      ci('Structure'),
    ),

    module_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Module'),
      field('name', $.identifier),
      $._terminator,
      optional(field('body', $.type_body)),
      ci('End'),
      ci('Module'),
    ),

    interface_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Interface'),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameter_list)),
      $._terminator,
      optional(field('body', $.interface_body)),
      ci('End'),
      ci('Interface'),
    ),

    enum_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Enum'),
      field('name', $.identifier),
      optional(seq(ci('As'), field('type', $._type))),
      $._terminator,
      optional(field('body', $.enum_body)),
      ci('End'),
      ci('Enum'),
    ),

    enum_body: $ => repeat1(choice(seq($.enum_member, $._terminator), $._terminator)),

    enum_member: $ => seq(
      optional($._attributes),
      field('name', $.identifier),
      optional(seq('=', field('value', $._expression))),
    ),

    type_body: $ => repeat1(choice(seq($._member, $._terminator), $._terminator)),

    interface_body: $ => repeat1(choice(seq($._interface_member, $._terminator), $._terminator)),

    _member: $ => choice(
      $.inherits_statement,
      $.implements_statement,
      $.class_block,
      $.structure_block,
      $.module_block,
      $.interface_block,
      $.enum_block,
      $.delegate_declaration,
      $.method_block,
      $.method_declaration,
      $.declare_statement,
      $.operator_block,
      $.property_block,
      $.property_declaration,
      $.event_declaration,
      $.event_block,
      $.field_declaration,
    ),

    _interface_member: $ => choice(
      $.inherits_statement,
      $.class_block,
      $.structure_block,
      $.interface_block,
      $.enum_block,
      $.delegate_declaration,
      alias($._interface_method, $.method_declaration),
      alias($._interface_property, $.property_declaration),
      $.event_declaration,
    ),

    inherits_statement: $ => seq(ci('Inherits'), commaSep1($._type)),

    implements_statement: $ => seq(ci('Implements'), commaSep1($._type)),

    type_parameter_list: $ => seq($._open_of, commaSep1($.type_parameter), ')'),

    // `(Of` is one token: after a name, `(` alone cannot tell type arguments from arguments.
    _open_of: _ => alias(token(seq('(', /[ \t]*/, /[oO][fF]/, /[ \t\r\n]/)), '(Of'),

    type_parameter: $ => seq(
      optional(choice(ci('In'), ci('Out'))),
      field('name', $.identifier),
      optional(seq(ci('As'), choice(
        $._constraint,
        seq('{', commaSep1($._constraint), '}'),
      ))),
    ),

    _constraint: $ => choice($._type, ci('New'), ci('Class'), ci('Structure')),

    // --- Members -----------------------------------------------------------------

    _method_signature: $ => seq(
      field('kind', choice(ci('Sub'), ci('Function'))),
      field('name', choice($.identifier, ci('New'))),
      optional(field('type_parameters', $.type_parameter_list)),
      optional(field('parameters', $.parameter_list)),
      optional($.as_clause),
      optional(choice($.handles_clause, $.implements_clause)),
    ),

    method_block: $ => choice(
      seq(
        optional($._attributes),
        optional($._modifiers),
        field('kind', ci('Sub')),
        field('name', choice($.identifier, ci('New'))),
        optional(field('type_parameters', $.type_parameter_list)),
        optional(field('parameters', $.parameter_list)),
        optional(choice($.handles_clause, $.implements_clause)),
        $._terminator,
        optional(field('body', $.block)),
        ci('End'),
        ci('Sub'),
      ),
      seq(
        optional($._attributes),
        optional($._modifiers),
        field('kind', ci('Function')),
        field('name', $.identifier),
        optional(field('type_parameters', $.type_parameter_list)),
        optional(field('parameters', $.parameter_list)),
        optional($.as_clause),
        optional(choice($.handles_clause, $.implements_clause)),
        $._terminator,
        optional(field('body', $.block)),
        ci('End'),
        ci('Function'),
      ),
    ),

    // MustOverride members have no body.
    method_declaration: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      alias(ci('MustOverride'), $.modifier),
      optional($._modifiers),
      $._method_signature,
    ),

    _interface_method: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      $._method_signature,
    ),

    declare_statement: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Declare'),
      optional(choice(ci('Ansi'), ci('Unicode'), ci('Auto'))),
      field('kind', choice(ci('Sub'), ci('Function'))),
      field('name', $.identifier),
      ci('Lib'),
      field('library', $.string_literal),
      optional(seq(ci('Alias'), field('alias', $.string_literal))),
      optional(field('parameters', $.parameter_list)),
      optional($.as_clause),
    ),

    delegate_declaration: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Delegate'),
      field('kind', choice(ci('Sub'), ci('Function'))),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameter_list)),
      optional(field('parameters', $.parameter_list)),
      optional($.as_clause),
    ),

    operator_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Operator'),
      field('operator', choice(
        ...OVERLOADABLE_OPERATORS,
        ci('Mod'), ci('Like'), ci('Not'), ci('And'), ci('Or'), ci('Xor'), ci('IsTrue'), ci('IsFalse'),
        ci('CType'),
      )),
      field('parameters', $.parameter_list),
      optional($.as_clause),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      ci('Operator'),
    ),

    _property_header: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Property'),
      field('name', $.identifier),
      optional(field('parameters', $.parameter_list)),
      optional($.as_clause),
      optional(seq('=', field('value', $._expression))),
      optional($.implements_clause),
    ),

    // An auto-implemented property (or one in an interface): no accessors.
    property_declaration: $ => choice(
      $._property_header,
      seq(
        optional($._attributes),
        optional($._modifiers),
        alias(ci('MustOverride'), $.modifier),
        optional($._modifiers),
        ci('Property'),
        field('name', $.identifier),
        optional(field('parameters', $.parameter_list)),
        optional($.as_clause),
        optional($.implements_clause),
      ),
    ),

    _interface_property: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Property'),
      field('name', $.identifier),
      optional(field('parameters', $.parameter_list)),
      optional($.as_clause),
    ),

    property_block: $ => seq(
      $._property_header,
      $._terminator,
      repeat($._terminator),
      repeat1(seq($.accessor_block, repeat1($._terminator))),
      ci('End'),
      ci('Property'),
    ),

    accessor_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      field('kind', choice(ci('Get'), ci('Set'), ci('AddHandler'), ci('RemoveHandler'), ci('RaiseEvent'))),
      optional(field('parameters', $.parameter_list)),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      choice(ci('Get'), ci('Set'), ci('AddHandler'), ci('RemoveHandler'), ci('RaiseEvent')),
    ),

    event_declaration: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Event'),
      field('name', $.identifier),
      optional(choice(field('parameters', $.parameter_list), $.as_clause)),
      optional($.implements_clause),
    ),

    event_block: $ => seq(
      optional($._attributes),
      optional($._modifiers),
      ci('Custom'),
      ci('Event'),
      field('name', $.identifier),
      $.as_clause,
      optional($.implements_clause),
      $._terminator,
      repeat($._terminator),
      repeat1(seq($.accessor_block, repeat1($._terminator))),
      ci('End'),
      ci('Event'),
    ),

    field_declaration: $ => seq(
      optional($._attributes),
      choice(
        seq($._modifiers, optional(choice(ci('Dim'), ci('Const')))),
        ci('Dim'),
        ci('Const'),
      ),
      commaSep1($.variable_declarator),
    ),

    variable_declarator: $ => prec.right(seq(
      field('name', $.identifier),
      optional('?'),
      optional(field('bounds', $.argument_list)),
      optional($.as_clause),
      optional(seq('=', field('value', $._expression))),
    )),

    as_clause: $ => seq(
      ci('As'),
      repeat($.attribute_block),
      choice(field('type', $._type), $.new_expression),
    ),

    handles_clause: $ => seq(ci('Handles'), commaSep1($._expression)),

    implements_clause: $ => seq(ci('Implements'), commaSep1($.type_name)),

    parameter_list: $ => seq('(', optional(commaSep1($.parameter)), ')'),

    parameter: $ => seq(
      repeat($.attribute_block),
      repeat(choice(ci('Optional'), ci('ByVal'), ci('ByRef'), ci('ParamArray'))),
      field('name', $.identifier),
      optional('?'),
      optional(seq('(', repeat(','), ')')),
      optional(seq(ci('As'), field('type', $._type))),
      optional(seq('=', field('default', $._expression))),
    ),

    // --- Statements --------------------------------------------------------------

    block: $ => repeat1(choice(seq($._statement, $._terminator), $._terminator)),

    _statement: $ => choice(
      $._simple_statement,
      $.if_block,
      $.select_block,
      $.for_block,
      $.for_each_block,
      $.while_block,
      $.do_block,
      $.try_block,
      $.using_block,
      $.with_block,
      $.synclock_block,
    ),

    // The statements a single-line If or Sub lambda may hold.
    _simple_statement: $ => choice(
      $.local_declaration,
      $.assignment_statement,
      $.expression_statement,
      $.call_statement,
      $.return_statement,
      $.exit_statement,
      $.continue_statement,
      $.throw_statement,
      $.raise_event_statement,
      $.handler_statement,
      $.redim_statement,
      $.erase_statement,
      $.goto_statement,
      $.label_statement,
      $.on_error_statement,
      $.resume_statement,
      $.stop_statement,
      $.yield_statement,
      $.single_line_if,
    ),

    local_declaration: $ => prec.right(seq(
      choice(
        ci('Dim'),
        ci('Const'),
        seq(ci('Static'), optional(ci('Dim'))),
      ),
      commaSep1($.variable_declarator),
    )),

    assignment_statement: $ => prec.right(seq(
      field('left', $._primary_expression),
      field('operator', choice('=', '+=', '-=', '*=', '/=', '\\=', '^=', '&=', '<<=', '>>=')),
      field('right', $._expression),
    )),

    expression_statement: $ => prec(-1, choice(
      $.invocation,
      $.member_access,
      $.identifier,
      $.await_expression,
      $.generic_name,
    )),

    call_statement: $ => prec.right(seq(ci('Call'), $._expression)),

    return_statement: $ => prec.right(seq(ci('Return'), optional($._expression))),

    exit_statement: $ => seq(ci('Exit'), choice(
      ci('Sub'), ci('Function'), ci('Property'), ci('For'), ci('Do'), ci('While'), ci('Select'), ci('Try'),
    )),

    continue_statement: $ => seq(ci('Continue'), choice(ci('For'), ci('Do'), ci('While'))),

    throw_statement: $ => prec.right(seq(ci('Throw'), optional($._expression))),

    raise_event_statement: $ => prec.right(seq(ci('RaiseEvent'), field('name', $.identifier), optional($.argument_list))),

    handler_statement: $ => prec.right(seq(
      choice(ci('AddHandler'), ci('RemoveHandler')),
      field('event', $._expression),
      ',',
      field('handler', $._expression),
    )),

    redim_statement: $ => prec.right(seq(ci('ReDim'), optional(ci('Preserve')), commaSep1($._primary_expression))),

    erase_statement: $ => prec.right(seq(ci('Erase'), commaSep1($._expression))),

    goto_statement: $ => seq(ci('GoTo'), field('label', choice($.identifier, $.integer_literal))),

    label_statement: $ => seq(field('label', $.integer_literal), ':'),

    on_error_statement: $ => seq(ci('On'), ci('Error'), choice(
      seq(ci('GoTo'), choice($.identifier, $.integer_literal, seq('-', $.integer_literal))),
      seq(ci('Resume'), ci('Next')),
    )),

    resume_statement: $ => prec.right(seq(ci('Resume'), optional(choice(ci('Next'), $.identifier, $.integer_literal)))),

    stop_statement: _ => ci('Stop'),

    yield_statement: $ => prec.right(seq(ci('Yield'), $._expression)),

    if_block: $ => seq(
      ci('If'),
      field('condition', $._expression),
      optional(ci('Then')),
      $._newline,
      optional(field('consequence', $.block)),
      repeat($.elseif_clause),
      optional($.else_clause),
      ci('End'),
      ci('If'),
    ),

    elseif_clause: $ => seq(
      choice(ci('ElseIf'), seq(ci('Else'), ci('If'))),
      field('condition', $._expression),
      optional(ci('Then')),
      $._terminator,
      optional(field('consequence', $.block)),
    ),

    else_clause: $ => seq(ci('Else'), $._terminator, optional(field('body', $.block))),

    single_line_if: $ => prec.right(seq(
      ci('If'),
      field('condition', $._expression),
      ci('Then'),
      field('consequence', $._single_line_statements),
      optional(seq(ci('Else'), field('alternative', $._single_line_statements))),
    )),

    _single_line_statements: $ => prec.right(sep1($._simple_statement, ':')),

    select_block: $ => seq(
      ci('Select'),
      optional(ci('Case')),
      field('value', $._expression),
      $._terminator,
      repeat($._terminator),
      repeat($.case_clause),
      ci('End'),
      ci('Select'),
    ),

    case_clause: $ => seq(
      ci('Case'),
      choice(ci('Else'), commaSep1($._case_item)),
      $._terminator,
      optional(field('body', $.block)),
    ),

    _case_item: $ => choice(
      $._expression,
      seq($._expression, ci('To'), $._expression),
      seq(optional(ci('Is')), choice('=', '<>', '<', '>', '<=', '>='), $._expression),
    ),

    for_block: $ => seq(
      ci('For'),
      field('variable', $._loop_variable),
      '=',
      field('start', $._expression),
      ci('To'),
      field('end', $._expression),
      optional(seq(ci('Step'), field('step', $._expression))),
      $._terminator,
      optional(field('body', $.block)),
      ci('Next'),
      optional(commaSep1($._expression)),
    ),

    for_each_block: $ => seq(
      ci('For'),
      ci('Each'),
      field('variable', $._loop_variable),
      ci('In'),
      field('collection', $._expression),
      $._terminator,
      optional(field('body', $.block)),
      ci('Next'),
      optional(commaSep1($._expression)),
    ),

    _loop_variable: $ => choice(
      seq($.identifier, optional('?'), ci('As'), $._type),
      $._primary_expression,
    ),

    while_block: $ => seq(
      ci('While'),
      field('condition', $._expression),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      ci('While'),
    ),

    do_block: $ => seq(
      ci('Do'),
      optional(seq(choice(ci('While'), ci('Until')), field('condition', $._expression))),
      $._terminator,
      optional(field('body', $.block)),
      ci('Loop'),
      optional(seq(choice(ci('While'), ci('Until')), field('condition', $._expression))),
    ),

    try_block: $ => seq(
      ci('Try'),
      $._terminator,
      optional(field('body', $.block)),
      repeat($.catch_clause),
      optional($.finally_clause),
      ci('End'),
      ci('Try'),
    ),

    catch_clause: $ => seq(
      ci('Catch'),
      optional(seq(field('name', $.identifier), optional(seq(ci('As'), field('type', $._type))))),
      optional(seq(ci('When'), field('filter', $._expression))),
      $._terminator,
      optional(field('body', $.block)),
    ),

    finally_clause: $ => seq(ci('Finally'), $._terminator, optional(field('body', $.block))),

    using_block: $ => seq(
      ci('Using'),
      choice(commaSep1(alias($._using_declarator, $.variable_declarator)), $._expression),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      ci('Using'),
    ),

    _using_declarator: $ => prec(20, seq(
      field('name', $.identifier),
      choice(
        $.as_clause,
        seq(optional($.as_clause), '=', field('value', $._expression)),
      ),
    )),

    with_block: $ => seq(
      ci('With'),
      field('object', $._expression),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      ci('With'),
    ),

    synclock_block: $ => seq(
      ci('SyncLock'),
      field('lock', $._expression),
      $._terminator,
      optional(field('body', $.block)),
      ci('End'),
      ci('SyncLock'),
    ),

    // --- Expressions ---------------------------------------------------------------

    _expression: $ => choice(
      $._primary_expression,
      $.binary_expression,
      $.unary_expression,
      $.await_expression,
      $.typeof_expression,
      $.lambda_expression,
      $.query_expression,
    ),

    _primary_expression: $ => choice(
      $.identifier,
      // A query's opening keyword is also a plain name (`Run(f, from, [to])`).
      alias(choice(ci('From'), ci('Aggregate')), $.identifier),
      $.member_access,
      $.invocation,
      $.generic_name,
      $.parenthesized_expression,
      $.tuple_expression,
      $.ternary_expression,
      $.cast_expression,
      $.gettype_expression,
      $.nameof_expression,
      $.new_expression,
      $.collection_initializer,
      $.primitive_type,
      $.me,
      $.my_base,
      $.my_class,
      $.global,
      $.boolean_literal,
      $.nothing,
      $.integer_literal,
      $.float_literal,
      $.string_literal,
      $.character_literal,
      $.interpolated_string,
      $.date_literal,
    ),

    me: _ => ci('Me'),
    my_base: _ => ci('MyBase'),
    my_class: _ => ci('MyClass'),
    global: _ => ci('Global'),
    nothing: _ => ci('Nothing'),
    boolean_literal: _ => choice(ci('True'), ci('False')),

    member_access: $ => prec(PREC.primary, seq(
      optional(field('object', $._primary_expression)),
      choice('.', '?.', '!'),
      field('member', $.identifier),
    )),

    invocation: $ => prec(PREC.primary, seq(
      field('function', $._primary_expression),
      field('arguments', $.argument_list),
    )),

    generic_name: $ => prec(PREC.primary, seq(
      field('name', $._primary_expression),
      field('type_arguments', $.type_argument_list),
    )),

    argument_list: $ => seq(
      '(',
      optional($.argument),
      repeat(seq(',', optional($.argument))),
      ')',
    ),

    argument: $ => choice(
      $._expression,
      seq(field('name', $.identifier), ':=', field('value', $._expression)),
      seq(field('lower', $._expression), ci('To'), field('upper', $._expression)),
    ),

    type_argument_list: $ => seq($._open_of, optional(commaSep1($._type)), repeat(','), ')'),

    parenthesized_expression: $ => seq('(', $._expression, ')'),

    tuple_expression: $ => seq('(', $._tuple_element, repeat1(seq(',', $._tuple_element)), ')'),

    _tuple_element: $ => choice($._expression, seq(field('name', $.identifier), ':=', $._expression)),

    ternary_expression: $ => prec(1, seq(
      ci('If'),
      '(',
      $._expression,
      ',',
      $._expression,
      optional(seq(',', $._expression)),
      ')',
    )),

    cast_expression: $ => choice(
      seq(
        field('cast', choice(ci('CType'), ci('DirectCast'), ci('TryCast'))),
        '(', field('value', $._expression), ',', field('type', $._type), ')',
      ),
      seq(field('cast', choice(...CAST_FUNCTIONS.map(ci))), '(', field('value', $._expression), ')'),
    ),

    gettype_expression: $ => seq(ci('GetType'), '(', $._type, ')'),

    nameof_expression: $ => seq(ci('NameOf'), '(', $._expression, ')'),

    typeof_expression: $ => prec(PREC.compare, seq(
      ci('TypeOf'),
      field('value', $._primary_expression),
      choice(ci('Is'), ci('IsNot')),
      field('type', $._type),
    )),

    new_expression: $ => prec.right(choice(
      seq(ci('New'), ci('With'), $.object_initializer),
      seq(
        ci('New'),
        field('type', choice($.type_name, $.primitive_type, $.tuple_type)),
        optional(field('arguments', $.argument_list)),
        optional(choice(
          seq(ci('With'), $.object_initializer),
          seq(ci('From'), $.collection_initializer),
          $.collection_initializer,
        )),
      ),
    )),

    object_initializer: $ => seq('{', commaSep1($.field_initializer), '}'),

    field_initializer: $ => seq(
      optional(ci('Key')),
      choice(
        prec(PREC.primary + 4, seq('.', field('name', $.identifier), '=', field('value', $._expression))),
        field('value', $._expression),
      ),
    ),

    collection_initializer: $ => seq('{', optional(commaSep1($._expression)), '}'),

    await_expression: $ => prec(PREC.await, seq(ci('Await'), $._expression)),

    unary_expression: $ => choice(
      prec(PREC.unary, seq(field('operator', choice('-', '+')), field('operand', $._expression))),
      prec(PREC.not, seq(field('operator', ci('Not')), field('operand', $._expression))),
      prec(PREC.unary, seq(field('operator', ci('AddressOf')), field('operand', $._expression))),
    ),

    binary_expression: $ => {
      const table = [
        [PREC.pow, '^'],
        [PREC.mul, choice('*', '/')],
        [PREC.intdiv, '\\'],
        [PREC.mod, ci('Mod')],
        [PREC.add, choice('+', '-')],
        [PREC.concat, '&'],
        [PREC.shift, choice('<<', '>>')],
        [PREC.compare, choice('=', '<>', '<', '>', '<=', '>=', ci('Is'), ci('IsNot'), ci('Like'))],
        [PREC.and, choice(ci('And'), ci('AndAlso'))],
        [PREC.or, choice(ci('Or'), ci('OrElse'))],
        [PREC.xor, ci('Xor')],
      ];
      return choice(...table.map(([p, op]) => prec.left(p, seq(
        field('left', $._expression),
        field('operator', op),
        field('right', $._expression),
      ))));
    },

    lambda_expression: $ => choice(
      prec.right(PREC.lambda, seq(
        repeat(choice(ci('Async'), ci('Iterator'))),
        ci('Function'),
        field('parameters', $.parameter_list),
        optional($.as_clause),
        field('body', $._expression),
      )),
      prec.right(PREC.lambda, seq(
        repeat(choice(ci('Async'), ci('Iterator'))),
        ci('Sub'),
        field('parameters', $.parameter_list),
        field('body', $._simple_statement),
      )),
      seq(
        repeat(choice(ci('Async'), ci('Iterator'))),
        ci('Function'),
        field('parameters', $.parameter_list),
        optional($.as_clause),
        $._newline,
        optional(field('body', $.block)),
        ci('End'),
        ci('Function'),
      ),
      seq(
        repeat(choice(ci('Async'), ci('Iterator'))),
        ci('Sub'),
        field('parameters', $.parameter_list),
        $._newline,
        optional(field('body', $.block)),
        ci('End'),
        ci('Sub'),
      ),
    ),

    // LINQ: a newline before a clause continues the query. The external
    // scanner (src/scanner.c) looks past the newline and returns
    // _query_newline only when a clause keyword follows, so the parser never
    // has to guess whether the newline ends the statement.
    query_expression: $ => prec.right(seq(
      choice($.from_clause, $.aggregate_clause),
      repeat(seq(optional($._query_newline), $._query_clause)),
    )),

    from_clause: $ => prec.right(seq(ci('From'), commaSep1($._range_variable))),

    aggregate_clause: $ => prec.right(seq(ci('Aggregate'), $._range_variable)),

    _range_variable: $ => seq(
      field('name', $.identifier),
      optional(seq(ci('As'), $._type)),
      ci('In'),
      $._expression,
    ),

    _query_clause: $ => prec.right(choice(
      $.from_clause,
      seq(ci('Where'), $._expression),
      seq(ci('Select'), commaSep1($._query_item)),
      seq(ci('Order'), ci('By'), commaSep1(seq($._expression, optional(choice(ci('Ascending'), ci('Descending')))))),
      seq(ci('Group'), optional(commaSep1($._query_item)), ci('By'), commaSep1($._query_item), ci('Into'), commaSep1($._query_item)),
      seq(ci('Join'), $._range_variable, ci('On'), $._expression, ci('Equals'), $._expression),
      seq(ci('Let'), commaSep1(prec(20, seq($.identifier, '=', $._expression)))),
      seq(choice(ci('Take'), ci('Skip')), optional(ci('While')), $._expression),
      ci('Distinct'),
      seq(ci('Into'), commaSep1($._query_item)),
    )),

    _query_item: $ => choice(
      $._expression,
      prec(20, seq($.identifier, '=', $._expression)),
    ),

    // --- Types -------------------------------------------------------------------

    _type: $ => choice(
      $.type_name,
      $.primitive_type,
      $.array_type,
      $.nullable_type,
      $.tuple_type,
    ),

    tuple_type: $ => seq('(', $._tuple_type_element, repeat1(seq(',', $._tuple_type_element)), ')'),

    _tuple_type_element: $ => choice($._type, seq(field('name', $.identifier), ci('As'), $._type)),

    type_name: $ => prec.right(seq(
      optional(seq(ci('Global'), '.')),
      sep1($._type_part, '.'),
    )),

    _type_part: $ => prec.right(PREC.primary + 1, seq($.identifier, optional($.type_argument_list))),

    primitive_type: _ => choice(...PRIMITIVE_TYPES.map(ci)),

    array_type: $ => prec(1, seq($._type, '(', repeat(','), ')')),

    nullable_type: $ => seq($._type, '?'),

    // --- Lexical -------------------------------------------------------------------

    identifier: _ => token(choice(
      /[A-Za-z][A-Za-z0-9_]*[$%]?/,
      /_[A-Za-z0-9_]+[$%]?/,
      /\[[A-Za-z_][A-Za-z0-9_]*\]/,
    )),

    integer_literal: _ => token(choice(
      /[0-9][0-9_]*([sS]|[uU][sS]|[iI]|[uU][iI]|[lL]|[uU][lL]|%)?/,
      /&[hH][0-9a-fA-F_]+([sS]|[uU][sS]|[iI]|[uU][iI]|[lL]|[uU][lL])?/,
      /&[oO][0-7_]+([sS]|[uU][sS]|[iI]|[uU][iI]|[lL]|[uU][lL])?/,
      /&[bB][01_]+([sS]|[uU][sS]|[iI]|[uU][iI]|[lL]|[uU][lL])?/,
    )),

    float_literal: _ => token(choice(
      /[0-9][0-9_]*\.[0-9][0-9_]*([eE][+-]?[0-9]+)?[fFrRdD@!]?/,
      /\.[0-9][0-9_]*([eE][+-]?[0-9]+)?[fFrRdD@!]?/,
      /[0-9][0-9_]*[eE][+-]?[0-9]+[fFrRdD@!]?/,
      /[0-9][0-9_]*[fFrRdD@!]/,
    )),

    string_literal: _ => token(/"([^"]|"")*"/),

    character_literal: _ => token(/"([^"]|"")"[cC]/),

    interpolated_string: _ => token(seq(
      '$"',
      repeat(choice(
        /[^"{]/,
        '""',
        '{{',
        seq('{', repeat(choice(/[^}"]/, /"([^"]|"")*"/)), '}'),
      )),
      '"',
    )),

    date_literal: _ => token(/#[ \t]*[0-9][^#\r\n]*#/),
  },
});
