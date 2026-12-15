#include "python_format_emit.h"

typedef ARRAY(size_t) Indices;

typedef struct {
    size_t lo, hi;
    Indices pre, post;
    bool has_code;
} Element;

typedef ARRAY(Element) Elements;

typedef struct {
    const PythonFormatToken *tokens;
    const PythonFormatLayout *layout;
    int width, indent_width;
    PythonFormatEmission result;
} Emitter;

static bool opener(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{");
}

static bool closer(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}");
}

static int cols(const Emitter *emitter, int indent) { return indent * emitter->indent_width; }

static void append_spaces(Str *text, size_t count) {
    for (size_t i = 0; i < count; ++i) str_push(text, ' ');
}

static void push(Emitter *emitter, int indent, StrView text) {
    Str line = STR_INIT;
    append_spaces(&line, (size_t)cols(emitter, indent));
    str_append(&line, text);
    strlist_push(&emitter->result.lines, str_view(&line));
    str_free(&line);
}

static size_t rendered_width(const Emitter *emitter, size_t lo, size_t hi) {
    size_t width = 0;
    for (size_t i = lo; i < hi; ++i) {
        if (i > lo) width += (size_t)emitter->layout[i].spaces;
        width += emitter->tokens[i].text.len;
    }
    return width;
}

static void push_rendered(Emitter *emitter, int indent, size_t lo, size_t hi, StrView suffix) {
    Str line = STR_INIT;
    append_spaces(&line, (size_t)cols(emitter, indent));
    for (size_t i = lo; i < hi; ++i) {
        if (i > lo) append_spaces(&line, (size_t)emitter->layout[i].spaces);
        str_append(&line, emitter->tokens[i].text);
    }
    str_append(&line, suffix);
    strlist_push(&emitter->result.lines, str_view(&line));
    str_free(&line);
}

static void emit_simple(Emitter *emitter, size_t lo, size_t hi, int indent);
static void emit_expr(Emitter *emitter, size_t lo, size_t hi, int indent, StrView suffix);
static void right_hand_split(Emitter *emitter, size_t lo, size_t hi, int indent, StrView suffix);

// Commas in [lo, hi) that separate this bracket's own elements. Two things
// make a comma *not* one of those and both matter: a nested bracket, and an
// unparenthesized `lambda`, whose parameter commas sit at the enclosing
// bracket's depth (`f(lambda a, b: a)` has one element, not two). Splitting on
// a lambda's comma would emit `lambda a,` on a line of its own, which is not
// merely ugly but a syntax error -- exactly the class of mistake the header's
// note about a token-stream formatter's limits is about, caught here rather
// than left to the verifier.
static Indices top_commas(Emitter *emitter, size_t lo, size_t hi) {
    Indices commas = {0};
    int depth = 0;
    int lambdas = 0;
    for (size_t i = lo; i < hi; i++) {
        const PythonFormatToken *tk = & emitter->tokens[i];
        if (tk->kind == PY_FORMAT_KEYWORD && sv_eq_cstr(tk->text, "lambda") && depth == 0) {
            lambdas++;
        } else if (tk->kind == PY_FORMAT_OP) {
            if (opener(tk->text)) {
                depth++;
            } else if (closer(tk->text)) {
                depth--;
            } else if (depth == 0 && sv_eq_cstr(tk->text, ":") && lambdas > 0) {
                lambdas--;
            } else if (depth == 0 && sv_eq_cstr(tk->text, ",") && lambdas == 0) {
                array_push(&commas, i);
            }
        }
    }
    return commas;
}

// A `for` at this bracket's own depth means the body is a comprehension or a
// generator expression. Neither may gain a trailing comma, and neither may be
// split on its commas -- `{k: v for k, v in items}` would become
// `{k: v for k,` / `v in items}`.
static bool has_top_for(Emitter *emitter, size_t lo, size_t hi) {
    int depth = 0;
    for (size_t i = lo; i < hi; i++) {
        if (emitter->tokens[i].kind == PY_FORMAT_OP && opener(emitter->tokens[i].text)) depth++;
        else if (emitter->tokens[i].kind == PY_FORMAT_OP && closer(emitter->tokens[i].text)) depth--;
        else if (emitter->tokens[i].kind == PY_FORMAT_KEYWORD && sv_eq_cstr(emitter->tokens[i].text, "for") && depth == 0) return true;
    }
    return false;
}

// black's "magic trailing comma": a comma the author left before a closing
// bracket is read as "keep this exploded", so the bracket is split even when
// it would fit on one line. The two exceptions are the ones where the comma is
// not stylistic but part of the value -- a one-tuple `(a,)` and a
// single-element subscript `x[a,]` -- which must stay exactly as they are.
static bool is_magic_comma(Emitter *emitter, size_t open) {
    size_t close = emitter->layout[open].match;
    if (close == SV_NPOS) return false;
    if (close <= open + 1) return false;
    if (!(emitter->tokens[close - 1].kind == PY_FORMAT_OP && sv_eq_cstr(emitter->tokens[close - 1].text, ","))) return false;
    Indices commas = top_commas(emitter, open + 1, close);
    bool single_axis = commas.len == 1;
    array_free(&commas);
    bool grouping_paren = sv_eq_cstr(emitter->tokens[open].text, "(") && !emitter->layout[open].call_paren && !emitter->layout[open].def_paren;
    bool subscript = sv_eq_cstr(emitter->tokens[open].text, "[") && emitter->layout[open].call_paren;
    if ((grouping_paren || subscript) && single_axis) return false;
    return true;
}

// Does anything in [lo, hi) demand a multi-line rendering regardless of width?
// A magic trailing comma in any bracket, or a comment that would otherwise end
// up inline in the middle of the expression.
static bool forced_split(Emitter *emitter, size_t lo, size_t hi) {
    for (size_t i = lo; i < hi; i++) {
        if (emitter->tokens[i].kind == PY_FORMAT_COMMENT) return true;
        if (emitter->tokens[i].kind == PY_FORMAT_OP && opener(emitter->tokens[i].text)) {
            size_t close = emitter->layout[i].match;
            if (close != SV_NPOS && close < hi && is_magic_comma(emitter, i)) return true;
        }
    }
    return false;
}

static Elements split_elements(Emitter *emitter, size_t lo, size_t hi) {
    Elements els = {0};
    Element cur = {0};
    cur.lo = lo;
    cur.hi = lo;
    int depth = 0;
    int lambdas = 0;
    int last_comma_line = -1;
    bool closed_any = false;
    for (size_t i = lo; i < hi; i++) {
        const PythonFormatToken *tk = & emitter->tokens[i];
        if (tk->kind == PY_FORMAT_COMMENT) {
            if (!cur.has_code && closed_any && tk->line == last_comma_line &&
                els.len) {
                // Same source line as the comma just consumed: it trails the
                // element that comma closed.
                array_push(&els.items[els.len - 1].post, i);
            } else if (!cur.has_code) {
                array_push(&cur.pre, i);
            } else {
                array_push(&cur.post, i);
            }
            continue;
        }
        if (tk->kind == PY_FORMAT_KEYWORD && sv_eq_cstr(tk->text, "lambda") && depth == 0) {
            lambdas++;
        } else if (tk->kind == PY_FORMAT_OP) {
            if (opener(tk->text)) {
                depth++;
            } else if (closer(tk->text)) {
                depth--;
            } else if (sv_eq_cstr(tk->text, ":") && depth == 0 && lambdas > 0) {
                lambdas--;
            } else if (sv_eq_cstr(tk->text, ",") && depth == 0 && lambdas == 0) {
                array_push(&els, cur);
                closed_any = true;
                last_comma_line = tk->line;
                cur = (Element){0};
                cur.lo = i + 1;
                cur.hi = i + 1;
                continue;
            }
        }
        if (!cur.has_code) {
            cur.lo = i;
            cur.has_code = true;
        } else if (cur.post.len) {
            // Code after what looked like a trailing comment means the comment
            // was *interior* to this element after all. It stays inside
            // [lo, hi) and EmitExpr's stranded-comment path renders it; keeping
            // it here as well would emit it a second time.
            array_clear(&cur.post);
        }
        cur.hi = i + 1;
    }
    if (cur.has_code || cur.pre.len || cur.post.len) array_push(&els, cur);
    else {
        array_free(&cur.pre);
        array_free(&cur.post);
    }
    return els;
}

static bool can_add_trailing_comma(Emitter *emitter, size_t open, size_t close, bool body_has_comma) {
    // A comprehension or generator has no comma to be trailing: `[x for x in y,]`
    // and `f(x for x in y,)` are both syntax errors.
    if (has_top_for(emitter, open + 1, close)) return false;
    // A bare `*` separator in a def's parameter list cannot be followed by a
    // comma-and-close.
    if (close >= 2 && emitter->tokens[close - 1].kind == PY_FORMAT_OP && sv_eq_cstr(emitter->tokens[close - 1].text, "*")) return false;
    if (body_has_comma) return true;  // already a comma context; adding is a no-op
    char open_ch = emitter->tokens[open].text.ptr[0];
    if (open_ch == '(') return emitter->layout[open].call_paren || emitter->layout[open].def_paren;
    if (open_ch == '[') return !emitter->layout[open].call_paren;  // a literal list, not a subscript
    return true;                                      // '{' set/dict literal
}

// The first `:` at bracket depth 0 that introduces a suite, skipping any that
// belongs to a `lambda` at the same level.
static size_t first_top_level_colon(Emitter *emitter, size_t lo, size_t hi) {
    int depth = 0;
    int lambdas = 0;
    for (size_t i = lo; i < hi; i++) {
        const PythonFormatToken *tk = & emitter->tokens[i];
        if (tk->kind == PY_FORMAT_KEYWORD && sv_eq_cstr(tk->text, "lambda") && depth == 0) {
            lambdas++;
        } else if (tk->kind == PY_FORMAT_OP) {
            if (opener(tk->text)) depth++;
            else if (closer(tk->text)) depth--;
            else if (sv_eq_cstr(tk->text, ":") && depth == 0) {
                if (lambdas > 0) lambdas--;
                else return i;
            }
        }
    }
    return SV_NPOS;
}

static void emit_statement(Emitter *emitter, size_t lo, size_t hi, int indent) {
    if (lo >= hi) return;
    // The suite split has to happen *before* the `;` split, not after: in
    // `if x: a; b` both `a` and `b` belong to the body, so splitting on the
    // semicolon first would emit `b` at the header's own indent and quietly
    // move it out of the `if`.
    if (emitter->tokens[lo].kind == PY_FORMAT_KEYWORD) {
        static const char *const kSuite[] = {"if",  "elif",    "else",  "for",
                                             "while", "with",  "try",   "except",
                                             "finally", "def", "class", "async"};
        bool compound = false;
        for (size_t i = 0; i < sizeof(kSuite) / sizeof(kSuite[0]); ++i) {
            if (sv_eq_cstr(emitter->tokens[lo].text, kSuite[i])) compound = true;
        }
        if (compound) {
            size_t colon = first_top_level_colon(emitter, lo, hi);
            // Only split when something other than a trailing comment follows
            // the colon -- `else:` and `def f():  # note` stay one line.
            if (colon != SV_NPOS && colon + 1 < hi &&
                !(colon + 2 == hi && emitter->tokens[colon + 1].kind == PY_FORMAT_COMMENT)) {
                emit_expr(emitter, lo, colon + 1, indent, SV_LIT(""));
                emit_statement(emitter, colon + 1, hi, indent + 1);
                return;
            }
        }
    }
    // `a = 1; b = 2` is two statements that happen to share a line; black
    // gives each its own, and so does this.
    int depth = 0;
    size_t seg_start = lo;
    for (size_t i = lo; i < hi; i++) {
        if (emitter->tokens[i].kind != PY_FORMAT_OP) continue;
        if (opener(emitter->tokens[i].text)) depth++;
        else if (closer(emitter->tokens[i].text)) depth--;
        else if (sv_eq_cstr(emitter->tokens[i].text, ";") && depth == 0) {
            if (i > seg_start) emit_simple(emitter, seg_start, i, indent);
            seg_start = i + 1;
        }
    }
    if (seg_start < hi) {
        emit_simple(emitter, seg_start, hi, indent);
    } else if (seg_start == lo) {
        emit_simple(emitter, lo, hi, indent);
    }
}

static void emit_simple(Emitter *emitter, size_t lo, size_t hi, int indent) {
    if (lo >= hi) return;
    emit_expr(emitter, lo, hi, indent, SV_LIT(""));
    // Whether the *last* line emitted opened a block, which is what the blank
    // line tracker needs to know (a split one-liner ends with its body, not
    // with the header).
    size_t last = hi;
    while (last > lo && emitter->tokens[last - 1].kind == PY_FORMAT_COMMENT) last--;
    emitter->result.opens_block = last > lo && emitter->tokens[last - 1].kind == PY_FORMAT_OP &&
                        sv_eq_cstr(emitter->tokens[last - 1].text, ":");
}

// Emits [lo, hi) at `indent`, on one line if it fits and nothing forces a
// split, otherwise by splitting at its rightmost bracket. `suffix` is text
// appended to the final physical line (an inline comment, or the comma a
// caller wants after an exploded element).
static void emit_expr(Emitter *emitter, size_t lo, size_t hi, int indent, StrView suffix) {
    if (lo >= hi) return;
    // A trailing comment is carried along rather than measured as part of the
    // expression's own bracket structure. `suffix` (the comma an exploded
    // element is owed) has to land *before* it -- put a comment first and the
    // comma ends up inside it, i.e. deleted.
    size_t code_hi = hi;
    while (code_hi > lo && emitter->tokens[code_hi - 1].kind == PY_FORMAT_COMMENT) code_hi--;

    if (code_hi <= lo) {
        // Nothing but comments (a dangling comment inside a bracket).
        for (size_t i = lo; i < hi; i++) push(emitter, indent, emitter->tokens[i].text);
        return;
    }
    Str tail = str_from(suffix);
    for (size_t i = code_hi; i < hi; ++i) {
        str_append(&tail, SV_LIT("  "));
        str_append(&tail, emitter->tokens[i].text);
    }
    if (!forced_split(emitter, lo, code_hi) &&
        cols(emitter, indent) + (int)(rendered_width(emitter, lo, code_hi) + tail.len) <= emitter->width) {
        push_rendered(emitter, indent, lo, code_hi, str_view(&tail));
    } else {
        right_hand_split(emitter, lo, code_hi, indent, str_view(&tail));
    }
    str_free(&tail);
}

static void right_hand_split(Emitter *emitter, size_t lo, size_t hi, int indent,
                             StrView suffix) {
    // Which bracket pair to split at. The preference is the rightmost one
    // that is wholly inside this range and has a body worth moving, because
    // that is what produces black's familiar shape: the call's arguments
    // explode while everything leading up to `(` stays on the first line.
    //
    // But rightmost alone is not enough. `def f(a, b) -> Dict[str, int]:`
    // ends in a subscript, and splitting there leaves the head
    // `def f(a, b) -> Dict[` still over the limit -- so the split bought
    // nothing and the parameter list, the thing actually worth exploding,
    // never gets its turn. So candidates are tried right to left and the
    // first whose *head* fits wins; if none fits, the leftmost is used, since
    // it has the shortest head and is the best of a bad set.
    Indices candidates = {0};
    {
        int depth = 0;
        for (size_t i = lo; i < hi; i++) {
            if (emitter->tokens[i].kind != PY_FORMAT_OP) continue;
            if (opener(emitter->tokens[i].text)) {
                if (depth == 0) {
                    size_t c = emitter->layout[i].match;
                    if (c != SV_NPOS && c < hi && c > i + 1) array_push(&candidates, i);
                }
                depth++;
            } else if (closer(emitter->tokens[i].text)) {
                // A tail range (`) -> Dict[str, int]:`) opens on a closer whose
                // partner is outside the range; it must not drive depth
                // negative, or every later bracket here looks nested.
                if (depth > 0) depth--;
            }
        }
    }
    size_t open = SV_NPOS;
    for (size_t k = candidates.len; k-- > 0;) {
        // A head that itself has to split is not a head that "fits", however
        // short its flattened form measures: that flattened form is never
        // what gets emitted. Checking the length alone is also not stable,
        // because the measurement counts trailing commas this formatter adds
        // -- a head could come in one character under the limit, gain a comma
        // from its own exploded bracket, and be over it on the next run, so
        // the same file would alternate between two shapes forever.
        if (forced_split(emitter, lo, candidates.items[k] + 1)) continue;
        if (cols(emitter, indent) + (int)rendered_width(emitter, lo, candidates.items[k] + 1) <=
            emitter->width) {
            open = candidates.items[k];
            break;
        }
    }
    if (open == SV_NPOS && candidates.len) open = candidates.items[0];
    array_free(&candidates);
    if (open == SV_NPOS) {
        // Nothing to split at. If comments are stranded *inside* the range --
        // the classic case is implicitly concatenated string pieces each with
        // its own trailing note -- they cannot be rendered inline, because
        // everything after the first '#' would be swallowed into that comment
        // and the rest of the expression would be lost. Break the line at each
        // one instead. Such a comment is always inside a bracket (a '#' at
        // statement level ends the logical line), so the break is safe.
        Indices comments = {0};
        for (size_t i = lo; i < hi; i++) {
            if (emitter->tokens[i].kind == PY_FORMAT_COMMENT) array_push(&comments, i);
        }
        if (!comments.len) {
            // Genuinely nothing to do: emit over-long rather than invent a
            // break that would change what the code means.
            push_rendered(emitter, indent, lo, hi, suffix);
            array_free(&comments);
            return;
        }
        size_t seg = lo;
        for (size_t i = 0; i < comments.len; ++i) {
            size_t idx = comments.items[i];
            if (idx > seg) {
                Str comment_suffix = str_from_cstr("  ");
                str_append(&comment_suffix, emitter->tokens[idx].text);
                emit_expr(emitter, seg, idx, indent, str_view(&comment_suffix));
                str_free(&comment_suffix);
            } else {
                push(emitter, indent, emitter->tokens[idx].text);
            }
            seg = idx + 1;
        }
        if (seg < hi) {
            emit_expr(emitter, seg, hi, indent, suffix);
        } else if (suffix.len && emitter->result.lines.len) {
            str_append(&emitter->result.lines.items[emitter->result.lines.len - 1], suffix);
        }
        array_free(&comments);
        return;
    }
    size_t close = emitter->layout[open].match;

    emit_expr(emitter, lo, open + 1, indent, SV_LIT(""));

    Indices commas = top_commas(emitter, open + 1, close);
    bool body_has_comma = commas.len != 0;
    array_free(&commas);
    // A comprehension body is one element however many commas it contains.
    bool comma_split = !has_top_for(emitter, open + 1, close) &&
                       (body_has_comma || can_add_trailing_comma(emitter, open, close, body_has_comma));
    if (!comma_split) {
        // A single grouping-paren body (`if (\n    a and b\n):`): indent it one
        // level and let it split further on its own terms, with no comma added.
        emit_expr(emitter, open + 1, close, indent + 1, SV_LIT(""));
    } else if (!is_magic_comma(emitter, open) && !forced_split(emitter, open + 1, close) &&
               cols(emitter, indent + 1) + (int)rendered_width(emitter, open + 1, close) <=
                   emitter->width) {
        // (A magic trailing comma on *this* bracket is a request for the
        // one-per-line shape specifically, so it skips this stage. ForcedSplit
        // only sees the brackets nested inside the body, not this one's own
        // trailing comma.)
        // black's two-stage split: once the brackets are on their own lines the
        // contents often fit on a single line between them, and that is the
        // preferred shape -- one argument per line (below) is the fallback for
        // when they still do not. No trailing comma is added in this form,
        // because adding one would force the exploded shape on the next run.
        push_rendered(emitter, indent + 1, open + 1, close, SV_LIT(""));
    } else {
        Elements elements = split_elements(emitter, open + 1, close);
        bool add_trailing = can_add_trailing_comma(emitter, open, close, body_has_comma);
        for (size_t e = 0; e < elements.len; ++e) {
            Element *element = &elements.items[e];
            for (size_t i = 0; i < element->pre.len; ++i) {
                push(emitter, indent + 1, emitter->tokens[element->pre.items[i]].text);
            }
            if (element->has_code) {
                bool last = true;
                for (size_t k = e + 1; k < elements.len; ++k) {
                    if (elements.items[k].has_code) last = false;
                }
                Str element_suffix = str_from(!last || add_trailing ? SV_LIT(",") : SV_LIT(""));
                if (element->post.len) {
                    str_append(&element_suffix, SV_LIT("  "));
                    str_append(&element_suffix, emitter->tokens[element->post.items[0]].text);
                }
                emit_expr(emitter, element->lo, element->hi, indent + 1, str_view(&element_suffix));
                str_free(&element_suffix);
                for (size_t k = 1; k < element->post.len; ++k) {
                    push(emitter, indent + 1, emitter->tokens[element->post.items[k]].text);
                }
            }
            array_free(&element->pre);
            array_free(&element->post);
        }
        array_free(&elements);
    }

    // The tail (`)`, plus whatever follows it -- `) -> Dict[str, int]:`) is
    // emitted at the original indent and may itself need splitting.
    emit_expr(emitter, close, hi, indent, suffix);
}


PythonFormatEmission python_format_emit(const PythonFormatToken *tokens, const PythonFormatLayout *layout,
                                       size_t count, int indent, int width, int indent_width) {
    Emitter emitter = {.tokens = tokens, .layout = layout, .width = width, .indent_width = indent_width};
    emit_statement(&emitter, 0, count, indent);
    return emitter.result;
}
