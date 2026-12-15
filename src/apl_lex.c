// APL tokenizer: see apl_lex.h.
#include "apl_lex.h"

#include <ctype.h>

#include "base/array.h"

int apl_utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

bool apl_is_name_start(StrView cp) {
    if (cp.len == 1) {
        const unsigned char c = (unsigned char)cp.ptr[0];
        return isalpha(c) || c == '_';
    }
    return sv_eq(cp, SV_LIT("∆")) || sv_eq(cp, SV_LIT("⍙")) || sv_eq(cp, SV_LIT("Ⓐ"));
}

bool apl_is_name_char(StrView cp) {
    if (apl_is_name_start(cp)) return true;
    if (cp.len == 1) return isdigit((unsigned char)cp.ptr[0]) != 0;
    return sv_eq(cp, SV_LIT("¯"));
}

static const char *const primitives[] = {
    "+", "-", "−", "×", "÷", "⌈", "⌊", "*", "⍟", "|", "!", "○", "~", "∼", "∨", "∧", "⍱", "⍲", "<", "≤",
    "=", "≥", ">", "≠", "≡", "≢", "⍴", ",", "⍪", "⌽", "⊖", "⍉", "↑", "↓", "⊂", "⊃", "⊆", "⊇", "⌷", "⍋",
    "⍒", "⍳", "⍸", "∊", "⍷", "∪", "∩", "⊣", "⊢", "⍎", "⍕", "⌹", "?", "⊥", "⊤", "⍞", "⍯",
};
static const char *const operators[] = {
    "/", "\\", "⌿", "⍀", "¨", "⍨", "⍣", ".", "∘", "⍤", "⍥", "@", "⌸", "⌺", "⍠", "&", "⌶", "⍛",
};

static bool in_table(StrView cp, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (sv_eq_cstr(cp, list[i])) return true;
    }
    return false;
}

static StrView code_point(StrView s, size_t i) {
    if (i >= s.len) return (StrView){0};
    size_t n = (size_t)apl_utf8_len((unsigned char)s.ptr[i]);
    if (i + n > s.len) n = s.len - i;
    return sv_sub(s, i, n);
}

static bool is_digit(StrView s, size_t i) {
    return i < s.len && isdigit((unsigned char)s.ptr[i]);
}

// Scans a number (without the leading ¯) at i; returns the end.
static size_t scan_real(StrView s, size_t i) {
    while (is_digit(s, i)) i++;
    if (i < s.len && s.ptr[i] == '.' && (is_digit(s, i + 1) || (i > 0 && is_digit(s, i - 1)))) {
        i++;
        while (is_digit(s, i)) i++;
    }
    if (i < s.len && (s.ptr[i] == 'e' || s.ptr[i] == 'E')) {
        size_t j = i + 1;
        if (sv_starts_with(sv_tail(s, j), SV_LIT("¯"))) j += 2;
        if (is_digit(s, j)) {
            i = j;
            while (is_digit(s, i)) i++;
        }
    }
    return i;
}

static bool starts_number(StrView s, size_t i) {
    if (is_digit(s, i)) return true;
    return i < s.len && s.ptr[i] == '.' && is_digit(s, i + 1);
}

static size_t scan_name(StrView s, size_t i) {
    while (i < s.len) {
        const StrView cp = code_point(s, i);
        if (!apl_is_name_char(cp)) break;
        i += cp.len;
    }
    return i;
}

static void push_token(AplTokens *tokens, StrView line, AplTok kind, size_t start, size_t end) {
    AplToken token = {kind, (int)start, (int)end, sv_sub(line, start, end - start)};
    array_push(tokens, token);
}

void apl_tokens_free(AplTokens *tokens) {
    array_free(tokens);
}

AplTokens apl_lex_line(StrView s) {
    AplTokens out = {0};
    size_t i = 0;
    // )command and ]user command: a line starting with ) or ] and a letter.
    {
        size_t j = 0;
        while (j < s.len && (s.ptr[j] == ' ' || s.ptr[j] == '\t')) j++;
        if (j + 1 < s.len && (s.ptr[j] == ')' || s.ptr[j] == ']') && isalpha((unsigned char)s.ptr[j + 1])) {
            size_t e = s.len;
            while (e > j && (s.ptr[e - 1] == ' ' || s.ptr[e - 1] == '\t' || s.ptr[e - 1] == '\r')) e--;
            push_token(&out, s, APL_TOK_SYS_COMMAND, j, e);
            return out;
        }
        if (sv_starts_with(s, SV_LIT("#!"))) {
            push_token(&out, s, APL_TOK_COMMENT, 0, s.len);
            return out;
        }
    }
    while (i < s.len) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            i++;
            continue;
        }
        const StrView cp = code_point(s, i);
        const size_t start = i;
        if (sv_eq(cp, SV_LIT("⍝"))) {
            push_token(&out, s, APL_TOK_COMMENT, i, s.len);
            break;
        }
        if (c == '\'' || c == '"') {
            size_t j = i + 1;
            bool closed = false;
            while (j < s.len) {
                if (c == '"' && s.ptr[j] == '\\' && j + 1 < s.len) {
                    j += 2;
                    continue;
                }
                if ((unsigned char)s.ptr[j] == c) {
                    if (c == '\'' && j + 1 < s.len && s.ptr[j + 1] == '\'') {
                        j += 2;
                        continue;
                    }
                    closed = true;
                    j++;
                    break;
                }
                j++;
            }
            push_token(&out, s, closed ? APL_TOK_STRING : APL_TOK_BAD_STRING, i, j);
            i = j;
            continue;
        }
        // Numbers: ¯1.5E¯3J2
        if (starts_number(s, i) || (sv_eq(cp, SV_LIT("¯")) && (starts_number(s, i + 2) || sv_starts_with(sv_tail(s, i + 2), SV_LIT("∞"))))) {
            size_t j = i;
            if (sv_eq(cp, SV_LIT("¯"))) j += 2;
            if (sv_starts_with(sv_tail(s, j), SV_LIT("∞"))) {
                j += 3;
            } else {
                j = scan_real(s, j);
            }
            if (j < s.len && (s.ptr[j] == 'j' || s.ptr[j] == 'J')) {
                size_t k = j + 1;
                if (sv_starts_with(sv_tail(s, k), SV_LIT("¯"))) k += 2;
                if (starts_number(s, k)) j = scan_real(s, k);
            }
            push_token(&out, s, APL_TOK_NUMBER, i, j);
            i = j;
            continue;
        }
        // Names, dotted names.
        const bool quad = sv_eq(cp, SV_LIT("⎕"));
        if (apl_is_name_start(cp) || quad || c == '#') {
            size_t j = i;
            AplTok kind = APL_TOK_NAME;
            if (quad) {
                j += cp.len;
                while (j < s.len && isalpha((unsigned char)s.ptr[j])) j++;
                kind = APL_TOK_SYS_NAME;
            } else if (c == '#') {
                j++;
                if (j < s.len && s.ptr[j] == '#') j++;
                kind = APL_TOK_ROOT;
            } else {
                j = scan_name(s, i);
            }
            // .name continuations
            bool dotted = false;
            while (j + 1 < s.len && s.ptr[j] == '.' && apl_is_name_start(code_point(s, j + 1))) {
                j = scan_name(s, j + 1);
                dotted = true;
            }
            if (dotted) kind = APL_TOK_QUAL_NAME;
            push_token(&out, s, kind, i, j);
            i = j;
            continue;
        }
        if (c == ':') {
            // :Keyword, or :: / :
            size_t j = i + 1;
            if (j < s.len && s.ptr[j] == ':') {
                push_token(&out, s, APL_TOK_DOUBLE_COLON, i, j + 1);
                i = j + 1;
                continue;
            }
            // A keyword only where a statement could start: after nothing, a
            // diamond, or (:In) after a :For's names. A guard's colon follows
            // an expression; `x:If` isn't a keyword there.
            bool keyword_pos = out.len == 0 || out.items[out.len - 1].kind == APL_TOK_DIAMOND;
            if (!keyword_pos && out.len != 0) {
                // :In / :InEach after `:For names`
                for (size_t k = 0; k < out.len; k++) {
                    const AplToken *t = &out.items[k];
                    if (t->kind == APL_TOK_KEYWORD && sv_eq_ignore_ascii_case(t->text, SV_LIT(":FOR"))) {
                        keyword_pos = true;
                        break;
                    }
                }
                // after a label `L:` at the line start
                if (out.len == 2 && out.items[0].kind == APL_TOK_NAME && out.items[1].kind == APL_TOK_COLON) keyword_pos = true;
                // `:Class Name : Base`: a colon followed by a space is never a keyword
            }
            if (keyword_pos && j < s.len && isalpha((unsigned char)s.ptr[j])) {
                while (j < s.len && isalpha((unsigned char)s.ptr[j])) j++;
                push_token(&out, s, APL_TOK_KEYWORD, i, j);
                i = j;
                continue;
            }
            push_token(&out, s, APL_TOK_COLON, i, i + 1);
            i++;
            continue;
        }
        i += cp.len;
        if (sv_eq(cp, SV_LIT("←"))) push_token(&out, s, APL_TOK_ASSIGN, start, i);
        else if (sv_eq(cp, SV_LIT("→"))) push_token(&out, s, APL_TOK_BRANCH, start, i);
        else if (sv_eq(cp, SV_LIT("⋄")) || sv_eq(cp, SV_LIT("◊"))) push_token(&out, s, APL_TOK_DIAMOND, start, i);  // ◊: GNU APL's diamond
        else if (sv_eq(cp, SV_LIT("("))) push_token(&out, s, APL_TOK_LPAREN, start, i);
        else if (sv_eq(cp, SV_LIT(")"))) push_token(&out, s, APL_TOK_RPAREN, start, i);
        else if (sv_eq(cp, SV_LIT("["))) push_token(&out, s, APL_TOK_LBRACKET, start, i);
        else if (sv_eq(cp, SV_LIT("]"))) push_token(&out, s, APL_TOK_RBRACKET, start, i);
        else if (sv_eq(cp, SV_LIT("{"))) push_token(&out, s, APL_TOK_LBRACE, start, i);
        else if (sv_eq(cp, SV_LIT("}"))) push_token(&out, s, APL_TOK_RBRACE, start, i);
        else if (sv_eq(cp, SV_LIT(";"))) push_token(&out, s, APL_TOK_SEMICOLON, start, i);
        else if (sv_eq(cp, SV_LIT("⍫"))) push_token(&out, s, APL_TOK_LOCK, start, i);
        else if (sv_eq(cp, SV_LIT("⍬"))) push_token(&out, s, APL_TOK_ZILDE, start, i);
        else if (sv_eq(cp, SV_LIT("∇"))) {
            if (sv_starts_with(sv_tail(s, i), SV_LIT("∇"))) {
                i += 3;
                push_token(&out, s, APL_TOK_DEL_DEL, start, i);
            } else {
                push_token(&out, s, APL_TOK_DEL, start, i);
            }
        } else if (sv_eq(cp, SV_LIT("⍺")) || sv_eq(cp, SV_LIT("⍵"))) {
            if (sv_starts_with(sv_tail(s, i), cp)) i += cp.len;
            push_token(&out, s, APL_TOK_SPECIAL, start, i);
        } else if (sv_eq(cp, SV_LIT("λ")) || sv_eq(cp, SV_LIT("χ"))) {
            push_token(&out, s, APL_TOK_SPECIAL, start, i);
        } else if (in_table(cp, primitives, sizeof(primitives) / sizeof(*primitives))) {
            push_token(&out, s, APL_TOK_PRIMITIVE, start, i);
        } else if (in_table(cp, operators, sizeof(operators) / sizeof(*operators))) {
            push_token(&out, s, APL_TOK_OPERATOR, start, i);
        } else {
            push_token(&out, s, APL_TOK_UNKNOWN, start, i);
        }
    }
    return out;
}
