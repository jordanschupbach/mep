#include "c_format_metrics.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static bool opens_scope(CFmtMetricToken token)
{
    return token.kind == CFMT_TOK_l_paren || token.kind == CFMT_TOK_l_brace ||
           token.kind == CFMT_TOK_l_square || token.type == CFMT_TT_TemplateOpener;
}

static bool opens_block(CFmtMetricToken token)
{
    return cfmt_token_opens_block_or_list(token.kind, token.type, token.brace == CFMT_BRACE_BLOCK);
}

static bool trailing_comment(const CFmtLineMetrics *line, CFmtMetricToken token)
{
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || line->breaks.describe(token.next).newlines > 0);
}

static void break_before_commented_parameter(const CFmtLineMetrics *line, void *previous)
{
    for (void *at = previous; at;) {
        CFmtMetricToken token = line->describe(at);
        if (token.kind == CFMT_TOK_comment || token.kind == CFMT_TOK_r_brace || !token.previous) break;
        CFmtMetricToken before = line->describe(token.previous);
        if (before.kind == CFMT_TOK_comma) {
            if (before.type != CFMT_TT_CtorInitializerComma && token.unescaped_newline) line->force_break(at);
            break;
        }
        at = token.previous;
    }
}

void cfmt_measure_first_token(const CFmtLineMetrics *line)
{
    CFmtMetricToken first = line->describe(line->first);
    line->set_line_start(line->first, first.multiline ? line->column_limit : line->first_start_column + first.width,
                         false);
}

void cfmt_measure_line(const CFmtLineMetrics *line)
{
    CFmtMetricToken first = line->describe(line->first);
    if (first.type == CFMT_TT_ElseLBrace) line->set_line_start(line->first, first.total, true);
    bool in_function = line->costs.might_be_function;
    for (void *at = first.next; at;) {
        CFmtMetricToken token = line->describe(at);
        CFmtMetricToken prev = line->describe(token.previous);
        unsigned spaces = token.spaces;
        if (token.type == CFMT_TT_LineComment) {
            spaces = prev.brace == CFMT_BRACE_INITIALIZER && opens_scope(prev) ? 0 : line->trailing_comment_spaces;
            if (!token.unescaped_newline) break_before_commented_parameter(line, token.previous);
        } else if (!token.finalized && spaces == 0 && cfmt_space_required_before(&line->space, at)) {
            spaces = 1;
        }

        CFmtMetricToken child_end = {0};
        if (prev.last_child_end) child_end = line->describe(prev.last_child_end);
        bool must_break = child_end.type == CFMT_TT_LineComment || token.must_break ||
                          cfmt_must_break_before(&line->breaks, at);
        bool can_break = must_break || cfmt_can_break_before(&line->breaks, at);
        unsigned advance = line->column_limit;
        if (!must_break && !token.multiline && prev.children <= 1 &&
            !(prev.children == 1 && line->describe(prev.first_child_start).must_break)) {
            unsigned child_size = 0;
            if (prev.children == 1)
                child_size = trailing_comment(line, child_end) ? line->column_limit
                                                                                   : child_end.total + 1;
            advance = token.width + child_size + spaces;
        }
        if (token.type == CFMT_TT_CtorInitializerColon) in_function = false;
        unsigned penalty = cfmt_split_penalty(&line->costs, at, in_function) + 20 * token.binding_strength;
        line->set_metrics(at, (CFmtTokenMetrics){spaces, prev.total + advance, penalty, must_break, can_break});
        at = token.next;
    }
    cfmt_unbreakable_tail_lengths(line->last, line->costs.describe, line->set_tail);
    unsigned indent = line->indent;
    for (void *at = line->first; at;) {
        line->prepare_role(at, line->column_limit);
        CFmtMetricToken token = line->describe(at);
        if (token.matching && opens_block(line->describe(token.matching)) && indent > 0) --indent;
        line->set_indent(at, indent);
        if (opens_block(token)) ++indent;
        at = token.next;
    }
}
