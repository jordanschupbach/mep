#include "ocaml_format_indent.h"

#include "ocaml_format_render.h"

typedef enum FrameKind {
    FK_TOP, FK_BRACKET, FK_BLOCK, FK_LET, FK_LET_BODY, FK_LET_IN, FK_ASSIGN, FK_TYPE, FK_TYPE_BODY,
    FK_ITEM, FK_MATCH, FK_ARMS, FK_ARM_BODY, FK_FUN, FK_FUN_BODY, FK_IF, FK_THEN, FK_ELSE, FK_LOOP, FK_DO,
} FrameKind;

typedef struct Frame {
    FrameKind k;
    int base, inner, cont, open_col;
    bool has_content, aligned, same_line, bar;
    int bar_col;
    const char *closer;
} Frame;

typedef ARRAY(Frame) Frames;

typedef struct PendingComment {
    size_t line;
    int attach;
} PendingComment;

typedef struct IndentState {
    Frames frames;
    ARRAY(PendingComment) pending;
} IndentState;

static bool is_kw(const OcamlToken *token, const char *word) {
    return token->kind == OCAML_TOKEN_KEYWORD && sv_eq_cstr(token->text, word);
}

static bool is_punct(const OcamlToken *token, const char *word) {
    return (token->kind == OCAML_TOKEN_PUNCT || token->kind == OCAML_TOKEN_OP) && sv_eq_cstr(token->text, word);
}

static bool is_let(const OcamlToken *token) {
    return token->kind == OCAML_TOKEN_KEYWORD && sv_starts_with(token->text, SV_LIT("let"));
}

static bool is_and(const OcamlToken *token) {
    return token->kind == OCAML_TOKEN_KEYWORD && sv_starts_with(token->text, SV_LIT("and"));
}

static bool is_operand_end(const OcamlToken *token) {
    return ocaml_operand_end(token->kind, token->text);
}

static bool is_infix(const OcamlToken *token) {
    if (ocaml_binary_op(token->kind, token->text)) return true;
    return is_kw(token, "mod") || is_kw(token, "land") || is_kw(token, "lor") || is_kw(token, "lxor") ||
           is_kw(token, "lsl") || is_kw(token, "lsr") || is_kw(token, "asr") || is_kw(token, "or");
}

static bool is_close(const OcamlToken *token) {
    return ocaml_close_bracket(token->kind, token->text);
}

static bool is_item(const OcamlToken *token) {
    if (token->kind != OCAML_TOKEN_KEYWORD) return false;
    if (is_let(token)) return true;
    static const char *const words[] = {
        "type", "module", "open", "include", "exception", "external", "val",
        "class", "method", "inherit", "initializer",
    };
    for (size_t i = 0; i < sizeof words / sizeof *words; ++i) {
        if (sv_eq_cstr(token->text, words[i])) return true;
    }
    return false;
}

static bool is_new_item(const OcamlToken *previous) {
    return !previous || is_operand_end(previous) || is_punct(previous, ";;") || ocaml_format_block_open(previous);
}

static size_t block_index(const Frames *frames) {
    for (size_t i = frames->len; i-- > 0;) {
        FrameKind kind = frames->items[i].k;
        if (kind == FK_BLOCK || kind == FK_TOP) return i;
    }
    return 0;
}

#define FRAME_BIT(kind) (UINT32_C(1) << (kind))

// Find the nearest matching frame without crossing a bracket or a block.
static int find_frame(const Frames *frames, uint32_t kinds) {
    for (size_t i = frames->len; i-- > 0;) {
        FrameKind kind = frames->items[i].k;
        if (kinds & FRAME_BIT(kind)) return (int)i;
        if (kind == FK_BRACKET || kind == FK_BLOCK || kind == FK_TOP) return -1;
    }
    return -1;
}

static void pop_to(Frames *frames, size_t index) {
    frames->len = index + 1;
}

static int match_closer(const Frames *frames, const OcamlToken *token) {
    for (size_t i = frames->len; i-- > 1;) {
        const Frame *frame = &frames->items[i];
        if (frame->k == FK_BRACKET) return sv_eq_cstr(token->text, frame->closer) ? (int)i : -2;
        if (frame->k == FK_BLOCK) return -2;
    }
    return -1;
}

static int match_end(const Frames *frames) {
    for (size_t i = frames->len; i-- > 1;) {
        FrameKind kind = frames->items[i].k;
        if (kind == FK_BLOCK) return (int)i;
        if (kind == FK_BRACKET) return -2;
    }
    return -1;
}

static void push_frame(Frames *frames, FrameKind kind, int base, int inner) {
    Frame frame = {.k = kind, .base = base, .inner = inner};
    array_push(frames, frame);
}

    // The indentation of a line whose first code token is t (frames not yet updated for t).
static int indent_for(const Frames *frames, const OcamlToken *prev, const OcamlToken *t, int step) {
    const Frame *f = &array_last(frames);
    if (is_close(t)) {
        const int i = match_closer(frames, t);
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "end")) {
        const int i = match_end(frames);
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "done")) {
        const int i = find_frame(frames, FRAME_BIT(FK_DO));
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "in")) {
        const int i = find_frame(frames, FRAME_BIT(FK_LET) | FRAME_BIT(FK_LET_BODY));
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "then")) {
        const int i = find_frame(frames, FRAME_BIT(FK_IF));
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "else")) {
        const int i = find_frame(frames, FRAME_BIT(FK_THEN) | FRAME_BIT(FK_IF));
        return i >= 0 ? frames->items[i].base : f->inner;
    }
    if (is_kw(t, "with")) {
        const int i = find_frame(frames, FRAME_BIT(FK_MATCH));
        if (i >= 0) return frames->items[i].base;
    }
    if (is_kw(t, "do")) {
        const int i = find_frame(frames, FRAME_BIT(FK_LOOP));
        if (i >= 0) return frames->items[i].base;
    }
    if (is_and(t)) {
        const int i = find_frame(frames, FRAME_BIT(FK_LET) | FRAME_BIT(FK_LET_BODY) | FRAME_BIT(FK_TYPE) | FRAME_BIT(FK_TYPE_BODY));
        if (i >= 0) return frames->items[i].base;
    }
    if (is_punct(t, "|")) {
        const int i = find_frame(frames, FRAME_BIT(FK_ARMS) | FRAME_BIT(FK_TYPE_BODY));
        if (i >= 0) {
            const Frame *x = &frames->items[i];
            return x->k == FK_ARMS ? x->base : x->inner;
        }
        if (f->k == FK_BRACKET) return f->open_col;
    }
    if (is_punct(t, ";;") || is_punct(t, "[@@@")) return frames->items[block_index(frames)].inner;
    if (is_punct(t, "[@@")) {
        // An item attribute lines up with its item.
        const int i = find_frame(frames, FRAME_BIT(FK_LET) | FRAME_BIT(FK_LET_BODY) | FRAME_BIT(FK_TYPE) | FRAME_BIT(FK_TYPE_BODY) | FRAME_BIT(FK_ITEM));
        return i >= 0 ? frames->items[i].base : frames->items[block_index(frames)].inner;
    }
    if (is_item(t) && is_new_item(prev)) return frames->items[block_index(frames)].inner;
    if (f->k == FK_BRACKET && (is_punct(t, ";") || is_punct(t, ","))) return f->open_col;
    // A GADT constructor's type continues four in from its `|`.
    if (f->k == FK_TYPE_BODY && f->bar) return f->bar_col + 2 * step;
    if (is_infix(t) && prev && is_operand_end(prev))
        return (f->k == FK_BRACKET && f->same_line) ? f->open_col : f->inner;
    if (prev && (is_operand_end(prev) || is_kw(prev, "lazy") || is_kw(prev, "assert")) && f->has_content) return f->cont;
    return f->inner;
}

static bool compute_indents(IndentState *state, OcamlSpacing *spacing, const OcamlToken *tokens, int step,
                            int *columns, unsigned char *binding_eq, unsigned char *body_arrow,
                            Str *error, int *error_line) {
    Frames *frames = &state->frames;
    push_frame(frames, FK_TOP, 0, 0);
    const OcamlToken *prev = NULL;

    for (size_t li = 0; li < spacing->lines.len; ++li) {
        OcamlFormatLine *line = &spacing->lines.items[li];
        const OcamlToken *first_code = NULL;
        for (size_t k = line->start; k < line->end; ++k) {
            if (tokens[k].kind != OCAML_TOKEN_COMMENT) {
                first_code = &tokens[k];
                break;
            }
        }
        if (line->keep_indent) {
            line->indent = line->original_indent;
        } else if (first_code == NULL && line->blank_before == 0 && li > 0 && spacing->lines.items[li - 1].indent >= 0 &&
                   !spacing->lines.items[li - 1].keep_indent && array_last(frames).k == FK_TYPE_BODY &&
                   is_punct(&tokens[spacing->lines.items[li - 1].start], "|")) {
            // A comment right under a constructor documents it: ocamlformat's place for a doc
            // comment, or for any comment inside a constructor's type (after `:`, `->`, `*`); a
            // plain comment only when another constructor follows.
            const bool doc = sv_starts_with(tokens[line->start].text, SV_LIT("(**"));
            const int bar_indent = spacing->lines.items[li - 1].indent;
            if (doc || (prev && !is_operand_end(prev))) {
                line->indent = bar_indent + 2 * step;
            } else {
                PendingComment pending = {li, bar_indent + step};
                array_push(&state->pending, pending);
                line->indent = -1;
            }
        } else if (first_code == NULL) {
            // Decided by the next code line.
            PendingComment pending = {li, -1};
            array_push(&state->pending, pending);
            line->indent = -1;
        } else {
            const OcamlToken *first = first_code;
            line->indent = indent_for(frames, prev, first, step);
            if (line->indent < 0) line->indent = 0;
            // Comment lines before this one take its indentation, unless it closes something:
            // then the indentation of what it closes.
            int closed_inner = -1;
            if (is_close(first)) {
                const int i = match_closer(frames, first);
                if (i >= 0) closed_inner = frames->items[i].inner;
            } else if (is_kw(first, "end")) {
                const int i = match_end(frames);
                if (i >= 0) closed_inner = frames->items[i].inner;
            } else if (is_kw(first, "done")) {
                const int i = find_frame(frames, FRAME_BIT(FK_DO));
                if (i >= 0) closed_inner = frames->items[i].inner;
            }
            for (size_t p = 0; p < state->pending.len; ++p) {
                const PendingComment *pending = &state->pending.items[p];
                spacing->lines.items[pending->line].indent = pending->attach >= 0 && is_punct(first, "|") ? pending->attach :
                                                              closed_inner >= 0 ? closed_inner : line->indent;
            }
            array_clear(&state->pending);
        }
        // Walk the line's tokens: columns, then the frame machine.
        int col = line->indent;
        const int line_indent = line->keep_indent ? line->original_indent : (line->indent >= 0 ? line->indent : 0);
        bool first_on_line = true;
        for (size_t k = line->start; k < line->end; ++k) {
            const OcamlToken *t = &tokens[k];
            if (k > line->start) col = ocaml_format_end_column(&tokens[k - 1], columns[k - 1]) + (int)spacing->gaps[k].len;
            columns[k] = col;
            if (line->indent < 0 || t->kind == OCAML_TOKEN_COMMENT) continue;
            bool is_first = first_on_line;
            first_on_line = false;
            if (t->kind == OCAML_TOKEN_DIRECTIVE) continue;

            // 1. Tokens that close or switch frames.
            if (is_close(t)) {
                const int i = match_closer(frames, t);
                if (i < 0) {
                    str_set(error, SV_LIT("unbalanced `"));
                    str_append(error, t->text);
                    str_push(error, '`');
                    *error_line = t->line + 1;
                    return false;
                }
                pop_to(frames, (size_t)(i - 1));
                prev = t;
                continue;
            }
            if (is_kw(t, "end")) {
                const int i = match_end(frames);
                if (i < 0) {
                    str_set(error, SV_LIT("`end` without a matching `begin`/`struct`/`sig`/`object`"));
                    *error_line = t->line + 1;
                    return false;
                }
                pop_to(frames, (size_t)(i - 1));
                prev = t;
                continue;
            }
            if (is_kw(t, "done")) {
                const int i = find_frame(frames, FRAME_BIT(FK_DO));
                if (i >= 0) pop_to(frames, (size_t)(i - 1));
                prev = t;
                continue;
            }
            if (is_kw(t, "in")) {
                const int i = find_frame(frames, FRAME_BIT(FK_LET) | FRAME_BIT(FK_LET_BODY));
                if (i >= 0) {
                    // The body after `in` reaches as far as it can (`let ... in a; b` is one
                    // body): a LetIn frame keeps `;` from closing an enclosing `then`/`else`.
                    const int base = frames->items[i].base;
                    pop_to(frames, (size_t)(i - 1));
                    if (!(array_last(frames).k == FK_LET_IN && array_last(frames).base == base)) {
                        Frame n = {0};
                        n.k = FK_LET_IN;
                        n.base = base;
                        n.inner = base;
                        array_push(frames, n);
                    }
                }
                prev = t;
                continue;
            }
            if (is_punct(t, ";;")) {
                pop_to(frames, block_index(frames));
                prev = t;
                continue;
            }
            if (is_kw(t, "then")) {
                const int i = find_frame(frames, FRAME_BIT(FK_IF));
                if (i >= 0) {
                    pop_to(frames, (size_t)(i));
                    array_last(frames).k = FK_THEN;
                    array_last(frames).inner = array_last(frames).base + step;
                    array_last(frames).has_content = false;
                }
                prev = t;
                continue;
            }
            if (is_kw(t, "else")) {
                const int i = find_frame(frames, FRAME_BIT(FK_THEN) | FRAME_BIT(FK_IF));
                if (i >= 0) {
                    pop_to(frames, (size_t)(i));
                    array_last(frames).k = FK_ELSE;
                    array_last(frames).inner = array_last(frames).base + step;
                    array_last(frames).has_content = false;
                }
                prev = t;
                continue;
            }
            if (is_kw(t, "with")) {
                const int i = find_frame(frames, FRAME_BIT(FK_MATCH));
                if (i >= 0) {
                    pop_to(frames, (size_t)(i));
                    Frame *f = &array_last(frames);
                    f->k = FK_ARMS;
                    f->inner = f->base;
                    f->has_content = false;
                    prev = t;
                    continue;
                }
            }
            if (is_kw(t, "do")) {
                const int i = find_frame(frames, FRAME_BIT(FK_LOOP));
                if (i >= 0) {
                    pop_to(frames, (size_t)(i));
                    array_last(frames).k = FK_DO;
                    array_last(frames).inner = array_last(frames).base + step;
                    array_last(frames).has_content = false;
                    prev = t;
                    continue;
                }
            }
            if (is_and(t)) {
                const int i = find_frame(frames, FRAME_BIT(FK_LET) | FRAME_BIT(FK_LET_BODY) | FRAME_BIT(FK_TYPE) | FRAME_BIT(FK_TYPE_BODY));
                if (i >= 0) {
                    pop_to(frames, (size_t)(i));
                    Frame *f = &array_last(frames);
                    f->k = (f->k == FK_TYPE_BODY || f->k == FK_TYPE) ? FK_TYPE : FK_LET;
                    f->inner = f->base + step;
                    f->has_content = false;
                    f->bar = false;
                    prev = t;
                    continue;
                }
            }
            if (is_punct(t, ";")) {
                while (array_last(frames).k == FK_IF || array_last(frames).k == FK_THEN || array_last(frames).k == FK_ELSE ||
                       array_last(frames).k == FK_ASSIGN)
                    --frames->len;
                prev = t;
                continue;
            }
            if (is_punct(t, "|")) {
                const int i = find_frame(frames, FRAME_BIT(FK_ARMS));
                if (i >= 0 && array_last(frames).k != FK_ARMS) {
                    // A new arm: close the previous arm's body.
                    bool through_body = false;
                    for (size_t q = (size_t)i + 1; q < frames->len; q++)
                        if (frames->items[q].k == FK_ARM_BODY) through_body = true;
                    if (through_body) pop_to(frames, (size_t)(i));
                }
            }
            if ((is_item(t) || is_punct(t, "[@@@")) && is_new_item(prev)) pop_to(frames, block_index(frames));
            if (is_punct(t, "|") && array_last(frames).k == FK_ARMS) array_last(frames).bar = true;
            if (is_punct(t, "|") && array_last(frames).k == FK_TYPE_BODY) {
                array_last(frames).bar = true;
                array_last(frames).bar_col = col;
            }

            // 2. Content of the enclosing frame.
            Frame *f = &array_last(frames);
            if (!f->has_content) {
                f->has_content = true;
                if (is_first) {
                    f->cont = f->inner + step;
                } else if (f->aligned) {
                    f->inner = col;
                    f->cont = col + step;
                    f->same_line = true;
                } else {
                    f->cont = f->inner;
                }
            }
            const int anchor = is_first ? col : array_last(frames).inner;

            // 3. Openers.
            const char *closer = t->kind == OCAML_TOKEN_PUNCT ? ocaml_bracket_closer(t->text) : NULL;
            if (closer) {
                Frame n = {0};
                n.k = FK_BRACKET;
                n.base = line_indent;
                n.inner = line_indent + step;
                // `| p -> (` : the parenthesised body sits where the arm's body would.
                if (array_last(frames).k == FK_ARM_BODY && prev && is_punct(prev, "->")) n.inner = array_last(frames).inner;
                n.open_col = col;
                n.aligned = true;
                n.closer = closer;
                array_push(frames, n);
            } else if (ocaml_format_block_open(t)) {
                push_frame(frames, FK_BLOCK, line_indent, line_indent + step);
            } else if (is_let(t) || is_kw(t, "method") || is_kw(t, "class")) {
                // A binding's head continues four columns in (`let f a b\n    c =`).
                push_frame(frames, FK_LET, anchor, anchor + 2 * step);
            } else if (is_kw(t, "module")) {
                // `let module M = ...` is the `let`'s; `(module M : S)` is a value.
                if (!(prev && (is_let(prev) || is_punct(prev, "(") || is_punct(prev, ":") || is_punct(prev, "["))))
                    push_frame(frames, FK_LET, anchor, anchor + 2 * step);
            } else if (is_kw(t, "type") && prev && (is_kw(prev, "module") || is_kw(prev, "class"))) {
                // `module type S = ...`: part of the module's frame.
            } else if (is_kw(t, "type") && (is_new_item(prev) || array_last(frames).k == FK_BLOCK || array_last(frames).k == FK_TOP)) {
                push_frame(frames, FK_TYPE, anchor, anchor + step);
            } else if (is_item(t) && (is_new_item(prev) || array_last(frames).k == FK_BLOCK || array_last(frames).k == FK_TOP) &&
                       !(prev && is_let(prev))) {
                push_frame(frames, FK_ITEM, anchor, anchor + step);
            } else if ((is_punct(t, ":=") || is_punct(t, "<-")) && array_last(frames).k != FK_TYPE) {
                // `r :=\n  value`: the value two in from the assignment's line, up to the `;`.
                push_frame(frames, FK_ASSIGN, line_indent, line_indent + step);
            } else if (is_punct(t, "=") || is_punct(t, "+=") || is_punct(t, ":=")) {
                Frame *g = &array_last(frames);
                if ((g->k == FK_LET && sv_eq_cstr(t->text, "=")) || g->k == FK_TYPE) {
                    g->k = g->k == FK_TYPE ? FK_TYPE_BODY : FK_LET_BODY;
                    g->inner = g->base + step;
                    g->has_content = false;
                    g->bar = false;
                    binding_eq[k] = true;
                }
            } else if (is_kw(t, "match") || is_kw(t, "try")) {
                // `begin match x with` lines its arms (and `with`) up with the `begin`.
                const int base = (!is_first && prev && is_kw(prev, "begin") && array_last(frames).k == FK_BLOCK)
                                     ? array_last(frames).base : anchor;
                push_frame(frames, FK_MATCH, base, base + step);
                if (is_kw(t, "match")) array_last(frames).bar = false;
            } else if (is_kw(t, "function")) {
                // `(function` puts its arms two in from the parenthesis.
                const int base = (!is_first && prev && is_punct(prev, "(") && array_last(frames).k == FK_BRACKET)
                                     ? array_last(frames).open_col + step : anchor;
                push_frame(frames, FK_ARMS, base, base);
            } else if (is_kw(t, "fun")) {
                push_frame(frames, FK_FUN, anchor, anchor + step);
            } else if (is_kw(t, "if")) {
                if (prev && is_kw(prev, "else") && array_last(frames).k == FK_ELSE && !is_first) {
                    const int base = array_last(frames).base;
                    --frames->len;
                    push_frame(frames, FK_IF, base, base + step);
                } else {
                    // `begin if c then` lines its `else` up with the `begin`.
                    const int base = (!is_first && prev && is_kw(prev, "begin") && array_last(frames).k == FK_BLOCK)
                                         ? array_last(frames).base : anchor;
                    push_frame(frames, FK_IF, base, base + step);
                }
            } else if (is_kw(t, "for") || is_kw(t, "while")) {
                push_frame(frames, FK_LOOP, anchor, anchor + step);
            } else if (is_punct(t, "->")) {
                Frame *g = &array_last(frames);
                if (g->k == FK_ARMS) {
                    // `| P ->` bodies go four in from the bar; a first arm written without
                    // one (`with Not_found ->`) two in from its line.
                    const int body = g->bar ? g->base + 2 * step : line_indent + step;
                    g->bar = false;
                    push_frame(frames, FK_ARM_BODY, g->base, body);
                    body_arrow[k] = true;
                } else if (g->k == FK_FUN) {
                    g->k = FK_FUN_BODY;
                    g->inner = line_indent + step;
                    g->has_content = false;
                    body_arrow[k] = true;
                }
            }
            prev = t;
        }
    }
    // Trailing comment lines take the enclosing block's indentation.
    for (size_t p = 0; p < state->pending.len; ++p) {
        spacing->lines.items[state->pending.items[p].line].indent = frames->items[block_index(frames)].inner;
    }
    for (size_t i = 1; i < frames->len; ++i) {
        const Frame *frame = &frames->items[i];
        if (frame->k == FK_BRACKET) {
            str_set(error, SV_LIT("unclosed `(`-style bracket (expected `"));
            str_append_cstr(error, frame->closer);
            str_append_cstr(error, "`)");
        } else if (frame->k == FK_BLOCK) {
            str_set(error, SV_LIT("unclosed `begin`/`struct`/`sig`/`object` (expected `end`)"));
        } else {
            continue;
        }
        *error_line = 0;
        return false;
    }
    for (size_t i = 0; i < spacing->lines.len; ++i) {
        OcamlFormatLine *line = &spacing->lines.items[i];
        if (line->indent < 0) line->indent = 0;
        int col = line->indent;
        for (size_t k = line->start; k < line->end; ++k) {
            if (k > line->start) col = ocaml_format_end_column(&tokens[k - 1], columns[k - 1]) + (int)spacing->gaps[k].len;
            columns[k] = col;
        }
    }
    return true;
}

bool ocaml_format_indent(OcamlSpacing *spacing, const OcamlToken *tokens, size_t count, int step,
                         int *columns, unsigned char *binding_eq, unsigned char *body_arrow,
                         Str *error, int *error_line) {
    IndentState state = {0};
    memset(columns, 0, count * sizeof *columns);
    memset(binding_eq, 0, count * sizeof *binding_eq);
    memset(body_arrow, 0, count * sizeof *body_arrow);
    bool ok = compute_indents(&state, spacing, tokens, step, columns, binding_eq, body_arrow, error, error_line);
    array_free(&state.pending);
    array_free(&state.frames);
    return ok;
}
