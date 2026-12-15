#include "bash_format_layout.h"

void bash_format_function_header(BashFormatOutput *output, StrView name, StrView before_body, bool keyword) {
    if (keyword) bash_format_output_emit(output, SV_LIT("function "));
    bash_format_output_emit(output, name);
    if (keyword && sv_find_char(before_body, '(', 0) == SV_NPOS) return;
    // Keep the parentheses distinct from an extglob.
    const char last = name.len ? name.ptr[name.len - 1] : ' ';
    if (sv_find_char(SV_LIT("?*+@!"), last, 0) != SV_NPOS) {
        bash_format_output_emit(output, SV_LIT(" "));
    }
    bash_format_output_emit(output, SV_LIT("()"));
}

void bash_format_compound_redirects(BashFormatOutput *output, size_t count, const int *last_token_line,
                                    const BashFormatRedirectOps *ops, void *context) {
    const int saved_indent = output->indent;
    const int base = bash_format_output_indent(output);
    for (size_t i = 0; i < count; ++i) {
        if (ops->line(context, i) > *last_token_line && output->current.len) {
            bash_format_output_emit(output, SV_LIT(" \\"));
            ops->newline(context);
            output->indent = base + 1;
        } else {
            bash_format_output_emit(output, SV_LIT(" "));
        }
        ops->redirect(context, i);
    }
    output->indent = saved_indent;
}

void bash_format_statements(BashFormatOutput *output, bool *in_rhs, size_t count, BashFormatPoint end,
    bool inline_items, bool final_separator, const BashFormatStatementOps *ops, void *context) {
    const bool rhs = *in_rhs;
    if (!inline_items) *in_rhs = false;
    for (size_t i = 0; i < count; ++i) {
        if (!inline_items || i) {
            const BashRange range = ops->range(context, i);
            const BashFormatPoint start = {range.line, range.col};
            ops->comments(context, start);
            if (!inline_items) {
                ops->start_line(context, start);
            } else if (output->current.len) {
                bash_format_output_emit(output, SV_LIT(" "));
            }
        }
        ops->statement(context, i);
        if (ops->background(context, i)) {
            bash_format_output_emit(output, SV_LIT(" &"));
        } else if (inline_items && (i + 1 < count || final_separator)) {
            bash_format_output_emit(output, SV_LIT(";"));
        }
    }
    if (!inline_items) {
        ops->comments(context, end);
        *in_rhs = rhs;
    }
}

void bash_format_condition(BashFormatOutput *output, size_t count, BashFormatPoint close,
                           const BashFormatConditionOps *ops, void *context) {
    const int continuation = bash_format_output_indent(output) + 1;
    ops->keyword(context, false);
    BashFormatConditionTerm previous = {0};
    bool break_next = false;
    for (size_t i = 0; i < count; ++i) {
        const BashFormatConditionTerm term = ops->term(context, i);
        const bool later = i && term.range.line > previous.range.end_line;
        bool broken = break_next || (later && previous.logical);
        // A break before && or || is rendered after that operator.
        break_next = later && term.logical;
        if (break_next) broken = false;
        if (i) ops->comments(context, (BashFormatPoint){term.range.line, term.range.col});
        if (broken || !output->current.len) {
            if (output->current.len) ops->newline(context);
            output->next_indent = continuation;
        } else if (!i || (!previous.open && !term.close)) {
            bash_format_output_emit(output, SV_LIT(" "));
        }
        ops->emit_term(context, i);
        previous = term;
    }
    ops->comments(context, close);
    bash_format_output_emit(output, SV_LIT(" "));
    ops->keyword(context, true);
}

void bash_format_chain(BashFormatOutput *output, bool *in_rhs, size_t count,
                       const BashFormatChainOps *ops, void *context) {
    const int base = output->indent;
    const bool rhs = *in_rhs;
    for (size_t i = 0; i < count; ++i) {
        if (i) {
            bash_format_output_emit(output, SV_LIT(" "));
            bash_format_output_emit(output, ops->separator(context, i - 1));
            const BashRange next = ops->range(context, i);
            const bool source_break = next.line > ops->range(context, i - 1).end_line;
            if (source_break) output->indent = rhs ? base : base + 1;
            ops->comments(context, (BashFormatPoint){next.line, next.col});
            const bool broken = source_break || !output->current.len;
            if (broken) {
                if (output->current.len) ops->newline(context);
            } else {
                bash_format_output_emit(output, SV_LIT(" "));
            }
            output->indent = broken && !rhs ? base + 1 : base;
            *in_rhs = rhs || broken;
        }
        ops->child(context, i);
        *in_rhs = rhs;
    }
    output->indent = base;
}
#include "base/sort.h"

void bash_format_if_body(const BashFormatCompoundOps *ops, void *context, size_t bodies, bool has_else, bool in_line) {
    ops->keyword(context, 0);
    size_t keyword = 0;
    for (size_t body = 0; body < bodies;) {
        if (has_else && body + 1 == bodies) {
            ops->body(context, body, keyword + 1, in_line);
            break;
        }
        ops->condition(context, body, keyword, keyword + 1);
        ops->body(context, body + 1, keyword + 2, in_line);
        body += 2;
        keyword += 2;
    }
}

void bash_format_if(const BashFormatCompoundOps *ops, void *context, size_t keywords, size_t bodies, bool has_else) {
    bool inline_all = keywords >= 3 && ops->one_line(context, 0, keywords - 1);
    for (size_t i = 0; inline_all && i < bodies; ++i) {
        const bool condition = i % 2 == 0 && !(has_else && i + 1 == bodies);
        const BashFormatBodyInfo body = ops->body_info(context, i);
        if (!body.present || (!condition && body.statements != 1)) inline_all = false;
    }
    if (inline_all && ops->try_if(context)) return;
    bash_format_if_body(ops, context, bodies, has_else, false);
}

static void loop_body(const BashFormatCompoundOps *ops, void *context, size_t body, size_t open) {
    const BashFormatBodyInfo info = ops->body_info(context, body);
    if (!info.present) return;
    const size_t close = open + 1;
    if (info.statements == 1 && ops->one_line(context, open, close) && !ops->at_line_start(context) &&
        ops->try_body(context, body, close)) return;
    ops->body(context, body, close, false);
}

void bash_format_loop(const BashFormatCompoundOps *ops, void *context, BashFormatLoop kind, bool has_in) {
    ops->keyword(context, 0);
    switch (kind) {
        case BASH_FORMAT_CONDITION_LOOP:
            ops->condition(context, 0, 0, 1);
            loop_body(ops, context, 1, 1);
            break;
        case BASH_FORMAT_ARITHMETIC_LOOP:
            ops->arithmetic_header(context);
            ops->after(context, 2);
            loop_body(ops, context, 0, 2);
            break;
        case BASH_FORMAT_WORD_LOOP: {
            ops->word_header(context);
            const size_t open = has_in ? 2 : 1;
            ops->after(context, open);
            loop_body(ops, context, 0, open);
            break;
        }
    }
}

Str bash_format_arithmetic_loop_header(const StrView *parts, size_t count) {
    Str header = str_from(SV_LIT(" (("));
    for (size_t i = 0; i < 3; ++i) {
        if (i) str_push(&header, ';');
        Str part = i < count ? bash_format_arithmetic(parts[i], false) : (Str)STR_INIT;
        if (i || !part.len) str_push(&header, ' ');
        str_append(&header, str_view(&part));
        str_free(&part);
    }
    str_append_cstr(&header, "))");
    return header;
}

bool bash_format_inline_condition(size_t count, BashRange (*range)(const void *context, size_t index),
                                  const void *context, int keyword_end) {
    if (!count || range(context, 0).line != keyword_end || range(context, count - 1).line != keyword_end) return false;
    for (size_t i = 0; i + 1 < count; ++i) {
        if (range(context, i).end_line != keyword_end) return false;
    }
    return true;
}

typedef struct BashFormatElement {
    BashFormatElementView view;
    BashFormatElementKind kind;
    size_t index;
    int rank;
} BashFormatElement;

static bool starts_before(BashRange a, BashRange b) {
    return a.line != b.line ? a.line < b.line : a.col < b.col;
}

static int order_elements(const void *a, const void *b, void *context) {
    (void)context;
    const BashFormatElement *left = a, *right = b;
    if (left->rank != right->rank) return left->rank < right->rank ? -1 : 1;
    if (starts_before(left->view.range, right->view.range)) return -1;
    return starts_before(right->view.range, left->view.range) ? 1 : 0;
}

void bash_format_simple(BashFormatOutput *output, const BashFormatSimpleOps *ops, void *context,
                        size_t assignments, size_t words, size_t redirects) {
    ARRAY(BashFormatElement) elements = ARRAY_INIT;
    const BashRange first = words ? ops->view(context, BASH_FORMAT_WORD, 0).range : (BashRange){0};
    const BashRange second = words > 1 ? ops->view(context, BASH_FORMAT_WORD, 1).range : (BashRange){0};
    for (size_t i = 0; i < assignments; ++i) {
        const BashFormatElementView view = ops->view(context, BASH_FORMAT_ASSIGNMENT, i);
        if (!view.declaration) array_push(&elements, ((BashFormatElement){view, BASH_FORMAT_ASSIGNMENT, i, 0}));
    }
    for (size_t i = 0; i < words; ++i) {
        const BashFormatElementView view = ops->view(context, BASH_FORMAT_WORD, i);
        const int rank = starts_before(view.range, first) ? 0 : i == 0 ? 1 : 3;
        array_push(&elements, ((BashFormatElement){view, BASH_FORMAT_WORD, i, rank}));
    }
    bool deferred = false;
    for (size_t i = 0; i < redirects; ++i) {
        const BashFormatElementView view = ops->view(context, BASH_FORMAT_REDIRECT, i);
        int rank = 0;
        if (words && !starts_before(view.range, first)) {
            if (view.heredoc || (words > 1 && !starts_before(view.range, second))) deferred = true;
            rank = deferred ? 4 : 2;
        }
        array_push(&elements, ((BashFormatElement){view, BASH_FORMAT_REDIRECT, i, rank}));
    }
    sort_stable(elements.items, elements.len, sizeof(BashFormatElement), order_elements, NULL);
    const int save_indent = output->indent;
    const int base = bash_format_output_indent(output);
    int previous = -1;
    for (size_t i = 0; i < elements.len; ++i) {
        const BashFormatElement *element = &elements.items[i];
        if (i && element->view.range.line > previous) {
            bash_format_output_emit(output, SV_LIT(" \\"));
            ops->newline(context);
            output->indent = base + 1;
        } else if (i) {
            bash_format_output_emit(output, SV_LIT(" "));
        }
        ops->element(context, element->kind, element->index);
        previous = element->view.rendered_end_line;
    }
    output->indent = save_indent;
    array_free(&elements);
}

static void case_patterns(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context,
                          size_t item, BashFormatCaseItemView view, bool inline_case) {
    if (view.keyword_pattern) bash_format_output_emit(output, SV_LIT("("));
    const int indent = output->indent;
    for (size_t i = 0; i < view.patterns; ++i) {
        if (i) {
            const bool split = !inline_case && ops->pattern_range(context, item, i).line >
                                              ops->pattern_range(context, item, i - 1).end_line;
            bash_format_output_emit(output, split ? SV_LIT(" | \\") : SV_LIT(" | "));
            if (split) {
                ops->newline(context);
                output->indent = indent + 1;
            }
        }
        ops->pattern(context, item, i);
    }
    if (!inline_case) output->indent = indent;
    bash_format_output_emit(output, SV_LIT(")"));
}

void bash_format_case_inline(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context, size_t items) {
    ops->header(context);
    for (size_t i = 0; i < items; ++i) {
        const BashFormatCaseItemView item = ops->item(context, i);
        bash_format_output_emit(output, SV_LIT(" "));
        case_patterns(output, ops, context, i, item, true);
        if (item.statements) {
            bash_format_output_emit(output, SV_LIT(" "));
            ops->body(context, i, (BashFormatPoint){0}, true);
        }
        bash_format_output_emit(output, SV_LIT(" "));
        bash_format_output_emit(output, item.terminator.len ? item.terminator : SV_LIT(";;"));
    }
    bash_format_output_emit(output, SV_LIT(" "));
    ops->closer(context, true);
}

static void case_block(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context,
                       size_t items, bool indent_patterns) {
    ops->header(context);
    const int base = output->indent;
    if (indent_patterns) ++output->indent;
    const BashFormatPoint closing = ops->closing_point(context);
    for (size_t i = 0; i < items; ++i) {
        const BashFormatCaseItemView item = ops->item(context, i);
        const BashFormatPoint start = {item.range.line, item.range.col};
        ops->case_comments(context, start);
        ops->start_line(context, start);
        case_patterns(output, ops, context, i, item, false);
        const bool explicit_term = item.terminator.len != 0;
        const StrView term = explicit_term ? item.terminator : SV_LIT(";;");
        const BashFormatPoint end = explicit_term ? (BashFormatPoint){item.range.end_line, item.range.end_col} : closing;
        BashFormatPoint term_pos = end;
        if (explicit_term) term_pos.col = term_pos.col > (int)term.len ? term_pos.col - (int)term.len : 0;
        const int pattern_line = item.patterns ? ops->pattern_range(context, i, item.patterns - 1).end_line
                                               : item.range.line;
        const bool empty = item.statements == 0;
        const bool one_line = (explicit_term ? item.range.end_line == pattern_line
                                            : empty || item.body_range.end_line == pattern_line) &&
                              !ops->has_comment(context, start, end) && item.statements <= 1;
        const bool empty_inline = empty && !ops->has_comment(context, start, term_pos) &&
                                  (term_pos.line == pattern_line || !explicit_term);
        const bool multiline_inline = item.statements == 1 && item.first_statement.line == pattern_line &&
                                      item.first_statement.end_line == term_pos.line && term_pos.line > pattern_line &&
                                      !ops->has_comment(context, start, end) && explicit_term;
        if (empty_inline || multiline_inline || one_line) {
            bash_format_output_emit(output, SV_LIT(" "));
            if (!empty_inline && item.has_body) {
                ops->body(context, i, term_pos, true);
                bash_format_output_emit(output, SV_LIT(" "));
            }
            bash_format_output_emit(output, term);
            if (explicit_term) ops->token_end(context, end);
            continue;
        }
        ++output->indent;
        if (item.has_body) ops->body(context, i, term_pos, false);
        ops->start_line(context, term_pos);
        bash_format_output_emit(output, term);
        if (explicit_term) ops->token_end(context, end);
        --output->indent;
    }
    ops->case_comments(context, closing);
    output->indent = base;
    ops->closer(context, false);
}

void bash_format_case(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context,
                      size_t items, bool indent_patterns) {
    bool one_line = ops->one_line(context);
    for (size_t i = 0; one_line && i < items; ++i) {
        if (ops->item(context, i).statements > 1) one_line = false;
    }
    if (one_line && ops->try_inline(context)) return;
    case_block(output, ops, context, items, indent_patterns);
}
