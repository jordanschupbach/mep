#include "c_format_indent_break.h"
#include "c_format_token_fields.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

CFmtIndentBreakToken cfmt_describe_indent_break_token(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    const CFmtTokenFields *match = token->MatchingParen;
    bool closes_block = match &&
        cfmt_token_opens_block_or_list(match->Kind, match->Type, match->BlockKind == CFMT_BRACE_BLOCK);
    return (CFmtIndentBreakToken){
        token->Previous, token->Next, match, token->NextOperator, token->TokenText,
        token->Kind, token->Type, (CFmtBraceKind)token->BlockKind,
        token->NestingLevel, token->ParameterCount, token->TotalLength, token->NewlinesBefore,
        token->ColumnWidth, token->LongestObjCSelectorName, token->FakeRParens, token->BlockParameterCount,
        token->SpacesRequiredBefore, token->OperatorIndex, token->SplitPenalty, token->ParentBracket,
        token->PartOfMultiVariableDeclStmt, token->StartsBinaryExpression, token->HasUnescapedNewline,
        token->Children.len != 0, token->FakeLParens.len &&
            token->FakeLParens.items[token->FakeLParens.len - 1] == CFMT_PREC_CONDITIONAL,
        token->CanBreakBefore, token->MustBreakBefore, closes_block, token->EndsBinaryExpression,
        token->ClosesTemplateDeclaration, token->FirstAfterPPLine, token->IsMultiline,
    };
}

static bool opens_scope(CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool closes_scope(CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_r_paren || token.kind == CFMT_TOK_r_brace ||
           token.kind == CFMT_TOK_r_square || token.type == CFMT_TT_TemplateCloser;
}

static bool member_access(CFmtIndentBreakToken token) {
    return (token.kind == CFMT_TOK_arrow || token.kind == CFMT_TOK_period) &&
           token.type != CFMT_TT_DesignatedInitializerPeriod && token.type != CFMT_TT_TrailingReturnArrow &&
           token.type != CFMT_TT_LambdaArrow;
}

static bool trailing_comment(const CFmtIndentBreak *rules, CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || rules->describe(token.next).newlines > 0);
}

static const void *skip_comments(const CFmtIndentBreak *rules, const void *at) {
    while (at) {
        CFmtIndentBreakToken token = rules->describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = token.next;
    }
    return at;
}

static bool selector_block(const CFmtIndentBreak *rules, const void *at) {
    at = skip_comments(rules, at);
    if (!at) return false;
    CFmtIndentBreakToken selector = rules->describe(at);
    if (selector.type != CFMT_TT_SelectorName) return false;
    at = skip_comments(rules, selector.next);
    if (!at) return false;
    CFmtIndentBreakToken colon = rules->describe(at);
    if (colon.kind != CFMT_TOK_colon) return false;
    at = skip_comments(rules, colon.next);
    return at && rules->describe(at).kind == CFMT_TOK_caret;
}

bool cfmt_indent_can_break(const CFmtIndentBreak *rules) {
    CFmtIndentBreakToken current = rules->describe(rules->current);
    CFmtIndentBreakToken previous = rules->describe(current.previous);
    if (!current.can_break && !(rules->closing_brace_break && current.closes_block)) return false;
    if (!current.must_break && previous.kind == CFMT_TOK_l_brace && previous.type != CFMT_TT_DictLiteral &&
        previous.brace == CFMT_BRACE_INITIALIZER && previous.previous) {
        uint16_t before = rules->describe(previous.previous).kind;
        if (before == CFMT_TOK_l_brace || before == CFMT_TOK_l_paren || before == CFMT_TOK_comma) return false;
    }
    if (opens_scope(previous) && previous.kind != CFMT_TOK_l_brace &&
        rules->lowest_level < rules->start_level && rules->lowest_level < current.level) return false;
    if (member_access(current) && rules->unwrapped_builder) return false;
    if (previous.kind == CFMT_TOK_l_brace && rules->multiple_inlined_blocks) return false;
    if (current.type == CFMT_TT_FunctionDeclarationName && rules->column < 6) return false;
    if (current.type != CFMT_TT_BinaryOperator && current.kind != CFMT_TOK_comma && rules->no_operand_break)
        return false;
    if (previous.kind == CFMT_TOK_l_square && previous.type == CFMT_TT_ObjCMethodExpr) return false;
    return !rules->no_line_break;
}

bool cfmt_indent_must_break(const CFmtIndentBreak *rules) {
    CFmtIndentBreakToken current = rules->describe(rules->current);
    CFmtIndentBreakToken previous = rules->describe(current.previous);
    if (current.must_break || current.type == CFMT_TT_InlineASMColon ||
        (rules->closing_brace_break && current.closes_block)) return true;
    CFmtIndentBreakToken first = rules->describe(rules->first);
    bool trailing = trailing_comment(rules, current);
    bool ternary = rules->break_before_ternary
        ? current.type == CFMT_TT_ConditionalExpr && previous.kind != CFMT_TOK_question
        : previous.type == CFMT_TT_ConditionalExpr;
    if ((cfmt_token_starts_parameter(previous.kind, trailing) || previous.kind == CFMT_TOK_semi ||
         (previous.type == CFMT_TT_TemplateCloser && current.type == CFMT_TT_StartOfName &&
          first.type != CFMT_TT_AttributeSquare) || ternary) &&
        rules->break_parameter && !trailing && current.kind != CFMT_TOK_r_paren &&
        current.kind != CFMT_TOK_r_brace) return true;
    CFmtIndentBreakToken conditional = rules->break_before_ternary ? current : previous;
    if (rules->chained_conditional && conditional.type == CFMT_TT_ConditionalExpr &&
        conditional.kind == CFMT_TOK_colon) return true;
    if (((previous.type == CFMT_TT_DictLiteral && previous.kind == CFMT_TOK_l_brace) ||
         (previous.type == CFMT_TT_ArrayInitializerLSquare && previous.parameters > 1)) &&
        rules->limit && rules->matching_length(rules->context) + rules->column - 1 > rules->directive_limit)
        return true;
    if (current.type == CFMT_TT_CtorInitializerColon &&
        (rules->column + rules->last_total - previous.total > rules->directive_limit || rules->break_parameter) &&
        ((!trailing && rules->limit) || current.newlines > 0)) return true;
    if (current.type == CFMT_TT_ObjCMethodExpr && previous.type != CFMT_TT_SelectorName) {
        const void *start = skip_comments(rules, rules->first);
        if (start && rules->describe(start).type == CFMT_TT_ObjCMethodSpecifier) return true;
    }
    if (current.type == CFMT_TT_SelectorName && previous.kind != CFMT_TOK_at && rules->selector_found &&
        rules->break_parameter && !selector_block(rules, rules->current)) return true;

    unsigned newline_column = rules->newline_column(rules->context);
    if (member_access(current)) {
        unsigned length = current.next_operator ? rules->describe(current.next_operator).total - current.total : 0;
        if (rules->limit && rules->column + length > rules->limit &&
            (rules->column > newline_column || current.level < rules->start_level)) return true;
        if (closes_scope(previous) && (rules->call_continuation || rules->break_parameter) &&
            !(rules->closes_scope_after_block(current.previous) && rules->column <= newline_column)) return true;
    }
    if (previous.closes_template && rules->break_parameter && current.can_break) return true;
    if (first.kind != CFMT_TOK_kw_enum && rules->column <= newline_column) return false;
    if (previous.type == CFMT_TT_BinaryOperator && current.can_break) {
        CFmtPrecedence precedence = cfmt_token_precedence(previous.kind);
        if (precedence != CFMT_PREC_ASSIGNMENT && rules->break_parameter && !trailing) {
            CFmtIndentBreakToken before = previous.previous ? rules->describe(previous.previous)
                                                           : (CFmtIndentBreakToken){0};
            if (before.ends_expression) return true;
            bool comparison = (precedence == CFMT_PREC_RELATIONAL || precedence == CFMT_PREC_EQUALITY ||
                               precedence == CFMT_PREC_SPACESHIP) &&
                              previous.previous && before.type != CFMT_TT_BinaryOperator;
            if (!comparison) return true;
        }
    } else if (current.type == CFMT_TT_BinaryOperator && current.can_break && rules->break_parameter) {
        return true;
    }
    if (current.kind == CFMT_TOK_lessless && rules->break_parameter && !rules->first_lessless) return true;
    if (!current.level && !trailing &&
        (previous.closes_template || (previous.type == CFMT_TT_FunctionAnnotationRParen &&
                                      rules->line_type != CFMT_LINE_DIRECTIVE))) return true;
    if (current.type == CFMT_TT_FunctionDeclarationName && !rules->wrapped_return_type && rules->break_parameter) {
        for (const void *at = current.previous; at;) {
            CFmtIndentBreakToken token = rules->describe(at);
            if (token.type == CFMT_TT_LineComment) return false;
            if (token.type == CFMT_TT_TemplateCloser) token = rules->describe(token.matching);
            if (token.after_directive) return false;
            at = token.previous;
        }
        return true;
    }
    if (rules->limit && previous.brace == CFMT_BRACE_BLOCK && previous.kind == CFMT_TOK_l_brace &&
        current.kind != CFMT_TOK_r_brace && current.kind != CFMT_TOK_comment) return true;
    if (current.kind == CFMT_TOK_lessless &&
        ((previous.kind == CFMT_TOK_identifier && sv_eq_cstr(previous.text, "endl")) ||
         (cfmt_token_is_literal(previous.kind) &&
          (sv_ends_with(previous.text, (StrView){"\\n\"", 3}) || sv_eq_cstr(previous.text, "'\\n'"))))) return true;
    return (previous.type == CFMT_TT_BlockComment && previous.multiline) || rules->no_continuation;
}

unsigned cfmt_indent_matching_length(CFmtIndentDescribe describe, const void *opener,
                                    const void *stack, size_t count,
                                    CFmtIndentScope (*scope)(const void *stack, size_t index)) {
    CFmtIndentBreakToken first = describe(opener);
    if (!first.matching) return 0;
    CFmtIndentBreakToken end = describe(first.matching);
    while (end.next) {
        CFmtIndentBreakToken next = describe(end.next);
        if (next.can_break) break;
        if (closes_scope(next) && next.matching) {
            CFmtIndentBreakToken start = describe(next.matching);
            if (start.kind == CFMT_TOK_l_brace || start.type == CFMT_TT_ArrayInitializerLSquare ||
                start.kind == CFMT_TOK_less) {
                while (count && scope(stack, count - 1).opener != next.matching) --count;
                if (count && scope(stack, count - 1).break_before_close) break;
            }
        }
        end = next;
    }
    return end.total - first.total + 1;
}

static CFmtIndentBreakToken describe_optional(CFmtIndentDescribe describe, const void *at) {
    return at ? describe(at) : (CFmtIndentBreakToken){0};
}

static const void *previous_content(CFmtIndentDescribe describe, const void *at) {
    while (at) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = token.previous;
    }
    return at;
}

static CFmtIndentBreakToken sequence_before(CFmtIndentDescribe describe, const void *at) {
    while (at) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment || !token.previous) return token;
        at = token.previous;
    }
    return (CFmtIndentBreakToken){0};
}

static bool attributed_pointer_name(CFmtIndentDescribe describe, const void *at) {
    CFmtIndentBreakToken name = sequence_before(describe, at);
    if (name.type != CFMT_TT_StartOfName) return false;
    CFmtIndentBreakToken attr = sequence_before(describe, name.previous);
    if (attr.type != CFMT_TT_AttributeMacro) return false;
    return sequence_before(describe, attr.previous).type == CFMT_TT_PointerOrReference;
}

unsigned cfmt_indent_newline_column(const CFmtNewlineColumn *layout) {
    if (!layout->current) return 0;
    CFmtIndentDescribe describe = layout->describe;
    CFmtIndentBreakToken current = describe(layout->current);
    if (!current.previous) return 0;
    CFmtIndentBreakToken previous = describe(current.previous);
    const void *before = previous_content(describe, current.previous);
    CFmtIndentBreakToken previous_noncomment = describe_optional(describe, before);
    CFmtIndentBreakToken next_noncomment = current;
    for (const void *at = previous.next; at;) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment) {
            next_noncomment = token;
            break;
        }
        at = token.next;
    }
    unsigned base = layout->last_space > layout->indent ? layout->last_space : layout->indent;
    unsigned continuation = base + layout->continuation_width;
    if (next_noncomment.kind == CFMT_TOK_l_brace && next_noncomment.brace == CFMT_BRACE_BLOCK)
        return current.level ? layout->indent : layout->first_indent;
    if ((current.kind == CFMT_TOK_r_brace || current.kind == CFMT_TOK_r_square) && layout->depth > 1) {
        if (current.closes_block) return layout->parent_block_indent;
        if (describe_optional(describe, current.matching).brace == CFMT_BRACE_INITIALIZER)
            return layout->parent_last_space;
        return layout->first_indent;
    }
    CFmtIndentBreakToken next = describe_optional(describe, current.next);
    if (current.kind == CFMT_TOK_r_paren && layout->depth > 1 &&
        (!current.next || next.kind == CFMT_TOK_semi || next.kind == CFMT_TOK_kw_const ||
         next.kind == CFMT_TOK_l_brace)) return layout->parent_last_space;
    if (current.kind == CFMT_TOK_identifier && next.type == CFMT_TT_DictLiteral) return layout->indent;
    if (layout->string_start && cfmt_token_is_string(next_noncomment.kind)) return layout->string_start;
    if (next_noncomment.kind == CFMT_TOK_lessless && layout->first_lessless) return layout->first_lessless;
    if (member_access(next_noncomment)) return layout->call_continuation ? layout->call_continuation : continuation;
    if (layout->question_column &&
        ((next_noncomment.kind == CFMT_TOK_colon && next_noncomment.type == CFMT_TT_ConditionalExpr) ||
         previous.type == CFMT_TT_ConditionalExpr)) {
        if (!layout->wrapped_conditional &&
            ((next_noncomment.kind == CFMT_TOK_colon &&
              describe_optional(describe, next_noncomment.next).opens_conditional) ||
             (previous.kind == CFMT_TOK_colon && current.opens_conditional)))
            return layout->indent - (layout->align_operands ? layout->continuation_width : 0);
        return layout->question_column;
    }
    if (previous.kind == CFMT_TOK_comma && layout->variable_pos) return layout->variable_pos;
    if (next_noncomment.type == CFMT_TT_CtorInitializerColon || next_noncomment.type == CFMT_TT_InheritanceColon ||
        next_noncomment.type == CFMT_TT_InheritanceComma) return layout->first_indent + 4;
    if (previous_noncomment.closes_template ||
        (previous_noncomment.type == CFMT_TT_AttributeMacro && current.kind != CFMT_TOK_l_paren &&
         !attributed_pointer_name(describe, layout->current)) ||
        previous_noncomment.type == CFMT_TT_AttributeRParen || previous_noncomment.type == CFMT_TT_AttributeSquare ||
        previous_noncomment.type == CFMT_TT_FunctionAnnotationRParen ||
        next_noncomment.type == CFMT_TT_FunctionDeclarationName) return base;
    if (next_noncomment.type == CFMT_TT_SelectorName) {
        if (!layout->selector_found) {
            unsigned width = next_noncomment.width;
            unsigned longest = next_noncomment.selector_width;
            return layout->indent + (longest > width ? longest - width : 0);
        }
        if (layout->align_colons && layout->colon_pos > next_noncomment.width)
            return layout->colon_pos - next_noncomment.width;
        return layout->indent;
    }
    if (next_noncomment.kind == CFMT_TOK_colon && next_noncomment.type == CFMT_TT_ObjCMethodExpr)
        return layout->colon_pos;
    if (next_noncomment.type == CFMT_TT_ArraySubscriptLSquare)
        return layout->subscript_start ? layout->subscript_start : continuation;
    if (layout->pragma) {
        CFmtIndentBreakToken first = describe(layout->first);
        CFmtIndentBreakToken directive = describe_optional(describe, first.next);
        if (directive.next && sv_eq_cstr(describe(directive.next).text, "omp"))
            return layout->indent + layout->continuation_width;
    }
    if (next_noncomment.kind == CFMT_TOK_identifier && !next_noncomment.fake_closers &&
        describe_optional(describe, next_noncomment.next).type == CFMT_TT_ObjCMethodExpr) return layout->indent;
    if (next_noncomment.type == CFMT_TT_StartOfName || next_noncomment.type == CFMT_TT_PointerOrReference ||
        previous.kind == CFMT_TOK_coloncolon || previous.kind == CFMT_TOK_equal) return continuation;
    if (previous_noncomment.kind == CFMT_TOK_colon &&
        (previous_noncomment.type == CFMT_TT_ObjCMethodExpr || previous_noncomment.type == CFMT_TT_DictLiteral))
        return continuation;
    if (next_noncomment.type == CFMT_TT_CtorInitializerComma) return layout->indent;
    if (previous.kind == CFMT_TOK_r_paren && cfmt_token_precedence(current.kind) <= CFMT_PREC_COMMA &&
        current.kind != CFMT_TOK_colon && current.kind != CFMT_TOK_comment) return continuation;
    if (layout->indent == layout->first_indent && before &&
        previous_noncomment.kind != CFMT_TOK_r_brace && previous_noncomment.type != CFMT_TT_CtorInitializerComma)
        return layout->indent + layout->continuation_width;
    return layout->indent;
}
