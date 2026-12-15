#include "c_format_line_join.h"
#include "c_format_line_layout.h"
#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtJoinLine line(const CFmtJoinRules *rules, size_t index) {
    return rules->line(rules->lines, index);
}

static void *noncomment(const CFmtJoinRules *rules, void *at, bool forward) {
    while (at) {
        CFmtJoinToken token = rules->token(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = forward ? token.next : token.previous;
    }
    return at;
}

static bool case_label(uint16_t kind) {
    return kind == CFMT_TOK_kw_case || kind == CFMT_TOK_kw_default;
}

static bool loop(CFmtJoinToken token) {
    return token.kind == CFMT_TOK_kw_for || token.kind == CFMT_TOK_kw_while ||
           token.type == CFMT_TT_ForEachMacro;
}

static bool control(CFmtJoinToken token) {
    return loop(token) || token.kind == CFMT_TOK_kw_if || token.kind == CFMT_TOK_kw_else ||
           token.kind == CFMT_TOK_kw_do;
}

static bool record_brace(uint8_t type) {
    return type == CFMT_TT_EnumLBrace || type == CFMT_TT_RecordLBrace ||
           type == CFMT_TT_StructLBrace || type == CFMT_TT_UnionLBrace;
}

bool cfmt_line_starts_extern_block(const CFmtJoinRules *rules, CFmtJoinLine current) {
    CFmtJoinToken first = rules->token(current.first);
    void *start = noncomment(rules, current.first, true);
    if (!start || rules->token(start).kind != CFMT_TOK_kw_extern) return false;
    void *name = noncomment(rules, first.next, true);
    if (!name) return false;
    CFmtJoinToken literal = rules->token(name);
    void *brace = noncomment(rules, literal.next, true);
    return cfmt_token_is_string(literal.kind) && brace && rules->token(brace).kind == CFMT_TOK_l_brace;
}

static unsigned macro_limit(const CFmtJoinRules *rules, size_t index, unsigned limit) {
    bool has_next = index + 1 != rules->count;
    CFmtJoinToken next = has_next ? rules->token(line(rules, index + 1).first) : (CFmtJoinToken){0};
    return cfmt_line_merge_column_limit(limit, line(rules, index).directive, has_next,
                                        next.unescaped_newline, next.kind == CFMT_TOK_eof && has_next);
}

static unsigned merge_directive(const CFmtJoinRules *rules, size_t index, unsigned limit) {
    if (!limit) return 0;
    if (index + 2 != rules->count) {
        CFmtJoinLine after = line(rules, index + 2);
        if (after.directive && !rules->token(after.first).unescaped_newline) return 0;
    }
    return 1 + rules->token(line(rules, index + 1).last).total <= limit;
}

static unsigned merge_control(const CFmtJoinRules *rules, size_t index, unsigned limit,
                              CFmtJoinLine current, CFmtJoinLine next, CFmtJoinToken first,
                              CFmtJoinToken last, CFmtJoinToken next_first) {
    if (!limit || next.directive != current.directive || (next.directive && next_first.unescaped_newline)) return 0;
    limit = macro_limit(rules, index + 1, limit);
    if (first.kind != CFMT_TOK_kw_do && first.kind != CFMT_TOK_kw_else &&
        last.kind != CFMT_TOK_kw_else && last.kind != CFMT_TOK_r_paren) return 0;
    if (first.kind == CFMT_TOK_kw_do && last.kind != CFMT_TOK_kw_do) return 0;
    if (1 + rules->token(next.last).total > limit) return 0;
    return next_first.kind != CFMT_TOK_semi && next_first.kind != CFMT_TOK_kw_if &&
           !loop(next_first) && next_first.type != CFMT_TT_LineComment;
}

static unsigned merge_cases(const CFmtJoinRules *rules, size_t index, unsigned limit,
                            CFmtJoinLine current, CFmtJoinToken last, CFmtJoinToken next_first) {
    if (!limit || case_label(next_first.kind) || last.kind == CFMT_TOK_l_brace ||
        next_first.kind == CFMT_TOK_l_brace) return 0;
    unsigned statements = 0, length = 0;
    bool ends_with_comment = false;
    for (; statements < 3 && index + 1 + statements != rules->count; ++statements) {
        CFmtJoinLine body = line(rules, index + 1 + statements);
        uint16_t kind = rules->token(body.first).kind;
        if (body.directive != current.directive || body.macro_body != current.macro_body ||
            case_label(kind) || kind == CFMT_TOK_r_brace) break;
        if (kind == CFMT_TOK_kw_if || kind == CFMT_TOK_kw_for || kind == CFMT_TOK_kw_switch ||
            kind == CFMT_TOK_kw_while || ends_with_comment) return 0;
        if (kind == CFMT_TOK_comment) {
            if (current.level != body.level) return 0;
            for (size_t scan = index + 2 + statements; scan != rules->count; ++scan) {
                body = line(rules, scan);
                kind = rules->token(body.first).kind;
                if (body.directive != current.directive || case_label(kind) || kind == CFMT_TOK_r_brace) break;
                if (kind != CFMT_TOK_comment || current.level != body.level) return 0;
            }
            break;
        }
        CFmtJoinToken tail = rules->token(body.last);
        ends_with_comment = tail.kind == CFMT_TOK_comment;
        length += tail.total + 1;
    }
    return statements < 3 && length <= limit ? statements : 0;
}

static unsigned merge_block(const CFmtJoinRules *rules, size_t index, unsigned limit) {
    CFmtJoinLine current = line(rules, index);
    CFmtJoinLine next = line(rules, index + 1);
    if (next.type == CFMT_LINE_DIRECTIVE) return 0;
    CFmtJoinToken first = rules->token(current.first);
    if (first.kind == CFMT_TOK_at || first.kind == CFMT_TOK_minus || first.kind == CFMT_TOK_plus ||
        first.kind == CFMT_TOK_kw_case ||
        (first.next && rules->token(first.next).kind == CFMT_TOK_kw_else)) return 0;
    if (first.kind == CFMT_TOK_kw_default) {
        void *after_default = noncomment(rules, first.next, true);
        if (after_default && rules->token(after_default).kind == CFMT_TOK_colon) return 0;
    }
    CFmtJoinToken next_first = rules->token(next.first);
    bool split = !rules->short_blocks || (!rules->nonempty_blocks && next_first.kind != CFMT_TOK_r_brace);
    bool seh = first.kind == CFMT_TOK_kw___try || first.kind == CFMT_TOK_kw___finally;
    bool except = first.kind == CFMT_TOK_identifier && sv_eq_cstr(first.text, "__except");
    if (seh || (split && (control(first) || first.kind == CFMT_TOK_r_brace || except))) return 0;

    void *end = noncomment(rules, current.last, false);
    if (end && rules->token(end).kind == CFMT_TOK_l_brace) {
        if (!rules->short_blocks && first.type == CFMT_TT_BlockLBrace) return 0;
        if (split && current.first == current.last && index > 0) {
            CFmtJoinLine previous = line(rules, index - 1);
            void *previous_end = noncomment(rules, previous.last, false);
            if ((previous_end && rules->token(previous_end).kind == CFMT_TOK_kw_else) ||
                control(rules->token(previous.first))) return 0;
        }
        CFmtJoinToken last = rules->token(current.last);
        if (next_first.kind == CFMT_TOK_r_brace && !next_first.must_break) {
            void *after_close = noncomment(rules, next_first.next, true);
            if (!after_close || rules->token(after_close).kind == CFMT_TOK_semi) {
                rules->empty_block(next.first, last.kind == CFMT_TOK_comment);
                return 1;
            }
        }
        if (!limit || cfmt_line_starts_extern_block(rules, current) || record_brace(last.type) ||
            index + 2 == rules->count) return 0;
        CFmtJoinLine close = line(rules, index + 2);
        if (close.type == CFMT_LINE_INVALID) return 0;
        limit = macro_limit(rules, index + 2, limit);
        CFmtJoinToken close_first = rules->token(close.first);
        CFmtJoinToken next_last = rules->token(next.last);
        if (next_first.must_break || close_first.must_break ||
            1 + next_last.total + 1 + rules->token(close.last).total > limit ||
            next_last.type == CFMT_TT_LineComment) return 0;
        for (CFmtJoinToken token = next_first;; token = rules->token(token.next)) {
            if (token.kind == CFMT_TOK_l_brace && token.brace != CFMT_BRACE_INITIALIZER) return 0;
            if (!token.next) break;
        }
        if (close_first.kind != CFMT_TOK_r_brace ||
            (close_first.next && rules->token(close_first.next).kind == CFMT_TOK_kw_else)) return 0;
        return 2;
    }
    if (next_first.kind != CFMT_TOK_l_brace || rules->token(next.last).type == CFMT_TT_LineComment ||
        limit <= 2) return 0;
    if (!rules->short_blocks &&
        (next.first != next.last || index + 2 == rules->count ||
         rules->token(line(rules, index + 2).first).kind != CFMT_TOK_r_brace)) return 0;
    unsigned merged = merge_block(rules, index + 1, limit - 2);
    return merged ? merged + 1 : 0;
}

unsigned cfmt_line_join_count(const CFmtJoinRules *rules, size_t index, unsigned indent) {
    if (index + 1 == rules->count) return 0;
    CFmtJoinLine current = line(rules, index);
    CFmtJoinToken last = rules->token(current.last);
    if (last.type == CFMT_TT_LineComment) return 0;
    CFmtJoinLine next = line(rules, index + 1);
    CFmtJoinToken next_first = rules->token(next.first);
    if (next.type == CFMT_LINE_INVALID || next_first.must_break ||
        (current.directive && (!next.directive || next_first.unescaped_newline)) ||
        (rules->column_limit > 0 && indent > rules->column_limit)) return 0;
    unsigned limit = rules->column_limit - indent;
    limit = last.total > limit ? 0 : limit - last.total;
    bool closes_block = next_first.kind == CFMT_TOK_r_brace;
    bool opens_block = last.kind == CFMT_TOK_l_brace;
    CFmtJoinToken first = rules->token(current.first);
    CFmtJoinLine previous = index ? line(rules, index - 1) : (CFmtJoinLine){0};
    if (index && opens_block && current.first == current.last) {
        void *record = noncomment(rules, previous.first, true);
        if (record && rules->token(record).kind == CFMT_TOK_kw_typedef)
            record = noncomment(rules, rules->token(record).next, true);
        if (record) {
            uint16_t kind = rules->token(record).kind;
            if (kind == CFMT_TOK_kw_struct || kind == CFMT_TOK_kw_union || kind == CFMT_TOK_kw_extern)
                return !rules->split_empty_record && closes_block ? merge_block(rules, index, limit) : 0;
        }
    }
    bool short_function = rules->short_functions || (rules->empty_functions && closes_block);
    void *first_content = noncomment(rules, current.first, true);
    if (!first_content) return 0;
    void *last_content = noncomment(rules, current.last, false);
    if (rules->token(last_content).type == CFMT_TT_FunctionLBrace && current.first != last_content)
        return short_function ? merge_block(rules, index, limit) : 0;
    CFmtJoinToken head = rules->token(first_content);
    if (opens_block && first_content != current.last && (head.kind == CFMT_TOK_kw_if || loop(head)))
        return rules->short_blocks ? merge_block(rules, index, limit) : 0;
    if (next_first.type == CFMT_TT_ControlStatementLBrace) return 0;
    if (index && first.kind == CFMT_TOK_l_brace && case_label(rules->token(previous.first).kind)) return 0;
    if (index && rules->split_empty_record && opens_block) {
        void *tail = noncomment(rules, previous.last, false);
        if (tail) {
            CFmtJoinToken token = rules->token(tail);
            if (token.kind == CFMT_TOK_greater && !previous.directive) return 0;
            if (token.kind == CFMT_TOK_identifier) {
                void *before = noncomment(rules, token.previous, false);
                if (before && rules->token(before).kind == CFMT_TOK_kw_struct) return 0;
            }
        }
    }
    if (opens_block) {
        bool merge = false;
        if (last.type == CFMT_TT_EnumLBrace) {
            merge = rules->short_enums;
        } else if (last.type == CFMT_TT_StructLBrace) {
            merge = true;
        } else if (current.directive || (first.kind != CFMT_TOK_kw_enum && first.kind != CFMT_TOK_kw_struct)) {
            merge = !rules->wrap_function || (closes_block && !rules->split_empty_function);
        }
        return merge ? merge_block(rules, index, limit) : 0;
    }
    if (next_first.type == CFMT_TT_FunctionLBrace && rules->wrap_function) {
        if (rules->token(next.last).type == CFMT_TT_LineComment || limit <= 2) return 0;
        if (!short_function &&
            (!rules->empty_functions || next.first != next.last || index + 2 == rules->count ||
             rules->token(line(rules, index + 2).first).kind != CFMT_TOK_r_brace)) return 0;
        unsigned merged = merge_block(rules, index + 1, limit - 2);
        return merged ? merged + 1 : 0;
    }
    if (first.kind == CFMT_TOK_kw_if)
        return rules->short_if ? merge_control(rules, index, limit, current, next, first, last, next_first) : 0;
    if (loop(first) || first.kind == CFMT_TOK_kw_do)
        return rules->short_loops ? merge_control(rules, index, limit, current, next, first, last, next_first) : 0;
    if (case_label(first.kind))
        return rules->short_cases ? merge_cases(rules, index, limit, current, last, next_first) : 0;
    if (current.directive && (first.unescaped_newline || first.first))
        return merge_directive(rules, index, limit);
    return 0;
}

void cfmt_line_join_apply(const CFmtJoinRules *rules, size_t index, unsigned count) {
    if (!count) return;
    void *last = line(rules, index).last;
    for (unsigned offset = 1; offset <= count; ++offset) {
        void *right = line(rules, index + offset).first;
        unsigned prefix = rules->token(last).total + rules->token(right).spaces;
        rules->link(last, right);
        for (void *at = right; at;) {
            CFmtJoinToken token = rules->token(at);
            rules->set_total(at, token.total + prefix);
            last = at;
            at = token.next;
        }
    }
    rules->set_last(rules->lines, index, last);
}
