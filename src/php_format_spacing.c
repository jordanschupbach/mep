#include "php_format_spacing.h"
#include <string.h>

#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

static bool one_of(StrView value, const char *const *options, size_t count, bool ignore_case) {
    for (size_t i = 0; i < count; ++i) {
        const StrView option = sv_from_cstr(options[i]);
        if (ignore_case ? sv_eq_ignore_ascii_case(value, option) : sv_eq(value, option)) return true;
    }
    return false;
}

static bool is_word(const PhpToken *t) {
    return t->kind == PHP_TOK_NAME || t->kind == PHP_TOK_KEYWORD || t->kind == PHP_TOK_VARIABLE ||
           t->kind == PHP_TOK_NUMBER;
}

static bool trivia(const PhpToken *t) {
    return t->kind == PHP_TOK_COMMENT || t->kind == PHP_TOK_DOC_COMMENT || t->kind == PHP_TOK_NEWLINE;
}

static int next_significant(const PhpTokens *tokens, size_t index) {
    for (size_t i = index + 1; i < tokens->len; ++i) {
        if (!trivia(&tokens->items[i])) return (int)i;
    }
    return -1;
}

static const char *const binary_ops[] = {
        "=",  "+=", "-=", "*=", "/=", ".=", "%=", "**=", "?\?=", "|=", "&=", "^=", "<<=", ">>=", "=>", "==", "===",
        "!=", "!==", "<>", "<", ">", "<=", ">=", "<=>", "&&", "||", "??", "+", "-", "*", "/", "%", "**", ".",
        "<<", ">>", "^",
};

static bool ends_operand(const PhpTokens *tokens, const unsigned *flags, int j) {
    if (j < 0) return false;
    const PhpToken t = tokens->items[j];
    const unsigned f = flags[j];
    switch (t.kind) {
    case PHP_TOK_VARIABLE:
    case PHP_TOK_NUMBER:
    case PHP_TOK_STRING:
    case PHP_TOK_HEREDOC:
    case PHP_TOK_NAME: return true;
    case PHP_TOK_OPERATOR:
        if (sv_eq_cstr(t.text, ")")) return !(f & PHP_FMT_CAST_CLOSE);
        if (sv_eq_cstr(t.text, "]")) return true;
        if (sv_eq_cstr(t.text, "}")) return (f & PHP_FMT_TIGHT_BRACE) != 0;
        if (sv_eq_cstr(t.text, "++") || sv_eq_cstr(t.text, "--")) return (f & PHP_FMT_POSTFIX) != 0;
        return false;
    default: return false;
    }
}

// The spacing between adjacent tokens a and b on one line.
PhpFormatGap php_format_gap(const PhpToken *a, const PhpToken *b, unsigned fa, unsigned fb) {
    const bool aop = a->kind == PHP_TOK_OPERATOR, bop = b->kind == PHP_TOK_OPERATOR;
    const StrView at = a->text, bt = b->text;

    if (a->kind == PHP_TOK_OPEN_TAG || b->kind == PHP_TOK_CLOSE_TAG) return PHP_GAP_KEEP;
    if (a->kind == PHP_TOK_COMMENT || a->kind == PHP_TOK_DOC_COMMENT) return PHP_GAP_KEEP;

    // Operators that bind tightly to both sides.
    if ((aop && (sv_eq_cstr(at, "->") || sv_eq_cstr(at, "?->") || sv_eq_cstr(at, "::") || sv_eq_cstr(at, "$") || sv_eq_cstr(at, "\\"))) ||
        (bop && (sv_eq_cstr(bt, "->") || sv_eq_cstr(bt, "?->") || sv_eq_cstr(bt, "::")))) {
        return PHP_GAP_NONE;
    }
    if (bop && (sv_eq_cstr(bt, ",") || sv_eq_cstr(bt, ";"))) return PHP_GAP_NONE;
    if (aop && (sv_eq_cstr(at, "(") || sv_eq_cstr(at, "[") || sv_eq_cstr(at, "#["))) return PHP_GAP_NONE;
    if (bop && (sv_eq_cstr(bt, ")") || sv_eq_cstr(bt, "]"))) return aop && sv_eq_cstr(at, ",") ? PHP_GAP_KEEP : PHP_GAP_NONE;
    if (bop && fb & PHP_FMT_POSTFIX) return PHP_GAP_NONE;
    if (aop && (fa & PHP_FMT_UNARY)) return sv_eq_cstr(at, "&") ? PHP_GAP_KEEP : PHP_GAP_NONE;
    if (aop && sv_eq_cstr(at, "...")) return PHP_GAP_NONE;
    if (aop && (fa & PHP_FMT_NULLABLE)) return PHP_GAP_NONE;
    if (aop && (fa & PHP_FMT_DECLARE_EQ)) return PHP_GAP_NONE;
    if (bop && (fb & PHP_FMT_DECLARE_EQ)) return PHP_GAP_NONE;
    if (aop && (fa & PHP_FMT_CAST_CLOSE)) return PHP_GAP_ONE;
    if (aop && (fa & PHP_FMT_TERNARY_Q) && bop && sv_eq_cstr(bt, ":")) return PHP_GAP_KEEP;  // ?: stays as written

    // Braces.
    if (bop && sv_eq_cstr(bt, "{")) return (fb & PHP_FMT_TIGHT_BRACE) ? PHP_GAP_NONE : PHP_GAP_ONE;
    if (aop && sv_eq_cstr(at, "{")) return (fa & PHP_FMT_TIGHT_BRACE) || (bop && sv_eq_cstr(bt, "}")) ? PHP_GAP_NONE : PHP_GAP_ONE;
    if (bop && sv_eq_cstr(bt, "}")) return (fb & PHP_FMT_TIGHT_BRACE) ? PHP_GAP_NONE : PHP_GAP_ONE;

    // Commas and semicolons: a space after.
    if (aop && (sv_eq_cstr(at, ",") || sv_eq_cstr(at, ";"))) return PHP_GAP_ONE;

    // Colons: none before (return types, named arguments, case), one after; ternary both sides.
    if (bop && sv_eq_cstr(bt, ":")) return (fb & PHP_FMT_TERNARY_COLON) ? PHP_GAP_ONE : PHP_GAP_NONE;
    if (aop && sv_eq_cstr(at, ":")) return PHP_GAP_ONE;
    if (aop && (fa & PHP_FMT_TERNARY_Q)) return PHP_GAP_ONE;
    if (bop && (fb & PHP_FMT_TERNARY_Q)) return PHP_GAP_ONE;

    // Parentheses.
    if (bop && sv_eq_cstr(bt, "(")) {
        if (fb & PHP_FMT_CAST_OPEN) return aop ? PHP_GAP_KEEP : PHP_GAP_ONE;
        if (a->kind == PHP_TOK_KEYWORD) {
            static const char *const space_before[] = {
                "if", "elseif", "while", "for", "foreach", "switch", "catch", "match",
                "return", "echo", "and", "or", "xor", "instanceof", "as", "case", "yield", "throw",
            };
            static const char *const no_space_before[] = {
                "declare", "array", "list", "isset", "empty", "unset", "eval", "exit", "die",
            };
            if (one_of(at, space_before, COUNT(space_before), true)) return PHP_GAP_ONE;
            if (one_of(at, no_space_before, COUNT(no_space_before), true)) return PHP_GAP_NONE;
            return PHP_GAP_KEEP;
        }
        if (a->kind == PHP_TOK_NAME || a->kind == PHP_TOK_VARIABLE || a->kind == PHP_TOK_STRING) return PHP_GAP_NONE;
        if (aop && (sv_eq_cstr(at, ")") || sv_eq_cstr(at, "]"))) return PHP_GAP_NONE;
        if (aop && sv_eq_cstr(at, "}")) return PHP_GAP_KEEP;
    }
    if (aop && sv_eq_cstr(at, ")") && b->kind != PHP_TOK_OPERATOR) return PHP_GAP_ONE;  // ) use, ) => handled below
    // Index brackets.
    if (bop && sv_eq_cstr(bt, "[")) {
        if (a->kind == PHP_TOK_VARIABLE || a->kind == PHP_TOK_NAME || a->kind == PHP_TOK_STRING) return PHP_GAP_NONE;
        if (aop && (sv_eq_cstr(at, ")") || sv_eq_cstr(at, "]") || (sv_eq_cstr(at, "}") && (fa & PHP_FMT_TIGHT_BRACE)))) return PHP_GAP_NONE;
    }

    if (bop && sv_eq_cstr(bt, "...")) return PHP_GAP_KEEP;
    if ((aop && (sv_eq_cstr(at, "&") || sv_eq_cstr(at, "|"))) || (bop && (sv_eq_cstr(bt, "&") || sv_eq_cstr(bt, "|")))) return PHP_GAP_KEEP;
    if (aop && one_of(at, binary_ops, COUNT(binary_ops), false)) return PHP_GAP_ONE;
    if (bop && (fb & PHP_FMT_UNARY)) return PHP_GAP_KEEP;  // a prefix operator after a keyword: as written
    if (bop && one_of(bt, binary_ops, COUNT(binary_ops), false)) return PHP_GAP_ONE;
    if (aop && sv_eq_cstr(at, "?")) return PHP_GAP_ONE;
    if (bop && sv_eq_cstr(bt, "?") && !(fb & PHP_FMT_NULLABLE)) return PHP_GAP_ONE;
    if (bop && sv_eq_cstr(bt, "?")) return PHP_GAP_KEEP;
    if (is_word(a) && is_word(b)) return PHP_GAP_ONE;
    if (is_word(a) && (b->kind == PHP_TOK_STRING || b->kind == PHP_TOK_HEREDOC)) return PHP_GAP_ONE;
    if ((a->kind == PHP_TOK_STRING || a->kind == PHP_TOK_HEREDOC) && is_word(b)) return PHP_GAP_ONE;
    if (aop && sv_eq_cstr(at, ")") && b->kind == PHP_TOK_KEYWORD) return PHP_GAP_ONE;
    if (aop && sv_eq_cstr(at, "]") && is_word(b)) return PHP_GAP_ONE;
    if (aop && sv_eq_cstr(at, "}") && is_word(b)) return PHP_GAP_ONE;
    return PHP_GAP_KEEP;
}


typedef struct {
    bool declare, tight;
    int ternary;
} Frame;

static bool cast_type(const PhpToken *token) {
    static const char *const types[] = {
        "int", "integer", "bool", "boolean", "float", "double", "real", "string", "array", "object", "unset", "binary",
    };
    return (token->kind == PHP_TOK_NAME || token->kind == PHP_TOK_KEYWORD) &&
           one_of(token->text, types, COUNT(types), true);
}

static bool prevents_cast(const PhpToken *token) {
    static const char *const keywords[] = {
        "if", "elseif", "while", "for", "foreach", "switch", "match", "catch", "declare", "function",
        "fn", "use", "array", "list", "isset", "empty", "unset", "exit", "die", "eval",
    };
    return token->kind == PHP_TOK_KEYWORD && one_of(token->text, keywords, COUNT(keywords), true);
}

static void mark_cast(const PhpTokens *tokens, unsigned *flags, size_t i, int prev) {
    const int next = next_significant(tokens, i);
    if (next < 0 || !cast_type(&tokens->items[next])) return;
    const int close = next_significant(tokens, (size_t)next);
    if (close < 0 || tokens->items[close].kind != PHP_TOK_OPERATOR || !sv_eq_cstr(tokens->items[close].text, ")") ||
        ends_operand(tokens, flags, prev) || (prev >= 0 && prevents_cast(&tokens->items[prev]))) return;
    flags[i] |= PHP_FMT_CAST_OPEN;
    flags[close] |= PHP_FMT_CAST_CLOSE;
}

void php_format_classify(const PhpTokens *tokens, unsigned *flags) {
    static const char *const tight_before[] = {"->", "?->", "::", "$", "\\"};
    typedef ARRAY(Frame) Stack;
    Stack stack = ARRAY_INIT;
    array_push(&stack, ((Frame){0}));
    if (tokens->len) memset(flags, 0, tokens->len * sizeof(*flags));
    int prev = -1;
    for (size_t i = 0; i < tokens->len; ++i) {
        const PhpToken *token = &tokens->items[i];
        if (trivia(token)) continue;
        const int p = prev;
        prev = (int)i;
        if (token->kind != PHP_TOK_OPERATOR) continue;
        const PhpToken *before = p >= 0 ? &tokens->items[p] : NULL;
        const StrView op = token->text;
        if (sv_eq_cstr(op, "(") || sv_eq_cstr(op, "[") || sv_eq_cstr(op, "{") || sv_eq_cstr(op, "#[")) {
            Frame frame = {0};
            if (sv_eq_cstr(op, "(")) {
                frame.declare = before && before->kind == PHP_TOK_KEYWORD &&
                                sv_eq_ignore_ascii_case(before->text, SV_LIT("declare"));
                mark_cast(tokens, flags, i, p);
            } else if (sv_eq_cstr(op, "{") && before && before->kind == PHP_TOK_OPERATOR &&
                       one_of(before->text, tight_before, COUNT(tight_before), false)) {
                frame.tight = true;
                flags[i] |= PHP_FMT_TIGHT_BRACE;
            }
            array_push(&stack, frame);
            continue;
        }
        Frame *frame = &array_last(&stack);
        if (sv_eq_cstr(op, ")") || sv_eq_cstr(op, "]") || sv_eq_cstr(op, "}")) {
            if (stack.len > 1) {
                if (frame->tight) flags[i] |= PHP_FMT_TIGHT_BRACE;
                (void)array_pop(&stack);
            }
        } else if (sv_eq_cstr(op, ";")) {
            frame->ternary = 0;
        } else if (sv_eq_cstr(op, "=") && frame->declare) {
            flags[i] |= PHP_FMT_DECLARE_EQ;
        } else if (sv_eq_cstr(op, "?")) {
            if (ends_operand(tokens, flags, p)) {
                flags[i] |= PHP_FMT_TERNARY_Q;
                ++frame->ternary;
            } else {
                flags[i] |= PHP_FMT_NULLABLE;
            }
        } else if (sv_eq_cstr(op, ":")) {
            if (frame->ternary > 0) {
                flags[i] |= PHP_FMT_TERNARY_COLON;
                --frame->ternary;
            }
        } else if (sv_eq_cstr(op, "++") || sv_eq_cstr(op, "--")) {
            flags[i] |= ends_operand(tokens, flags, p) ? PHP_FMT_POSTFIX : PHP_FMT_UNARY;
        } else if (sv_eq_cstr(op, "-") || sv_eq_cstr(op, "+") || sv_eq_cstr(op, "&")) {
            if (!ends_operand(tokens, flags, p)) flags[i] |= PHP_FMT_UNARY;
        } else if (sv_eq_cstr(op, "!") || sv_eq_cstr(op, "~") || sv_eq_cstr(op, "@")) {
            flags[i] |= PHP_FMT_UNARY;
        }
    }
    array_free(&stack);
}

bool php_format_aligns_column(const PhpToken *a, const PhpToken *b) {
    static const char *const aligned[] = {
        "=", "=>", ".=", "+=", "-=", "*=", "/=", "?\?=", "|=", "&=", "==", "===", "!=", "!==",
    };
    return (a->kind == PHP_TOK_OPERATOR && sv_eq_cstr(a->text, ",")) ||
           (b->kind == PHP_TOK_OPERATOR && one_of(b->text, aligned, COUNT(aligned), false));
}

static bool comment(const PhpToken *token) {
    return token->kind == PHP_TOK_COMMENT || token->kind == PHP_TOK_DOC_COMMENT;
}

bool php_format_would_merge(const PhpToken *a, const PhpToken *b) {
    if (comment(a) || comment(b) || a->kind == PHP_TOK_HEREDOC || b->kind == PHP_TOK_HEREDOC) return true;
    Str joined = str_from(a->text);
    str_append(&joined, b->text);
    PhpTokens tokens = php_lex(str_view(&joined), true);
    const bool merge = tokens.len != 2 || !sv_eq(tokens.items[0].text, a->text) || !sv_eq(tokens.items[1].text, b->text);
    php_tokens_free(&tokens);
    str_free(&joined);
    return merge;
}

bool php_format_would_split(const PhpToken *a, const PhpToken *b) {
    return a->kind == PHP_TOK_KEYWORD && b->kind == PHP_TOK_NAME && sv_starts_with(b->text, SV_LIT("\\"));
}

static Str normalize_comment(StrView source) {
    Str text = STR_INIT;
    bool line_start = false;
    for (size_t i = 0; i < source.len; ++i) {
        const char c = source.ptr[i];
        if (c == '\n') {
            while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) {
                str_truncate(&text, text.len - 1);
            }
            str_push(&text, '\n');
            line_start = true;
        } else if (!line_start || (c != ' ' && c != '\t')) {
            line_start = false;
            str_push(&text, c);
        }
    }
    return text;
}

static bool same_token(const PhpToken *a, const PhpToken *b) {
    if (a->kind != b->kind) return false;
    if (!comment(a)) return sv_eq(a->text, b->text);
    Str x = normalize_comment(a->text), y = normalize_comment(b->text);
    const bool equal = sv_eq(str_view(&x), str_view(&y));
    str_free(&x);
    str_free(&y);
    return equal;
}

static size_t skip_newlines(const PhpTokens *tokens, size_t i) {
    while (i < tokens->len && tokens->items[i].kind == PHP_TOK_NEWLINE) ++i;
    return i;
}

bool php_format_same_tokens(const PhpTokens *before, const PhpTokens *after, Str *why, int *line) {
    size_t i = 0, j = 0;
    for (;;) {
        i = skip_newlines(before, i);
        j = skip_newlines(after, j);
        if (i == before->len || j == after->len) break;
        const PhpToken *x = &before->items[i++], *y = &after->items[j++];
        if (!same_token(x, y)) {
            str_append_cstr(why, "token '");
            str_append(why, sv_sub(x->text, 0, 20));
            str_append_cstr(why, "' became '");
            str_append(why, sv_sub(y->text, 0, 20));
            str_push(why, '\'');
            *line = x->line;
            return false;
        }
    }
    if (i != before->len || j != after->len) {
        str_append_cstr(why, "a token was lost or added");
        *line = i < before->len ? before->items[i].line : 0;
        return false;
    }
    return true;
}
