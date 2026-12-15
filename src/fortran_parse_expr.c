#include "fortran_parse_expr.h"

static bool is_op(FortranExprToken token, const char *op) {
    return token.kind == FORTRAN_TOKEN_OP && sv_eq_cstr(token.text, op);
}

static FortranExprToken token_at(FortranExprTokens tokens, size_t index) {
    return index < tokens.count ? tokens.get(tokens.context, index) :
           (FortranExprToken){.kind = FORTRAN_TOKEN_OP, .text = SV_LIT("")};
}

Str fortran_expr_text(FortranExprTokens tokens, size_t start, size_t end) {
    Str text = STR_INIT;
    bool previous_name = false;
    for (size_t i = start; i < end && i < tokens.count; i++) {
        FortranExprToken token = token_at(tokens, i);
        bool name = token.kind == FORTRAN_TOKEN_NAME;
        if (text.len && name && previous_name) str_push(&text, ' ');
        str_append(&text, name ? token.lower : token.text);
        previous_name = name;
    }
    return text;
}

static int group_delta(FortranExprToken token) {
    if (token.kind != FORTRAN_TOKEN_OP) return 0;
    if (sv_eq_cstr(token.text, "(") || sv_eq_cstr(token.text, "(/") || sv_eq_cstr(token.text, "[")) return 1;
    if (sv_eq_cstr(token.text, ")") || sv_eq_cstr(token.text, "/)") || sv_eq_cstr(token.text, "]")) return -1;
    return 0;
}

size_t fortran_expr_close(FortranExprTokens tokens, size_t start) {
    int depth = 0;
    for (size_t i = start; i < tokens.count; i++) {
        int delta = group_delta(token_at(tokens, i));
        depth += delta;
        if (delta < 0 && depth <= 0) return depth == 0 ? i : tokens.count;
    }
    return tokens.count;
}

size_t fortran_expr_find_top(FortranExprTokens tokens, size_t start, size_t end, const char *op) {
    int depth = 0;
    for (size_t i = start; i < end && i < tokens.count; i++) {
        FortranExprToken token = token_at(tokens, i);
        int delta = group_delta(token);
        if (delta == 0 && depth == 0 && is_op(token, op)) return i;
        depth += delta;
    }
    return end;
}

size_t fortran_expr_keyword_pair(FortranExprTokens tokens, size_t start, const char *first, const char *second) {
    FortranExprToken token = token_at(tokens, start);
    if (token.kind != FORTRAN_TOKEN_NAME) return 0;
    StrView a = sv_from_cstr(first), b = sv_from_cstr(second);
    if (token.lower.len == a.len + b.len &&
        sv_starts_with(token.lower, a) && sv_ends_with(token.lower, b)) return 1;
    if (!sv_eq(token.lower, a)) return 0;
    FortranExprToken next = token_at(tokens, start + 1);
    return next.kind == FORTRAN_TOKEN_NAME && sv_eq(next.lower, b) ? 2 : 0;
}

size_t fortran_expr_type_spec(FortranExprTokens tokens, size_t start) {
    static const char *const types[] = {
        "integer", "real", "complex", "logical", "character", "doubleprecision", "doublecomplex", "byte",
    };
    FortranExprToken token = token_at(tokens, start);
    if (token.kind != FORTRAN_TOKEN_NAME) return 0;
    size_t count = fortran_expr_keyword_pair(tokens, start, "double", "precision");
    if (!count) count = fortran_expr_keyword_pair(tokens, start, "double", "complex");
    if (!count) {
        for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
            if (sv_eq_cstr(token.lower, types[i])) {
                count = 1;
                break;
            }
        }
    }
    if (!count) {
        if ((sv_eq_cstr(token.lower, "type") || sv_eq_cstr(token.lower, "class") ||
             sv_eq_cstr(token.lower, "procedure")) && is_op(token_at(tokens, start + 1), "(")) {
            size_t close = fortran_expr_close(tokens, start + 1);
            return close < tokens.count ? close - start + 1 : 0;
        }
        return 0;
    }
    size_t index = start + count;
    FortranExprToken next = token_at(tokens, index);
    if (is_op(next, "*")) {
        FortranExprToken spec = token_at(tokens, index + 1);
        if (spec.kind == FORTRAN_TOKEN_INT) return count + 2;
        if (is_op(spec, "(")) {
            index++;
            next = spec;
        }
    }
    if (is_op(next, "(")) {
        size_t close = fortran_expr_close(tokens, index);
        return close < tokens.count ? close - start + 1 : 0;
    }
    return index - start;
}

typedef struct ExprGroup {
    int ref, arguments;
    bool argument_list;
} ExprGroup;

static void scan_kind_suffix(FortranExprToken token, const FortranExprSink *sink) {
    if (token.pos.line != token.end.line) return;
    size_t underscore = sv_find_char(token.text, '_', 0);
    if (underscore == SV_NPOS || underscore + 1 >= token.text.len) return;
    unsigned char first = (unsigned char)token.text.ptr[underscore + 1];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) return;
    Str name = str_from(sv_tail(token.text, underscore + 1));
    str_ascii_lower(&name);
    FortranExprRef ref = {
        .name = str_view(&name), .pos = {token.pos.line, token.pos.col + (int)underscore + 1},
        .end = token.end, .context = FORTRAN_REF_READ, .base = -1,
    };
    sink->add_ref(sink->context, &ref);
    str_free(&name);
}

bool fortran_expr_scan(FortranExprTokens tokens, size_t start, size_t end, FortranRefContext first_context,
                       size_t max_depth, const FortranExprSink *sink) {
    ARRAY(ExprGroup) groups = ARRAY_INIT;
    int previous_ref = -1;
    int last_name_ref = -1;
    bool first = true;
    bool valid = true;
    for (size_t i = start; i < end && i < tokens.count; i++) {
        FortranExprToken token = token_at(tokens, i);
        FortranExprToken previous = token_at(tokens, i - 1);
        FortranExprToken next = token_at(tokens, i + 1);
        if (token.kind == FORTRAN_TOKEN_NAME) {
            bool component = i > start && is_op(previous, "%");
            bool after_separator = i > start && (is_op(previous, "(") || is_op(previous, ","));
            FortranRefContext context = FORTRAN_REF_READ;
            if (component) context = FORTRAN_REF_COMPONENT;
            else if (is_op(next, "=") && after_separator && groups.len) {
                context = array_last(&groups).argument_list ? FORTRAN_REF_KEYWORD : FORTRAN_REF_WRITE;
            } else if (first) context = first_context;
            FortranExprRef ref = {
                .name = token.lower, .pos = token.pos, .end = token.end, .context = context,
                .base = component ? previous_ref : -1, .has_args = is_op(next, "("),
            };
            previous_ref = last_name_ref = sink->add_ref(sink->context, &ref);
            first = false;
            continue;
        }
        if (token.kind == FORTRAN_TOKEN_INT || token.kind == FORTRAN_TOKEN_REAL || token.kind == FORTRAN_TOKEN_LOGICAL) {
            scan_kind_suffix(token, sink);
            continue;
        }
        if (token.kind != FORTRAN_TOKEN_OP) continue;
        int delta = group_delta(token);
        if (delta > 0) {
            bool named = i > start && previous.kind == FORTRAN_TOKEN_NAME;
            bool list = is_op(token, "(") && i > start && (named || is_op(previous, ")"));
            ExprGroup group = {.ref = list && named ? last_name_ref : -1,
                               .arguments = is_op(next, ")") ? 0 : 1, .argument_list = list};
            array_push(&groups, group);
            if (groups.len > max_depth) {
                sink->depth_error(sink->context, i);
                valid = false;
                break;
            }
        } else if (delta < 0) {
            if (!groups.len) {
                valid = false;
                break;
            }
            ExprGroup group = array_pop(&groups);
            if (group.ref >= 0) sink->set_args(sink->context, group.ref, group.arguments);
            if (!is_op(next, "%")) previous_ref = -1;
        } else if (is_op(token, ",") && groups.len) {
            array_last(&groups).arguments++;
        } else if (!is_op(token, "%")) {
            previous_ref = -1;
        }
    }
    valid = valid && !groups.len;
    array_free(&groups);
    return valid;
}
