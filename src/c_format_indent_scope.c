#include "c_format_indent_scope.h"

#include "c_format_token_kind.h"

static unsigned max_column(unsigned a, unsigned b) {
    return a > b ? a : b;
}

CFmtIndentFrame cfmt_indent_frame(const void *opener, unsigned indent, unsigned last_space,
                                 bool avoid_bin_packing, bool no_line_break) {
    return (CFmtIndentFrame){
        .Tok = opener, .Indent = indent, .LastSpace = last_space, .NestedBlockIndent = indent,
        .AvoidBinPacking = avoid_bin_packing, .NoLineBreak = no_line_break,
        .LastOperatorWrapped = true, .AlignColons = true,
    };
}

CFmtIndentFrame cfmt_indent_fake_scope(CFmtIndentFrame frame, const CFmtFakeScope *scope,
                                     CFmtPrecedence precedence, bool first) {
    CFmtIndentBreakToken previous = scope->previous;
    CFmtPrecedence previous_precedence = cfmt_token_precedence(previous.kind);
    bool opens = scope->has_previous &&
        (previous.kind == CFMT_TOK_l_paren || previous.kind == CFMT_TOK_l_brace ||
         previous.kind == CFMT_TOK_l_square || previous.type == CFMT_TT_TemplateOpener);
    bool skip_extra_indent = first && scope->has_previous &&
        (opens || previous.kind == CFMT_TOK_semi || previous.kind == CFMT_TOK_kw_return ||
         (previous_precedence == CFMT_PREC_ASSIGNMENT && scope->align_operands) ||
         previous.type == CFMT_TT_ObjCMethodExpr);
    bool chained = precedence == CFMT_PREC_CONDITIONAL && first && !frame.IsWrappedConditional &&
                   scope->has_previous && previous.kind == CFMT_TOK_colon &&
                   previous.type == CFMT_TT_ConditionalExpr;
    frame.Tok = NULL;
    frame.ContainsLineBreak = false;
    frame.LastOperatorWrapped = true;
    frame.IsChainedConditional = chained;
    frame.IsWrappedConditional = false;
    frame.UnindentOperator = chained && frame.UnindentOperator;
    frame.NoLineBreak = frame.NoLineBreak || frame.NoLineBreakInOperand;
    if (precedence > CFMT_PREC_COMMA) frame.AvoidBinPacking = false;
    if (!scope->trailing_comment && (scope->align_operands || precedence < CFMT_PREC_ASSIGNMENT) &&
        (!scope->has_previous || previous.kind != CFMT_TOK_kw_return || precedence > CFMT_PREC_UNKNOWN))
        frame.Indent = max_column(max_column(scope->column, frame.Indent), frame.LastSpace);
    if (scope->generic_selection && scope->parent)
        frame.Indent = scope->parent->Indent + scope->continuation_width;
    if (!scope->newline && scope->align_operands && scope->has_previous &&
        (previous_precedence == CFMT_PREC_ASSIGNMENT || previous.kind == CFMT_TOK_kw_return ||
         (precedence == CFMT_PREC_CONDITIONAL && previous.kind == CFMT_TOK_question &&
          previous.type == CFMT_TT_ConditionalExpr))) frame.IsAligned = true;
    if (precedence > CFMT_PREC_UNKNOWN) frame.LastSpace = max_column(frame.LastSpace, scope->column);
    if (precedence != CFMT_PREC_CONDITIONAL && !scope->unary_operator) frame.StartOfFunctionCall = scope->column;
    if (!chained && (precedence == CFMT_PREC_CONDITIONAL ||
                    (!skip_extra_indent && precedence > CFMT_PREC_ASSIGNMENT && !scope->trailing_comment)))
        frame.Indent += scope->continuation_width;
    if ((scope->has_previous && !opens) || precedence != CFMT_PREC_COMMA) frame.BreakBeforeParameter = false;
    return frame;
}

static CFmtIndentBreakToken noncomment(CFmtIndentDescribe describe, const void *at, bool forward) {
    while (at) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment) return token;
        at = forward ? token.next : token.previous;
    }
    return (CFmtIndentBreakToken){0};
}

CFmtIndentFrame cfmt_indent_open_scope(const CFmtIndentFrame *frame, const CFmtRealScope *scope) {
    CFmtIndentDescribe describe = scope->describe;
    CFmtIndentBreakToken current = describe(scope->current);
    if (current.matching && current.brace == CFMT_BRACE_BLOCK) {
        unsigned width = current.type == CFMT_TT_ObjCBlockLBrace ? 2 : scope->indent_width;
        CFmtIndentFrame block = cfmt_indent_frame(scope->current, frame->NestedBlockIndent + width,
                                                frame->LastSpace, true, false);
        block.NestedBlockIndent = frame->NestedBlockIndent;
        block.BreakBeforeParameter = true;
        return block;
    }
    unsigned indent;
    unsigned last_space = frame->LastSpace;
    bool avoid_bin_packing;
    bool break_parameter = false;
    unsigned nested_indent = max_column(frame->StartOfFunctionCall, frame->NestedBlockIndent);
    if (current.kind == CFMT_TOK_l_brace || current.type == CFMT_TT_ArrayInitializerLSquare) {
        if (cfmt_token_opens_block_or_list(current.kind, current.type, current.brace == CFMT_BRACE_BLOCK)) {
            unsigned base = scope->column < frame->NestedBlockIndent ? scope->column : frame->NestedBlockIndent;
            indent = scope->indent_width + base;
        } else {
            indent = frame->LastSpace + scope->continuation_width;
        }
        bool ends_in_comma = current.matching &&
            noncomment(describe, describe(current.matching).previous, false).kind == CFMT_TOK_comma;
        uint8_t next = noncomment(describe, current.next, true).type;
        avoid_bin_packing = ends_in_comma || current.type == CFMT_TT_DictLiteral || !scope->bin_pack_arguments ||
                            next == CFMT_TT_DesignatedInitializerPeriod || next == CFMT_TT_DesignatedInitializerLSquare;
        break_parameter = ends_in_comma;
        if (current.parameters > 1) nested_indent = max_column(nested_indent, scope->column + 1);
    } else {
        indent = scope->continuation_width + max_column(frame->LastSpace, frame->StartOfFunctionCall);
        if (current.kind == CFMT_TOK_less && current.parent_bracket == CFMT_TOK_l_paren) {
            indent = max_column(indent, frame->Indent);
            last_space = max_column(last_space, frame->Indent);
        }
        bool generic = noncomment(describe, current.previous, false).kind == CFMT_TOK_kw__Generic;
        avoid_bin_packing = generic || !(scope->declaration ? scope->bin_pack_parameters : scope->bin_pack_arguments);
        break_parameter = current.type == CFMT_TT_ObjCMethodExpr && current.matching &&
            scope->matching_length(scope->context, scope->current) + scope->column > scope->directive_limit;
    }
    bool no_break = !current.has_children && current.type != CFMT_TT_DictLiteral &&
        current.type != CFMT_TT_ArrayInitializerLSquare &&
        (frame->NoLineBreak || frame->NoLineBreakInOperand ||
         (current.type == CFMT_TT_TemplateOpener && frame->ContainsUnwrappedBuilder));
    CFmtIndentFrame open = cfmt_indent_frame(scope->current, indent, last_space, avoid_bin_packing, no_break);
    open.NestedBlockIndent = nested_indent;
    open.BreakBeforeParameter = break_parameter;
    open.HasMultipleNestedBlocks = current.block_parameters > 1;
    return open;
}

bool cfmt_indent_pop_scope(CFmtIndentBreakToken current, bool first, size_t depth) {
    return depth > 1 && (current.kind == CFMT_TOK_r_paren || current.kind == CFMT_TOK_r_square ||
                         (current.kind == CFMT_TOK_r_brace && !first) || current.type == CFMT_TT_TemplateCloser);
}

void cfmt_indent_close_scope(CFmtIndentFrame *frame, const CFmtRealScope *scope) {
    CFmtIndentDescribe describe = scope->describe;
    CFmtIndentBreakToken current = describe(scope->current);
    if (frame->BreakBeforeParameter && current.matching) {
        const void *before_opener = describe(current.matching).previous;
        if (before_opener) {
            CFmtIndentBreakToken opener = describe(before_opener);
            if (opener.type == CFMT_TT_ObjCMethodExpr && opener.matching) {
                int needed = (int)scope->matching_length(scope->context, before_opener) + (int)opener.total -
                             (int)current.total - 1;
                if ((int)(scope->column + current.width) + needed <= (int)scope->column_limit)
                    frame->BreakBeforeParameter = false;
            }
        }
    }
    if (current.kind == CFMT_TOK_r_square) {
        const void *at = current.next;
        while (at) {
            CFmtIndentBreakToken next = describe(at);
            if (next.kind != CFMT_TOK_comment) {
                if (next.kind != CFMT_TOK_l_square) frame->StartOfArraySubscripts = 0;
                break;
            }
            at = next.next;
        }
    }
}
