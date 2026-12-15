#include "cpp_pp_expand.h"

enum { MAX_EXPANDED_TOKENS = 2000000, MAX_MACRO_DEPTH = 40 };

typedef struct Active {
    StrView names[MAX_MACRO_DEPTH + 1];
    size_t len;
} Active;

typedef struct Argument {
    const CppPpExpandToken *tokens;
    size_t count;
} Argument;
typedef ARRAY(Argument) Arguments;

static size_t try_expand(CppPpExpansion *state, Argument in, size_t i, CppPpExpandTokens *out,
                         Active *active, int depth);

static bool op_is(const CppPpExpandToken *token, const char *op) {
    return token->lex.kind == CPP_LEX_OP && sv_eq_cstr(token->lex.text, op);
}

static void append(CppPpExpandTokens *out, Argument range) {
    if (!range.count) return;
    array_reserve(out, out->len + range.count);
    memcpy(out->items + out->len, range.tokens, range.count * sizeof(*out->items));
    out->len += range.count;
}

static Argument as_argument(const CppPpExpandTokens *tokens) {
    return (Argument){tokens->items, tokens->len};
}

static StrView save_spelling(CppPpExpansion *state, Str text) {
    const StrView result = sv_make(arena_strndup(&state->scratch, str_cstr(&text), text.len), text.len);
    str_free(&text);
    return result;
}

static StrView stringize(CppPpExpansion *state, Argument arg) {
    Str out = str_from_cstr("\"");
    for (size_t i = 0; i < arg.count; i++) {
        const CppLexToken *token = &arg.tokens[i].lex;
        if (i && token->space_before) str_push(&out, ' ');
        for (size_t j = 0; j < token->text.len; j++) {
            const char c = token->text.ptr[j];
            if (c == '"' || c == '\\') str_push(&out, '\\');
            str_push(&out, c);
        }
    }
    str_push(&out, '"');
    return save_spelling(state, out);
}

static CppLexKind pasted_kind(StrView text) {
    if (!text.len) return CPP_LEX_OP;
    const unsigned char c = (unsigned char)text.ptr[0];
    if (c >= '0' && c <= '9') return CPP_LEX_NUMBER;
    if (cpp_lex_ident_start(c)) return cpp_lex_keyword(text) ? CPP_LEX_KEYWORD : CPP_LEX_IDENT;
    if (c == '"') return CPP_LEX_STRING;
    if (c == '\'') return CPP_LEX_CHAR;
    return CPP_LEX_OP;
}

static size_t arg_index(const CppPpMacroView *macro, StrView name) {
    for (size_t i = 0; i < macro->param_count; i++) {
        if (sv_eq(macro->params[i], name)) return i;
    }
    if (macro->variadic && macro->param_count && sv_eq_cstr(name, "__VA_ARGS__")) return macro->param_count - 1;
    return SV_NPOS;
}

static Argument arg_at(const Arguments *args, size_t i) {
    return i < args->len ? args->items[i] : (Argument){0};
}

static size_t read_args(const CppPpMacroView *macro, Argument in, size_t first, Arguments *args) {
    if (first >= in.count || !op_is(&in.tokens[first], "(")) return 0;
    size_t start = first + 1;
    int nesting = 1;
    for (size_t i = start; i < in.count; i++) {
        const CppPpExpandToken *token = &in.tokens[i];
        if (token->lex.kind != CPP_LEX_OP) continue;
        const StrView text = token->lex.text;
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{")) nesting++;
        else if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}")) nesting--;
        if (!nesting) {
            if (i > start || args->len || macro->param_count) {
                array_push(args, ((Argument){in.tokens + start, i - start}));
            }
            return i - first + 1;
        }
        if (nesting == 1 && sv_eq_cstr(text, ",") &&
            (!macro->variadic || args->len + 1 < macro->param_count)) {
            array_push(args, ((Argument){in.tokens + start, i - start}));
            start = i + 1;
        }
    }
    return 0;
}

static void expand_all(CppPpExpansion *state, Argument in, CppPpExpandTokens *out, Active *active, int depth) {
    for (size_t i = 0; i < in.count;) {
        const size_t consumed = try_expand(state, in, i, out, active, depth);
        if (consumed) {
            i += consumed;
        } else {
            if (!state->budget) {
                state->truncated = true;
                return;
            }
            state->budget--;
            array_push(out, in.tokens[i++]);
        }
    }
}

static size_t va_opt(const CppPpMacroView *macro, const Arguments *args, size_t start, CppPpExpandTokens *out) {
    int nesting = 1;
    size_t end = start;
    const bool have_args = macro->variadic && macro->param_count && arg_at(args, macro->param_count - 1).count;
    for (; end < macro->body_count; end++) {
        const CppPpExpandToken *token = &macro->body[end];
        if (sv_eq_cstr(token->lex.text, "(")) nesting++;
        if (sv_eq_cstr(token->lex.text, ")") && --nesting == 0) break;
        if (!have_args) continue;
        const size_t index = arg_index(macro, token->lex.text);
        if (index == SV_NPOS) array_push(out, *token);
        else append(out, arg_at(args, index));
    }
    return end;
}

static CppPpExpandTokens substitute(CppPpExpansion *state, const CppPpMacroView *macro, const Arguments *args,
                                    CppLexToken site) {
    CppPpExpandTokens seq = {0};
    const CppPpExpandToken empty = {.lex = {.kind = CPP_LEX_OP, .start = site.start, .end = site.end,
                                          .directive_line = -1}};
    for (size_t i = 0; i < macro->body_count; i++) {
        const CppPpExpandToken token = macro->body[i];
        const bool more = i + 1 < macro->body_count;
        if (token.lex.kind == CPP_LEX_IDENT && sv_eq_cstr(token.lex.text, "__VA_OPT__") && more &&
            sv_eq_cstr(macro->body[i + 1].lex.text, "(")) {
            i = va_opt(macro, args, i + 2, &seq);
            continue;
        }
        if (more && op_is(&token, "#")) {
            const size_t index = arg_index(macro, macro->body[i + 1].lex.text);
            if (index != SV_NPOS) {
                CppPpExpandToken quoted = token;
                quoted.lex.kind = CPP_LEX_STRING;
                quoted.lex.text = stringize(state, arg_at(args, index));
                array_push(&seq, quoted);
                i++;
                continue;
            }
        }
        const size_t index = arg_index(macro, token.lex.text);
        if (index == SV_NPOS) {
            array_push(&seq, token);
            continue;
        }
        const bool pasted = (more && sv_eq_cstr(macro->body[i + 1].lex.text, "##")) ||
                            (i && sv_eq_cstr(macro->body[i - 1].lex.text, "##"));
        Argument value = arg_at(args, index);
        CppPpExpandTokens expanded = {0};
        if (!pasted && value.count) {
            Active inner = {0};
            expand_all(state, value, &expanded, &inner, MAX_MACRO_DEPTH - 4);
            value = as_argument(&expanded);
        }
        if (value.count) append(&seq, value);
        else array_push(&seq, empty);
        array_free(&expanded);
    }

    CppPpExpandTokens result = {0};
    for (size_t i = 0; i < seq.len; i++) {
        const CppPpExpandToken token = seq.items[i];
        if (op_is(&token, "##") && result.len && i + 1 < seq.len) {
            CppPpExpandToken left = array_pop(&result);
            const CppPpExpandToken right = seq.items[++i];
            if (!left.lex.text.len) {
                if (right.lex.text.len) array_push(&result, right);
                continue;
            }
            if (!right.lex.text.len) {
                if (!(macro->variadic && sv_eq_cstr(left.lex.text, ","))) array_push(&result, left);
                continue;
            }
            Str pasted = str_from(left.lex.text);
            str_append(&pasted, right.lex.text);
            left.lex.text = save_spelling(state, pasted);
            left.lex.kind = pasted_kind(left.lex.text);
            array_push(&result, left);
        } else if (token.lex.text.len || token.lex.kind != CPP_LEX_OP) {
            array_push(&result, token);
        }
    }
    array_free(&seq);
    return result;
}

static size_t try_expand(CppPpExpansion *state, Argument in, size_t i, CppPpExpandTokens *out,
                         Active *active, int depth) {
    const CppLexToken site = in.tokens[i].lex;
    if (site.kind != CPP_LEX_IDENT) return 0;
    CppPpMacroView macro;
    if (!state->lookup(state->context, site.text, &state->scratch, &macro)) return 0;
    if (depth > MAX_MACRO_DEPTH || state->call_depth > MAX_MACRO_DEPTH || !state->budget) {
        state->truncated = true;
        return 0;
    }
    for (size_t j = 0; j < active->len; j++) {
        if (sv_eq(site.text, active->names[j])) return 0;
    }
    size_t consumed = 1;
    Arguments args = {0};
    if (macro.function_like) {
        const size_t count = read_args(&macro, in, i + 1, &args);
        if (!count) {
            array_free(&args);
            return 0;
        }
        consumed += count;
    }
    // Argument pre-expansion starts a fresh active stack. Count total
    // recursion independently so a macro invoked through its own arguments
    // cannot bypass the depth limit.
    state->call_depth++;
    CppPpExpandTokens body = substitute(state, &macro, &args, site);
    array_free(&args);

    // Rescanning cannot expand the same macro while it is active. Stamp
    // generated tokens with the invocation's physical source coordinates.
    const size_t mark = out->len;
    active->names[active->len++] = macro.name;
    expand_all(state, as_argument(&body), out, active, depth + 1);
    active->len--;
    state->call_depth--;
    array_free(&body);
    const CppLexPos end = in.tokens[i + consumed - 1].lex.end;
    for (size_t j = mark; j < out->len; j++) {
        CppPpExpandToken *token = &out->items[j];
        token->from_macro = true;
        token->lex.start = site.start;
        token->lex.end = end;
        token->lex.bol = false;
        token->lex.directive_line = -1;
    }
    if (mark < out->len && site.space_before) out->items[mark].lex.space_before = true;
    return consumed;
}

CppPpExpansion cpp_pp_expansion_init(CppPpMacroLookup lookup, void *context) {
    CppPpExpansion state = {.budget = MAX_EXPANDED_TOKENS, .lookup = lookup, .context = context};
    arena_init(&state.scratch);
    return state;
}

void cpp_pp_expand_all(CppPpExpansion *state, const CppPpExpandTokens *in, CppPpExpandTokens *out) {
    Active active = {0};
    expand_all(state, as_argument(in), out, &active, 0);
}

size_t cpp_pp_try_expand(CppPpExpansion *state, const CppPpExpandTokens *in, size_t start, CppPpExpandTokens *out) {
    Active active = {0};
    if (start >= in->len) return 0;
    return try_expand(state, as_argument(in), start, out, &active, 0);
}

void cpp_pp_expansion_clear(CppPpExpansion *state) { arena_free(&state->scratch); }
