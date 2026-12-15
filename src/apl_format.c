// mep's APL formatter: see apl_format.h.
#include "apl_format.h"

#include <ctype.h>

#include "apl_control.h"
#include "apl_lex.h"
#include "base/array.h"

typedef enum FrameKind { FRAME_TRADFN, FRAME_CONTROL, FRAME_BRACE, FRAME_GROUP } FrameKind;

typedef struct Frame {
    FrameKind kind;
    const AplControlPair *control;
    int indent;
    int body;
    int line;
} Frame;

typedef ARRAY(Frame) FrameStack;

static bool is_mid_word(StrView w) {
    return sv_eq(w, SV_LIT("ELSE")) || sv_eq(w, SV_LIT("ELSEIF")) || sv_eq(w, SV_LIT("ANDIF")) ||
           sv_eq(w, SV_LIT("ORIF")) || sv_eq(w, SV_LIT("CASE")) || sv_eq(w, SV_LIT("CASELIST"));
}

static bool is_closer(StrView w) {
    return apl_control_is_end(w) || sv_eq(w, SV_LIT("UNTIL"));
}

static Str upper_word(StrView token) {
    Str word = str_from(sv_tail(token, 1));
    for (size_t i = 0; i < word.len; i++) word.ptr[i] = (char)toupper((unsigned char)word.ptr[i]);
    return word;
}

static int leading_width(StrView line) {
    int n = 0;
    for (size_t i = 0; i < line.len; i++) {
        if (line.ptr[i] == ' ') n++;
        else if (line.ptr[i] == '\t') n += 4 - n % 4;
        else break;
    }
    return n;
}

static StrView rtrim(StrView line) {
    while (line.len) {
        const char last = line.ptr[line.len - 1];
        if (last != ' ' && last != '\t' && last != '\r' && last != '\f') break;
        line.len--;
    }
    return line;
}

static StrView comment_key(StrView comment) {
    const StrView lamp = SV_LIT("⍝");
    if (!sv_starts_with(comment, lamp)) return comment;
    size_t i = lamp.len;
    while (i < comment.len && comment.ptr[i] == ' ') i++;
    return rtrim(sv_tail(comment, i));
}

static void append_comment(Str *out, StrView comment) {
    const StrView lamp = SV_LIT("⍝");
    comment = rtrim(comment);
    if (sv_starts_with(comment, lamp) && comment.len > lamp.len) {
        const unsigned char next = (unsigned char)comment.ptr[lamp.len];
        const StrView cp = sv_sub(comment, lamp.len, (size_t)apl_utf8_len(next));
        if (next < 0x80 ? isalnum(next) != 0 : apl_is_name_start(cp)) {
            str_append(out, lamp);
            str_push(out, ' ');
            str_append(out, sv_tail(comment, lamp.len));
            return;
        }
    }
    str_append(out, comment);
}

static void rebuild(Str *out, StrView line, const AplTokens *tokens, int indent) {
    for (int i = 0; i < indent; i++) str_push(out, ' ');
    for (size_t i = 0; i < tokens->len; i++) {
        const AplToken *t = &tokens->items[i];
        if (i > 0) {
            const AplToken *p = t - 1;
            StrView gap = sv_sub(line, (size_t)p->end, (size_t)(t->col - p->end));
            if (p->kind == APL_TOK_ASSIGN || t->kind == APL_TOK_ASSIGN) gap.len = 0;
            if (p->kind == APL_TOK_DIAMOND || t->kind == APL_TOK_DIAMOND ||
                (t->kind == APL_TOK_COMMENT && gap.len == 0)) gap = SV_LIT(" ");
            for (size_t j = 0; j < gap.len; j++) str_push(out, gap.ptr[j] == '\t' ? ' ' : gap.ptr[j]);
        }
        if (t->kind == APL_TOK_COMMENT) append_comment(out, t->text);
        else str_append(out, t->text);
    }
}

static const Frame *top(const FrameStack *stack) {
    return stack->len ? &stack->items[stack->len - 1] : NULL;
}

static bool top_is(const FrameStack *stack, FrameKind kind) {
    const Frame *frame = top(stack);
    return frame && frame->kind == kind;
}

static bool contains_frame(const FrameStack *stack, FrameKind kind) {
    for (size_t i = 0; i < stack->len; i++) {
        if (stack->items[i].kind == kind) return true;
    }
    return false;
}

static bool fail(AplFormatResult *result, int line, Str message) {
    result->error_line = line;
    result->error = message;
    return false;
}

static bool handle_control(FrameStack *stack, AplFormatResult *result, const AplToken *token,
                           int indent, int unit, int line) {
    Str name = upper_word(token->text);
    const StrView word = str_view(&name);
    const AplControlPair *pair = apl_control_pair(word);
    bool ok = true;
    if (pair) {
        array_push(stack, ((Frame){FRAME_CONTROL, pair, indent, indent + unit, line}));
    } else if (is_closer(word)) {
        const Frame *opening = top(stack);
        if (!opening || opening->kind != FRAME_CONTROL) {
            ok = fail(result, line, str_printf("%.*s without a matching opening word",
                                             (int)token->text.len, token->text.ptr));
        } else {
            const bool matches = sv_eq(word, SV_LIT("UNTIL"))
                ? apl_control_matches_until(opening->control)
                : apl_control_matches_end(opening->control, word);
            if (matches) {
                stack->len--;
            } else {
                ok = fail(result, line, str_printf("%.*s does not match :%s on line %d",
                         (int)token->text.len, token->text.ptr, opening->control->open, opening->line));
            }
        }
    }
    str_free(&name);
    return ok;
}

static int line_indent(StrView line, const AplTokens *tokens, const FrameStack *stack) {
    const Frame *frame = top(stack);
    if (!frame || frame->kind == FRAME_GROUP) return leading_width(line);
    const AplToken *first = &tokens->items[0];
    if (first->kind == APL_TOK_KEYWORD && frame->kind == FRAME_CONTROL) {
        Str name = upper_word(first->text);
        const bool aligns = is_mid_word(str_view(&name)) || is_closer(str_view(&name));
        str_free(&name);
        if (aligns) return frame->indent;
    } else if ((first->kind == APL_TOK_RBRACE && frame->kind == FRAME_BRACE) ||
               (first->kind == APL_TOK_DEL && frame->kind == FRAME_TRADFN && !contains_frame(stack, FRAME_BRACE))) {
        return frame->indent;
    }
    return frame->body;
}

static bool format_line(AplFormatResult *result, StrView line, const AplTokens *tokens,
                        FrameStack *stack, int unit, int ln) {
    for (size_t i = 0; i < tokens->len; i++) {
        if (tokens->items[i].kind == APL_TOK_BAD_STRING) return fail(result, ln, str_from_cstr("unterminated string"));
    }
    if (!tokens->len) return true;
    const AplToken *first = &tokens->items[0];
    if (first->kind == APL_TOK_SYS_COMMAND ||
        (first->kind == APL_TOK_COMMENT && sv_starts_with(first->text, SV_LIT("#!")))) {
        str_append(&result->text, rtrim(line));
        return true;
    }

    const int indent = line_indent(line, tokens, stack);
    bool stmt_start = true;
    for (size_t i = 0; i < tokens->len; i++) {
        const AplToken *t = &tokens->items[i];
        const bool at_start = stmt_start;
        stmt_start = false;
        switch (t->kind) {
        case APL_TOK_DIAMOND:
            stmt_start = true;
            break;
        case APL_TOK_KEYWORD:
            if (at_start && !top_is(stack, FRAME_GROUP) && !contains_frame(stack, FRAME_BRACE)) {
                if (!handle_control(stack, result, t, indent, unit, ln)) return false;
            }
            break;
        case APL_TOK_NAME:
            if (at_start && i + 1 < tokens->len && tokens->items[i + 1].kind == APL_TOK_COLON &&
                !contains_frame(stack, FRAME_BRACE)) {
                i++;
                stmt_start = true;
            }
            break;
        case APL_TOK_DEL:
            if (i == 0 && !contains_frame(stack, FRAME_BRACE) && !top_is(stack, FRAME_GROUP)) {
                if (top_is(stack, FRAME_TRADFN)) {
                    stack->len--;
                } else if (contains_frame(stack, FRAME_TRADFN)) {
                    const Frame *b = top(stack);
                    Str message = b->kind == FRAME_CONTROL
                        ? str_printf(":%s is not closed before the ∇ on line %d", b->control->open, ln)
                        : str_printf("unclosed bracket before the ∇ on line %d", ln);
                    return fail(result, b->line, message);
                } else {
                    array_push(stack, ((Frame){FRAME_TRADFN, NULL, indent, indent + 2, ln}));
                }
                i = tokens->len;  // the rest of the ∇ line is the header (or ⍫)
            }
            break;
        case APL_TOK_LBRACE:
            array_push(stack, ((Frame){FRAME_BRACE, NULL, indent, indent + unit, ln}));
            stmt_start = true;
            break;
        case APL_TOK_LPAREN:
        case APL_TOK_LBRACKET:
            array_push(stack, ((Frame){FRAME_GROUP, NULL, indent, indent, ln}));
            break;
        case APL_TOK_RBRACE:
        case APL_TOK_RPAREN:
        case APL_TOK_RBRACKET: {
            const FrameKind want = t->kind == APL_TOK_RBRACE ? FRAME_BRACE : FRAME_GROUP;
            if (!top_is(stack, want)) {
                return fail(result, ln, str_printf("unbalanced '%.*s'", (int)t->text.len, t->text.ptr));
            }
            stack->len--;
            break;
        }
        default:
            break;
        }
    }
    rebuild(&result->text, line, tokens, indent);
    return true;
}

static bool same_tokens(StrView in, StrView out) {
    AplTokens a = apl_lex_line(in);
    AplTokens b = apl_lex_line(out);
    bool same = a.len == b.len;
    for (size_t i = 0; same && i < a.len; i++) {
        const AplToken *left = &a.items[i];
        const AplToken *right = &b.items[i];
        StrView lhs = left->text;
        StrView rhs = right->text;
        if (left->kind == APL_TOK_COMMENT &&
            sv_starts_with(lhs, SV_LIT("⍝")) && sv_starts_with(rhs, SV_LIT("⍝"))) {
            lhs = comment_key(lhs);
            rhs = comment_key(rhs);
        } else if (left->kind == APL_TOK_SYS_COMMAND) {
            lhs = rtrim(lhs);
            rhs = rtrim(rhs);
        }
        same = left->kind == right->kind && sv_eq(lhs, rhs);
    }
    apl_tokens_free(&a);
    apl_tokens_free(&b);
    return same;
}

static bool verify_tokens(AplFormatResult *result, StrView src) {
    StrView after = str_view(&result->text);
    if (!after.ptr) after = SV_LIT("");
    StrView in_line, out_line;
    int line = 0;
    while (sv_split_next(&src, '\n', &in_line)) {
        if (!sv_split_next(&after, '\n', &out_line)) {
            return fail(result, 0, str_from_cstr("internal error: the line count changed"));
        }
        if (!same_tokens(in_line, out_line)) {
            return fail(result, line + 1, str_from_cstr("formatting would change the code here; left unformatted"));
        }
        line++;
    }
    if (after.ptr) return fail(result, 0, str_from_cstr("internal error: the line count changed"));
    return true;
}

AplFormatResult apl_format(StrView src, const AplFormatOptions *options) {
    AplFormatResult result = {0};
    if (!src.ptr) src = SV_LIT("");
    const int unit = options && options->indent > 0 ? options->indent : 4;
    FrameStack stack = {0};
    StrView rest = src, line;
    int ln = 0;
    while (sv_split_next(&rest, '\n', &line)) {
        if (ln) str_push(&result.text, '\n');
        AplTokens tokens = apl_lex_line(line);
        const bool ok = format_line(&result, line, &tokens, &stack, unit, ++ln);
        apl_tokens_free(&tokens);
        if (!ok) break;
    }
    if (!result.error.len && stack.len) {
        const Frame *frame = top(&stack);
        const char *what = frame->kind == FRAME_TRADFN ? "function (∇)" : frame->kind == FRAME_BRACE ? "'{'"
                         : frame->kind == FRAME_GROUP ? "bracket" : "control structure";
        fail(&result, frame->line, str_printf("unclosed %s", what));
    }
    array_free(&stack);
    result.ok = !result.error.len && verify_tokens(&result, src);
    if (!result.ok) str_set(&result.text, src);
    return result;
}

void apl_format_result_free(AplFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (AplFormatResult){0};
}
