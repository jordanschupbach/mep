// MISS_HIT's token spacing and output rules, using Octave's native parse tree.
// Preserve Octave's print behavior by leaving added semicolons opt-in.
// Carry a line break across a deleted bracket when they share a position.
#include "octave_format_layout.h"

#include "base/mem.h"
#include "octave_format_analyze.h"

#include <ctype.h>
#include <string.h>

static bool is_ket(OctaveLayoutKind kind) {
    return kind == OCTAVE_LAYOUT_Ket || kind == OCTAVE_LAYOUT_MKet || kind == OCTAVE_LAYOUT_CKet;
}

static int count_newlines(StrView text) {
    int count = 0;
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') ++count;
    return count;
}

// Match the original strchr-based trimming, including embedded NULs.
static StrView strip_right(StrView text) {
    while (text.len && strchr(" \t\n\r\f\v", text.ptr[text.len - 1])) --text.len;
    return text;
}

static StrView strip(StrView text) {
    size_t begin = 0;
    while (begin < text.len && strchr(" \t\n\r\f\v", text.ptr[begin])) ++begin;
    return strip_right(sv_tail(text, begin));
}

static StrView join(Arena *arena, StrView first, StrView second) {
    const size_t length = first.len + second.len;
    char *buffer = arena_alloc(arena, length);
    if (first.len) memcpy(buffer, first.ptr, first.len);
    if (second.len) memcpy(buffer + first.len, second.ptr, second.len);
    return sv_make(buffer, length);
}

static bool starts_alpha(StrView text, size_t index) {
    return index < text.len && isalpha((unsigned char)text.ptr[index]) != 0;
}

static size_t skip_spaces(StrView text, size_t index) {
    while (index < text.len && text.ptr[index] == ' ') ++index;
    return index;
}

static void space_comment(OctaveLayoutLexToken *token, Arena *arena) {
    const StrView raw = token->raw;
    if (!raw.len || token->block || sv_starts_with(raw, SV_LIT("%!")) || sv_starts_with(raw, SV_LIT("%|"))) return;
    const StrView trimmed = strip(raw);
    if (sv_eq_cstr(trimmed, "%{") || sv_eq_cstr(trimmed, "%}") || sv_eq_cstr(trimmed, "#{") ||
        sv_eq_cstr(trimmed, "#}"))
        return;
    if (sv_starts_with(raw, SV_LIT("%#"))) {
        if (starts_alpha(raw, 2)) return;
        if (raw.len > 2 && raw.ptr[2] == ' ' && starts_alpha(raw, skip_spaces(raw, 2))) {
            token->raw = join(arena, SV_LIT("%#"), strip(sv_tail(raw, 2)));
            return;
        }
    }
    if (raw.len > 2 && raw.ptr[0] == '%' && raw.ptr[1] == ' ') {
        const size_t hash = skip_spaces(raw, 1);
        if (hash < raw.len && raw.ptr[hash] == '#' && starts_alpha(raw, hash + 1)) {
            token->raw = join(arena, SV_LIT("%#"), sv_tail(raw, hash + 1));
            return;
        }
    }
    size_t body = 0;
    while (body < raw.len && raw.ptr[body] == raw.ptr[0]) ++body;
    if (body < raw.len && raw.ptr[body] != ' ') {
        char *buffer = arena_alloc(arena, raw.len + 1);
        memcpy(buffer, raw.ptr, body);
        buffer[body] = ' ';
        memcpy(buffer + body + 1, raw.ptr + body, raw.len - body);
        token->raw = sv_make(buffer, raw.len + 1);
    }
}

static bool closes_after_comments(const OctaveLayoutLexTokens *tb, size_t n) {
    for (size_t i = n + 1; i < tb->len; i++) {
        const OctaveLayoutKind k = tb->items[i].kind;
        if (k == OCTAVE_LAYOUT_Comment || k == OCTAVE_LAYOUT_Newline) continue;
        return k == OCTAVE_LAYOUT_MKet || k == OCTAVE_LAYOUT_CKet;
    }
    return false;
}

static bool keyword_with_ws(StrView w) {
    static const char *const kw[] = {"case",     "catch",  "classdef",   "elseif",  "for",
                                     "function", "global", "if",         "parfor",  "persistent",
                                     "switch",   "while",  "properties", "methods", "events"};
    for (size_t i = 0; i < sizeof(kw) / sizeof(*kw); ++i)
        if (sv_eq_cstr(w, kw[i])) return true;
    return false;
}

static void spacing_rules(OctaveLayoutLexTokens *tb, int tab, Arena *arena) {
    int stmt_start = -1;
    int current_indent = 0;
    bool have_enclosing = false;
    int enclosing_level = 0;
    ARRAY(int) brackets = {0};
    const size_t n_tok = tb->len;
    for (size_t n = 0; n < n_tok; n++) {
        OctaveLayoutLexToken *token = &tb->items[n];
        OctaveLayoutLexToken *prev = n > 0 ? &tb->items[n - 1] : NULL;
        OctaveLayoutLexToken *next = n + 1 < n_tok ? &tb->items[n + 1] : NULL;
        OctaveLayoutLexToken *prev_in_line = NULL, *next_in_line = NULL;
        int ws_before = 0, ws_after = 0;
        if (prev && prev->line == token->line) {
            prev_in_line = prev;
            ws_before = token->cs - prev->ce - 1;
        }
        if (next && next->line == token->line && next->kind != OCTAVE_LAYOUT_Newline) {
            next_in_line = next;
            ws_after = next->cs - token->ce - 1;
        }
        if (token->fis) {
            if (stmt_start >= 0) {
                const OctaveLayoutLexToken *s = &tb->items[(size_t)stmt_start];
                if (s->kind == OCTAVE_LAYOUT_Keyword && octave_end_type(s->value) != OCTAVE_END_NONE) {
                    have_enclosing = false;
                } else if (s->linked && s->causes) {
                    have_enclosing = true;
                    enclosing_level = s->level;
                }
            }
            stmt_start = (int)n;
        }
        if (token->anon) continue;

        switch (token->kind) {
        case OCTAVE_LAYOUT_Comma:
        case OCTAVE_LAYOUT_Semicolon:
            token->fix.trim_before = true;
            token->fix.ws_after = true;
            if (token->fix.spurious) token->fix.del = true;
            break;
        case OCTAVE_LAYOUT_Colon:
            if (prev_in_line && prev_in_line->kind == OCTAVE_LAYOUT_Comma) {
            } else if (next_in_line && next_in_line->kind == OCTAVE_LAYOUT_Continuation) {
                if (prev_in_line && ws_before > 0) token->fix.trim_before = true;
            } else if ((prev_in_line && ws_before > 0) || (next_in_line && ws_after > 0)) {
                token->fix.trim_before = true;
                token->fix.trim_after = true;
            }
            break;
        case OCTAVE_LAYOUT_Assignment:
            token->fix.ws_before = true;
            token->fix.ws_after = true;
            break;
        case OCTAVE_LAYOUT_Bra:
        case OCTAVE_LAYOUT_ABra:
        case OCTAVE_LAYOUT_MBra:
            if (next_in_line && ws_after > 0 && next_in_line->kind != OCTAVE_LAYOUT_Continuation)
                token->fix.trim_after = true;
            break;
        case OCTAVE_LAYOUT_Ket:
        case OCTAVE_LAYOUT_AKet:
        case OCTAVE_LAYOUT_MKet:
            if (prev_in_line && ws_before > 0) token->fix.trim_before = true;
            break;
        case OCTAVE_LAYOUT_Keyword: {
            // (not before a `,` or `;`, which wants no space before it: `case, "x"`)
            if (keyword_with_ws(token->value) && next_in_line && ws_after == 0 &&
                next_in_line->kind != OCTAVE_LAYOUT_Comma && next_in_line->kind != OCTAVE_LAYOUT_Semicolon)
                token->fix.ws_after = true;
            if (sv_eq_cstr(token->value, "function")) {
                size_t fstart = n;
                OctaveLayoutLexToken *fstart_prev = prev;
                for (size_t i = n; i-- > 0;) {
                    if (tb->items[i].kind == OCTAVE_LAYOUT_Comment && tb->items[i].fil) {
                        fstart = i;
                        fstart_prev = i > 0 ? &tb->items[i - 1] : NULL;
                    } else if (tb->items[i].kind == OCTAVE_LAYOUT_Newline && count_newlines(tb->items[i].raw) == 1) {
                    } else {
                        break;
                    }
                }
                if (fstart_prev && !(fstart_prev->line + 1 < tb->items[fstart].line))
                    fstart_prev->fix.add_newline = true;
            }
            if (token->fn_end) {
                size_t true_end = n;
                OctaveLayoutLexToken *true_end_nl = NULL;
                OctaveLayoutLexToken *true_end_next = NULL;
                for (size_t i = n + 1; i < n_tok; i++) {
                    if (tb->items[i].kind == OCTAVE_LAYOUT_Newline) {
                        true_end_nl = &tb->items[i];
                        break;
                    } else if (tb->items[i].line == token->line) {
                        true_end = i;
                    } else {
                        break;
                    }
                }
                for (size_t i = true_end + 1; i < n_tok; i++) {
                    if (tb->items[i].kind != OCTAVE_LAYOUT_Newline) {
                        true_end_next = &tb->items[i];
                        break;
                    }
                }
                if (true_end_next && !(tb->items[true_end].line + 1 < true_end_next->line)) {
                    if (true_end_nl)
                        true_end_nl->fix.add_newline = true;
                    else
                        tb->items[true_end].fix.add_newline = true;
                }
            }
            break;
        }
        case OCTAVE_LAYOUT_Comment:
            space_comment(token, arena);
            if (prev_in_line && ws_before == 0) token->fix.ws_before = true;
            break;
        case OCTAVE_LAYOUT_Continuation:
            if (prev_in_line && ws_before == 0) token->fix.ws_before = true;
            // A blank line ends the statement anyway, so the `...` is useless. A comment line
            // does not end it in Octave (it does in MATLAB, MISS_HIT's language): there the
            // `...` only goes when the statement has already ended.
            if (next && (next->kind == OCTAVE_LAYOUT_Newline ||
                         (next->kind == OCTAVE_LAYOUT_Comment &&
                          ((prev && prev->fix.statement_terminator) || closes_after_comments(tb, n))))) {
                token->fix.replace_with_newline = true;
            } else if (prev && prev->fix.statement_terminator) {
                token->fix.del = true;
            }
            break;
        case OCTAVE_LAYOUT_Operator:
            if (token->fix.unary) {
                // Octave's postfix `++`/`--` sit against their operand like a transpose.
                if (prev_in_line && ws_before > 0 && token->fix.postfix) {
                    token->fix.trim_before = true;
                } else if (next_in_line && ws_after > 0 && !token->fix.postfix &&
                           next_in_line->kind != OCTAVE_LAYOUT_Continuation) {
                    token->fix.trim_after = true;
                }
            } else if (token->fix.binary) {
                if (sv_eq_cstr(token->value, ".^") || sv_eq_cstr(token->value, "^")) {
                    if ((prev_in_line && ws_before > 0) || (next_in_line && ws_after > 0)) {
                        token->fix.trim_before = true;
                        // (a `...` keeps its space, or the next run would put it back)
                        if (!next_in_line || next_in_line->kind != OCTAVE_LAYOUT_Continuation)
                            token->fix.trim_after = true;
                    }
                } else if ((prev_in_line && ws_before == 0) || (next_in_line && ws_after == 0)) {
                    token->fix.ws_before = true;
                    token->fix.ws_after = true;
                }
            }
            break;
        case OCTAVE_LAYOUT_Newline:
            if (n == 0) token->fix.del = true;
            break;
        default:
            break;
        }

        if (token->fix.flag_continuations && next_in_line && next_in_line->kind == OCTAVE_LAYOUT_Continuation) {
            token->fix.add_newline = false;
            next_in_line->fix.replace_with_newline = true;
        }

        if (token->kind != OCTAVE_LAYOUT_Newline && token->fil && !(token->block && !sv_eq_cstr(token->value, "{"))) {
            int offset = 0;
            if (token->fis) {
                if (token->linked)
                    current_indent = token->level;
                else if (have_enclosing)
                    current_indent = enclosing_level + 1;
                offset = 0;
            } else if (brackets.len) {
                const OctaveLayoutLexToken *b = &tb->items[(size_t)brackets.items[brackets.len - 1]];
                const int start_cs = stmt_start >= 0 ? tb->items[(size_t)stmt_start].cs : 0;
                offset = (b->fix.correct_indent >= 0 ? b->fix.correct_indent : b->cs) - start_cs;
                if (!is_ket(token->kind)) offset += 1;
            } else {
                const int start_cs = stmt_start >= 0 ? tb->items[(size_t)stmt_start].cs : 0;
                offset = token->cs - start_cs;
                if (offset <= 0) offset = tab / 2;
            }
            token->fix.correct_indent = tab * current_indent + offset;
        }

        if (token->kind == OCTAVE_LAYOUT_MBra || token->kind == OCTAVE_LAYOUT_CBra ||
            token->kind == OCTAVE_LAYOUT_Bra) {
            array_push(&brackets, (int)n);
        } else if (is_ket(token->kind)) {
            if (brackets.len) --brackets.len;
        }
    }
    array_free(&brackets);
}

static void fixup_space(OctaveLayoutLexToken *token, bool before) {
    const OctaveLayoutKind kind = token->kind;
    if (before) {
        if (kind == OCTAVE_LAYOUT_Bra || kind == OCTAVE_LAYOUT_CBra || kind == OCTAVE_LAYOUT_MBra) {
            token->fix.trim_after = true;
        } else {
            if (kind == OCTAVE_LAYOUT_Semicolon || kind == OCTAVE_LAYOUT_Comma) token->fix.ws_after = true;
            token->fix.maxgap_after = true;
        }
    } else if (is_ket(kind)) {
        token->fix.trim_before = true;
    } else {
        if (kind == OCTAVE_LAYOUT_Semicolon || kind == OCTAVE_LAYOUT_Comma) token->fix.trim_before = true;
        token->fix.maxgap_before = true;
    }
}

static void apply_fix(OctaveLayoutLexToken *token, Arena *arena) {
    if (token->fix.change_to_semicolon) {
        token->kind = OCTAVE_LAYOUT_Semicolon;
        token->raw = token->value = SV_LIT(";");
        token->fix.trim_before = true;
    } else if (token->fix.replace_with_newline) {
        token->fix.replace_with_newline = false;
        if (!token->value.len) {
            token->kind = OCTAVE_LAYOUT_Newline;
            token->raw = token->value = SV_LIT("\n");
        } else {
            token->kind = OCTAVE_LAYOUT_Comment;
            size_t body = 0;
            while (body < token->value.len && token->value.ptr[body] == '%') ++body;
            token->value = strip(sv_tail(token->value, body));
            token->raw = join(arena, SV_LIT("% "), token->value);
            token->fix.add_newline = true;
        }
    }
}

static void apply_fixes(OctaveLayoutLexTokens *tokens, int tab, Arena *arena) {
    bool deleted = false, next_fil = false, next_fis = false;
    size_t kept = 0;
    for (size_t i = 0; i < tokens->len; ++i) {
        OctaveLayoutLexToken token = tokens->items[i];
        if (token.fix.del) {
            deleted = true;
            next_fil = token.fil;
            next_fis = token.fis;
            if (kept) {
                OctaveLayoutLexToken *prev = &tokens->items[kept - 1];
                fixup_space(prev, true);
                if (token.fix.add_semicolon_after) prev->fix.add_semicolon_after = true;
                if (token.fix.add_newline) prev->fix.add_newline = true;
            }
        } else if (!token.anon) {
            apply_fix(&token, arena);
            if (deleted) {
                fixup_space(&token, false);
                token.fil = next_fil;
                token.fis = next_fis;
                deleted = false;
                if (token.fis && token.linked) token.fix.correct_indent = token.level * tab;
            }
            tokens->items[kept++] = token;
        }
    }
    tokens->len = kept;
}

static void insert_newlines(const OctaveLayoutLexTokens *input, OctaveLayoutLexTokens *output, int tab, Arena *arena) {
    bool newline_added = false;
    int shift = 0, block_indent = 0;
    for (size_t i = 0; i < input->len; ++i) {
        OctaveLayoutLexToken token = input->items[i];
        token.line += shift;
        if (token.fis && token.linked) block_indent = token.level;
        if (newline_added) {
            newline_added = false;
            token.fil = token.fis = true;
            const OctaveLayoutLexToken *prev = i ? &input->items[i - 1] : NULL;
            if (token.linked)
                token.fix.correct_indent = token.level * tab;
            else if (prev && prev->linked && !prev->causes)
                token.fix.correct_indent = prev->level * tab;
            else
                token.fix.correct_indent = block_indent * tab;
        }
        if (token.fix.add_newline && token.kind == OCTAVE_LAYOUT_Newline) {
            token.raw = join(arena, token.raw, SV_LIT("\n"));
        }
        array_push(output, token);
        if (token.fix.add_newline) {
            ++shift;
            if (token.kind != OCTAVE_LAYOUT_Newline) {
                newline_added = true;
                const OctaveLayoutLexToken newline = {.kind = OCTAVE_LAYOUT_Newline,
                                                      .raw = SV_LIT("\n"),
                                                      .line = token.line,
                                                      .cs = token.cs,
                                                      .ce = token.ce,
                                                      .anon = true,
                                                      .mt = -1,
                                                      .fix.correct_indent = -1};
                array_push(output, newline);
            }
        }
    }
}

static void merge_newlines(OctaveLayoutLexTokens *tokens, Arena *arena) {
    size_t kept = 0;
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLayoutLexToken token = tokens->items[i];
        if (kept && tokens->items[kept - 1].kind == OCTAVE_LAYOUT_Newline && token.kind == OCTAVE_LAYOUT_Newline) {
            OctaveLayoutLexToken *prev = &tokens->items[kept - 1];
            if (token.raw.len == 1 && prev->raw.len == 1) prev->raw = join(arena, prev->raw, SV_LIT("\n"));
        } else {
            tokens->items[kept++] = token;
        }
    }
    tokens->len = kept;
}

static void replay(const OctaveLayoutLexTokens *tokens, Str *text) {
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLayoutLexToken *token = &tokens->items[i];
        const OctaveLayoutLexToken *next = i + 1 < tokens->len ? &tokens->items[i + 1] : NULL;
        if (token->fil) {
            const int indent = token->fix.correct_indent >= 0 ? token->fix.correct_indent : token->cs;
            for (int space = 0; space < indent; ++space) str_push(text, ' ');
        }
        if (token->kind == OCTAVE_LAYOUT_Newline) {
            const int amount = next ? count_newlines(token->raw) : 0;
            for (int lines = 0; lines < amount && lines < 2; ++lines) str_push(text, '\n');
        } else {
            str_append(text, strip_right(token->raw));
            if (token->kind == OCTAVE_LAYOUT_Continuation) str_push(text, '\n');
        }
        if (token->fix.add_semicolon_after) str_push(text, ';');
        if (next && next->line == token->line && next->kind != OCTAVE_LAYOUT_Newline) {
            int gap = next->cs - (token->ce + 1);
            if (token->fix.ws_after || next->fix.ws_before) {
                if (gap < 1) gap = 1;
            } else if (token->fix.trim_after || next->fix.trim_before) {
                gap = 0;
            }
            if ((token->fix.maxgap_after || next->fix.maxgap_before) && next->kind != OCTAVE_LAYOUT_Comment && gap > 1)
                gap = 1;
            for (int space = 0; space < gap; ++space) str_push(text, ' ');
        }
    }
    str_push(text, '\n');
}

bool octave_format_layout(StrView source, const OctaveParseResult *parsed, bool add_semicolons, int tab, Str *text,
                          Str *error) {
    OctaveLayoutLexTokens tokens = {0}, output = {0};
    const bool ok = octave_layout_lex(source, parsed, &tokens, error);
    if (ok) {
        Arena arena;
        arena_init(&arena);
        octave_layout_analyze(parsed, &tokens, add_semicolons);
        spacing_rules(&tokens, tab, &arena);
        apply_fixes(&tokens, tab, &arena);
        insert_newlines(&tokens, &output, tab, &arena);
        merge_newlines(&output, &arena);
        replay(&output, text);
        arena_free(&arena);
    }
    array_free(&output);
    array_free(&tokens);
    return ok;
}
