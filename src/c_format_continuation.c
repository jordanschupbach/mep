#include "c_format_continuation.h"

#include "c_format_annotation_setup.h"
#include "c_format_indent_list.h"
#include "c_format_indent_place.h"
#include "c_format_overflow.h"

typedef struct Context {
    const CFmtContinuation *indent;
    CFmtContinuationState *state;
    bool newline, dry_run;
} Context;

typedef struct ReadContext {
    const CFmtContinuation *indent;
    const CFmtContinuationState *state;
} ReadContext;

static unsigned move_next(const CFmtContinuation *indent, CFmtContinuationState *state, bool dry_run, bool newline);

void cfmt_continuation_copy(CFmtContinuationState *destination, const CFmtContinuationState *source) {
    if (destination == source) return;
    CFmtIndentStack stack = destination->stack;
    cfmt_indent_stack_copy(&stack, &source->stack);
    *destination = *source;
    destination->stack = stack;
}

void cfmt_continuation_free(CFmtContinuationState *state) {
    cfmt_indent_stack_free(&state->stack);
}

CFmtContinuationState cfmt_continuation_initial(const CFmtContinuation *indent, unsigned first_indent,
                                                unsigned first_column, const CFmtAnnotatedLineFields *line,
                                                bool dry_run) {
    CFmtContinuationState state = {.next = line->First, .line = line};
    cfmt_indent_initialize(&state.fields, &state.stack, first_indent, first_column, line->First->NewlinesBefore);
    move_next(indent, &state, dry_run, false);
    return state;
}

static CFmtIndentScope scope_at(const void *opaque, size_t index) {
    const CFmtIndentFrame *frames = opaque;
    return (CFmtIndentScope){frames[index].Tok, frames[index].BreakBeforeClosingBrace};
}

static unsigned matching_length(const void *opaque, const void *opener) {
    const CFmtIndentStack *stack = opaque;
    return cfmt_indent_matching_length(cfmt_describe_indent_break_token, opener, stack->items, stack->len, scope_at);
}

static unsigned newline_column(const CFmtContinuation *indent, const CFmtContinuationState *state) {
    if (!state->next || !state->next->Previous) return 0;
    size_t depth = state->stack.len;
    const CFmtIndentFrame *frame = &array_last(&state->stack);
    const CFmtIndentFrame *parent = depth > 1 ? &state->stack.items[depth - 2] : NULL;
    const CFmtStyle *style = indent->style;
    const CFmtNewlineColumn layout = {
        cfmt_describe_indent_break_token, state->next, state->line->First, depth, state->fields.FirstIndent,
        style->ContinuationIndentWidth, state->fields.StartOfStringLiteral, frame->Indent, frame->LastSpace,
        parent ? parent->NestedBlockIndent : 0, parent ? parent->LastSpace : 0, frame->FirstLessLess,
        frame->CallContinuation, frame->QuestionColumn, frame->VariablePos, frame->ColonPos,
        frame->StartOfArraySubscripts, style->AlignOperands, frame->IsWrappedConditional, frame->ObjCSelectorNameFound,
        frame->AlignColons, state->line->InPragmaDirective,
    };
    return cfmt_indent_newline_column(&layout);
}

static unsigned column_limit(const CFmtContinuation *indent, const CFmtContinuationState *state) {
    return cfmt_indent_directive_limit(indent->style->ColumnLimit, state->line->InPPDirective);
}

static CFmtIndentBreak break_rules(const CFmtContinuationState *state) {
    const CFmtIndentFrame *frame = &array_last(&state->stack);
    CFmtIndentBreak result = {
        .current = state->next, .describe = cfmt_describe_indent_break_token, .column = state->fields.Column,
        .start_level = state->fields.StartOfLineLevel, .lowest_level = state->fields.LowestLevelOnLine,
        .closing_brace_break = frame->BreakBeforeClosingBrace, .unwrapped_builder = frame->ContainsUnwrappedBuilder,
        .no_line_break = state->fields.NoLineBreak || frame->NoLineBreak, .no_operand_break = frame->NoLineBreakInOperand,
    };
    if (state->stack.len > 1) {
        const CFmtIndentFrame *parent = &state->stack.items[state->stack.len - 2];
        result.multiple_inlined_blocks = parent->NestedBlockInlined && parent->HasMultipleNestedBlocks;
    }
    return result;
}

bool cfmt_continuation_can_break(const CFmtContinuationState *state) {
    const CFmtIndentBreak rules = break_rules(state);
    return cfmt_indent_can_break(&rules);
}

static unsigned break_matching_length(const void *opaque) {
    const ReadContext *context = opaque;
    return matching_length(&context->state->stack, context->state->next->Previous);
}

static unsigned break_newline_column(const void *opaque) {
    const ReadContext *context = opaque;
    return newline_column(context->indent, context->state);
}

static bool closes_scope_after_block(const void *token) {
    return cfmt_decl_closes_scope_after_block(cfmt_describe_declaration_token, token);
}

bool cfmt_continuation_must_break(const CFmtContinuation *indent, const CFmtContinuationState *state) {
    const ReadContext context = {indent, state};
    const CFmtIndentFrame *frame = &array_last(&state->stack);
    CFmtIndentBreak rules = break_rules(state);
    rules.context = &context;
    rules.first = state->line->First;
    rules.matching_length = break_matching_length;
    rules.newline_column = break_newline_column;
    rules.closes_scope_after_block = closes_scope_after_block;
    rules.limit = indent->style->ColumnLimit;
    rules.directive_limit = column_limit(indent, state);
    rules.last_total = state->line->Last->TotalLength;
    rules.call_continuation = frame->CallContinuation;
    rules.first_lessless = frame->FirstLessLess;
    rules.line_type = state->line->Type;
    rules.break_parameter = frame->BreakBeforeParameter;
    rules.chained_conditional = frame->IsChainedConditional;
    rules.selector_found = frame->ObjCSelectorNameFound;
    rules.break_before_ternary = indent->style->BreakBeforeTernaryOperators;
    rules.wrapped_return_type = state->line->ReturnTypeWrapped;
    rules.no_continuation = state->fields.NoContinuation;
    return cfmt_indent_must_break(&rules);
}

static CFmtIndentFrame *frame_at(void *opaque, size_t index) {
    return &((Context *)opaque)->state->stack.items[index];
}

static CFmtIndentFrame *frame_top(void *opaque) {
    return &array_last(&((Context *)opaque)->state->stack);
}

static unsigned placement_newline_column(void *opaque) {
    const Context *context = opaque;
    return newline_column(context->indent, context->state);
}

static bool is_if(const void *token) {
    return cfmt_decl_is_if(cfmt_describe_declaration_token, token);
}

static void whitespace(void *opaque, unsigned newlines, unsigned spaces, unsigned column,
                       bool aligned, bool directive) {
    Context *context = opaque;
    cfmt_whitespace_replace(context->indent->whitespace, context->state->next, newlines, spaces, column,
                            aligned, directive);
}

unsigned cfmt_continuation_add(const CFmtContinuation *indent, CFmtContinuationState *state, bool newline,
                               bool dry_run, unsigned extra_spaces) {
    const CFmtTokenFields *token = state->next;
    const CFmtTokenFields *previous = token->Previous;
    state->fields.NoContinuation = false;
    if (token->Type == CFMT_TT_ImplicitStringLiteral &&
        (!previous->HasIdentifierInfo || previous->PPKind == CFMT_PP_none)) {
        state->fields.Column = cfmt_indent_implicit_column(indent->source, state->fields.Column,
                                                           token->WhitespaceStart, token->WhitespaceEnd,
                                                           token->LastNewlineOffset != 0);
        move_next(indent, state, dry_run, false);
        return 0;
    }
    const CFmtStyle *style = indent->style;
    const CFmtAnnotatedLineFields *line = state->line;
    CFmtIndentState *fields = &state->fields;
    Context context = {indent, state, newline, dry_run};
    const CFmtIndentPlacement placement = {
        &context, cfmt_describe_indent_break_token, frame_at, placement_newline_column, is_if, whitespace,
        state->next, line->First, state->stack.len, &fields->Column, &fields->StartOfLineLevel,
        &fields->LowestLevelOnLine, fields->FirstIndent, style->ContinuationIndentWidth, style->ColumnLimit,
        style->MaxEmptyLinesToKeep, style->PenaltyBreakFirstLessLess, style->PenaltyIndentedWhitespace,
        style->AlignOperands, style->BreakBeforeTernaryOperators, dry_run, line->InPPDirective, line->InMacroBody,
        line->Type == CFMT_LINE_IMPORT, line->MustBeDeclaration, style->AllowAllParametersOfDeclarationOnNextLine,
        style->AllowAllArgumentsOnNextLine,
    };
    unsigned penalty = 0;
    if (newline) penalty = cfmt_indent_place_newline(&placement);
    else cfmt_indent_place_current(&placement, extra_spaces);
    return move_next(indent, state, dry_run, newline) + penalty;
}

static const CFmtTokenFields *previous_noncomment(const CFmtTokenFields *token) {
    token = token->Previous;
    while (token && token->Kind == CFMT_TOK_comment) token = token->Previous;
    return token;
}

static void open_expressions(Context *context) {
    CFmtContinuationState *state = context->state;
    CFmtIndentStack *stack = &state->stack;
    const CFmtTokenFields *token = state->next;
    if (!token->FakeLParens.len) return;
    const CFmtTokenFields *previous = previous_noncomment(token);
    const CFmtTokenFields *before = previous ? previous_noncomment(previous) : NULL;
    const CFmtStyle *style = context->indent->style;
    CFmtFakeScope scope = {
        previous ? cfmt_describe_indent_break_token(previous) : (CFmtIndentBreakToken){0},
        state->fields.Column, style->ContinuationIndentWidth, NULL, previous != NULL, style->AlignOperands,
        context->newline, token->Kind == CFMT_TOK_comment &&
            (token->Type == CFMT_TT_LineComment || !token->Next || token->Next->NewlinesBefore > 0),
        token->Type == CFMT_TT_UnaryOperator,
        previous && previous->Kind == CFMT_TOK_l_paren && before && before->Kind == CFMT_TOK_kw__Generic,
    };
    for (size_t i = token->FakeLParens.len; i-- > 0;) {
        scope.parent = stack->len > 1 ? &stack->items[stack->len - 2] : NULL;
        CFmtIndentFrame frame = cfmt_indent_fake_scope(array_last(stack), &scope, token->FakeLParens.items[i],
                                                     i + 1 == token->FakeLParens.len);
        cfmt_indent_stack_push(stack, frame);
    }
}

static CFmtRealScope real_scope(const Context *context) {
    const CFmtContinuationState *state = context->state;
    const CFmtStyle *style = context->indent->style;
    return (CFmtRealScope){
        cfmt_describe_indent_break_token, state->next, &state->stack, matching_length,
        state->fields.Column, style->IndentWidth, style->ContinuationIndentWidth, style->ColumnLimit,
        column_limit(context->indent, state), style->BinPackArguments, style->BinPackParameters,
        state->line->MustBeDeclaration,
    };
}

static void move_scope(void *opaque, CFmtAdvanceScope step) {
    Context *context = opaque;
    CFmtContinuationState *state = context->state;
    CFmtIndentStack *stack = &state->stack;
    const CFmtTokenFields *token = state->next;
    switch (step) {
    case CFMT_ADVANCE_OPEN_EXPRESSION:
        open_expressions(context);
        break;
    case CFMT_ADVANCE_CLOSE_EXPRESSION:
        cfmt_indent_stack_close_expressions(stack, token->FakeRParens);
        break;
    case CFMT_ADVANCE_OPEN_SCOPE:
        if (token->Kind == CFMT_TOK_l_paren || token->Kind == CFMT_TOK_l_brace ||
            token->Kind == CFMT_TOK_l_square || token->Type == CFMT_TT_TemplateOpener) {
            CFmtRealScope scope = real_scope(context);
            cfmt_indent_stack_push(stack, cfmt_indent_open_scope(&array_last(stack), &scope));
        }
        break;
    case CFMT_ADVANCE_CLOSE_SCOPE:
        if (token->Kind == CFMT_TOK_r_paren || token->Kind == CFMT_TOK_r_brace ||
            token->Kind == CFMT_TOK_r_square || token->Type == CFMT_TT_TemplateCloser) {
            if (cfmt_indent_pop_scope(cfmt_describe_indent_break_token(token), token == state->line->First, stack->len))
                --stack->len;
            CFmtRealScope scope = real_scope(context);
            cfmt_indent_close_scope(&array_last(stack), &scope);
        }
        break;
    }
}

static CFmtCommentToken describe_comment(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    bool line_comment = token->Type == CFMT_TT_LineComment;
    return (CFmtCommentToken){
        token->TokenText, token->Next, line_comment, token->ContinuesLineCommentSection,
        line_comment && cfmt_switches_formatting(token->TokenText), token->Finalized,
    };
}

static bool can_break_next(void *opaque) {
    const Context *context = opaque;
    return context->state->next && cfmt_continuation_can_break(context->state);
}

static void overflow_edit(void *opaque, CFmtTokenWhitespaceEdit edit) {
    const Context *context = opaque;
    CFmtWhitespaceRuntime *whitespace_manager = context->indent->whitespace;
    if (edit.outside_token) {
        CFmtTokenFields *token = (void *)edit.token;
        cfmt_whitespace_replace(whitespace_manager, token, edit.newlines, edit.length,
                                (unsigned)edit.indent, true, edit.directive);
        return;
    }
    Str storage = {0};
    StrView prefix = edit.prefix;
    if (edit.prefix_spaces) {
        str_reserve(&storage, prefix.len + edit.prefix_spaces);
        str_append(&storage, prefix);
        for (unsigned i = 0; i < edit.prefix_spaces; ++i) str_push(&storage, ' ');
        prefix = str_view(&storage);
    }
    cfmt_whitespace_replace_inside(whitespace_manager, edit.token, edit.offset, edit.length, edit.postfix,
                                   prefix, edit.directive, edit.newlines, edit.indent);
    str_free(&storage);
}

static CFmtWrapResult protruding_token(const CFmtContinuation *indent, const CFmtTokenFields *token,
                                        CFmtContinuationState *state, bool allow_break, bool dry_run, bool strict) {
    Context context = {.indent = indent, .state = state, .dry_run = dry_run};
    const CFmtStyle *style = indent->style;
    const CFmtOverflow overflow = {
        &context, cfmt_describe_indent_break_token, describe_comment, can_break_next, overflow_edit,
        token, state->fields.Column, token->OriginalColumn, style->TabWidth, style->ColumnLimit,
        column_limit(indent, state), token->UnbreakableTailLength, style->PenaltyBreakString,
        style->PenaltyBreakComment, style->PenaltyExcessCharacter, dry_run, strict, style->BreakStringLiterals,
        allow_break, token->IsUnterminatedLiteral, style->ReflowComments, state->line->InPPDirective,
        state->line->Type == CFMT_LINE_DIRECTIVE, indent->whitespace->style.crlf,
    };
    CFmtOverflowResult result = cfmt_wrap_overflow(&overflow);
    if (!result.applied) return (CFmtWrapResult){.column = state->fields.Column};
    state->fields.Column = result.wrap.column;
    if (result.wrap.broke) {
        if (result.break_before_parameter) cfmt_indent_stack_break_parameters(&state->stack);
        if (result.no_continuation) state->fields.NoContinuation = true;
        array_last(&state->stack).LastSpace = result.start_column;
    }
    if (result.consumed_section) state->next = (void *)result.next;
    return result.wrap;
}

typedef struct WrapContext {
    const CFmtContinuation *indent;
    const CFmtTokenFields *token;
    CFmtContinuationState *current;
    CFmtContinuationState original, strict;
    bool allow_break;
} WrapContext;

static CFmtWrapResult simulate(void *opaque, bool strict) {
    WrapContext *context = opaque;
    CFmtContinuationState *candidate = context->current;
    if (strict) {
        cfmt_continuation_copy(&context->strict, &context->original);
        candidate = &context->strict;
    }
    return protruding_token(context->indent, context->token, candidate, context->allow_break, true, strict);
}

static void accept_strict(void *opaque) {
    WrapContext *context = opaque;
    cfmt_continuation_free(context->current);
    *context->current = context->strict;
    context->strict = (CFmtContinuationState){0};
}

static void replay(void *opaque, bool strict) {
    WrapContext *context = opaque;
    protruding_token(context->indent, context->token, &context->original, context->allow_break, false, strict);
}

static unsigned end_of_line(const CFmtContinuation *indent, const CFmtTokenFields *token,
                            CFmtContinuationState *state, bool dry_run, bool allow_break) {
    unsigned penalty = 0;
    unsigned excess = indent->style->PenaltyExcessCharacter;
    if (token->IsMultiline && token->Type != CFMT_TT_BlockComment) {
        cfmt_indent_stack_break_parameters(&state->stack);
        penalty = cfmt_excess_penalty(state->fields.Column, column_limit(indent, state), excess);
        state->fields.Column = token->LastLineColumnWidth;
    } else if (state->line->Type != CFMT_LINE_IMPORT) {
        WrapContext context = {.indent = indent, .token = token, .current = state, .allow_break = allow_break};
        cfmt_continuation_copy(&context.original, state);
        const CFmtOverflowTrial trial = {&context, simulate, accept_strict, replay, dry_run};
        penalty = cfmt_choose_overflow(&trial);
        cfmt_continuation_free(&context.original);
        cfmt_continuation_free(&context.strict);
    }
    return penalty + cfmt_excess_penalty(state->fields.Column, column_limit(indent, state), excess);
}

static const void *list_next(void *opaque) {
    return ((Context *)opaque)->state->next;
}

static unsigned list_advance(void *opaque, bool newline, unsigned spaces) {
    Context *context = opaque;
    return cfmt_continuation_add(context->indent, context->state, newline, context->dry_run, spaces);
}

static unsigned move_next(const CFmtContinuation *indent, CFmtContinuationState *state, bool dry_run, bool newline) {
    const CFmtTokenFields *token = state->next;
    CFmtIndentState *fields = &state->fields;
    Context context = {indent, state, newline, dry_run};
    const CFmtIndentAdvance advance = {
        &context, cfmt_describe_indent_break_token, frame_at, frame_top, move_scope,
        token, state->stack.len, &fields->Column, &fields->LowestLevelOnLine, &fields->StartOfStringLiteral,
        fields->FirstIndent, newline, indent->style->BreakBeforeTernaryOperators,
    };
    const CFmtAdvanceResult result = cfmt_indent_advance(&advance);
    state->next = token->Next;
    unsigned penalty = end_of_line(indent, token, state, dry_run, result.allow_break);
    if (token->Role) cfmt_indent_list_start(token->Role, &array_last(&state->stack));
    const CFmtTokenFields *previous = result.previous_noncomment;
    if (previous && previous->Role) {
        const CFmtListPlacement placement = {
            &context, cfmt_describe_indent_break_token, list_next, list_advance,
            fields->Column, indent->style->ColumnLimit,
        };
        penalty += cfmt_indent_list_place(previous->Role, &placement);
    }
    return penalty;
}
