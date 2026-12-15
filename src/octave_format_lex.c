// MISS_HIT's layout token stream over the Octave parser's source extents.
#include "octave_format_lex.h"

#include "base/map.h"

#include <ctype.h>
#include <string.h>

typedef struct OctaveLayoutLexer {
    StrView s;
    const OctaveParseResult *parsed;
    IntMap tokens_at, command_names;
    ARRAY(OctaveLayoutKind) brackets;
    Str *error;
    long lexpos, col_offset;
    int line, cont_chain, block_comment;
    bool fil, fis, add_comma, in_lambda, command_mode, have_last;
    OctaveLayoutKind last_kind;
} OctaveLayoutLexer;

static char at(const OctaveLayoutLexer *lex, long index) {
    return index >= 0 && (size_t)index < lex->s.len ? lex->s.ptr[index] : '\0';
}

static char current(const OctaveLayoutLexer *lex) { return at(lex, lex->lexpos); }
static char next(const OctaveLayoutLexer *lex) { return at(lex, lex->lexpos + 1); }
static char next_second(const OctaveLayoutLexer *lex) { return at(lex, lex->lexpos + 2); }
static char next_third(const OctaveLayoutLexer *lex) { return at(lex, lex->lexpos + 3); }

static void skip(OctaveLayoutLexer *lex) {
    const char previous = current(lex);
    ++lex->lexpos;
    if (previous == '\n') lex->col_offset = lex->lexpos;
}

static int lex_error(OctaveLayoutLexer *lex, const char *message) {
    str_appendf(lex->error, "%s (line %d)", message, lex->line);
    return -1;
}

static bool is_comment_char(char c) { return c == '%' || c == '#'; }
static bool is_alnum(char c) { return isalnum((unsigned char)c) != 0; }
static bool is_digit(char c) { return isdigit((unsigned char)c) != 0; }
static bool is_ket(OctaveLayoutKind kind) {
    return kind == OCTAVE_LAYOUT_Ket || kind == OCTAVE_LAYOUT_MKet || kind == OCTAVE_LAYOUT_CKet;
}

static int count_newlines(StrView text) {
    int count = 0;
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') ++count;
    return count;
}

// Match the original strchr-based trimming, including embedded NUL.
static StrView strip(StrView text) {
    size_t begin = 0, end = text.len;
    while (begin < end && strchr(" \t\n\r\f\v", text.ptr[begin])) ++begin;
    while (end > begin && strchr(" \t\n\r\f\v", text.ptr[end - 1])) --end;
    return sv_sub(text, begin, end - begin);
}

// 1: a token, 0: end of input, -1: error
static int next_token(OctaveLayoutLexer *lex, OctaveLayoutLexToken *tok) {
    if (lex->add_comma) {
        lex->add_comma = false;
        tok->kind = OCTAVE_LAYOUT_Comma;
        tok->raw = tok->value = SV_LIT(",");
        tok->line = lex->line;
        tok->cs = (int)(lex->lexpos - lex->col_offset + 1);
        tok->ce = tok->cs + 6;
        tok->begin = (int)(lex->lexpos + 1);
        tok->anon = true;
        lex->have_last = true;
        lex->last_kind = OCTAVE_LAYOUT_Comma;
        return 1;
    }
    if (!lex->block_comment) {
        for (;;) {
            skip(lex);
            if (current(lex) != ' ' && current(lex) != '\t') break;
        }
    } else {
        skip(lex);
    }
    if ((size_t)lex->lexpos >= lex->s.len) return 0;
    const long t_start = lex->lexpos;
    const int col_start = (int)(t_start - lex->col_offset);
    OctaveLayoutKind kind = OCTAVE_LAYOUT_Newline;
    bool quotes = false;
    int mt = -1;
    const int *mapped = intmap_get(&lex->tokens_at, (uint64_t)(int)t_start);

    if (lex->block_comment) {
        if (current(lex) == '\n') {
            kind = OCTAVE_LAYOUT_Newline;
        } else {
            kind = OCTAVE_LAYOUT_Comment;
            while (next(lex) != '\n' && next(lex) != '\0') skip(lex);
        }
    } else if (lex->command_mode && !mapped) {
        if (is_comment_char(current(lex))) {
            kind = OCTAVE_LAYOUT_Comment;
            while (next(lex) != '\n' && next(lex) != '\0') skip(lex);
        } else if (current(lex) == '\n') {
            kind = OCTAVE_LAYOUT_Newline;
            while (next(lex) == '\n' || next(lex) == ' ' || next(lex) == '\t') skip(lex);
        } else if (current(lex) == ';') {
            kind = OCTAVE_LAYOUT_Semicolon;
        } else if (current(lex) == ',') {
            kind = OCTAVE_LAYOUT_Comma;
        } else if (current(lex) == '.' && next(lex) == '.' && next_second(lex) == '.') {
            kind = OCTAVE_LAYOUT_Continuation;
            while (current(lex) != '\n' && current(lex) != '\0') skip(lex);
        } else {
            kind = OCTAVE_LAYOUT_Carray;
            int local = 0;
            bool str = current(lex) == '\'';
            for (;;) {
                if (str) {
                    if (next(lex) == '\'' && next_second(lex) == '\'') {
                        skip(lex);
                    } else if (next(lex) == '\'') {
                        str = false;
                    } else if (next(lex) == '\0' || next(lex) == '\n') {
                        break;
                    }
                } else {
                    if (current(lex) == '(' || current(lex) == '{' || current(lex) == '[') local++;
                    else if (current(lex) == ')' || current(lex) == '}' || current(lex) == ']') local--;
                    if (next(lex) == '.' && next_second(lex) == '.' && next_third(lex) == '.') break;
                    if (is_comment_char(next(lex))) break;
                    if (next(lex) == '\n' || next(lex) == '\0') break;
                    if (local == 0 && (next(lex) == ' ' || next(lex) == '\t' || next(lex) == ',' || next(lex) == ';')) break;
                    if (next(lex) == '\'') str = true;
                }
                skip(lex);
            }
        }
    } else if (mapped) {
        mt = *mapped;
        const OctaveLexToken *m = &lex->parsed->tokens.items[mt];
        lex->lexpos = m->end - 1;
        switch (m->kind) {
        case OCTAVE_TOKEN_Name:
            kind = sv_eq_cstr(str_view(&m->text), "end") ? OCTAVE_LAYOUT_Keyword : OCTAVE_LAYOUT_Identifier;
            break;
        case OCTAVE_TOKEN_StructElt:
        case OCTAVE_TOKEN_FcnHandle:
        case OCTAVE_TOKEN_MetaQuery:
        case OCTAVE_TOKEN_SuperclassRef:
        case OCTAVE_TOKEN_FqIdent:
            kind = OCTAVE_LAYOUT_Identifier;
            break;
        case OCTAVE_TOKEN_Keyword:
            kind = OCTAVE_LAYOUT_Keyword;
            break;
        case OCTAVE_TOKEN_Number:
            kind = OCTAVE_LAYOUT_Number;
            break;
        case OCTAVE_TOKEN_SqString:
            kind = OCTAVE_LAYOUT_Carray;
            quotes = lex->s.ptr[(size_t)(m->begin)] == '\'';
            break;
        case OCTAVE_TOKEN_DqString:
            kind = OCTAVE_LAYOUT_String;
            quotes = true;
            break;
        case OCTAVE_TOKEN_Comma:
            kind = OCTAVE_LAYOUT_Comma;
            break;
        case OCTAVE_TOKEN_Semi:
            kind = OCTAVE_LAYOUT_Semicolon;
            break;
        case OCTAVE_TOKEN_Op: {
            const StrView o = str_view(&m->text);
            if (sv_eq_cstr(o, "=")) kind = OCTAVE_LAYOUT_Assignment;
            else if (o.len == 2 && o.ptr[1] == '=' && strchr("+-*/^|&", o.ptr[0])) kind = OCTAVE_LAYOUT_Assignment;
            else if (sv_eq_cstr(o, ",")) kind = OCTAVE_LAYOUT_Comma;
            else if (sv_eq_cstr(o, ";")) kind = OCTAVE_LAYOUT_Semicolon;
            else if (sv_eq_cstr(o, ":")) kind = OCTAVE_LAYOUT_Colon;
            else if (sv_eq_cstr(o, "(")) kind = OCTAVE_LAYOUT_Bra;
            else if (sv_eq_cstr(o, ")")) kind = OCTAVE_LAYOUT_Ket;
            else if (sv_eq_cstr(o, "[")) kind = OCTAVE_LAYOUT_MBra;
            else if (sv_eq_cstr(o, "]")) kind = OCTAVE_LAYOUT_MKet;
            else if (sv_eq_cstr(o, "{")) kind = OCTAVE_LAYOUT_CBra;
            else if (sv_eq_cstr(o, "}")) kind = OCTAVE_LAYOUT_CKet;
            else if (sv_eq_cstr(o, ".")) kind = OCTAVE_LAYOUT_Selection;
            else if (sv_eq_cstr(o, "@")) kind = OCTAVE_LAYOUT_At;
            else if (sv_eq_cstr(o, "?")) kind = OCTAVE_LAYOUT_Metaclass;
            else kind = OCTAVE_LAYOUT_Operator;
            break;
        }
        default:
            return lex_error(lex, "unexpected token");
        }
    } else if (is_comment_char(current(lex))) {
        kind = OCTAVE_LAYOUT_Comment;
        while (next(lex) != '\n' && next(lex) != '\0') skip(lex);
    } else if (current(lex) == '\n') {
        kind = OCTAVE_LAYOUT_Newline;
        while (next(lex) == '\n' || next(lex) == ' ' || next(lex) == '\t') skip(lex);
    } else if (current(lex) == ';') {
        kind = OCTAVE_LAYOUT_Semicolon;
    } else if (current(lex) == ',') {
        kind = OCTAVE_LAYOUT_Comma;
    } else if (current(lex) == '.' && next(lex) == '.' && next_second(lex) == '.') {
        kind = OCTAVE_LAYOUT_Continuation;
        skip(lex);
        skip(lex);
        while (current(lex) != '\n' && current(lex) != '\0') skip(lex);
    } else if (current(lex) == '\r' || current(lex) == '\f' || current(lex) == '\v') {
        return lex_error(lex, "unexpected control character");
    } else {
        str_append(lex->error, SV_LIT("unexpected character '"));
        str_push(lex->error, current(lex));
        return lex_error(lex, "'");
    }

    const long last = (long)lex->s.len - 1;
    const long t_end = lex->lexpos < last ? lex->lexpos : last;
    tok->kind = kind;
    tok->raw = sv_sub(lex->s, (size_t)t_start, (size_t)(t_end - t_start + 1));
    tok->line = lex->line;
    tok->cs = col_start;
    tok->ce = (int)(t_end - lex->col_offset);
    tok->begin = (int)(t_start);
    tok->fil = lex->fil;
    tok->fis = lex->fis;
    tok->block = lex->block_comment > 0;
    tok->mt = mt;
    // MATLAB_Token's value
    if (kind == OCTAVE_LAYOUT_Continuation) tok->value = strip(sv_tail(tok->raw, 3));
    else if (kind == OCTAVE_LAYOUT_Comment) tok->value = tok->block ? strip(tok->raw) : strip(sv_tail(tok->raw, 1));
    else if ((kind == OCTAVE_LAYOUT_Carray || kind == OCTAVE_LAYOUT_String) && quotes && tok->raw.len >= 2)
        tok->value = sv_sub(tok->raw, 1, tok->raw.len - 2);
    else tok->value = tok->raw;
    lex->fil = false;
    lex->fis = false;

    if (kind == OCTAVE_LAYOUT_Bra && lex->have_last && lex->last_kind == OCTAVE_LAYOUT_At) lex->in_lambda = true;
    const int newlines = kind == OCTAVE_LAYOUT_Newline ? count_newlines(tok->raw) : 0;
    if (kind == OCTAVE_LAYOUT_Newline) {
        lex->line += newlines;
        lex->fil = true;
    } else if (kind == OCTAVE_LAYOUT_Continuation) {
        lex->line += 1;
        lex->fil = true;
    }
    if (mt >= 0 && intmap_has(&lex->command_names, (uint64_t)mt)) lex->command_mode = true;
    // Octave reads on through a comment line after `...`: the line after it still
    // continues the statement.
    const bool continued = kind == OCTAVE_LAYOUT_Newline && lex->cont_chain == 2 &&
                           newlines == 1;
    tok->continued = continued;
    if (kind == OCTAVE_LAYOUT_Continuation || continued) {
        lex->cont_chain = 1;
    } else {
        lex->cont_chain = lex->cont_chain > 0 && kind == OCTAVE_LAYOUT_Comment && tok->fil ? 2 : 0;
    }
    if (!lex->brackets.len && !continued) {
        if (kind == OCTAVE_LAYOUT_Newline || kind == OCTAVE_LAYOUT_Comma || kind == OCTAVE_LAYOUT_Semicolon ||
            (kind == OCTAVE_LAYOUT_Keyword && sv_eq_cstr(tok->raw, "try"))) {
            lex->fis = true;
            lex->command_mode = false;
        }
    }
    if (kind == OCTAVE_LAYOUT_Comment) {
        const StrView trimmed = strip(tok->raw);
        const bool block_start = sv_eq_cstr(trimmed, "%{") || sv_eq_cstr(trimmed, "#{");
        const bool first_on_line = tok->fil && sv_eq_cstr(tok->value, "{") &&
                                   tok->raw.len > 1 && tok->raw.ptr[1] == '{';
        if (block_start && (lex->block_comment || first_on_line)) {
            ++lex->block_comment;
            tok->block = true;
        } else if (lex->block_comment && (sv_eq_cstr(trimmed, "%}") || sv_eq_cstr(trimmed, "#}"))) {
            --lex->block_comment;
            tok->value = SV_LIT("}");
        }
    }
    lex->have_last = true;
    lex->last_kind = kind;

    if (kind == OCTAVE_LAYOUT_Bra || kind == OCTAVE_LAYOUT_MBra || kind == OCTAVE_LAYOUT_CBra) {
        if (kind == OCTAVE_LAYOUT_MBra && !lex->brackets.len) tok->top_level_open = true;
        array_push(&lex->brackets, kind);
    } else if (is_ket(kind) && lex->brackets.len) {
        --lex->brackets.len;
    }

    // Anonymous commas: whitespace between elements of a matrix or a cell.
    const OctaveLayoutKind bracket = lex->brackets.len ? lex->brackets.items[lex->brackets.len - 1] : OCTAVE_LAYOUT_Newline;
    const bool ws_significant = (bracket == OCTAVE_LAYOUT_MBra || bracket == OCTAVE_LAYOUT_CBra) &&
                                kind != OCTAVE_LAYOUT_MBra && kind != OCTAVE_LAYOUT_CBra;
    if (ws_significant) {
        bool ws_follows = next(lex) == ' ' || next(lex) == '\t';
        bool skip_cont = false;
        char next_non_ws = 0, after_next = 0;
        for (size_t n = (size_t)(lex->lexpos + 1); n < lex->s.len; n++) {
            const char c = lex->s.ptr[n];
            if (skip_cont && c == '\n') {
                skip_cont = false;
            } else if (skip_cont) {
            } else if ((c == ' ' || c == '\t') && !next_non_ws) {
            } else if (sv_starts_with(sv_tail(lex->s, n), SV_LIT("...")) && !next_non_ws) {
                skip_cont = true;
                ws_follows = true;
            } else if (!next_non_ws) {
                next_non_ws = c;
            } else {
                after_next = c;
                break;
            }
        }
        bool relevant = kind == OCTAVE_LAYOUT_Identifier || kind == OCTAVE_LAYOUT_Number || kind == OCTAVE_LAYOUT_Carray || kind == OCTAVE_LAYOUT_String ||
                        is_ket(kind) || (kind == OCTAVE_LAYOUT_Keyword && sv_eq_cstr(tok->raw, "end")) ||
                        (kind == OCTAVE_LAYOUT_Operator && (sv_eq_cstr(tok->raw, "'") || sv_eq_cstr(tok->raw, ".'")));
        if (next_non_ws && after_next) {
            if (next_non_ws == '.' && is_digit(after_next)) {
            } else if (strchr("*/\\^<>&|=.:!", next_non_ws)) {
                relevant = false;
            } else if (next_non_ws == '~' && after_next == '=') {
                relevant = false;
            }
        }
        if (ws_follows && next_non_ws && relevant) {
            const char c = next_non_ws;
            if (c == ',' || c == ';' || c == '\n' || is_comment_char(c)) {
            } else if (is_alnum(c) || c == '\'' || c == '"' || strchr("([{@?.", c)) {
                lex->add_comma = true;
            } else if (strchr("-+~", c)) {
                if (after_next && (strchr("+-([.~", after_next) || is_alnum(after_next))) lex->add_comma = true;
            }
        }
    }
    if (lex->in_lambda && kind == OCTAVE_LAYOUT_Ket) {
        lex->add_comma = false;
        lex->in_lambda = false;
    }
    return 1;
}

static void classify_assignment_lists(OctaveLayoutLexTokens *out) {
    for (size_t i = 0; i < out->len; ++i) {
        OctaveLayoutLexToken *open = &out->items[i];
        if (open->kind != OCTAVE_LAYOUT_MBra || !open->top_level_open) continue;
        int depth = 0;
        size_t close = i;
        for (; close < out->len; ++close) {
            const OctaveLayoutKind kind = out->items[close].kind;
            if (kind == OCTAVE_LAYOUT_Bra || kind == OCTAVE_LAYOUT_MBra || kind == OCTAVE_LAYOUT_CBra) ++depth;
            if (is_ket(kind) && --depth == 0) break;
        }
        if (close == out->len) continue;
        size_t assign = close + 1;
        while (assign < out->len && out->items[assign].kind == OCTAVE_LAYOUT_Continuation) ++assign;
        if (assign < out->len && out->items[assign].kind == OCTAVE_LAYOUT_Assignment) {
            open->kind = OCTAVE_LAYOUT_ABra;
            out->items[close].kind = OCTAVE_LAYOUT_AKet;
        }
    }
}

bool octave_layout_lex(StrView source, const OctaveParseResult *parsed, OctaveLayoutLexTokens *out, Str *error) {
    OctaveLayoutLexer lex = {.s = source, .parsed = parsed, .error = error, .lexpos = -1,
                             .line = 1, .fil = true, .fis = true};
    intmap_init(&lex.tokens_at, sizeof(int));
    intmap_init(&lex.command_names, sizeof(bool));
    for (size_t i = 0; i < parsed->tokens.len; ++i) {
        const OctaveLexToken *token = &parsed->tokens.items[i];
        if (token->synthetic || token->kind == OCTAVE_TOKEN_Eof || token->kind == OCTAVE_TOKEN_Newline ||
            token->end <= token->begin) continue;
        bool added;
        int *index = intmap_put(&lex.tokens_at, (uint64_t)token->begin, &added);
        if (added) *index = (int)i;
    }
    for (size_t i = 0; i < parsed->nodes.len; ++i) {
        const OctaveAstNode *node = &parsed->nodes.items[i];
        if (node->kind == OCTAVE_NODE_Command && node->tok >= 0) {
            bool *marked = intmap_put(&lex.command_names, (uint64_t)node->tok, NULL);
            *marked = true;
        }
    }
    int status;
    for (;;) {
        OctaveLayoutLexToken token = {.mt = -1, .fix.correct_indent = -1};
        status = next_token(&lex, &token);
        if (status <= 0) break;
        array_push(out, token);
    }
    array_free(&lex.brackets);
    intmap_free(&lex.command_names);
    intmap_free(&lex.tokens_at);
    if (status < 0) return false;
    classify_assignment_lists(out);
    return true;
}
