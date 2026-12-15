#include "python_format_verify.h"

#include "python_format_text.h"

static bool opener(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{");
}

static bool closer(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}");
}

static bool soft_keyword_head(StrView text) {
    return sv_eq_cstr(text, "match") || sv_eq_cstr(text, "case");
}

void python_format_proof_append(PythonFormatProof *proof, const PythonFormatToken *tokens, size_t count) {
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        const PythonFormatToken *token = &tokens[i];
        if (token->kind == PY_FORMAT_COMMENT ||
            (token->kind == PY_FORMAT_OP && sv_eq_cstr(token->text, ";"))) continue;
        PythonFormatProofToken item = {.kind = token->kind, .stmt_start = first};
        first = false;
        switch (item.kind) {
        case PY_FORMAT_STRING: item.text = python_format_normalize_string(token->text); break;
        case PY_FORMAT_NUMBER: item.text = python_format_normalize_number(token->text); break;
        default: item.text = str_from(token->text); break;
        }
        array_push(proof, item);
    }
}

void python_format_proof_free(PythonFormatProof *proof) {
    for (size_t i = 0; i < proof->len; ++i) str_free(&proof->items[i].text);
    array_free(proof);
}

static bool inert_trailing_comma(const PythonFormatProof *proof, size_t j) {
    const PythonFormatProofToken *after = proof->items;
    if (!(after[j].kind == PY_FORMAT_OP && sv_eq_cstr(str_view(&after[j].text), ","))) return false;
    if (j + 1 >= proof->len) return false;
    if (!(after[j + 1].kind == PY_FORMAT_OP && closer(str_view(&after[j + 1].text)))) return false;
    // Walk back to the matching opener, starting *at* the closer so it is the
    // one that opens the count.
    int depth = 0;
    size_t open = SV_NPOS;
    for (size_t k = j + 1;; k--) {
        if (after[k].kind == PY_FORMAT_OP) {
            if (closer(str_view(&after[k].text))) {
                depth++;
            } else if (opener(str_view(&after[k].text))) {
                depth--;
                if (depth == 0) {
                    open = k;
                    break;
                }
            }
        }
        if (k == 0) break;
    }
    if (open == SV_NPOS) return false;
    bool applied = open > 0 && (after[open - 1].kind == PY_FORMAT_NAME ||
                                after[open - 1].kind == PY_FORMAT_NUMBER ||
                                after[open - 1].kind == PY_FORMAT_STRING ||
                                (after[open - 1].kind == PY_FORMAT_OP &&
                                 closer(str_view(&after[open - 1].text))));
    if (open > 0 && after[open - 1].kind == PY_FORMAT_NAME &&
        after[open - 1].stmt_start && soft_keyword_head(str_view(&after[open - 1].text))) {
        applied = false;
    }
    char ch = after[open].text.ptr[0];
    // If the bracket already holds another separator comma it is a tuple, an
    // argument list or a multi-axis subscript either way, so one more before
    // the closer cannot change the value -- this is the same first rule
    // CanAddTrailingComma applies. A `lambda`'s parameter commas sit at this
    // same depth without making the bracket a tuple, so they do not count.
    int d = 0;
    int lambdas = 0;
    for (size_t k = open + 1; k < j; k++) {
        const PythonFormatProofToken *tk = &after[k];
        if (tk->kind == PY_FORMAT_KEYWORD && sv_eq_cstr(str_view(&tk->text), "lambda") && d == 0) {
            lambdas++;
        } else if (tk->kind == PY_FORMAT_OP) {
            if (opener(str_view(&tk->text))) d++;
            else if (closer(str_view(&tk->text))) d--;
            else if (d == 0 && sv_eq_cstr(str_view(&tk->text), ":") && lambdas > 0) lambdas--;
            else if (d == 0 && sv_eq_cstr(str_view(&tk->text), ",") && lambdas == 0) return true;
        }
    }
    if (ch == '(') return applied;   // a call's arg list, not a parenthesized expr
    if (ch == '[') return !applied;  // a list literal, not a subscript
    return true;                     // '{' set/dict literal
}

// Compares the formatted output's tokens against the input's. The one
// tolerated difference is a comma the splitter *added* before a closing
// bracket, and only where that comma cannot change the value (see
// IsInertTrailingComma). The tolerance is deliberately one-directional, so a
// comma the formatter wrongly *dropped* -- which would silently turn `(1,)`
// into `(1)` -- still fails the check.
static void append_quoted(Str *why, const char *prefix, const Str *token) {
    str_append_cstr(why, prefix);
    str_append(why, str_view(token));
    str_push(why, '\'');
}

bool python_format_verify(const PythonFormatProof *before, const PythonFormatProof *after, Str *why) {
    size_t i = 0, j = 0;
    while (i < before->len && j < after->len) {
        const PythonFormatProofToken *expected = &before->items[i];
        const PythonFormatProofToken *produced = &after->items[j];
        if (expected->kind == produced->kind && sv_eq(str_view(&expected->text), str_view(&produced->text))) {
            ++i;
            ++j;
            continue;
        }
        if (inert_trailing_comma(after, j)) {
            ++j;
            continue;
        }
        str_appendf(why, "token %zu", i);
        append_quoted(why, ": expected '", &expected->text);
        append_quoted(why, ", produced '", &produced->text);
        return false;
    }
    while (j < after->len && inert_trailing_comma(after, j)) ++j;
    if (i != before->len) {
        append_quoted(why, "output ended early, missing '", &before->items[i].text);
        return false;
    }
    if (j != after->len) {
        append_quoted(why, "output has extra '", &after->items[j].text);
        return false;
    }
    return true;
}
