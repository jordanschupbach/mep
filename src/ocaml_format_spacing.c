#include "ocaml_format_spacing.h"

#include "base/mem.h"

bool ocaml_operand_end(OcamlTokenKind kind, StrView text) {
    switch (kind) {
    case OCAML_TOKEN_IDENT:
    case OCAML_TOKEN_UIDENT:
    case OCAML_TOKEN_NUMBER:
    case OCAML_TOKEN_CHAR:
    case OCAML_TOKEN_STRING:
    case OCAML_TOKEN_QSTRING:
    case OCAML_TOKEN_TYVAR:
    case OCAML_TOKEN_TAG:
        return true;
    case OCAML_TOKEN_LABEL:
        return !sv_ends_with(text, SV_LIT(":"));
    case OCAML_TOKEN_PUNCT:
        return ocaml_close_bracket(kind, text);
    case OCAML_TOKEN_KEYWORD:
        return sv_eq_cstr(text, "end") || sv_eq_cstr(text, "done");
    case OCAML_TOKEN_OP:
        return sv_eq_cstr(text, "..");
    default:
        return false;
    }
}

bool ocaml_binary_op(OcamlTokenKind kind, StrView text) {
    if (kind != OCAML_TOKEN_OP || !text.len) return false;
    char first = text.ptr[0];
    if (first == '!') return sv_eq_cstr(text, "!=");
    return first != '~' && first != '?' && first != '.' && first != '#';
}

const char *ocaml_bracket_closer(StrView open) {
    if (sv_eq_cstr(open, "(")) return ")";
    if (sv_eq_cstr(open, "{")) return "}";
    if (sv_eq_cstr(open, "[|")) return "|]";
    if (sv_eq_cstr(open, "{<")) return ">}";
    if (sv_starts_with(open, SV_LIT("["))) return "]";
    return NULL;
}

bool ocaml_close_bracket(OcamlTokenKind kind, StrView text) {
    return kind == OCAML_TOKEN_PUNCT &&
           (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}") ||
            sv_eq_cstr(text, "|]") || sv_eq_cstr(text, ">}"));
}

static bool open_bracket(const OcamlToken *token) {
    return token->kind == OCAML_TOKEN_PUNCT && ocaml_bracket_closer(token->text);
}

static bool padded_open(const OcamlToken *token) {
    if (token->kind != OCAML_TOKEN_PUNCT) return false;
    StrView text = token->text;
    return sv_eq_cstr(text, "[") || sv_eq_cstr(text, "[|") || sv_eq_cstr(text, "{") ||
           sv_eq_cstr(text, "{<") || sv_eq_cstr(text, "[<") || sv_eq_cstr(text, "[>");
}

static bool padded_close(const OcamlToken *token) {
    return ocaml_close_bracket(token->kind, token->text) && !sv_eq_cstr(token->text, ")");
}

static bool dotted(const OcamlToken *token) {
    return token->kind == OCAML_TOKEN_OP && sv_starts_with(token->text, SV_LIT(".")) &&
           !sv_eq_cstr(token->text, "..");
}

static bool closes_padded_bracket(const OcamlToken *tokens, size_t k) {
    size_t depth = 0;
    for (size_t i = k; i-- > 0;) {
        const OcamlToken *token = &tokens[i];
        if (ocaml_close_bracket(token->kind, token->text)) ++depth;
        if (open_bracket(token)) {
            if (!depth) return padded_open(token) && !(i > 0 && dotted(&tokens[i - 1]));
            --depth;
        }
    }
    return false;
}

static bool is_punctuation(const OcamlToken *token, const char *text) {
    return (token->kind == OCAML_TOKEN_OP || token->kind == OCAML_TOKEN_PUNCT) &&
           sv_eq_cstr(token->text, text);
}

static bool separator(const OcamlToken *token) {
    return is_punctuation(token, ",") || is_punctuation(token, ";");
}

static StrView gap_before(StrView source, const OcamlToken *tokens, size_t k, const OcamlFormatLine *line) {
    const OcamlToken *prev = &tokens[k - 1], *cur = &tokens[k];
    StrView original = sv_sub(source, prev->end, cur->begin - prev->end);
    if (sv_find_char(original, '\n', 0) != SV_NPOS) original = SV_LIT(" ");
    if (cur->kind == OCAML_TOKEN_COMMENT) return original;
    if (separator(cur) && prev->kind != OCAML_TOKEN_COMMENT) return SV_LIT("");

    bool earlier_on_line = k - line->start >= 2;
    if ((ocaml_binary_op(cur->kind, cur->text) && ocaml_operand_end(prev->kind, prev->text) && k + 1 < line->end) ||
        (ocaml_binary_op(prev->kind, prev->text) && earlier_on_line &&
         ocaml_operand_end(tokens[k - 2].kind, tokens[k - 2].text))) {
        // Keep a labelled argument's tight colon.
        bool tight_colon = !original.len &&
            ((sv_eq_cstr(cur->text, ":") && !sv_eq_cstr(sv_sub(source, cur->end, 1), " ")) ||
             (sv_eq_cstr(prev->text, ":") && k >= 2 && prev->begin == tokens[k - 2].end));
        return tight_colon ? original : SV_LIT(" ");
    }
    if (padded_open(prev) && !(earlier_on_line && dotted(&tokens[k - 2])) &&
        !ocaml_close_bracket(cur->kind, cur->text)) return SV_LIT(" ");
    if (padded_close(cur) && !open_bracket(prev) && closes_padded_bracket(tokens, k)) return SV_LIT(" ");
    if ((separator(prev) && !is_punctuation(cur, ";")) || original.len) return SV_LIT(" ");
    return original;
}

OcamlSpacing ocaml_format_spacing(StrView source, const OcamlToken *tokens, size_t count,
                                  const unsigned char *break_before) {
    OcamlSpacing spacing = {0};
    if (!count) return spacing;
    spacing.gaps = xcalloc(count, sizeof *spacing.gaps);
    for (size_t k = 0; k < count; ++k) {
        unsigned newlines = 0;
        if (k > 0) {
            for (size_t b = tokens[k - 1].end; b < tokens[k].begin && newlines < 2; ++b) {
                if (source.ptr[b] == '\n') ++newlines;
            }
        }
        if (!k || newlines || (break_before && break_before[k])) {
            if (spacing.lines.len) array_last(&spacing.lines).end = k;
            OcamlFormatLine line = {
                .start = k, .end = count, .blank_before = newlines > 1,
                .original_indent = tokens[k].col, .keep_indent = tokens[k].kind == OCAML_TOKEN_DIRECTIVE,
            };
            array_push(&spacing.lines, line);
        }
    }
    for (size_t i = 0; i < spacing.lines.len; ++i) {
        const OcamlFormatLine *line = &spacing.lines.items[i];
        for (size_t k = line->start + 1; k < line->end; ++k) {
            spacing.gaps[k] = gap_before(source, tokens, k, line);
        }
    }
    return spacing;
}

void ocaml_format_spacing_free(OcamlSpacing *spacing) {
    array_free(&spacing->lines);
    free(spacing->gaps);
    spacing->gaps = NULL;
}

static Str normalize_comment(StrView text) {
    Str normalized = STR_INIT;
    bool first = true;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (!first) {
            size_t blanks = 0;
            while (blanks < line.len && (line.ptr[blanks] == ' ' || line.ptr[blanks] == '\t')) ++blanks;
            line = sv_tail(line, blanks);
        }
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t' ||
                            line.ptr[line.len - 1] == '\r')) --line.len;
        if (!first) str_push(&normalized, '\n');
        str_append(&normalized, line);
        first = false;
    }
    return normalized;
}

static bool tokens_equal(const OcamlToken *lhs, const OcamlToken *rhs) {
    if (lhs->kind != rhs->kind) return false;
    bool exact = sv_eq(lhs->text, rhs->text);
    if (exact || lhs->kind != OCAML_TOKEN_COMMENT) return exact;
    Str a = normalize_comment(lhs->text);
    Str b = normalize_comment(rhs->text);
    bool same = sv_eq(str_view(&a), str_view(&b));
    str_free(&a);
    str_free(&b);
    return same;
}

static bool compare_tokens(const OcamlLex *a, const OcamlLex *b, Str *why) {
    const char *error = a->error ? a->error : b->error;
    if (error) {
        if (why) {
            str_set(why, SV_LIT("does not lex: "));
            str_append_cstr(why, error);
        }
        return false;
    }
    if (a->tokens.len != b->tokens.len) {
        if (why) {
            str_clear(why);
            str_appendf(why, "token count differs: %zu vs %zu", a->tokens.len, b->tokens.len);
        }
        return false;
    }
    for (size_t i = 0; i < a->tokens.len; ++i) {
        const OcamlToken *lhs = &a->tokens.items[i], *rhs = &b->tokens.items[i];
        if (tokens_equal(lhs, rhs)) continue;
        if (why) {
            str_clear(why);
            str_appendf(why, "token %zu differs at line %d: `", i, lhs->line + 1);
            str_append(why, sv_sub(lhs->text, 0, 40));
            str_append_cstr(why, "` vs `");
            str_append(why, sv_sub(rhs->text, 0, 40));
            str_push(why, '`');
        }
        return false;
    }
    return true;
}

bool ocaml_same_tokens(StrView a, StrView b, Str *why) {
    OcamlLex lhs = ocaml_lex(a), rhs = {0};
    if (!lhs.error) rhs = ocaml_lex(b);
    bool same = compare_tokens(&lhs, &rhs, why);
    ocaml_lex_free(&lhs);
    ocaml_lex_free(&rhs);
    return same;
}
