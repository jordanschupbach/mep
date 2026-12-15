#include "c_format_indent_place.h"

#include "c_format_token_kind.h"

static unsigned max_column(unsigned a, unsigned b) {
    return a > b ? a : b;
}

static bool opens(CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool closes(CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_brace ||
           token.kind == CFMT_TOK_r_square || token.type == CFMT_TT_TemplateCloser;
}

static bool member(CFmtIndentBreakToken token) {
    return (token.kind == CFMT_TOK_arrow || token.kind == CFMT_TOK_period) &&
           token.type != CFMT_TT_DesignatedInitializerPeriod && token.type != CFMT_TT_TrailingReturnArrow &&
           token.type != CFMT_TT_LambdaArrow;
}

static CFmtIndentBreakToken describe_optional(CFmtIndentDescribe describe, const void *at) {
    return at ? describe(at) : (CFmtIndentBreakToken){0};
}

static const void *noncomment(CFmtIndentDescribe describe, const void *at, bool forward) {
    while (at) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment) return at;
        at = forward ? token.next : token.previous;
    }
    return NULL;
}

static bool trailing(CFmtIndentDescribe describe, CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || describe(token.next).newlines > 0);
}

void cfmt_indent_place_current(const CFmtIndentPlacement *place, unsigned extra_spaces) {
    CFmtIndentDescribe describe = place->describe;
    CFmtIndentBreakToken current = describe(place->current);
    CFmtIndentBreakToken previous = describe(current.previous);
    CFmtIndentBreakToken before = describe_optional(describe, previous.previous);
    CFmtIndentFrame *frame = place->frame(place->context, place->depth - 1);
    unsigned column = *place->column;
    if (current.kind == CFMT_TOK_equal &&
        (!current.level || describe(place->first).kind == CFMT_TOK_kw_for) &&
        !frame->VariablePos && before.type != CFMT_TT_DesignatedInitializerPeriod) {
        frame->VariablePos = column;
        for (const void *at = current.previous; at;) {
            CFmtIndentBreakToken token = describe(at);
            if (frame->VariablePos < token.width) break;
            frame->VariablePos -= token.width;
            if (token.spaces) break;
            at = token.previous;
        }
        if (previous.multi_variable) frame->LastSpace = frame->VariablePos;
    }
    unsigned spaces = current.spaces + extra_spaces;
    unsigned placement = column + spaces;
    if (!place->dry_run) place->whitespace(place->context, 0, spaces, placement, false, place->macro_body);
    if (current.type == CFMT_TT_SelectorName && !frame->ObjCSelectorNameFound) {
        if (!current.selector_width) {
            frame->AlignColons = false;
        } else {
            unsigned minimum = max_column(place->first_indent + place->continuation_width, frame->Indent);
            frame->ColonPos = max_column(minimum + current.selector_width, placement + current.width);
        }
    }
    if (opens(previous) && previous.type != CFMT_TT_ObjCMethodExpr &&
        (current.type != CFMT_TT_LineComment || previous.brace == CFMT_BRACE_INITIALIZER)) {
        frame->Indent = placement;
        frame->IsAligned = true;
    }
    if (frame->AvoidBinPacking && cfmt_token_starts_parameter(previous.kind, trailing(describe, current)))
        frame->NoLineBreak = true;
    if (member(current) && closes(previous) && column > place->newline_column(place->context))
        frame->ContainsUnwrappedBuilder = true;
    if (member(current) && previous.kind == CFMT_TOK_r_paren && previous.matching &&
        previous.total - describe(previous.matching).total > 10) frame->NoLineBreak = true;
    const void *left_at = noncomment(describe, current.previous, false);
    CFmtIndentBreakToken left = describe_optional(describe, left_at);
    CFmtPrecedence precedence = cfmt_token_precedence(left.kind);
    if (current.kind != CFMT_TOK_comment &&
        (left.type == CFMT_TT_BinaryOperator || left.kind == CFMT_TOK_comma ||
         (left.type == CFMT_TT_ConditionalExpr && left.kind == CFMT_TOK_colon)) &&
        left.type != CFMT_TT_CtorInitializerComma && precedence != CFMT_PREC_ASSIGNMENT &&
        precedence != CFMT_PREC_RELATIONAL && precedence != CFMT_PREC_SPACESHIP) {
        bool break_before = left.must_break || left.kind == CFMT_TOK_lessless ||
            (left.type == CFMT_TT_ConditionalExpr && place->break_before_ternary);
        bool two_operands = !left.operator_index && !left.next_operator && left.type != CFMT_TT_ConditionalExpr;
        if ((!break_before && !(two_operands && place->align_operands)) ||
            (!frame->LastOperatorWrapped && break_before)) frame->NoLineBreakInOperand = true;
    }
    *place->column = placement;
    if (current.kind != CFMT_TOK_comment && previous.kind == CFMT_TOK_l_paren && previous.previous &&
        (before.kind == CFMT_TOK_kw_for || place->is_if(previous.previous))) {
        frame->LastSpace = placement;
        frame->NestedBlockIndent = placement;
    } else if ((current.kind != CFMT_TOK_comment && current.kind != CFMT_TOK_caret &&
                (previous.kind == CFMT_TOK_comma ||
                 (previous.kind == CFMT_TOK_colon && previous.type == CFMT_TT_ObjCMethodExpr))) ||
               previous.type == CFMT_TT_ConditionalExpr || previous.type == CFMT_TT_CtorInitializerColon) {
        frame->LastSpace = placement;
    } else if (previous.type == CFMT_TT_BinaryOperator &&
               ((cfmt_token_precedence(previous.kind) != CFMT_PREC_ASSIGNMENT &&
                 (previous.kind != CFMT_TOK_lessless || previous.operator_index || previous.next_operator)) ||
                current.starts_expression)) {
        frame->LastSpace = placement;
    } else if (previous.type == CFMT_TT_InheritanceColon) {
        frame->Indent = placement;
        frame->LastSpace = placement;
    } else if (opens(previous) && previous.matching) {
        const void *after = noncomment(describe, describe(previous.matching).next, true);
        if (after && member(describe(after)) && place->depth > 1 && !place->frame(place->context, place->depth - 2)->CallContinuation)
            frame->LastSpace = placement;
    }
}

unsigned cfmt_indent_place_newline(const CFmtIndentPlacement *place) {
    CFmtIndentDescribe describe = place->describe;
    CFmtIndentBreakToken current = describe(place->current);
    CFmtIndentBreakToken previous = describe(current.previous);
    const void *left_at = noncomment(describe, current.previous, false);
    CFmtIndentBreakToken left = describe_optional(describe, left_at);
    const void *right_at = noncomment(describe, previous.next, true);
    CFmtIndentBreakToken right = right_at ? describe(right_at) : current;
    CFmtIndentFrame *frame = place->frame(place->context, place->depth - 1);
    unsigned penalty = current.split_penalty + (frame->ContainsLineBreak ? 0u : 15u);
    frame->ContainsLineBreak = true;
    if (right.kind == CFMT_TOK_lessless && !frame->FirstLessLess &&
        (*place->column <= place->column_limit / 3 || frame->BreakBeforeParameter))
        penalty += place->first_shift_penalty;
    unsigned column = place->newline_column(place->context);
    *place->column = column;
    if (column > place->first_indent) penalty += place->indent_penalty * (column - place->first_indent);
    if (current.type != CFMT_TT_LambdaArrow) frame->NestedBlockIndent = column;
    if (member(right)) {
        if (!frame->CallContinuation) frame->CallContinuation = column;
    } else if (right.type == CFMT_TT_SelectorName) {
        if (!frame->ObjCSelectorNameFound) {
            if (!right.selector_width) frame->AlignColons = false;
            else frame->ColonPos = frame->Indent + max_column(right.selector_width, right.width);
        } else if (frame->AlignColons && frame->ColonPos <= right.width) {
            frame->ColonPos = column + right.width;
        }
    } else if (left.kind == CFMT_TOK_colon && (left.type == CFMT_TT_ObjCMethodExpr || left.type == CFMT_TT_DictLiteral)) {
        if (place->depth > 1)
            place->frame(place->context, place->depth - 2)->LastSpace =
                max_column(frame->LastSpace, frame->Indent) + place->continuation_width;
    }
    if (((left.kind == CFMT_TOK_comma || left.kind == CFMT_TOK_semi) && !frame->AvoidBinPacking) ||
        previous.type == CFMT_TT_BinaryOperator || (left.type == CFMT_TT_TemplateCloser && !current.level))
        frame->BreakBeforeParameter = false;
    if (right.kind == CFMT_TOK_question || left.kind == CFMT_TOK_question) frame->BreakBeforeParameter = true;
    if (current.type == CFMT_TT_BinaryOperator && current.can_break) frame->BreakBeforeParameter = false;
    if (!place->dry_run) {
        unsigned maximum = place->max_empty_lines + 1;
        if (current.kind == CFMT_TOK_r_brace && current.matching && describe(current.matching).has_children)
            maximum = 1;
        unsigned newlines = current.newlines < maximum ? current.newlines : maximum;
        place->whitespace(place->context, max_column(1, newlines), column, column, frame->IsAligned,
                          place->directive && !place->import);
    }
    if (!trailing(describe, current)) frame->LastSpace = column;
    if (current.kind == CFMT_TOK_lessless) frame->LastSpace += 3;
    *place->start_level = current.level;
    *place->lowest_level = current.level;
    for (size_t i = 0; i + 1 < place->depth; ++i) place->frame(place->context, i)->BreakBeforeParameter = true;
    if (left_at && left.kind != CFMT_TOK_comma && left.kind != CFMT_TOK_colon &&
        left.kind != CFMT_TOK_semi && (left.type != CFMT_TT_TemplateCloser || current.level) &&
        left.type != CFMT_TT_BinaryOperator && left.type != CFMT_TT_FunctionAnnotationRParen &&
        current.type != CFMT_TT_BinaryOperator && !opens(left)) frame->BreakBeforeParameter = true;
    if (left.kind == CFMT_TOK_l_brace || left.type == CFMT_TT_ArrayInitializerLSquare)
        frame->BreakBeforeClosingBrace = true;
    if (frame->AvoidBinPacking &&
        ((previous.kind != CFMT_TOK_l_paren && previous.kind != CFMT_TOK_l_brace && previous.type != CFMT_TT_BinaryOperator) ||
         (place->declaration ? !place->all_parameters_next_line : !place->all_arguments_next_line) ||
         previous.type == CFMT_TT_DictLiteral)) frame->BreakBeforeParameter = true;
    return penalty;
}

CFmtAdvanceResult cfmt_indent_advance(const CFmtIndentAdvance *advance) {
    CFmtIndentDescribe describe = advance->describe;
    void *context = advance->context;
    CFmtIndentBreakToken current = describe(advance->current);
    CFmtIndentFrame *frame = advance->top(context);
    unsigned column = *advance->column;
    bool newline = advance->newline;
    bool binary = current.type == CFMT_TT_BinaryOperator;
    bool conditional = current.type == CFMT_TT_ConditionalExpr;
    if (current.kind == CFMT_TOK_comma || binary) frame->NoLineBreakInOperand = false;
    if (current.type == CFMT_TT_InheritanceColon) frame->AvoidBinPacking = true;
    if (current.kind == CFMT_TOK_lessless) {
        if (!frame->FirstLessLess) frame->FirstLessLess = column;
        else frame->LastOperatorWrapped = newline;
    } else if (binary) {
        frame->LastOperatorWrapped = newline;
    }
    if (conditional && current.previous && describe(current.previous).type != CFMT_TT_ConditionalExpr)
        frame->LastOperatorWrapped = newline;
    if (current.type == CFMT_TT_ArraySubscriptLSquare && !frame->StartOfArraySubscripts)
        frame->StartOfArraySubscripts = column;
    if (conditional && current.kind == CFMT_TOK_question) {
        const void *right = current.must_break ? NULL : noncomment(describe, current.next, true);
        if (current.must_break || (right && describe(right).must_break)) frame->IsWrappedConditional = true;
    }
    if (advance->break_before_ternary) {
        if (current.kind == CFMT_TOK_question) frame->QuestionColumn = column;
    } else if (current.kind != CFMT_TOK_colon) {
        for (const void *at = current.previous; at;) {
            CFmtIndentBreakToken token = describe(at);
            if (trailing(describe, token)) {
                at = token.previous;
                continue;
            }
            if (token.kind == CFMT_TOK_question) frame->QuestionColumn = column;
            break;
        }
    }
    if (!opens(current) && !closes(current) && current.type != CFMT_TT_PointerOrReference &&
        current.level < *advance->lowest_level) *advance->lowest_level = current.level;
    if (member(current)) frame->StartOfFunctionCall = current.next_operator ? column : 0;
    if (current.type == CFMT_TT_SelectorName) frame->ObjCSelectorNameFound = true;
    if (current.type == CFMT_TT_CtorInitializerColon) {
        frame->Indent = column + 2;
        frame->NestedBlockIndent = frame->Indent;
        frame->BreakBeforeParameter = false;
    }
    if (current.type == CFMT_TT_InheritanceColon) frame->Indent = advance->first_indent + 4;
    if ((binary || conditional) && newline) frame->NestedBlockIndent = column + current.width + 1;
    if (current.type == CFMT_TT_LambdaLSquare || current.type == CFMT_TT_LambdaArrow) frame->LastSpace = column;

    const void *before = noncomment(describe, current.previous, false);
    CFmtIndentBreakToken previous = describe_optional(describe, before);
    if (current.kind != CFMT_TOK_comment &&
        (previous.kind == CFMT_TOK_l_brace || previous.type == CFMT_TT_ArrayInitializerLSquare) &&
        previous.type != CFMT_TT_DictLiteral && advance->depth > 1 && !frame->HasMultipleNestedBlocks) {
        CFmtIndentFrame *parent = advance->frame(context, advance->depth - 2);
        if (parent->NestedBlockInlined && newline)
            for (size_t i = 0; i + 1 < advance->depth; ++i) advance->frame(context, i)->NoLineBreak = true;
        parent->NestedBlockInlined = false;
    }
    if (previous.type == CFMT_TT_BinaryOperator || previous.type == CFMT_TT_ConditionalExpr ||
        ((previous.kind == CFMT_TOK_l_paren || previous.kind == CFMT_TOK_comma || previous.kind == CFMT_TOK_colon) &&
         previous.type != CFMT_TT_DictLiteral && previous.type != CFMT_TT_ObjCMethodExpr)) {
        frame->NestedBlockInlined = !newline && (previous.kind != CFMT_TOK_l_paren || previous.parameters > 1);
    }
    advance->scope(context, CFMT_ADVANCE_OPEN_EXPRESSION);
    advance->scope(context, CFMT_ADVANCE_CLOSE_SCOPE);
    frame = advance->top(context);
    bool allow_break = !frame->NoLineBreak && !frame->NoLineBreakInOperand;
    advance->scope(context, CFMT_ADVANCE_OPEN_SCOPE);
    advance->scope(context, CFMT_ADVANCE_CLOSE_EXPRESSION);
    if (cfmt_token_is_string(current.kind)) {
        if (!*advance->string_start) *advance->string_start = column;
    } else if (current.kind != CFMT_TOK_comment && current.kind != CFMT_TOK_identifier &&
               current.kind != CFMT_TOK_hash) {
        *advance->string_start = 0;
    }
    *advance->column = column + current.width;
    return (CFmtAdvanceResult){before, allow_break};
}
