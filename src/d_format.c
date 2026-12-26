// mep's D formatter: see d_format.h. A port of dfmt 0.15.2 (dfmt/formatter.d,
// indentation.d, wrapping.d, tokens.d; Boost Software License 1.0, Copyright
// Brian Schott and the dfmt contributors) at its default settings: Allman
// braces, four-space indents, a soft limit of 80 columns and a hard one of
// 120. The tokens come from a port of libdparse's lexer (d_format_lex.c);
// the AST facts dfmt's visitor collects come from tree-sitter-d's tree
// (d_format_ast.c). The function names below are dfmt's.
//
// Safety: a file that does not lex, or has a syntax error, is refused; so
// is a result whose tokens differ from the input's (a re-lex proof-read).
#include "d_format.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "d_format_ast.h"
#include "d_format_lex.h"

enum { INVALID_TOKEN_LENGTH = -1, INDENT_STACK_SIZE = 256 };

typedef struct Details {
    bool wrap, temp, mini, break_every_item, prefer_long_breaking;
} Details;

typedef struct Config {
    int soft_max, max_line, indent_size;
} Config;

typedef struct IndentStack {
    const Config *config;
    size_t index;
    DTok arr[INDENT_STACK_SIZE];
    Details details[INDENT_STACK_SIZE];
    bool overflow;
} IndentStack;

typedef struct F {
    const char *src;
    const DToken *tokens;
    size_t n;
    short *depths;
    DAstInfo *ast;
    Config config;
    const char *eol;
    Str out;

    int indent_level;
    size_t index;
    uint32_t current_line_length;
    DSizeList linebreak_hints;
    IndentStack indents;
    bool just_added_extra_newline;
    int paren_depth, s_brace_depth, ni_brace_depth;
    bool space_after_parens, in_asm, this_space, inline_else;
    int paren_depth_on_line;
    bool failed;
    size_t steps;
} F;

// ---------------------------------------------------------------------------
// Tokens (dfmt/tokens.d)

static StrView tok_text(const F *f, size_t i) { return sv_make(f->src + f->tokens[i].index, f->tokens[i].len); }

// libdparse gives operators and keywords no text (dfmt prints str(type)).
static bool text_is_null(DTok t) { return t >= DT_COMMA && t <= DT_U_VERSION; }

static int token_length_of(const F *f, size_t i) {
    const DToken *t = &f->tokens[i];
    switch (t->type) {
    case DT_DOUBLE_LITERAL: case DT_FLOAT_LITERAL: case DT_IDOUBLE_LITERAL: case DT_IFLOAT_LITERAL:
    case DT_INT_LITERAL: case DT_LONG_LITERAL: case DT_REAL_LITERAL: case DT_IREAL_LITERAL:
    case DT_UINT_LITERAL: case DT_ULONG_LITERAL: case DT_CHARACTER_LITERAL:
        return (int)t->len;
    case DT_IDENTIFIER: case DT_STRING_LITERAL: case DT_WSTRING_LITERAL: case DT_DSTRING_LITERAL: {
        const char *p = memchr(f->src + t->index, '\n', t->len);
        return p ? (int)(p - (f->src + t->index)) : (int)t->len;
    }
    // Spaced operators: their length plus one.
    case DT_COMMA: case DT_DOTDOT: case DT_ELLIPSIS: case DT_SLASH: case DT_SLASH_EQ: case DT_NOT: case DT_NOT_LT:
    case DT_NOT_LE: case DT_NOT_LG: case DT_NOT_LGE: case DT_NOT_EQ: case DT_NOT_GT: case DT_NOT_GE: case DT_PERCENT:
    case DT_PERCENT_EQ: case DT_AMP: case DT_AMPAMP: case DT_AMP_EQ: case DT_STAR: case DT_STAR_EQ: case DT_PLUS:
    case DT_PLUS_EQ: case DT_MINUS: case DT_MINUS_EQ: case DT_COLON: case DT_SEMI: case DT_LT: case DT_SHL:
    case DT_SHL_EQ: case DT_LE: case DT_LG: case DT_LGE: case DT_ASSIGN: case DT_EQEQ: case DT_ARROW: case DT_GT:
    case DT_GE: case DT_SHR: case DT_SHR_EQ: case DT_USHR: case DT_USHR_EQ: case DT_QUESTION: case DT_AT:
    case DT_CARET: case DT_CARET_EQ: case DT_POW: case DT_POW_EQ: case DT_PIPE: case DT_PIPE_EQ: case DT_PIPEPIPE:
    case DT_TILDE: case DT_TILDE_EQ:
        return (int)strlen(d_tok_str(t->type)) + 1;
    case DT_DOLLAR: case DT_PLUSPLUS: case DT_MINUSMINUS: case DT_DOT: case DT_LBRACKET: case DT_RBRACKET:
    case DT_LPAREN: case DT_RPAREN: case DT_LBRACE: case DT_RBRACE:
        return (int)strlen(d_tok_str(t->type));
    // Keywords in dfmt's identifierTokens list (not __FILE_FULL_PATH__).
    case DT_U_FILE_FULL_PATH:
        return INVALID_TOKEN_LENGTH;
    default:
        if (t->type >= DT_ABSTRACT && t->type <= DT_U_VERSION) return (int)strlen(d_tok_str(t->type));
        return INVALID_TOKEN_LENGTH;
    }
}

static bool is_break_token(DTok t) {
    switch (t) {
    case DT_PIPEPIPE: case DT_AMPAMP: case DT_LPAREN: case DT_LBRACKET: case DT_COMMA: case DT_COLON: case DT_SEMI:
    case DT_POW: case DT_CARET_EQ: case DT_CARET: case DT_TILDE_EQ: case DT_SHL_EQ: case DT_SHL: case DT_LE:
    case DT_LGE: case DT_LG: case DT_LT: case DT_EQEQ: case DT_ARROW: case DT_ASSIGN: case DT_GE: case DT_SHR_EQ:
    case DT_USHR_EQ: case DT_USHR: case DT_SHR: case DT_GT: case DT_PIPE_EQ: case DT_PIPE: case DT_MINUS_EQ:
    case DT_NOT_LE: case DT_NOT_LGE: case DT_NOT_LG: case DT_NOT_LT: case DT_NOT_EQ: case DT_NOT_GE: case DT_NOT_GT:
    case DT_QUESTION: case DT_SLASH_EQ: case DT_SLASH: case DT_DOTDOT: case DT_STAR_EQ: case DT_STAR: case DT_AMP_EQ:
    case DT_PERCENT_EQ: case DT_PERCENT: case DT_PLUS_EQ: case DT_DOT: case DT_TILDE: case DT_PLUS: case DT_MINUS:
        return true;
    default:
        return false;
    }
}

static int break_cost(DTok p, DTok c) {
    switch (c) {
    case DT_PIPEPIPE: case DT_AMPAMP: case DT_COMMA: case DT_QUESTION:
        return 0;
    case DT_LPAREN:
        return 60;
    case DT_LBRACKET:
        return 300;
    case DT_SEMI: case DT_POW: case DT_CARET_EQ: case DT_CARET: case DT_TILDE_EQ: case DT_SHL_EQ: case DT_SHL:
    case DT_LE: case DT_LGE: case DT_LG: case DT_LT: case DT_EQEQ: case DT_ARROW: case DT_ASSIGN: case DT_GE:
    case DT_SHR_EQ: case DT_USHR_EQ: case DT_USHR: case DT_SHR: case DT_GT: case DT_PIPE_EQ: case DT_PIPE:
    case DT_MINUS_EQ: case DT_NOT_LE: case DT_NOT_LGE: case DT_NOT_LG: case DT_NOT_LT: case DT_NOT_EQ: case DT_NOT_GE:
    case DT_NOT_GT: case DT_SLASH_EQ: case DT_SLASH: case DT_DOTDOT: case DT_STAR_EQ: case DT_STAR: case DT_AMP_EQ:
    case DT_PERCENT_EQ: case DT_PERCENT: case DT_PLUS: case DT_MINUS: case DT_TILDE: case DT_PLUS_EQ:
        return 200;
    case DT_COLON:
        return p == DT_IDENTIFIER ? 0 : 300;
    case DT_DOT:
        return p == DT_RPAREN ? 0 : 300;
    default:
        return 1000;
    }
}

// ---------------------------------------------------------------------------
// Line breaking (dfmt/wrapping.d)

typedef struct State {
    uint32_t breaks;
    int cost;
    bool solved;
} State;

enum { ALGORITHMIC_COMPLEXITY_SUCKS = 32 };

static int bsf32(uint32_t v) {
    int i = 0;
    while (!(v & 1u)) {
        v >>= 1;
        ++i;
    }
    return i;
}

static int sum_lengths(const F *f, size_t from, size_t to) {
    int sum = 0;
    for (size_t k = from; k < to; ++k) sum += token_length_of(f, k);
    return sum;
}

// State's constructor: the cost of breaking before the tokens in `breaks`
// (bits relative to `base`), over tokens [base, base + count).
static State make_state(const F *f, uint32_t breaks, size_t base, size_t count, int current_line_length,
                        int indent_level) {
    const int remaining_chars_multiplier = 25, newline_penalty = 480;
    State s = {.breaks = breaks, .cost = 0, .solved = true};
    const Config *c = &f->config;
    if (breaks == 0) {
        const int l = current_line_length + sum_lengths(f, base, base + count);
        if (l > c->soft_max) {
            const int long_penalty = (l - c->soft_max) * remaining_chars_multiplier;
            s.cost += long_penalty;
            s.solved = long_penalty < newline_penalty;
        }
        return s;
    }
    for (size_t i = 0; i < 32; ++i) {
        if (((1u << i) & breaks) == 0) continue;
        const DTok prev = i > 0 ? f->tokens[base + i - 1].type : DT_NONE;
        const DTok cur = f->tokens[base + i].type;
        const int depth = f->depths[base + i];
        const int p = depth < 0 ? -depth : depth;
        const int bc = break_cost(prev, cur) * (p == 0 ? 1 : p * 2);
        s.cost += bc + newline_penalty;
    }
    int ll = current_line_length;
    size_t i = 0;
    for (int iter = 0; iter < 32; ++iter) {
        const uint32_t k = breaks >> (i & 31u);  // x86 masks the shift count
        const bool b = k == 0;
        const size_t bits = b ? ALGORITHMIC_COMPLEXITY_SUCKS : (size_t)bsf32(k);
        size_t j = i + bits + 1;
        if (j > count) j = count;
        ll += i < j ? sum_lengths(f, base + i, base + j) : 0;
        if (ll > c->soft_max) {
            const int long_penalty = (ll - c->soft_max) * remaining_chars_multiplier;
            s.cost += long_penalty;
        }
        if (ll > c->max_line) {
            s.solved = false;
            break;
        }
        i = j;
        if (indent_level < 0)
            ll = (-indent_level + 1) * c->indent_size;
        else
            ll = (indent_level + (i == 0 ? 0 : 1)) * c->indent_size;
        if (b) break;
    }
    return s;
}

// State.opCmp < 0: the order of dfmt's RedBlackTree!State.
static bool state_less(const State *a, const State *b) {
    if (a->cost < b->cost) return true;
    if (a->cost == b->cost && a->breaks != 0 && b->breaks != 0 && bsf32(a->breaks) > bsf32(b->breaks)) return true;
    return false;
}

typedef ARRAY(State) StateSet;

// RedBlackTree.insert: dropped when an equivalent state is already there.
static void set_insert(StateSet *set, State s) {
    size_t lo = 0, hi = set->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (state_less(&set->items[mid], &s))
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < set->len && !state_less(&s, &set->items[lo])) return;  // equivalent
    array_insert(set, lo, s);
}

static void gen_ret_val(DSizeList *out, uint32_t breaks, size_t index) {
    array_clear(out);
    for (uint32_t i = 0; i < 32; ++i)
        if ((1u << i) & breaks) array_push(out, index + i);
}

static void choose_line_break_tokens(F *f, DSizeList *out, size_t index, size_t count, int current_line_length,
                                     int indent_level) {
    const size_t end = count < ALGORITHMIC_COMPLEXITY_SUCKS ? count : ALGORITHMIC_COMPLEXITY_SUCKS;
    StateSet open = {0};
    set_insert(&open, make_state(f, 0, index, end, current_line_length, indent_level));
    State lowest = {0};
    lowest.solved = false;
    int tries = 0;
    while (open.len && tries < 1000) {
        tries++;
        const State current = open.items[0];
        array_remove(&open, 0);
        if (current.solved) {
            gen_ret_val(out, current.breaks, index);
            array_free(&open);
            return;
        }
        if (state_less(&current, &lowest)) lowest = current;
        for (size_t i = 0; i < end; ++i) {
            if (!is_break_token(f->tokens[index + i].type) || ((1u << i) & current.breaks) != 0) continue;
            const uint32_t breaks = current.breaks | (1u << i);
            set_insert(&open, make_state(f, breaks, index, end, current_line_length, indent_level));
        }
    }
    for (size_t i = 0; i < open.len; ++i) {
        if (open.items[i].solved) {
            gen_ret_val(out, open.items[i].breaks, index);
            array_free(&open);
            return;
        }
    }
    if (open.len && state_less(&open.items[0], &lowest))
        gen_ret_val(out, open.items[0].breaks, index);
    else
        gen_ret_val(out, lowest.breaks, index);
    array_free(&open);
}

// ---------------------------------------------------------------------------
// The indent stack (dfmt/indentation.d)

static bool is_wrap_indent(DTok t) {
    return t != DT_LBRACE && t != DT_CASE && t != DT_AT && t != DT_RBRACKET && t != DT_LPAREN && t != DT_RPAREN &&
           d_tok_is_operator(t);
}

static bool is_temp_indent(DTok t) { return t != DT_RPAREN && t != DT_LBRACE && t != DT_CASE && t != DT_AT; }

static int indent_size(const IndentStack *s, size_t k) {
    if (s->index == 0 || k == 0) return 0;
    const size_t j = k == SIZE_MAX ? s->index : k;
    int size = 0, paren_count = 0;
    for (size_t i = 0; i < j; ++i) {
        const int pc = (s->arr[i] == DT_NOT || s->arr[i] == DT_LPAREN || s->arr[i] == DT_RPAREN) ? paren_count + 1
                                                                                                 : paren_count;
        if ((s->details[i].wrap || s->arr[i] == DT_LPAREN) && paren_count > 1) {
            paren_count = pc;
            continue;
        }
        if (i + 1 < s->index) {
            const bool non_wrap_temp =
                !s->details[i].wrap && s->details[i].temp && s->arr[i] != DT_RPAREN && s->arr[i] != DT_NOT;
            if (non_wrap_temp && s->arr[i + 1] == DT_RBRACKET) {
                paren_count = pc;
                continue;
            }
            if (s->arr[i] == DT_STATIC &&
                (s->arr[i + 1] == DT_IF || s->arr[i + 1] == DT_ELSE || s->arr[i + 1] == DT_FOREACH ||
                 s->arr[i + 1] == DT_FOREACH_REVERSE) &&
                (i + 2 >= s->index || s->arr[i + 2] != DT_LBRACE)) {
                paren_count = pc;
                continue;
            }
            if (non_wrap_temp &&
                (s->arr[i + 1] == DT_SWITCH || s->arr[i + 1] == DT_LBRACE || s->arr[i + 1] == DT_RPAREN)) {
                paren_count = pc;
                continue;
            }
        } else if (paren_count == 0 && s->arr[i] == DT_LPAREN) {
            size++;
        }
        if (s->arr[i] == DT_NOT) size++;
        paren_count = pc;
        size++;
    }
    return size;
}

static int is_indent_level(const IndentStack *s) { return indent_size(s, SIZE_MAX); }

static int is_indent_to_most_recent(const IndentStack *s, DTok item) {
    if (s->index == 0) return -1;
    size_t i = s->index - 1;
    for (;;) {
        if (s->arr[i] == item) return indent_size(s, i);
        if (i > 0)
            i--;
        else
            return -1;
    }
}

static int is_wrap_indents(const IndentStack *s) {
    int count = 0;
    for (size_t i = s->index; i > 0; i--) {
        if (!s->details[i - 1].wrap && s->arr[i - 1] != DT_RBRACKET) break;
        count++;
    }
    return count;
}

static void is_push_details(IndentStack *s, DTok item, Details d) {
    if (s->index >= INDENT_STACK_SIZE) {
        s->overflow = true;
        return;
    }
    s->arr[s->index] = item;
    s->details[s->index] = d;
    s->index++;
}

static void is_push(IndentStack *s, DTok item) {
    Details d = {.wrap = is_wrap_indent(item), .temp = is_temp_indent(item)};
    is_push_details(s, item, d);
}

static void is_pop(IndentStack *s) {
    if (s->index) s->index--;
}

static void is_pop_wrap(IndentStack *s) {
    while (s->index > 0 && s->details[s->index - 1].wrap) s->index--;
}

static void is_pop_temp(IndentStack *s) {
    while (s->index > 0 && s->details[s->index - 1].temp) s->index--;
}

static bool is_top_are2(const IndentStack *s, DTok a, DTok b) {
    return s->index >= 2 && s->arr[s->index - 2] == a && s->arr[s->index - 1] == b;
}

static bool is_top_is(const IndentStack *s, DTok t) { return s->index > 0 && s->arr[s->index - 1] == t; }
static bool is_top_is_temp(const IndentStack *s) { return s->index > 0 && s->details[s->index - 1].temp; }
static bool is_top_is_wrap(const IndentStack *s) { return s->index > 0 && s->details[s->index - 1].wrap; }

static bool is_top_is_one_of(const IndentStack *s, const DTok *types, size_t count) {
    if (s->index == 0) return false;
    const DTok top = s->arr[s->index - 1];
    for (size_t i = 0; i < count; ++i)
        if (types[i] == top) return true;
    return false;
}
#define TOP_IS_ONE_OF(s, ...) \
    is_top_is_one_of((s), (const DTok[]){__VA_ARGS__}, sizeof((const DTok[]){__VA_ARGS__}) / sizeof(DTok))

static DTok is_top(const IndentStack *s) { return s->arr[s->index - 1]; }
static Details is_top_details(const IndentStack *s) { return s->details[s->index - 1]; }

// ---------------------------------------------------------------------------
// The token formatter (dfmt/formatter.d)

static bool has_current(const F *f) { return f->index < f->n; }
static const DToken *current(const F *f) { return &f->tokens[f->index]; }
static bool current_is(const F *f, DTok t) { return has_current(f) && f->tokens[f->index].type == t; }

static bool peek_impl(const F *f, DTok t, long n, bool ignore_comments) {
    size_t i = f->index + (size_t)n;
    if (ignore_comments)
        while (n != 0 && i < f->n && f->tokens[i].type == DT_COMMENT) i = n > 0 ? i + 1 : i - 1;
    return i < f->n && f->tokens[i].type == t;
}

static bool peek_back_is(const F *f, DTok t, bool ignore) { return peek_impl(f, t, -1, ignore); }
static bool peek_back2_is(const F *f, DTok t, bool ignore) { return peek_impl(f, t, -2, ignore); }
static bool peek_is(const F *f, DTok t) { return peek_impl(f, t, 1, true); }
static bool peek_is_ci(const F *f, DTok t, bool ignore) { return peek_impl(f, t, 1, ignore); }
static bool peek2_is(const F *f, DTok t) { return peek_impl(f, t, 2, true); }

static bool peek_back_is_one_of(const F *f, bool ignore_comments, const DTok *types, size_t count) {
    if (f->index == 0) return false;
    size_t i = f->index - 1;
    if (ignore_comments)
        while (f->tokens[i].type == DT_COMMENT) {
            if (i == 0) return false;
            i--;
        }
    const DTok t = f->tokens[i].type;
    for (size_t k = 0; k < count; ++k)
        if (types[k] == t) return true;
    return false;
}
#define PEEK_BACK_IS_ONE_OF(f, ignore, ...) \
    peek_back_is_one_of((f), (ignore), (const DTok[]){__VA_ARGS__}, sizeof((const DTok[]){__VA_ARGS__}) / sizeof(DTok))

static bool peek_back_is_keyword(const F *f) {
    if (f->index == 0) return false;
    size_t i = f->index - 1;
    while (f->tokens[i].type == DT_COMMENT) {
        if (i == 0) return false;
        i--;
    }
    return d_tok_is_keyword(f->tokens[i].type);
}

static bool peek_back_is_operator(const F *f) {
    return f->index != 0 && d_tok_is_operator(f->tokens[f->index - 1].type);
}

static bool peek_is_operator(const F *f) {
    return f->index + 1 < f->n && d_tok_is_operator(f->tokens[f->index + 1].type);
}

static bool peek_is_keyword(const F *f) {
    return f->index + 1 < f->n && d_tok_is_keyword(f->tokens[f->index + 1].type);
}

static bool peek_is_basic_type(const F *f) {
    return f->index + 1 < f->n && d_tok_is_basic_type(f->tokens[f->index + 1].type);
}

static bool is_literal_or_ident(DTok t, bool with_bools) {
    switch (t) {
    case DT_DOUBLE_LITERAL: case DT_FLOAT_LITERAL: case DT_IDOUBLE_LITERAL: case DT_IFLOAT_LITERAL:
    case DT_INT_LITERAL: case DT_LONG_LITERAL: case DT_REAL_LITERAL: case DT_IREAL_LITERAL: case DT_UINT_LITERAL:
    case DT_ULONG_LITERAL: case DT_CHARACTER_LITERAL: case DT_IDENTIFIER: case DT_STRING_LITERAL:
    case DT_WSTRING_LITERAL: case DT_DSTRING_LITERAL:
        return true;
    case DT_TRUE: case DT_FALSE:
        return with_bools;
    default:
        return false;
    }
}

static bool peek_back_is_literal_or_ident(const F *f) {
    return f->index != 0 && is_literal_or_ident(f->tokens[f->index - 1].type, true);
}

static bool peek_is_literal_or_ident(const F *f) {
    return f->index + 1 < f->n && is_literal_or_ident(f->tokens[f->index + 1].type, false);
}

static bool text_eq(const F *f, size_t i, const char *s) { return sv_eq_cstr(tok_text(f, i), s); }

static bool peek_is_body(const F *f) {
    return f->index + 1 < f->n && f->tokens[f->index + 1].type == DT_IDENTIFIER && text_eq(f, f->index + 1, "body");
}

static bool current_text_is_body(const F *f) {
    return current(f)->type == DT_IDENTIFIER && text_eq(f, f->index, "body");
}

static bool peek_back_is_function_declaration_ending(const F *f) {
    return PEEK_BACK_IS_ONE_OF(f, false, DT_RPAREN, DT_CONST, DT_IMMUTABLE, DT_INOUT, DT_SHARED, DT_AT, DT_PURE,
                               DT_NOTHROW, DT_RETURN, DT_SCOPE);
}

static bool peek_back_is_slash_slash(const F *f) {
    if (f->index == 0 || f->tokens[f->index - 1].type != DT_COMMENT) return false;
    const StrView t = tok_text(f, f->index - 1);
    return t.len >= 2 && t.ptr[0] == '/' && t.ptr[1] == '/';
}

static size_t count_newlines(StrView s) {
    size_t c = 0;
    for (size_t i = 0; i < s.len; ++i)
        if (s.ptr[i] == '\n') c++;
    return c;
}

static size_t token_end_line(const F *f, size_t i) {
    const DToken *t = &f->tokens[i];
    switch (t->type) {
    case DT_COMMENT: case DT_STRING_LITERAL: case DT_WSTRING_LITERAL: case DT_DSTRING_LITERAL:
        return t->line + count_newlines(tok_text(f, i));
    default:
        return t->line;
    }
}

static bool is_block_header_token(DTok t) {
    return t == DT_FOR || t == DT_FOREACH || t == DT_FOREACH_REVERSE || t == DT_WHILE || t == DT_IF || t == DT_IN ||
           t == DT_OUT || t == DT_DO || t == DT_CATCH || t == DT_WITH || t == DT_SYNCHRONIZED || t == DT_SCOPE ||
           t == DT_DEBUG;
}

static bool is_block_header(const F *f, long i) {
    const size_t at = f->index + (size_t)i;
    if (at >= f->n) return false;
    const DTok t = f->tokens[at].type;
    bool is_expression_contract = false;
    if (at + 3 < f->n) {
        is_expression_contract =
            (t == DT_IN && peek_impl(f, DT_LPAREN, i + 1, true)) ||
            (t == DT_OUT && (peek_impl(f, DT_LPAREN, i + 1, true) &&
                             (peek_impl(f, DT_SEMI, i + 2, true) ||
                              (peek_impl(f, DT_IDENTIFIER, i + 2, true) && peek_impl(f, DT_SEMI, i + 3, true)))));
    }
    return is_block_header_token(t) && !is_expression_contract;
}

static bool is_separation_token(DTok t) {
    return t == DT_COMMA || t == DT_SEMI || t == DT_COLON || t == DT_LPAREN || t == DT_RPAREN || t == DT_LBRACKET ||
           t == DT_RBRACKET || t == DT_LBRACE || t == DT_RBRACE;
}

static size_t expression_end_index(const F *f, size_t i, bool match_comma) {
    if (i >= f->n) return i;
    const bool braces = f->tokens[i].type == DT_LBRACE;
    const bool brackets = f->tokens[i].type == DT_LBRACKET;
    const short d = f->depths[i];
    for (;;) {
        if (i >= f->n) break;
        if (f->depths[i] < d) break;
        if (!braces && !brackets && match_comma && f->depths[i] == d && f->tokens[i].type == DT_COMMA) break;
        if (!braces && !brackets && (f->tokens[i].type == DT_SEMI || f->tokens[i].type == DT_LBRACE)) break;
        i++;
    }
    return i;
}

static bool is_multiline_at(const F *f, size_t i, bool match_comma) {
    const size_t e = expression_end_index(f, i, match_comma);
    const int l = (int)(f->current_line_length + (uint32_t)sum_lengths(f, i, e));
    if (l > f->config.soft_max) return true;
    for (size_t k = i; k < e; ++k)
        if (f->tokens[k].type == DT_COMMENT || is_block_header_token(f->tokens[k].type)) return true;
    return false;
}

static int next_token_length(const F *f) {
    const size_t i = f->index + 1;
    if (i >= f->n) return INVALID_TOKEN_LENGTH;
    return token_length_of(f, i);
}

static uint32_t between_paren_length(const F *f, size_t start) {
    uint32_t length = 0;
    size_t i = start + 1;
    int depth = 1;
    while (i < f->n && depth > 0) {
        if (f->tokens[i].type == DT_LPAREN)
            depth++;
        else if (f->tokens[i].type == DT_RPAREN)
            depth--;
        length += (uint32_t)token_length_of(f, i);
        i++;
    }
    return length;
}

static bool on_next_line(const F *f) {
    (void)f;
    return false;  // dfmt_keep_line_breaks is off by default
}

// --- Output ---------------------------------------------------------------

static void write_str(F *f, const char *s, size_t len) {
    f->current_line_length += (uint32_t)len;
    str_append_n(&f->out, s, len);
}

static void write(F *f, const char *s) { write_str(f, s, strlen(s)); }

static void simple_newline(F *f) { str_append_cstr(&f->out, f->eol); }

// std.string.lineSplitter's line terminators.
static size_t line_break_at(StrView s, size_t i) {
    const unsigned char c = (unsigned char)s.ptr[i];
    if (c == '\r') return i + 1 < s.len && s.ptr[i + 1] == '\n' ? 2 : 1;
    if (c == '\n' || c == '\v' || c == '\f') return 1;
    if (c == 0xc2 && i + 1 < s.len && (unsigned char)s.ptr[i + 1] == 0x85) return 2;
    if (c == 0xe2 && i + 2 < s.len && (unsigned char)s.ptr[i + 1] == 0x80 &&
        ((unsigned char)s.ptr[i + 2] == 0xa8 || (unsigned char)s.ptr[i + 2] == 0xa9))
        return 3;
    return 0;
}

static void put_line_split(F *f, StrView text) {
    size_t start = 0;
    bool first = true;
    for (size_t i = 0; i < text.len;) {
        const size_t b = line_break_at(text, i);
        if (!b) {
            ++i;
            continue;
        }
        if (!first) str_append_cstr(&f->out, f->eol);
        str_append_n(&f->out, text.ptr + start, i - start);
        first = false;
        i += b;
        start = i;
    }
    if (start < text.len) {
        if (!first) str_append_cstr(&f->out, f->eol);
        str_append_n(&f->out, text.ptr + start, text.len - start);
    }
}

static bool ident_byte(unsigned char c) { return c == '_' || c >= 0x80 || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z'); }

// Where dfmt glues two tokens into one (`@safe return` -> `@safereturn`,
// `- -x` -> `--x`), a space keeps them apart: dfmt's output would not
// survive the proof-read, so this never changes a file dfmt formats right.
static void keep_apart(F *f, const DToken *t) {
    if (f->out.len == 0) return;
    const unsigned char last = (unsigned char)f->out.ptr[f->out.len - 1];
    const unsigned char first = (unsigned char)f->src[t->index];
    bool glue = ident_byte(last) && ident_byte(first);
    if (!glue && last == first && t->len >= 1 && strchr("+-&|<>=", first) != NULL) glue = true;
    if (!glue && last == '/' && (first == '/' || first == '*' || first == '+')) glue = true;
    if (glue) write(f, " ");
}

static void write_token(F *f) {
    const DToken *t = current(f);
    keep_apart(f, t);
    if (text_is_null(t->type)) {
        write(f, d_tok_str(t->type));
    } else {
        const StrView text = tok_text(f, f->index);
        put_line_split(f, text);
        if (d_tok_is_string_literal(t->type)) {
            size_t last = SIZE_MAX;
            for (size_t i = text.len; i > 0; --i)
                if (text.ptr[i - 1] == '\n') {
                    last = i - 1;
                    break;
                }
            if (last == SIZE_MAX)
                f->current_line_length += (uint32_t)text.len;
            else
                f->current_line_length = (uint32_t)(text.len - 1 - last);
        } else {
            f->current_line_length += (uint32_t)text.len;
        }
    }
    f->index++;
}

static void indent(F *f) {
    for (int i = 0; i < f->indent_level; ++i)
        for (int j = 0; j < f->config.indent_size; ++j) {
            str_push(&f->out, ' ');
            f->current_line_length++;
        }
}

static void push_wrap_indent_details(F *f, DTok type, Details d) {
    if (f->paren_depth == 0) {
        if (is_wrap_indents(&f->indents) == 0) is_push_details(&f->indents, type, d);
    } else if (is_wrap_indents(&f->indents) < 1) {
        is_push_details(&f->indents, type, d);
    }
}

static void push_wrap_indent(F *f, DTok type) {
    const DTok t = type == DT_NONE ? f->tokens[f->index].type : type;
    Details d = {.wrap = is_wrap_indent(t), .temp = is_temp_indent(t)};
    push_wrap_indent_details(f, t, d);
}

static bool in_struct_initializer(const F *f, size_t at) {
    const DBraceIndentList *l = &f->ast->struct_info;
    for (size_t i = 0; i < l->len; ++i)
        if (l->items[i].start < at && at < l->items[i].end) return true;
    return false;
}

static void newline(F *f);

static void regen_line_break_hints(F *f, size_t i) {
    // The end: the expression's, the next UFCS break, or a newline inside a string literal.
    size_t ufcs_break = SIZE_MAX;
    {
        const DSizeList *u = &f->ast->ufcs_hint;
        const size_t at = f->tokens[i].index;
        size_t lo = 0, hi = u->len;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (u->items[mid] <= at)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < u->len) {
            const size_t target = u->items[lo];
            for (size_t k = i; k < f->n; ++k)
                if (f->tokens[k].index == target) {
                    ufcs_break = k;
                    break;
                }
            // countUntil returning -1 plus i: wraps to i - 1.
            if (ufcs_break == SIZE_MAX) ufcs_break = i - 1;
        }
    }
    size_t multiline_string = SIZE_MAX;
    for (size_t k = i; k < f->n; ++k) {
        if (text_is_null(f->tokens[k].type)) continue;
        if (memchr(f->src + f->tokens[k].index, '\n', f->tokens[k].len)) {
            multiline_string = k + 1;
            break;
        }
    }
    size_t j = expression_end_index(f, i, false);
    if (ufcs_break < j) j = ufcs_break;
    if (multiline_string < j) j = multiline_string;
    const int in_lvl = (is_top_is_wrap(&f->indents) || is_top_is(&f->indents, DT_RBRACKET)) ? -f->indent_level
                                                                                            : f->indent_level;
    const size_t count = j > i ? j - i : 0;
    choose_line_break_tokens(f, &f->linebreak_hints, i, count, (int)f->current_line_length, in_lvl);
}

static void regen_line_break_hints_if_necessary(F *f, size_t i) {
    if (f->linebreak_hints.len == 0 || array_last(&f->linebreak_hints) <= i - 1) regen_line_break_hints(f, i);
}

static bool hints_have(const F *f, size_t i) {
    for (size_t k = 0; k < f->linebreak_hints.len; ++k)
        if (f->linebreak_hints.items[k] == i) return true;
    return false;
}

static void newline(F *f) {
    if (current_is(f, DT_COMMENT) && f->index > 0 && current(f)->line == token_end_line(f, f->index - 1)) return;
    const bool hc = has_current(f);
    if (f->ni_brace_depth > 0 && !peek_back_is_slash_slash(f) && hc && f->tokens[f->index].type == DT_RBRACE &&
        d_size_list_has(&f->ast->fun_lit_end, f->tokens[f->index].index))
        return;
    simple_newline(f);
    if (!f->just_added_extra_newline && f->index > 0 && hc &&
        f->tokens[f->index].line - token_end_line(f, f->index - 1) > 1 &&
        f->tokens[f->index].line > token_end_line(f, f->index - 1))
        simple_newline(f);
    f->just_added_extra_newline = false;
    f->current_line_length = 0;
    IndentStack *ind = &f->indents;
    if (hc) {
        if (current_is(f, DT_ELSE)) {
            const int i = is_indent_to_most_recent(ind, DT_IF);
            const int v = is_indent_to_most_recent(ind, DT_VERSION);
            const int most_recent = i > v ? i : v;
            if (most_recent != -1) f->indent_level = most_recent;
        } else if (current_is(f, DT_IDENTIFIER) && peek_is(f, DT_COLON)) {
            if (peek_back_is(f, DT_RBRACE, true) || peek_back_is(f, DT_SEMI, true)) is_pop_temp(ind);
            const int l = is_indent_to_most_recent(ind, DT_SWITCH);
            if (l != -1) {
                f->indent_level = l;  // dfmt_align_switch_statements
            } else if (in_struct_initializer(f, current(f)->index)) {
                const int l2 = is_indent_to_most_recent(ind, DT_LBRACE);
                f->indent_level = l2 + 1;
            } else if ((!is_block_header(f, 2) || peek2_is(f, DT_IF)) && !is_top_is(ind, DT_RBRACKET)) {
                const int l2 = is_indent_to_most_recent(ind, DT_LBRACE);
                f->indent_level = l2 != -1 ? l2 : is_indent_level(ind) - 1;
            } else {
                f->indent_level = is_indent_level(ind);
            }
        } else if (current_is(f, DT_CASE) || current_is(f, DT_DEFAULT)) {
            if (peek_back_is(f, DT_RBRACE, true) || peek_back_is(f, DT_SEMI, true) ||
                peek_back_is(f, DT_COLON, true)) {
                is_pop_temp(ind);
                if (is_top_is(ind, DT_CASE)) is_pop(ind);
            }
            const int l = is_indent_to_most_recent(ind, DT_SWITCH);
            if (l != -1) f->indent_level = l;
        } else if (current_is(f, DT_RPAREN)) {
            if (is_top_is(ind, DT_LPAREN)) is_pop(ind);
            f->indent_level = is_indent_level(ind);
        } else if (current_is(f, DT_LBRACE)) {
            is_pop_wrap(ind);
            if ((peek_back_is_slash_slash(f) && peek_back2_is(f, DT_SEMI, false)) || is_top_is(ind, DT_RBRACKET)) {
                is_pop_temp(ind);
                f->indent_level = is_indent_level(ind);
            }
        } else if (current_is(f, DT_RBRACE)) {
            is_pop_temp(ind);
            while (TOP_IS_ONE_OF(ind, DT_CASE, DT_AT, DT_STATIC)) is_pop(ind);
            if (is_top_is(ind, DT_LBRACE)) {
                f->indent_level = is_indent_to_most_recent(ind, DT_LBRACE);
                is_pop(ind);
            }
            if (TOP_IS_ONE_OF(ind, DT_TRY, DT_CATCH)) {
                is_pop(ind);
            } else {
                while (f->s_brace_depth == 0 && is_top_is_temp(ind) &&
                       (!TOP_IS_ONE_OF(ind, DT_ELSE, DT_IF, DT_STATIC, DT_VERSION) || !peek_is(f, DT_ELSE)))
                    is_pop(ind);
            }
        } else if (current_is(f, DT_RBRACKET)) {
            is_pop_wrap(ind);
            if (is_top_is(ind, DT_RBRACKET)) is_pop(ind);
            // The indentation of `if`/`foreach` under temporary indents, kept for a later `else`.
            IndentStack saved = {.config = ind->config};
            while (is_top_is_temp(ind)) {
                is_push_details(&saved, is_top(ind), is_top_details(ind));
                is_pop(ind);
            }
            f->indent_level = is_indent_level(ind);
            while (saved.index > 0) {
                is_push_details(ind, is_top(&saved), is_top_details(&saved));
                is_pop(&saved);
            }
        } else if (d_size_list_has(&f->ast->attribute_lines, current(f)->line)) {
            const int l = is_indent_to_most_recent(ind, DT_LBRACE);  // dfmt_outdent_attributes
            if (l != -1) f->indent_level = l;
        } else if (current_is(f, DT_CATCH) || current_is(f, DT_FINALLY)) {
            f->indent_level = is_indent_level(ind);
        } else {
            if (is_top_is_temp(ind) &&
                (PEEK_BACK_IS_ONE_OF(f, true, DT_RBRACE, DT_SEMI) && !is_top_is(ind, DT_SEMI)))
                is_pop_temp(ind);
            f->indent_level = is_indent_level(ind);
        }
        indent(f);
    }
    f->paren_depth_on_line = 0;
}

static void write_space(F *f) {
    if (on_next_line(f))
        newline(f);
    else
        write(f, " ");
}

static void format_step(F *f);

static void write_parens(F *f, bool space_after) {
    const int depth = f->paren_depth;
    const int starting_ni = f->ni_brace_depth;
    const int starting_s = f->s_brace_depth;
    f->paren_depth = 0;
    do {
        f->space_after_parens = space_after;
        if (current_is(f, DT_SEMI) && f->ni_brace_depth <= starting_ni && f->s_brace_depth <= starting_s) {
            if (f->current_line_length >= (uint32_t)f->config.soft_max) {
                push_wrap_indent(f, DT_NONE);
                write_token(f);
                newline(f);
            } else {
                write_token(f);
                if (!current_is(f, DT_RPAREN) && !current_is(f, DT_SEMI)) write(f, " ");
            }
        } else {
            format_step(f);
        }
    } while (has_current(f) && f->paren_depth > 0 && !f->failed);
    if (is_top_is(&f->indents, DT_NOT)) is_pop(&f->indents);
    f->paren_depth = depth;
    f->space_after_parens = space_after;
}

static bool current_is_indented_template_constraint(const F *f) {
    return has_current(f) && d_size_list_has(&f->ast->constraint, current(f)->index) &&
           f->current_line_length >= (uint32_t)f->config.soft_max;
}

static void format_constraint(F *f) {
    // conditional_newline_indent
    const uint32_t l = f->current_line_length + between_paren_length(f, f->index + 1);
    if (l > (uint32_t)f->config.soft_max) {
        push_wrap_indent(f, DT_NOT);
        newline(f);
    } else if (peek_back_is(f, DT_RPAREN, false) || peek_back_is(f, DT_IDENTIFIER, false)) {
        write(f, " ");
    }
    write_token(f);  // if
    write(f, " ");
    write_parens(f, false);
}

static StrView comment_text(const F *f, size_t i) {
    StrView t = tok_text(f, i);
    if (t.len >= 2 && t.ptr[0] == '/' && t.ptr[1] == '/')
        t = sv_tail(t, 2);
    else if (t.len > 3)
        t = sv_sub(t, 2, t.len - 4);
    else
        t = sv_tail(t, t.len < 2 ? t.len : 2);
    return sv_trim(t);
}

static void skip_formatting(F *f) {
    const size_t off = f->index;
    size_t on = f->index;
    for (size_t i = off + 1; i < f->n; ++i) {
        on = i;
        if (f->tokens[i].type != DT_COMMENT) continue;
        if (sv_eq_cstr(comment_text(f, i), "dfmt on")) break;
    }
    if (on == off) {
        f->failed = true;  // dfmt loops forever on a final `dfmt off`
        return;
    }
    write_str(f, f->src + f->tokens[off].index, f->tokens[on].index - f->tokens[off].index);
    f->index = on;
}

static void format_comment(F *f) {
    if (sv_eq_cstr(comment_text(f, f->index), "dfmt off")) {
        skip_formatting(f);
        return;
    }
    const StrView text = tok_text(f, f->index);
    const bool slash_slash = text.len >= 2 && text.ptr[0] == '/' && text.ptr[1] == '/';
    const size_t prev_end_line = f->index == 0 ? SIZE_MAX : token_end_line(f, f->index - 1);
    const size_t cur_line = f->tokens[f->index].line;
    if (f->index > 0) {
        const DTok t = f->tokens[f->index - 1].type;
        const bool can_add_newline = cur_line - prev_end_line < 1 || cur_line < prev_end_line;
        // (currTokenLine - prevTokenEndLine < 1 in size_t: only when equal... or wrapped)
        const bool can_add = (size_t)(cur_line - prev_end_line) < 1;
        (void)can_add_newline;
        if (peek_back_is_operator(f) && !is_separation_token(t))
            push_wrap_indent(f, t);
        else if (peek_back_is(f, DT_COMMA, false) && prev_end_line == cur_line &&
                 is_indent_to_most_recent(&f->indents, DT_ENUM) == -1)
            push_wrap_indent(f, DT_COMMA);
        if (peek_back_is_operator(f) &&
            !PEEK_BACK_IS_ONE_OF(f, false, DT_COMMENT, DT_LBRACE, DT_RBRACE, DT_COLON, DT_SEMI, DT_COMMA,
                                 DT_LBRACKET, DT_LPAREN) &&
            !can_add && prev_end_line < cur_line)
            write(f, " ");
        else if (prev_end_line == cur_line || (t == DT_RPAREN && peek_is(f, DT_LBRACE)))
            write(f, " ");
        else if (PEEK_BACK_IS_ONE_OF(f, false, DT_ELSE, DT_IDENTIFIER))
            write(f, " ");
        else if (can_add || (peek_is(f, DT_LBRACE) && t == DT_RBRACE))
            newline(f);
        if (peek_is(f, DT_LPAREN) && (peek_back_is(f, DT_RPAREN, false) || peek_back2_is(f, DT_NOT, false)))
            push_wrap_indent(f, DT_LPAREN);
        if (peek_is(f, DT_DOT) && !is_top_is(&f->indents, DT_DOT)) is_push(&f->indents, DT_DOT);
    }
    write_token(f);
    const bool j = f->just_added_extra_newline;
    if (slash_slash) {
        newline(f);
        f->just_added_extra_newline = j;
    } else if (has_current(f)) {
        if (prev_end_line == f->tokens[f->index].line) {
            if (current_is(f, DT_RBRACE)) {
                if (is_top_is(&f->indents, DT_LBRACE)) is_pop(&f->indents);
                write(f, " ");
            } else if (!current_is(f, DT_LBRACE)) {
                write(f, " ");
            }
        } else if (!current_is(f, DT_LBRACE) && !current_is(f, DT_IN) && !current_is(f, DT_OUT)) {
            if (current_is(f, DT_RPAREN) && is_top_is(&f->indents, DT_COMMA))
                is_pop(&f->indents);
            else if (peek_back2_is(f, DT_COMMA, false) && !is_top_is(&f->indents, DT_COMMA) &&
                     is_indent_to_most_recent(&f->indents, DT_ENUM) == -1)
                push_wrap_indent(f, DT_COMMA);
            newline(f);
        }
    } else {
        newline(f);
    }
}

static void format_module_or_import(F *f) {
    const DTok t = current(f)->type;
    write_token(f);
    if (current_is(f, DT_LPAREN)) {
        write_parens(f, false);
        return;
    }
    write(f, " ");
    while (has_current(f) && !f->failed) {
        if (current_is(f, DT_SEMI)) {
            is_pop_wrap(&f->indents);
            f->indent_level = is_indent_level(&f->indents);
            write_token(f);
            if (f->index >= f->n) {
                newline(f);
                break;
            }
            if (current_is(f, DT_COMMENT) && current(f)->line == f->tokens[f->index - 1].line) {
                break;
            } else if (current_is(f, DT_LBRACE)) {
                break;  // Allman
            } else if (t == DT_IMPORT && !current_is(f, DT_IMPORT) && !current_is(f, DT_RBRACE) &&
                       !((current_is(f, DT_PUBLIC) || current_is(f, DT_PRIVATE) || current_is(f, DT_STATIC)) &&
                         peek_is(f, DT_IMPORT)) &&
                       !TOP_IS_ONE_OF(&f->indents, DT_IF, DT_DEBUG, DT_VERSION)) {
                simple_newline(f);
                f->current_line_length = 0;
                f->just_added_extra_newline = true;
                newline(f);
            } else {
                newline(f);
            }
            break;
        } else if (current_is(f, DT_COLON)) {
            write(f, " ");  // dfmt_selective_import_space
            write_token(f);
            if (!current_is(f, DT_COMMENT)) write(f, " ");
            push_wrap_indent(f, DT_COMMA);
        } else if (current_is(f, DT_COMMENT)) {
            if (f->tokens[f->index - 1].line != current(f)->line) {
                if (!peek_back_is(f, DT_COMMENT, false)) newline(f);
            }
            format_step(f);
        } else {
            format_step(f);
        }
    }
}

static void revert_paren_indentation(F *f) {
    const size_t line = current(f)->line;
    for (size_t k = f->index; k < f->n && f->tokens[k].line == line; ++k)
        if (f->tokens[k].type == DT_RBRACKET) return;
    for (int i = 0; i < f->paren_depth_on_line; ++i) is_pop(&f->indents);
    f->paren_depth_on_line = 0;
}

static void format_left_paren_or_bracket(F *f) {
    const DTok p = current(f)->type;
    regen_line_break_hints_if_necessary(f, f->index);
    write_token(f);
    if (p == DT_LPAREN) {
        ++f->paren_depth_on_line;
        if (f->index < 2) return;
        if (is_block_header_token(f->tokens[f->index - 2].type))
            is_push(&f->indents, DT_RPAREN);
        else
            is_push(&f->indents, p);
        f->space_after_parens = true;
        f->paren_depth++;
    }
    if (f->index < 1) return;
    const bool array_initializer_start =
        p == DT_LBRACKET && d_size_list_has(&f->ast->array_start, f->tokens[f->index - 1].index);
    if (array_initializer_start && is_multiline_at(f, f->index - 1, false)) {
        revert_paren_indentation(f);
        Details d = {.wrap = false, .temp = false};
        d.break_every_item = d_size_list_has(&f->ast->assoc_array_start, f->tokens[f->index - 1].index);
        d.prefer_long_breaking = true;
        is_push_details(&f->indents, DT_RBRACKET, d);
        newline(f);
        const size_t j = expression_end_index(f, f->index, false);
        choose_line_break_tokens(f, &f->linebreak_hints, f->index, j > f->index ? j - f->index : 0,
                                 (int)f->current_line_length, f->indent_level);
    } else if (array_initializer_start) {
        Details d = {.wrap = false, .temp = false};
        d.break_every_item = d_size_list_has(&f->ast->assoc_array_start, f->tokens[f->index - 1].index);
        if (!d.break_every_item && current_is(f, DT_LBRACKET)) d.break_every_item = true;
        d.mini = true;
        is_push_details(&f->indents, DT_RBRACKET, d);
    } else if (p == DT_LBRACKET) {
        Details d = {.wrap = false, .temp = true, .mini = true};
        is_push_details(&f->indents, DT_RBRACKET, d);
    } else if (!current_is(f, DT_RPAREN) && !current_is(f, DT_RBRACKET) &&
               (hints_have(f, f->index - 1) ||
                (f->linebreak_hints.len == 0 && f->current_line_length > (uint32_t)f->config.max_line))) {
        newline(f);
    } else if (on_next_line(f)) {
        newline(f);
    }
}

static void format_right_paren(F *f) {
    f->paren_depth_on_line = f->paren_depth_on_line - 1 > 0 ? f->paren_depth_on_line - 1 : 0;
    f->paren_depth--;
    is_pop_wrap(&f->indents);
    while (TOP_IS_ONE_OF(&f->indents, DT_NOT, DT_RPAREN)) is_pop(&f->indents);
    if (is_top_is(&f->indents, DT_LPAREN)) is_pop(&f->indents);
    if (is_top_is(&f->indents, DT_DOT)) is_pop(&f->indents);
    if (on_next_line(f)) newline(f);
    if (f->paren_depth == 0 &&
        (peek_is(f, DT_IS) || peek_is(f, DT_IN) || peek_is(f, DT_OUT) || peek_is(f, DT_DO) || peek_is_body(f))) {
        write_token(f);
    } else if (peek_is_literal_or_ident(f) || peek_is_basic_type(f)) {
        write_token(f);
        if (f->space_after_parens || f->paren_depth > 0) write_space(f);
    } else if ((peek_is_keyword(f) || peek_is(f, DT_AT)) && f->space_after_parens && !peek_is(f, DT_IN) &&
               !peek_is(f, DT_IS) && !peek_is(f, DT_IF)) {
        write_token(f);
        write_space(f);
    } else {
        write_token(f);
    }
}

static void format_right_bracket(F *f) {
    is_pop_wrap(&f->indents);
    if (is_top_is(&f->indents, DT_RBRACKET)) {
        if (!is_top_details(&f->indents).mini && !is_top_details(&f->indents).temp)
            newline(f);
        else
            is_pop(&f->indents);
    }
    write_token(f);
    if (current_is(f, DT_IDENTIFIER)) write(f, " ");
}

static void format_at(F *f) {
    const size_t at_index = f->tokens[f->index].index;
    write_token(f);
    if (current_is(f, DT_IDENTIFIER)) write_token(f);
    if (current_is(f, DT_LPAREN)) {
        write_parens(f, false);
        if (!has_current(f)) return;
        if (f->tokens[f->index].type == DT_LBRACE) return;
        if (has_current(f) && f->tokens[f->index - 1].line < f->tokens[f->index].line &&
            d_size_list_has(&f->ast->at_attribute_start, at_index))
            newline(f);
        else
            write(f, " ");
    } else if (has_current(f) &&
               (current_is(f, DT_AT) || d_tok_is_basic_type(f->tokens[f->index].type) ||
                current_is(f, DT_INVARIANT) || current_is(f, DT_EXTERN) || current_is(f, DT_IDENTIFIER)) &&
               !current_is_indented_template_constraint(f)) {
        write_space(f);
    }
}

static void format_colon(F *f) {
    const size_t at = current(f)->index;
    const bool is_case = d_size_list_has(&f->ast->case_end, at);
    const bool is_attribute = d_size_list_has(&f->ast->attribute_lines, current(f)->line);
    const bool is_struct_initializer = in_struct_initializer(f, at);
    const bool is_ternary = d_size_list_has(&f->ast->ternary_colon, at);
    const bool is_named_arg = d_size_list_has(&f->ast->named_arg_colon, at);
    if (is_case || is_attribute) {
        write_token(f);
        if (!current_is(f, DT_LBRACE)) newline(f);  // align_switch_statements, outdent_attributes
    } else if (is_top_is(&f->indents, DT_RBRACKET) && !is_ternary) {
        write(f, ": ");
        ++f->index;
    } else if (is_named_arg) {
        write(f, ": ");
        ++f->index;
    } else if (peek_back_is(f, DT_IDENTIFIER, false) &&
               (peek_back2_is(f, DT_LBRACE, true) || peek_back2_is(f, DT_RBRACE, true) ||
                peek_back2_is(f, DT_SEMI, true) || peek_back2_is(f, DT_COLON, true) ||
                peek_back2_is(f, DT_COMMA, true)) &&
               (!is_block_header(f, 1) || peek_is(f, DT_IF))) {
        write_token(f);
        if (is_struct_initializer)
            write(f, " ");
        else if (!current_is(f, DT_LBRACE))
            newline(f);
    } else {
        regen_line_break_hints_if_necessary(f, f->index);
        if (peek_is(f, DT_DOTDOT)) {
            write_token(f);
        } else if (is_block_header(f, 1) && !peek_is(f, DT_IF)) {
            write_token(f);
            write(f, " ");  // dfmt_compact_labeled_statements
        } else if (hints_have(f, f->index)) {
            push_wrap_indent(f, DT_NONE);
            newline(f);
            write_token(f);
            write(f, " ");
        } else {
            write(f, " : ");
            f->index++;
        }
    }
}

static void format_semicolon(F *f) {
    if (f->inline_else && !peek_is(f, DT_ELSE)) f->inline_else = false;
    if ((f->paren_depth > 0 && f->s_brace_depth == 0) || (f->s_brace_depth > 0 && f->ni_brace_depth > 0)) {
        if (f->current_line_length > (uint32_t)f->config.soft_max) {
            write_token(f);
            push_wrap_indent(f, DT_SEMI);
            newline(f);
        } else {
            if (!(peek_is(f, DT_SEMI) || peek_is(f, DT_RPAREN) || peek_is(f, DT_RBRACE)))
                write(f, "; ");
            else
                write(f, ";");
            f->index++;
        }
    } else {
        write_token(f);
        is_pop_wrap(&f->indents);
        array_clear(&f->linebreak_hints);
        while (TOP_IS_ONE_OF(&f->indents, DT_ENUM, DT_TRY, DT_CATCH, DT_FINALLY, DT_DEBUG)) is_pop(&f->indents);
        if (is_top_are2(&f->indents, DT_STATIC, DT_ELSE)) {
            is_pop(&f->indents);
            is_pop(&f->indents);
        }
        f->indent_level = is_indent_level(&f->indents);
        if (!current_is(f, DT_LBRACE)) newline(f);  // Allman
    }
}

static DBraceIndentInfo *indent_info_starting(F *f, size_t start) {
    for (size_t i = 0; i < f->ast->indent_info.len; ++i)
        if (f->ast->indent_info.items[i].start == start) return &f->ast->indent_info.items[i];
    return NULL;
}

static DBraceIndentInfo *indent_info_ending(F *f, size_t end) {
    for (size_t i = 0; i < f->ast->indent_info.len; ++i)
        if (f->ast->indent_info.items[i].end == end) return &f->ast->indent_info.items[i];
    return NULL;
}

static void format_left_brace(F *f) {
    const size_t t_index = f->tokens[f->index].index;
    if (d_size_list_has(&f->ast->struct_init_start, t_index)) {
        f->s_brace_depth++;
        const bool multiline = is_multiline_at(f, f->index, false);
        write_token(f);
        if (multiline) {
            DBraceIndentInfo *info = indent_info_starting(f, t_index);
            if (!info) {
                f->failed = true;
                return;
            }
            info->flags |= D_BRACE_TEMP_INDENT;
            info->begin_indent_level = is_indent_level(&f->indents);
            is_push(&f->indents, DT_LBRACE);
            newline(f);
        } else {
            f->ni_brace_depth++;
        }
    } else if (d_size_list_has(&f->ast->fun_lit_start, t_index)) {
        is_pop_wrap(&f->indents);
        f->s_brace_depth++;
        if (PEEK_BACK_IS_ONE_OF(f, true, DT_RPAREN, DT_IDENTIFIER)) write(f, " ");
        const bool multiline = is_multiline_at(f, f->index, false);
        write_token(f);
        if (multiline) {
            is_push(&f->indents, DT_LBRACE);
            newline(f);
        } else {
            f->ni_brace_depth++;
            if (!current_is(f, DT_RBRACE)) write(f, " ");
        }
    } else {
        if (peek_back_is_slash_slash(f)) {
            if (peek_back2_is(f, DT_SEMI, false)) {
                is_pop_temp(&f->indents);
                f->indent_level = is_indent_level(&f->indents) - 1;
            }
            write_token(f);
        } else {
            if (is_top_is_temp(&f->indents) && is_indent_to_most_recent(&f->indents, DT_STATIC) == -1)
                f->indent_level = is_indent_level(&f->indents) - 1;
            else
                f->indent_level = is_indent_level(&f->indents);
            newline(f);  // Allman
            write_token(f);
        }
        is_push(&f->indents, DT_LBRACE);
        if (!current_is(f, DT_LBRACE)) newline(f);
        array_clear(&f->linebreak_hints);
    }
}

static void format_right_brace(F *f) {
    const size_t at = f->tokens[f->index].index;
    if (d_size_list_has(&f->ast->struct_init_end, at)) {
        if (f->s_brace_depth > 0) f->s_brace_depth--;
        if (f->ni_brace_depth > 0) f->ni_brace_depth--;
        DBraceIndentInfo *info = indent_info_ending(f, at);
        if (info && (info->flags & D_BRACE_TEMP_INDENT)) {
            for (int i = info->begin_indent_level; i < is_indent_level(&f->indents); ++i) is_pop(&f->indents);
            f->indent_level = info->begin_indent_level;
            simple_newline(f);
            indent(f);
        }
        write_token(f);
    } else if (d_size_list_has(&f->ast->fun_lit_end, at)) {
        if (f->ni_brace_depth > 0) {
            if (!peek_back_is_slash_slash(f) && !peek_back_is(f, DT_LBRACE, false)) write(f, " ");
            f->ni_brace_depth--;
        }
        if (f->s_brace_depth > 0) f->s_brace_depth--;
        write_token(f);
    } else {
        // Silly hack to format enums better.
        if ((peek_back_is_literal_or_ident(f) || PEEK_BACK_IS_ONE_OF(f, true, DT_RPAREN, DT_COMMA)) &&
            !peek_back_is_slash_slash(f))
            newline(f);
        write(f, "}");
        if (f->index + 1 < f->n && d_size_list_has(&f->ast->double_newline, at) && !peek_is(f, DT_RBRACE) &&
            !peek_is(f, DT_ELSE) && !peek_is(f, DT_SEMI) && !peek_is_ci(f, DT_COMMENT, false)) {
            simple_newline(f);
            f->current_line_length = 0;
            f->just_added_extra_newline = true;
        }
        if (!peek_is(f, DT_COMMA) && !peek_is(f, DT_RPAREN) && !peek_is(f, DT_SEMI) && !peek_is(f, DT_LBRACE)) {
            f->index++;
            if (is_top_is(&f->indents, DT_STATIC)) is_pop(&f->indents);
            newline(f);
        } else {
            f->index++;
        }
    }
}

static void format_switch(F *f) {
    while (is_top_is(&f->indents, DT_WITH)) is_pop(&f->indents);
    is_push(&f->indents, DT_SWITCH);
    write_token(f);
    write(f, " ");  // dfmt_space_after_keywords
}

static void format_block_header(F *f) {
    IndentStack *ind = &f->indents;
    if (is_top_is(ind, DT_NOT)) is_pop(ind);
    const bool a = !current_is(f, DT_VERSION) && !current_is(f, DT_DEBUG);
    const bool b = a || d_size_list_has(&f->ast->conditional_with_else, current(f)->index);
    const bool c = b || d_size_list_has(&f->ast->conditional_statement, current(f)->index);
    const bool should_push_indent =
        (c || peek_back_is(f, DT_ELSE, false)) && !(current_is(f, DT_IF) && is_top_is_wrap(ind));
    if (current_is(f, DT_OUT) && !peek_back_is(f, DT_RBRACE, false)) newline(f);
    if (should_push_indent) {
        if (peek_back_is(f, DT_STATIC, false)) {
            if (is_top_is(ind, DT_ELSE)) is_pop(ind);
            if (!is_top_is(ind, DT_STATIC)) is_push(ind, DT_STATIC);
        }
        is_push(ind, current(f)->type);
    }
    write_token(f);
    if (current_is(f, DT_LPAREN)) {
        write(f, " ");
        write_parens(f, false);
    }
    if (has_current(f)) {
        if (current_is(f, DT_SWITCH) || (current_is(f, DT_FINAL) && peek_is(f, DT_SWITCH))) {
            write(f, " ");
        } else if (current_is(f, DT_COMMENT)) {
            format_step(f);
        } else if (!should_push_indent) {
            if (!current_is(f, DT_LBRACE) && !current_is(f, DT_SEMI)) write(f, " ");
        } else if (has_current(f) && !current_is(f, DT_LBRACE) && !current_is(f, DT_SEMI) && !current_is(f, DT_IN) &&
                   !current_is(f, DT_OUT) && !current_is(f, DT_DO) && !current_text_is_body(f)) {
            newline(f);
        } else if (current_is(f, DT_LBRACE) && is_top_are2(ind, DT_STATIC, DT_IF)) {
            is_pop(ind);
            is_pop(ind);
            is_push(ind, DT_IF);
            format_left_brace(f);
        } else if (current_is(f, DT_LBRACE) && is_top_are2(ind, DT_STATIC, DT_FOREACH)) {
            is_pop(ind);
            is_pop(ind);
            is_push(ind, DT_FOREACH);
            format_left_brace(f);
        } else if (current_is(f, DT_LBRACE) && is_top_are2(ind, DT_STATIC, DT_FOREACH_REVERSE)) {
            is_pop(ind);
            is_pop(ind);
            is_push(ind, DT_FOREACH_REVERSE);
            format_left_brace(f);
        }
    }
}

static void format_else(F *f) {
    IndentStack *ind = &f->indents;
    write_token(f);
    if (f->inline_else || current_is(f, DT_IF) || current_is(f, DT_VERSION) ||
        (current_is(f, DT_STATIC) && peek_is(f, DT_IF))) {
        if (is_top_is(ind, DT_IF) || is_top_is(ind, DT_VERSION)) is_pop(ind);
        f->inline_else = false;
        write(f, " ");
    } else if (current_is(f, DT_COLON)) {
        write_token(f);
        newline(f);
    } else if (!current_is(f, DT_LBRACE) && !current_is(f, DT_COMMENT)) {
        while (TOP_IS_ONE_OF(ind, DT_FOREACH, DT_FOR, DT_WHILE)) is_pop(ind);
        if (TOP_IS_ONE_OF(ind, DT_IF, DT_VERSION)) is_pop(ind);
        is_push(ind, DT_ELSE);
        newline(f);
    } else if (current_is(f, DT_LBRACE) && is_top_are2(ind, DT_STATIC, DT_IF)) {
        is_pop(ind);
        is_pop(ind);
        is_push(ind, DT_ELSE);
    }
}

static void format_keyword(F *f) {
    switch (current(f)->type) {
    case DT_DEFAULT:
        write_token(f);
        break;
    case DT_CAST:
        write_token(f);
        if (has_current(f) && current_is(f, DT_LPAREN)) write_parens(f, true);  // dfmt_space_after_cast
        break;
    case DT_OUT:
        if (!peek_back_is_slash_slash(f)) {
            if (!peek_back_is(f, DT_RBRACE, false) && d_size_list_has(&f->ast->contract, current(f)->index))
                newline(f);
            else if (peek_back_is_keyword(f))
                write(f, " ");
        }
        write_token(f);
        if (has_current(f) && !current_is(f, DT_LBRACE) && !current_is(f, DT_COMMENT)) write(f, " ");
        break;
    case DT_TRY:
    case DT_FINALLY:
        is_push(&f->indents, current(f)->type);
        write_token(f);
        if (has_current(f) && !current_is(f, DT_LBRACE)) newline(f);
        break;
    case DT_DO:
        if (!peek_back_is(f, DT_RBRACE, false)) newline(f);
        write_token(f);
        break;
    case DT_IN: {
        const bool is_contract = d_size_list_has(&f->ast->contract, current(f)->index);
        if (!peek_back_is_slash_slash(f)) {
            if (is_contract) {
                is_pop_temp(&f->indents);
                newline(f);
            } else if (!PEEK_BACK_IS_ONE_OF(f, false, DT_LPAREN, DT_COMMA, DT_NOT)) {
                write(f, " ");
            }
        }
        write_token(f);
        if (!has_current(f)) return;
        const bool is_function_lit = d_size_list_has(&f->ast->fun_lit_start, current(f)->index);
        if (is_function_lit)
            newline(f);  // Allman
        else if (!is_contract || current_is(f, DT_LPAREN))
            write(f, " ");
        break;
    }
    case DT_IS:
        if (!PEEK_BACK_IS_ONE_OF(f, false, DT_NOT, DT_LPAREN, DT_COMMA, DT_RBRACE, DT_ASSIGN, DT_AMPAMP,
                                 DT_PIPEPIPE) &&
            !peek_back_is_keyword(f))
            write(f, " ");
        write_token(f);
        if (has_current(f) && !current_is(f, DT_LPAREN) && !current_is(f, DT_LBRACE) && !current_is(f, DT_COMMENT))
            write(f, " ");
        break;
    case DT_CASE:
        write_token(f);
        if (has_current(f) && !current_is(f, DT_SEMI)) write(f, " ");
        break;
    case DT_ENUM:
        if (peek_is(f, DT_RPAREN) || peek_is(f, DT_EQEQ)) {
            write_token(f);
        } else {
            if (peek_back_is(f, DT_IDENTIFIER, false)) write(f, " ");
            is_push(&f->indents, DT_ENUM);
            write_token(f);
            if (has_current(f) && !current_is(f, DT_COLON) && !current_is(f, DT_LBRACE)) write(f, " ");
        }
        break;
    case DT_INVARIANT:
        write_token(f);
        if (has_current(f) && current_is(f, DT_LPAREN)) write(f, " ");
        break;
    default:
        if (current(f)->type == DT_STATIC && d_size_list_has(&f->ast->static_ctor_dtor, current(f)->index))
            f->this_space = true;
        if (current(f)->type == DT_SHARED && d_size_list_has(&f->ast->shared_static_ctor_dtor, current(f)->index))
            f->this_space = true;
        if (current(f)->type == DT_IDENTIFIER && current_text_is_body(f)) {
            if (!peek_back_is(f, DT_RBRACE, false)) newline(f);
            write_token(f);
            break;
        }
        if (peek_back_is(f, DT_IDENTIFIER, false)) write_space(f);
        if (f->index + 1 < f->n) {
            if (!peek_is(f, DT_AT) && (peek_is_operator(f) || peek_is(f, DT_OUT) || peek_is(f, DT_IN))) {
                write_token(f);
            } else {
                write_token(f);
                if (!current_is_indented_template_constraint(f)) write_space(f);
            }
        } else {
            write_token(f);
        }
        break;
    }
}

static void format_comma(F *f);

static void format_operator(F *f) {
    const size_t at = current(f)->index;
    const DTok type = current(f)->type;
    switch (type) {
    case DT_STAR:
        if (d_size_list_has(&f->ast->space_after, at)) {
            write_token(f);
            if (!current_is(f, DT_STAR) && !current_is(f, DT_RPAREN) && !current_is(f, DT_LBRACKET) &&
                !current_is(f, DT_COMMA) && !current_is(f, DT_SEMI))
                write(f, " ");
            return;
        }
        if (d_size_list_has(&f->ast->unary, at)) {
            write_token(f);
            return;
        }
        regen_line_break_hints_if_necessary(f, f->index);
        goto binary;
    case DT_TILDE:
        if (peek_is(f, DT_THIS) && peek2_is(f, DT_LPAREN)) {
            if (!(f->index == 0 || peek_back_is(f, DT_LBRACE, true) || peek_back_is(f, DT_RBRACE, true) ||
                  peek_back_is(f, DT_SEMI, true)))
                write(f, " ");
            write_token(f);
            return;
        }
        D_FALLTHROUGH;
    case DT_AMP:
    case DT_PLUS:
    case DT_MINUS:
        if (d_size_list_has(&f->ast->unary, at)) {
            write_token(f);
            return;
        }
        regen_line_break_hints_if_necessary(f, f->index);
        goto binary;
    case DT_LBRACKET:
    case DT_LPAREN:
        format_left_paren_or_bracket(f);
        return;
    case DT_RPAREN:
        format_right_paren(f);
        return;
    case DT_AT:
        format_at(f);
        return;
    case DT_NOT:
        if (((peek_is(f, DT_IS) || peek_is(f, DT_IN)) && !peek_back_is_operator(f)) ||
            peek_back_is(f, DT_RPAREN, false))
            write(f, " ");
        write_token(f);
        return;
    case DT_ELLIPSIS:
    case DT_PLUSPLUS:
    case DT_MINUSMINUS:
    case DT_DOLLAR:
        write_token(f);
        return;
    case DT_COLON:
        format_colon(f);
        return;
    case DT_RBRACKET:
        format_right_bracket(f);
        return;
    case DT_SEMI:
        format_semicolon(f);
        return;
    case DT_LBRACE:
        format_left_brace(f);
        return;
    case DT_RBRACE:
        format_right_brace(f);
        return;
    case DT_DOT: {
        regen_line_break_hints_if_necessary(f, f->index);
        const bool ufcs_wrap = d_size_list_has(&f->ast->ufcs_hint, at);
        if (ufcs_wrap || hints_have(f, f->index) || on_next_line(f) ||
            (f->linebreak_hints.len == 0 &&
             f->current_line_length + (uint32_t)next_token_length(f) > (uint32_t)f->config.max_line)) {
            if (!is_top_is(&f->indents, DT_DOT)) is_push(&f->indents, DT_DOT);
            if (!peek_back_is(f, DT_COMMENT, false)) newline(f);
            if (ufcs_wrap || on_next_line(f)) regen_line_break_hints(f, f->index);
        }
        write_token(f);
        return;
    }
    case DT_COMMA:
        format_comma(f);
        return;
    case DT_AMPAMP:
    case DT_PIPEPIPE:
    case DT_PIPE:
        regen_line_break_hints_if_necessary(f, f->index);
        goto binary;
    case DT_ASSIGN: case DT_GE: case DT_SHR_EQ: case DT_USHR_EQ: case DT_PIPE_EQ: case DT_MINUS_EQ: case DT_SLASH_EQ:
    case DT_STAR_EQ: case DT_AMP_EQ: case DT_PERCENT_EQ: case DT_PLUS_EQ: case DT_POW: case DT_CARET_EQ: case DT_CARET:
    case DT_TILDE_EQ: case DT_SHL_EQ: case DT_SHL: case DT_LE: case DT_LGE: case DT_LG: case DT_LT: case DT_EQEQ:
    case DT_ARROW: case DT_USHR: case DT_SHR: case DT_GT: case DT_NOT_LE: case DT_NOT_LGE: case DT_NOT_LG:
    case DT_NOT_LT: case DT_NOT_EQ: case DT_NOT_GE: case DT_NOT_GT: case DT_QUESTION: case DT_SLASH: case DT_DOTDOT:
    case DT_PERCENT:
        goto binary;
    default:
        write_token(f);
        return;
    }
binary : {
    const bool is_wrap_token = hints_have(f, f->index);
    if (is_wrap_token) {
        if (!is_top_is(&f->indents, DT_ENUM)) push_wrap_indent(f, DT_NONE);
        newline(f);
        write_token(f);
    } else {
        write(f, " ");
        write_token(f);
    }
    if (!current_is(f, DT_COMMENT)) write(f, " ");
}
}

static void format_comma(F *f) {
    regen_line_break_hints_if_necessary(f, f->index);
    IndentStack *ind = &f->indents;
    if (is_indent_to_most_recent(ind, DT_ENUM) != -1 && !peek_is(f, DT_RBRACE) && is_top_is(ind, DT_LBRACE) &&
        f->paren_depth == 0) {
        write_token(f);
        newline(f);
    } else if (is_top_is(ind, DT_RBRACKET) && is_top_details(ind).break_every_item && !is_top_details(ind).mini) {
        write_token(f);
        newline(f);
        regen_line_break_hints(f, f->index - 1);
    } else if (is_top_is(ind, DT_RBRACKET) && is_top_details(ind).prefer_long_breaking && !current_is(f, DT_RPAREN) &&
               !current_is(f, DT_RBRACKET) && !current_is(f, DT_RBRACE) && !current_is(f, DT_COMMENT) &&
               f->index + 1 < f->n && is_multiline_at(f, f->index + 1, true)) {
        write_token(f);
        newline(f);
        regen_line_break_hints(f, f->index - 1);
    } else if (!peek_is(f, DT_RBRACE) &&
               (hints_have(f, f->index) ||
                (f->linebreak_hints.len == 0 && f->current_line_length > (uint32_t)f->config.max_line))) {
        push_wrap_indent(f, DT_NONE);
        write_token(f);
        if (is_top_is_wrap(ind) && !is_top_is(ind, DT_COMMA)) is_pop(ind);
        newline(f);
    } else {
        write_token(f);
        if (!current_is(f, DT_RPAREN) && !current_is(f, DT_RBRACKET) && !current_is(f, DT_RBRACE) &&
            !current_is(f, DT_COMMENT))
            write(f, " ");
    }
    regen_line_break_hints_if_necessary(f, f->index - 1);
}

static void format_step(F *f) {
    if (f->failed || !has_current(f)) return;
    if (++f->steps > 50u * (f->n + 16) || f->indents.overflow) {
        f->failed = true;
        return;
    }
    const DTok type = current(f)->type;
    if (type == DT_COMMENT) {
        format_comment(f);
    } else if (d_tok_is_string_literal(type) || d_tok_is_number_literal(type) || type == DT_CHARACTER_LITERAL) {
        write_token(f);
        if (has_current(f)) {
            const DTok t = f->tokens[f->index].type;
            if (t == DT_IDENTIFIER || d_tok_is_string_literal(t) || d_tok_is_number_literal(t) ||
                t == DT_CHARACTER_LITERAL || t == DT_FUNCTION || t == DT_DELEGATE)
                write(f, " ");
        }
    } else if (type == DT_MODULE || type == DT_IMPORT) {
        format_module_or_import(f);
    } else if (type == DT_RETURN) {
        write_token(f);
        if (has_current(f) && !current_is(f, DT_SEMI) && !current_is(f, DT_RPAREN) && !current_is(f, DT_LBRACE) &&
            !current_is(f, DT_IN) && !current_is(f, DT_OUT) && !current_is(f, DT_DO) && !current_text_is_body(f))
            write(f, " ");
    } else if (type == DT_WITH) {
        if (f->indents.index == 0 || !TOP_IS_ONE_OF(&f->indents, DT_SWITCH, DT_WITH)) is_push(&f->indents, DT_WITH);
        write_token(f);
        write(f, " ");
        if (has_current(f) && current_is(f, DT_LPAREN)) write_parens(f, false);
        if (has_current(f) && !current_is(f, DT_SWITCH) && !current_is(f, DT_WITH) && !current_is(f, DT_LBRACE) &&
            !(current_is(f, DT_FINAL) && peek_is(f, DT_SWITCH)))
            newline(f);
        else if (has_current(f) && !current_is(f, DT_LBRACE))
            write(f, " ");
    } else if (type == DT_SWITCH) {
        format_switch(f);
    } else if (type == DT_EXTERN && peek_is(f, DT_LPAREN)) {
        write_token(f);
        write(f, " ");
        while (has_current(f) && !f->failed) {
            if (current_is(f, DT_LPAREN)) {
                format_left_paren_or_bracket(f);
            } else if (current_is(f, DT_RPAREN)) {
                format_right_paren(f);
                break;
            } else {
                write_token(f);
            }
        }
    } else if (((is_block_header(f, 0) || type == DT_VERSION) && peek_is(f, DT_LPAREN)) ||
               (type == DT_DEBUG && peek_is(f, DT_LBRACE))) {
        if (d_size_list_has(&f->ast->constraint, current(f)->index))
            format_constraint(f);
        else
            format_block_header(f);
    } else if ((current_text_is_body(f) || type == DT_DO) && peek_back_is_function_declaration_ending(f)) {
        format_keyword(f);
    } else if (type == DT_DO) {
        format_block_header(f);
    } else if (type == DT_ELSE) {
        format_else(f);
    } else if (type == DT_ASM) {
        format_keyword(f);
        while (has_current(f) && !current_is(f, DT_LBRACE) && !f->failed) format_step(f);
        if (has_current(f)) {
            int depth = 1;
            format_step(f);
            f->in_asm = true;
            while (has_current(f) && depth > 0 && !f->failed) {
                if (current_is(f, DT_LBRACE))
                    ++depth;
                else if (current_is(f, DT_RBRACE))
                    --depth;
                format_step(f);
            }
            f->in_asm = false;
        }
    } else if (type == DT_THIS) {
        const size_t this_index = current(f)->index;
        format_keyword(f);
        (void)this_index;  // dfmt_space_before_function_parameters is off
    } else if (d_tok_is_keyword(type)) {
        if (type == DT_DEBUG) f->inline_else = true;
        format_keyword(f);
    } else if (d_tok_is_basic_type(type)) {
        write_token(f);
        if (has_current(f) &&
            (current_is(f, DT_IDENTIFIER) || d_tok_is_keyword(current(f)->type) || f->in_asm))
            write(f, " ");
    } else if (d_tok_is_operator(type)) {
        format_operator(f);
    } else if (type == DT_IDENTIFIER) {
        write_token(f);
        if (has_current(f) &&
            (current_is(f, DT_IDENTIFIER) || d_tok_is_basic_type(current(f)->type) || current_is(f, DT_AT) ||
             d_tok_is_number_literal(f->tokens[f->index].type) ||
             (f->in_asm && peek_back2_is(f, DT_SEMI, false) && current_is(f, DT_LBRACKET))))
            write(f, " ");
    } else if (type == DT_SCRIPT_LINE || type == DT_SPECIAL_TOKEN_SEQUENCE) {
        write_token(f);
        newline(f);
    } else {
        write_token(f);
    }
}

static short *generate_depth_info(const DToken *tokens, size_t n) {
    short *depths = xcalloc(n ? n : 1, sizeof *depths);
    int depth = 0;
    for (size_t i = 0; i < n; ++i) {
        switch (tokens[i].type) {
        case DT_LBRACKET:
            depth++;
            D_FALLTHROUGH;
        case DT_LBRACE:
        case DT_LPAREN:
            depth++;
            break;
        case DT_RBRACKET:
            depth--;
            D_FALLTHROUGH;
        case DT_RBRACE:
        case DT_RPAREN:
            depth--;
            break;
        default:
            break;
        }
        depths[i] = (short)depth;
    }
    return depths;
}

static const char *eol_from_input(StrView src) {
    const char *cr = memchr(src.ptr, '\r', src.len);
    const char *lf = memchr(src.ptr, '\n', src.len);
    if (cr && (!lf || cr < lf)) return (size_t)(cr - src.ptr) + 1 < src.len && cr[1] == '\n' ? "\r\n" : "\r";
    return "\n";
}

// The proof-read: the result lexes to the same tokens, texts equal up to the
// line endings dfmt rewrites inside comments and strings.
static bool same_text_modulo_eol(StrView a, StrView b) {
    size_t i = 0, j = 0;
    while (i < a.len && j < b.len) {
        const size_t ba = line_break_at(a, i), bb = line_break_at(b, j);
        if (ba || bb) {
            if (!ba || !bb) return false;
            i += ba;
            j += bb;
            continue;
        }
        if (a.ptr[i] != b.ptr[j]) return false;
        ++i;
        ++j;
    }
    // A trailing line break dropped by lineSplitter.
    while (i < a.len) {
        const size_t ba = line_break_at(a, i);
        if (!ba) return false;
        i += ba;
    }
    return j == b.len;
}

static bool tokens_match(StrView before, const DTokenList *a, StrView after, const DTokenList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i) {
        if (a->items[i].type != b->items[i].type) return false;
        const StrView ta = sv_make(before.ptr + a->items[i].index, a->items[i].len);
        const StrView tb = sv_make(after.ptr + b->items[i].index, b->items[i].len);
        if (!sv_eq(ta, tb) && !same_text_modulo_eol(ta, tb)) return false;
    }
    return true;
}

DFormatOptions d_format_defaults(void) { return (DFormatOptions){.width = 80, .max_width = 120, .indent = 4}; }

static DFormatResult fail_result(const char *message, size_t line) {
    DFormatResult r = {.ok = false, .error_line = (int)line};
    str_set(&r.error, sv_from_cstr(message));
    return r;
}

DFormatResult d_format(StrView source, const DFormatOptions *options) {
    DFormatOptions opt = options ? *options : d_format_defaults();
    if (opt.width <= 0) opt.width = 80;
    if (opt.max_width < opt.width) opt.max_width = opt.width > 120 ? opt.width : 120;
    if (opt.indent <= 0) opt.indent = 4;
    if (source.len >= 3 && memcmp(source.ptr, "\xef\xbb\xbf", 3) == 0)
        return fail_result("a byte order mark is not supported", 0);

    DLexResult lex = d_lex(source);
    if (!lex.ok) {
        DFormatResult r = fail_result(str_cstr(&lex.error), lex.error_line);
        d_lex_free(&lex);
        return r;
    }
    DAstInfo ast = d_ast_info(source.ptr, source.len);
    if (!ast.ok) {
        d_ast_info_free(&ast);
        d_lex_free(&lex);
        return fail_result("syntax error", ast.error_line);
    }

    F f = {
        .src = source.ptr,
        .tokens = lex.tokens.items,
        .n = lex.tokens.len,
        .ast = &ast,
        .config = {.soft_max = opt.width, .max_line = opt.max_width, .indent_size = opt.indent},
        .eol = eol_from_input(source),
    };
    f.indents.config = &f.config;
    f.depths = generate_depth_info(f.tokens, f.n);
    while (has_current(&f) && !f.failed) format_step(&f);

    DFormatResult r = {.ok = !f.failed};
    if (f.failed) {
        str_set(&r.error, SV_LIT("the formatter gave up on this file"));
        str_free(&f.out);
    } else {
        // Proof-read the result.
        DLexResult again = d_lex(str_view(&f.out));
        if (!again.ok || !tokens_match(source, &lex.tokens, str_view(&f.out), &again.tokens)) {
            r.ok = false;
            str_set(&r.error, SV_LIT("formatting would change the code (refused)"));
            str_free(&f.out);
        } else {
            r.text = f.out;
        }
        d_lex_free(&again);
    }
    free(f.depths);
    array_free(&f.linebreak_hints);
    d_ast_info_free(&ast);
    d_lex_free(&lex);
    return r;
}

void d_format_free(DFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (DFormatResult){0};
}
