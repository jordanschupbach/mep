#include "cpp_format_space.h"

// Columns a rendered string occupies. UTF-8 continuation bytes do not advance
// the cursor. The formatter counts one column per leading byte.
int cpp_fmt_width(StrView text) {
    int width = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (((unsigned char)text.ptr[i] & 0xc0) != 0x80) width++;
    }
    return width;
}

// Would writing `a` and `b` with nothing between them lex as something other
// than those two tokens? This is the backstop under the whole spacing table:
// every rule below that returns "no space" is checked against it, so a rule
// that is wrong about `:` next to `::`, or about the `>` of one template
// closing against the `>` of another, costs a stray space instead of a
// different program. (Format()'s re-lex-and-compare would catch those too,
// but as a refusal to format -- this turns them into output.)
static bool would_glue(CppFmtSpacingToken ta, CppFmtSpacingToken tb) {
    const StrView a = ta.text;
    const StrView b = tb.text;
    if (!a.len || !b.len) return false;
    const char x = a.ptr[a.len - 1];
    const char y = b.ptr[0];
    if (cpp_fmt_ident_cont(x) && cpp_fmt_ident_cont(y)) return true;
    if (x == '.' && cpp_fmt_digit(y)) return true;
    // A preprocessing-number swallows a following `.`, and a `+`/`-` after an
    // exponent marker: `case 0 ... 5:` must not become `case 0... 5:`.
    if (ta.kind == CPP_FMT_NUMBER) {
        if (y == '.') return true;
        if ((y == '+' || y == '-') && (x == 'e' || x == 'E' || x == 'p' || x == 'P')) {
            return true;
        }
    }
    // Two punctuation characters that begin a longer punctuator (or a
    // comment) glue into it.
    static const char *const glue[] = {"::", "->", "++", "--", "<<", ">>", "<=", ">=",
                                       "==", "!=", "&&", "||", "+=", "-=", "*=", "/=",
                                       "%=", "^=", "&=", "|=", ".*", "##", "//", "/*",
                                       "..", "<:", ":>", "%:", "<%", "%>"};
    for (size_t i = 0; i < sizeof(glue) / sizeof(*glue); i++) {
        if (x == glue[i][0] && y == glue[i][1]) return true;
    }
    return false;
}

// Is there a space between `a` and `b` when they are rendered adjacently?
// Everything this needs is on the two tokens, because Annotate() put it
// there; the table below is the whole house style.
static bool space_between(CppFmtSpacingToken a, CppFmtSpacingToken b) {
    if (b.style->no_space_before) return false;
    if (b.style->force_space_before) return true;

    // --- preprocessor -----------------------------------------------------
    if (a.pp && b.pp) {
        if (a.pp_lead) return false;                       // #include, #define
        if (a.kind == CPP_FMT_PUNCT && sv_eq_cstr(a.text, "#")) return false;  // #x stringize
        if (sv_eq_cstr(a.text, "##") || sv_eq_cstr(b.text, "##")) return false;
    }

    // --- comments ---------------------------------------------------------
    if (b.kind == CPP_FMT_BLOCK_COMMENT) {
        return !(sv_eq_cstr(a.text, "(") || sv_eq_cstr(a.text, "[") || a.style->tmpl_open || a.style->unary || a.style->pointer ||
                 sv_eq_cstr(a.text, "::") || sv_eq_cstr(a.text, ".") || sv_eq_cstr(a.text, "->"));
    }
    if (a.kind == CPP_FMT_BLOCK_COMMENT) {
        return !(sv_eq_cstr(b.text, ")") || sv_eq_cstr(b.text, "]") || sv_eq_cstr(b.text, ",") || sv_eq_cstr(b.text, ";") ||
                 b.style->tmpl_close);
    }

    // --- operator names ---------------------------------------------------
    if (a.kind == CPP_FMT_KEYWORD && sv_eq_cstr(a.text, "operator")) {
        return !(b.kind == CPP_FMT_PUNCT || b.kind == CPP_FMT_STRING);
    }
    if (a.style->op_name) return false;

    // --- brackets ---------------------------------------------------------
    if (sv_eq_cstr(a.text, "{") && sv_eq_cstr(b.text, "}")) return false;
    if (sv_eq_cstr(b.text, ")") || sv_eq_cstr(b.text, "]")) return false;
    if (b.style->tmpl_close) return false;
    if (sv_eq_cstr(b.text, "}")) return b.style->ctx != CPP_FMT_BRACE_INIT;
    if (sv_eq_cstr(a.text, "(") || sv_eq_cstr(a.text, "[")) return false;
    if (a.style->tmpl_open) return false;
    if (sv_eq_cstr(a.text, "{") && a.style->ctx == CPP_FMT_BRACE_INIT) return false;

    if (b.style->tmpl_open) return a.kind == CPP_FMT_KEYWORD && sv_eq_cstr(a.text, "template");
    if (sv_eq_cstr(b.text, "(")) {
        if (b.style->ctx == CPP_FMT_PAREN_CONTROL || b.style->ctx == CPP_FMT_PAREN_CATCH) return true;
        if (b.style->ctx == CPP_FMT_PAREN_FN_PTR) return true;
        if (b.style->ctx == CPP_FMT_PAREN_DECL) return false;
        if (a.kind == CPP_FMT_KEYWORD) {
            if (cpp_fmt_function_like_keyword(a.text)) return false;
            // `AnyInvocable<void()>`: a type keyword before a parameter list
            // is a function type, not a statement keyword taking a group.
            if (cpp_fmt_type_keyword(a.text)) return false;
            return !(sv_eq_cstr(a.text, "this") || sv_eq_cstr(a.text, "true") || sv_eq_cstr(a.text, "false") ||
                     sv_eq_cstr(a.text, "nullptr"));
        }
        if (a.kind == CPP_FMT_IDENT || sv_eq_cstr(a.text, ")") || sv_eq_cstr(a.text, "]") || a.style->tmpl_close) {
            return false;
        }
        if (a.style->unary || a.style->pointer) return false;
        if (sv_eq_cstr(a.text, "::") || sv_eq_cstr(a.text, ".") || sv_eq_cstr(a.text, "->") || sv_eq_cstr(a.text, ".*") ||
            sv_eq_cstr(a.text, "->*")) {
            return false;
        }
        return true;
    }
    if (sv_eq_cstr(b.text, "[")) {
        if (b.style->ctx == CPP_FMT_BRACKET_SUB) return false;
        if (b.style->ctx == CPP_FMT_BRACKET_ATTR) return !sv_eq_cstr(a.text, "[");
        if (a.kind == CPP_FMT_KEYWORD && (sv_eq_cstr(a.text, "new") || sv_eq_cstr(a.text, "delete"))) return false;
        if (sv_eq_cstr(a.text, "]")) return false;
        return true;
    }
    if (sv_eq_cstr(b.text, "{")) {
        if (b.style->ctx != CPP_FMT_BRACE_INIT) return true;  // a block brace always gets one
        // `Thing t{1, 2}` and `Foo(){...}` bind tight; `= {1, 2}` and
        // `return {1, 2}` do not (Cpp11BracedListStyle).
        return !(a.kind == CPP_FMT_IDENT || a.style->tmpl_close || sv_eq_cstr(a.text, ")") || sv_eq_cstr(a.text, "]") ||
                 (a.kind == CPP_FMT_KEYWORD && cpp_fmt_type_keyword(a.text)));
    }

    // --- separators -------------------------------------------------------
    if (sv_eq_cstr(b.text, ",") || sv_eq_cstr(b.text, ";")) return false;
    if (sv_eq_cstr(b.text, "::") || sv_eq_cstr(a.text, "::")) return false;
    if (sv_eq_cstr(b.text, ".") || sv_eq_cstr(b.text, "->") || sv_eq_cstr(b.text, ".*") || sv_eq_cstr(b.text, "->*")) return false;
    if (sv_eq_cstr(a.text, ".") || sv_eq_cstr(a.text, "->") || sv_eq_cstr(a.text, ".*") || sv_eq_cstr(a.text, "->*")) return false;
    if (sv_eq_cstr(b.text, "...")) return false;
    if (sv_eq_cstr(a.text, "...")) return true;
    if (sv_eq_cstr(a.text, ")") && a.style->ctx == CPP_FMT_PAREN_CAST) return false;

    // --- operators --------------------------------------------------------
    if (a.style->unary) return false;
    if (b.style->postfix) return false;
    if (a.style->pointer) return false;
    if (b.style->pointer) return true;
    if (sv_eq_cstr(b.text, ":")) return b.style->ctx != CPP_FMT_COLON_LABEL;
    if (sv_eq_cstr(a.text, "#") && !a.pp) return false;

    return true;
}

int cpp_fmt_spacing(CppFmtSpacingToken a, CppFmtSpacingToken b, int trailing_comment_gap) {
    if (a.kind != CPP_FMT_LINE_COMMENT && a.kind != CPP_FMT_BLOCK_COMMENT && b.kind == CPP_FMT_LINE_COMMENT) {
        return trailing_comment_gap > 0 ? trailing_comment_gap : 1;
    }
    return space_between(a, b) || would_glue(a, b);
}

int cpp_fmt_operator_class(CppFmtSpacingToken token) {
    if (token.kind != CPP_FMT_PUNCT) return -1;
    if (token.style->unary || token.style->pointer || token.style->postfix || token.style->tmpl_open || token.style->tmpl_close || token.style->op_name) return -1;
    const StrView text = token.text;
    if (sv_eq_cstr(text, "?")) return 0;
    if (sv_eq_cstr(text, ":")) return token.style->ctx == CPP_FMT_COLON_TERNARY ? 0 : -1;
    if (sv_eq_cstr(text, "||")) return 1;
    if (sv_eq_cstr(text, "&&")) return 2;
    if (sv_eq_cstr(text, "|")) return 3;
    if (sv_eq_cstr(text, "^")) return 4;
    if (sv_eq_cstr(text, "&")) return 5;
    if (sv_eq_cstr(text, "==") || sv_eq_cstr(text, "!=")) return 6;
    if (sv_eq_cstr(text, "<") || sv_eq_cstr(text, ">") || sv_eq_cstr(text, "<=") || sv_eq_cstr(text, ">=") || sv_eq_cstr(text, "<=>")) return 7;
    if (sv_eq_cstr(text, "<<") || sv_eq_cstr(text, ">>")) return 8;
    if (sv_eq_cstr(text, "+") || sv_eq_cstr(text, "-")) return 9;
    if (sv_eq_cstr(text, "*") || sv_eq_cstr(text, "/") || sv_eq_cstr(text, "%")) return 10;
    return -1;
}

static StrView strip_indent(StrView line) {
    size_t start = 0;
    while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) start++;
    return sv_tail(line, start);
}

Str cpp_fmt_reindent_comment(StrView text, int indent) {
    if (!text.len) return str_from(text);
    StrView rest = text, first;
    sv_split_next(&rest, '\n', &first);
    if (!rest.ptr) return str_from(text);

    // Keep banners, tables and nonstandard shapes verbatim. Eligibility only
    // depends on the comment's own lines, so it stays the same on a second run.
    StrView scan = rest, line;
    while (sv_split_next(&scan, '\n', &line)) {
        const StrView stripped = strip_indent(line);
        if (!sv_starts_with(stripped, SV_LIT("*")) || sv_starts_with(stripped, SV_LIT("**"))) return str_from(text);
    }

    Str out = str_from(first);
    const size_t spaces = indent >= 0 ? (size_t)indent + 1 : 0;
    while (sv_split_next(&rest, '\n', &line)) {
        str_push(&out, '\n');
        for (size_t i = 0; i < spaces; i++) str_push(&out, ' ');
        str_append(&out, strip_indent(line));
    }
    return out;
}
