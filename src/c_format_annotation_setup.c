#include "c_format_annotation_setup.h"

#include "c_format_indent_list.h"

CFmtDeclToken cfmt_describe_declaration_token(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtDeclToken){
        token->Previous, token->Next, token->MatchingParen, token->TokenText,
        token->Kind, token->Type, (CFmtBraceKind)token->BlockKind, token->NestingLevel,
        token->NewlinesBefore, token->EndsCppAttributeGroup,
    };
}

static void declaration_type(void *opaque, uint8_t type, bool finalize) {
    CFmtTokenFields *token = opaque;
    token->Type = type;
    if (finalize) token->TypeIsFinalized = true;
}

static void mark_block(void *opaque) {
    ((CFmtTokenFields *)opaque)->BlockKind = CFMT_BRACE_BLOCK;
}

static void force_break(void *opaque) {
    ((CFmtTokenFields *)opaque)->MustBreakBefore = true;
}

static CFmtDeclAnnotation declaration(const void *opaque) {
    const CFmtAnnotatedLineFields *line = opaque;
    return (CFmtDeclAnnotation){
        cfmt_describe_declaration_token, declaration_type, mark_block, force_break, line->First, line->Last,
    };
}

static CFmtExpressionToken describe_expression(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtExpressionToken){
        token->Previous, token->Next, token->MatchingParen, token->Kind, token->Type, token->NewlinesBefore,
    };
}

static void set_next_operator(void *previous, void *token) {
    ((CFmtTokenFields *)previous)->NextOperator = token;
}

static void set_operator_index(void *opaque, unsigned index) {
    ((CFmtTokenFields *)opaque)->OperatorIndex = index;
}

static void open_expression(void *opaque, CFmtPrecedence precedence) {
    CFmtTokenFields *token = opaque;
    cfmt_token_add_fake_paren(token, precedence);
    if (precedence > CFMT_PREC_UNKNOWN) token->StartsBinaryExpression = true;
}

static void close_expression(void *opaque, CFmtPrecedence precedence) {
    CFmtTokenFields *token = opaque;
    ++token->FakeRParens;
    if (precedence > CFMT_PREC_UNKNOWN) token->EndsBinaryExpression = true;
}

static const CFmtExpressionSink expression_sink = {
    describe_expression, set_next_operator, set_operator_index, open_expression, close_expression,
};

static CFmtCostToken describe_cost(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtCostToken){
        token->Previous, token->Next, token->NextOperator, token->TokenText,
        token->Kind, token->Type, token->NestingLevel, token->ParameterCount, token->OperatorIndex,
        token->ColumnWidth, token->SpacesRequiredBefore, token->PartOfMultiVariableDeclStmt,
        token->ClosesTemplateDeclaration, token->CanBreakBefore,
    };
}

static CFmtSpaceToken describe_space(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtSpaceToken){
        token->Previous, token->Next, token->MatchingParen, token->TokenText, token->Kind, token->Type, token->PPKind,
        (CFmtBraceKind)token->BlockKind, token->NestingLevel, token->HasIdentifierInfo, token->Finalized,
        token->WhitespaceStart != token->WhitespaceEnd, token->Children.len != 0,
    };
}

static CFmtBreakToken describe_break(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    bool attribute = token->Kind == CFMT_TOK_kw___attribute || token->Kind == CFMT_TOK_kw___declspec ||
                     token->Type == CFMT_TT_AttributeMacro;
    return (CFmtBreakToken){
        token->Previous, token->Next, token->MatchingParen, token->Kind, token->Type, (CFmtBraceKind)token->BlockKind,
        token->NewlinesBefore, token->HasUnescapedNewline, token->IsUnterminatedLiteral,
        token->ClosesTemplateDeclaration, attribute,
    };
}

static CFmtMetricToken describe_metric(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    const CFmtLayoutLines *children = &token->Children;
    return (CFmtMetricToken){
        token->Previous, token->Next, token->MatchingParen,
        children->len ? children->items[0]->First : NULL,
        children->len ? children->items[children->len - 1]->Last : NULL, children->len,
        token->Kind, token->Type, (CFmtBraceKind)token->BlockKind, token->ColumnWidth, token->TotalLength,
        token->SpacesRequiredBefore, token->BindingStrength, token->IsMultiline, token->Finalized,
        token->HasUnescapedNewline, token->MustBreakBefore,
    };
}

static void set_line_start(void *opaque, unsigned total, bool break_before) {
    CFmtTokenFields *token = opaque;
    token->TotalLength = total;
    if (break_before) token->MustBreakBefore = token->CanBreakBefore = true;
}

static void set_metrics(void *opaque, CFmtTokenMetrics metrics) {
    CFmtTokenFields *token = opaque;
    token->SpacesRequiredBefore = metrics.spaces;
    token->TotalLength = metrics.total;
    token->SplitPenalty = metrics.penalty;
    token->MustBreakBefore = metrics.must_break;
    token->CanBreakBefore = metrics.can_break;
}

static void set_tail(void *opaque, unsigned length) {
    ((CFmtTokenFields *)opaque)->UnbreakableTailLength = length;
}

static void prepare_role(void *opaque, unsigned limit) {
    CFmtTokenFields *token = opaque;
    if (token->Role) cfmt_indent_list_measure(token->Role, cfmt_describe_indent_break_token, token, limit);
}

static void set_indent(void *opaque, unsigned indent) {
    ((CFmtTokenFields *)opaque)->IndentLevel = indent;
}

static CFmtLineMetrics line_metrics(const void *context, const void *opaque) {
    const CFmtStyle *style = context;
    const CFmtAnnotatedLineFields *line = opaque;
    return (CFmtLineMetrics){
        .describe = describe_metric, .set_line_start = set_line_start, .force_break = force_break,
        .set_metrics = set_metrics, .set_tail = set_tail, .prepare_role = prepare_role, .set_indent = set_indent,
        .space = {
            describe_space, line->First, style->PointerAlignment, style->SpaceBeforeParens,
            line->IsMultiVariableDeclStmt, line->MightBeFunctionDecl, line->Children.len != 0,
            line->Type == CFMT_LINE_DIRECTIVE, line->Type == CFMT_LINE_OBJC_METHOD, line->Type == CFMT_LINE_IMPORT,
            style->SpaceAfterCStyleCast, style->SpaceBeforeAssignmentOperators,
        },
        .breaks = {
            describe_break, line->First, style->MaxEmptyLinesToKeep > 0, style->BreakAdjacentStringLiterals,
            style->BraceWrappingAfterEnum, style->BraceWrappingAfterStruct,
            style->AllowShortBlocksOnASingleLine == CFMT_SHORT_BLOCK_NEVER, line->IsMultiVariableDeclStmt,
            style->PointerAlignment == CFMT_POINTER_RIGHT, style->BreakBeforeTernaryOperators,
        },
        .costs = {
            describe_cost, line->First, style->PenaltyBreakScopeResolution, style->PenaltyReturnTypeOnItsOwnLine,
            style->PenaltyBreakBeforeMemberAccess, style->PenaltyBreakOpenParenthesis,
            style->PenaltyBreakBeforeFirstCallParameter, style->PenaltyBreakTemplateDeclaration,
            style->PenaltyBreakAssignment, line->MightBeFunctionDecl,
        },
        .first = line->First, .last = line->Last, .column_limit = style->ColumnLimit,
        .first_start_column = line->FirstStartColumn, .trailing_comment_spaces = style->SpacesBeforeTrailingComments,
        .indent = line->Level,
    };
}

static CFmtAnnotationLine describe_line(const void *opaque) {
    const CFmtAnnotatedLineFields *line = opaque;
    const CFmtTokenFields *first = line->First;
    bool comment = first->Kind == CFMT_TOK_comment;
    if (comment)
        for (const CFmtTokenFields *token = first->Next; token; token = token->Next)
            if (token->Kind != CFMT_TOK_comment) {
                comment = false;
                break;
            }
    return (CFmtAnnotationLine){
        line->First, first->TokenText, first->Kind, first->NewlinesBefore, first->OriginalColumn,
        line->Level, line->Children.len, line->Type, comment, line->InMacroBody, line->Computed,
    };
}

static void *line_child(const void *opaque, size_t index) {
    return ((const CFmtAnnotatedLineFields *)opaque)->Children.items[index];
}

static void *get_line(const void *opaque, size_t index) {
    return ((const CFmtLayoutLines *)opaque)->items[index];
}

static void set_type(void *opaque, CFmtLineType type) {
    ((CFmtAnnotatedLineFields *)opaque)->Type = type;
}

static void set_level(void *opaque, unsigned level) {
    ((CFmtAnnotatedLineFields *)opaque)->Level = level;
}

static void mark_computed(void *opaque) {
    ((CFmtAnnotatedLineFields *)opaque)->Computed = true;
}

static void mark_wrapped(void *opaque) {
    ((CFmtAnnotatedLineFields *)opaque)->ReturnTypeWrapped = true;
}

static void initialize_first(void *opaque) {
    CFmtTokenFields *token = opaque;
    token->SpacesRequiredBefore = 1;
    token->CanBreakBefore = token->MustBreakBefore;
}

CFmtAnnotationPass cfmt_annotation_pass(const CFmtStyle *style,
                                      CFmtLineType (*parse)(const void *, void *, CFmtAnnotationScopes *)) {
    return (CFmtAnnotationPass){
        style, describe_line, line_child, parse, declaration, line_metrics, set_type,
        mark_computed, mark_wrapped, initialize_first, &expression_sink,
    };
}

void cfmt_set_layout_comment_levels(CFmtLayoutLines *lines) {
    const CFmtCommentLines ops = {describe_line, line_child, set_level, set_type};
    cfmt_set_comment_line_levels(&ops, lines, lines->len, get_line);
}
