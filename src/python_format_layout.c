#include "python_format_layout.h"

#include "base/mem.h"

static bool opener(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{");
}

static bool closer(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}");
}

static bool value_keyword(StrView text) {
    return sv_eq_cstr(text, "None") || sv_eq_cstr(text, "True") || sv_eq_cstr(text, "False");
}

static bool soft_keyword_head(StrView text) {
    return sv_eq_cstr(text, "match") || sv_eq_cstr(text, "case");
}

static bool unary_context(const PythonFormatToken *tokens, size_t i) {
    if (i == 0) return true;
    const PythonFormatToken *pv = &tokens[i - 1];
    if (pv->kind == PY_FORMAT_OP) {
        // A closing bracket or an ellipsis completes a value, so what follows
        // is a binary operator; every other operator leaves an operand owing.
        return !closer(pv->text) && !sv_eq_cstr(pv->text, "...");
    }
    if (pv->kind == PY_FORMAT_KEYWORD) return !value_keyword(pv->text);
    return false;  // after a Name/Number/String
}

// "Simple" in black's sense for the `**` spacing rule: a plain name, a number,
// or a dotted attribute chain rooted in a name -- but not a call or a
// subscript, which is why `x**2` and `a.b**2` stay tight while `f()**2`
// becomes `f() ** 2`. `dir` walks left (-1) from the operand's last token or
// right (+1) from its first.
static bool simple_power_operand(const PythonFormatToken *tokens, size_t n, size_t idx, int dir) {
    size_t i = idx;
    if (dir > 0) {
        // Skip a unary sign: `x**-1` is still tight.
        while (i < n && tokens[i].kind == PY_FORMAT_OP &&
               (sv_eq_cstr(tokens[i].text, "-") || sv_eq_cstr(tokens[i].text, "+") || sv_eq_cstr(tokens[i].text, "~"))) {
            i++;
        }
        if (i >= n) return false;
        if (tokens[i].kind == PY_FORMAT_NUMBER) {
            return i + 1 >= n || (!sv_eq_cstr(tokens[i + 1].text, "(") && !sv_eq_cstr(tokens[i + 1].text, "["));
        }
        if (tokens[i].kind != PY_FORMAT_NAME) return false;
        while (i + 2 < n && sv_eq_cstr(tokens[i + 1].text, ".") && tokens[i + 2].kind == PY_FORMAT_NAME) {
            i += 2;
        }
        return i + 1 >= n || (!sv_eq_cstr(tokens[i + 1].text, "(") && !sv_eq_cstr(tokens[i + 1].text, "["));
    }
    if (tokens[i].kind == PY_FORMAT_NUMBER) {
        return true;
    }
    if (tokens[i].kind != PY_FORMAT_NAME) return false;
    while (i >= 2 && sv_eq_cstr(tokens[i - 1].text, ".") && tokens[i - 2].kind == PY_FORMAT_NAME) {
        i -= 2;
    }
    // If a dot still precedes the chain's root, the root was a call or a
    // subscript (`f().attr`), which is not simple.
    return !(i >= 1 && sv_eq_cstr(tokens[i - 1].text, "."));
}

// Is the token run [lo, hi) a "simple" slice operand -- empty, a bare
// name/number/string/None, or one of those behind a unary sign? Anything
// arithmetic makes the whole subscript's colons take spaces, per PEP 8's
// "treat the colon as the operator with the lowest priority".
static bool simple_slice_operand(const PythonFormatToken *tokens, size_t lo, size_t hi) {
    if (lo >= hi) return true;
    size_t i = lo;
    if (tokens[i].kind == PY_FORMAT_OP &&
        (sv_eq_cstr(tokens[i].text, "-") || sv_eq_cstr(tokens[i].text, "+") || sv_eq_cstr(tokens[i].text, "~"))) {
        i++;
    }
    if (i >= hi) return false;
    bool atom = tokens[i].kind == PY_FORMAT_NAME || tokens[i].kind == PY_FORMAT_NUMBER ||
                tokens[i].kind == PY_FORMAT_STRING ||
                (tokens[i].kind == PY_FORMAT_KEYWORD && value_keyword(tokens[i].text));
    return atom && i + 1 == hi;
}

// One open bracket (plus a synthetic frame for the statement's own top level)
// as the spacing walk sees it.
typedef struct {
    char open;
    bool call;           // '('/'[' directly applied to a value
    bool def;            // '(' holding def/class parameters
    bool arg_annotated;  // current element carries a `: annotation`
    int lambda_pending;      // `lambda`s here still owing their ':'
} Frame;

void python_format_analyze(const PythonFormatToken *tokens, size_t n, PythonFormatLayout *layout) {
    for (size_t i = 0; i < n; ++i) layout[i] = (PythonFormatLayout){.match = SV_NPOS, .spaces = 1};
    int *depth = xcalloc(n, sizeof(*depth));

    // --- brackets ----------------------------------------------------------
    {
        ARRAY(size_t) stack = {0};
        for (size_t i = 0; i < n; i++) {
            if (tokens[i].kind == PY_FORMAT_OP && closer(tokens[i].text) && stack.len) {
                size_t j = stack.items[stack.len - 1];
                --stack.len;
                layout[i].match = j;
                layout[j].match = i;
            }
            depth[i] = (int)stack.len;
            if (tokens[i].kind == PY_FORMAT_OP && opener(tokens[i].text)) array_push(&stack, i);
        }
        array_free(&stack);
    }

    // A `def`/`class` header's parameter list, whose `=` defaults are tight
    // but whose annotated ones are not. `async def` puts the keyword first.
    bool header = false;
    if (n && tokens[0].kind == PY_FORMAT_KEYWORD) {
        header = sv_eq_cstr(tokens[0].text, "def") || sv_eq_cstr(tokens[0].text, "class") ||
                 (sv_eq_cstr(tokens[0].text, "async") && n > 1 && sv_eq_cstr(tokens[1].text, "def"));
    }
    bool header_paren_seen = false;
    for (size_t i = 0; i < n; i++) {
        if (tokens[i].kind != PY_FORMAT_OP || !opener(tokens[i].text)) continue;
        bool applied = i > 0 && (tokens[i - 1].kind == PY_FORMAT_NAME ||
                                 tokens[i - 1].kind == PY_FORMAT_NUMBER ||
                                 tokens[i - 1].kind == PY_FORMAT_STRING ||
                                 (tokens[i - 1].kind == PY_FORMAT_OP && closer(tokens[i - 1].text)));
        if (i == 1 && tokens[0].kind == PY_FORMAT_NAME && soft_keyword_head(tokens[0].text)) {
            applied = false;
        }
        if (sv_eq_cstr(tokens[i].text, "(") || sv_eq_cstr(tokens[i].text, "[")) layout[i].call_paren = applied;
        if (header && sv_eq_cstr(tokens[i].text, "(") && depth[i] == 0 && !header_paren_seen) {
            layout[i].def_paren = true;
            header_paren_seen = true;
        }
    }

    // --- slice colons ------------------------------------------------------
    ARRAY(size_t) colons = {0};
    ARRAY(size_t) bounds = {0};
    for (size_t i = 0; i < n; i++) {
        if (!(tokens[i].kind == PY_FORMAT_OP && sv_eq_cstr(tokens[i].text, "[") && layout[i].call_paren)) continue;
        size_t close = layout[i].match;
        if (close == SV_NPOS) continue;
        // Boundaries at this subscript's own level: the colons that make it a
        // slice, and the commas of a multi-axis subscript.
        array_clear(&colons);
        array_clear(&bounds);
        array_push(&bounds, i);
        for (size_t j = i + 1; j < close; j++) {
            if (depth[j] != depth[i] + 1 || tokens[j].kind != PY_FORMAT_OP) continue;
            if (sv_eq_cstr(tokens[j].text, ":")) {
                array_push(&colons, j);
                array_push(&bounds, j);
            } else if (sv_eq_cstr(tokens[j].text, ",")) {
                array_push(&bounds, j);
            }
        }
        if (!colons.len) continue;  // an ordinary index, not a slice
        array_push(&bounds, close);
        bool simple = true;
        for (size_t b = 0; b + 1 < bounds.len; b++) {
            if (!simple_slice_operand(tokens, bounds.items[b] + 1, bounds.items[b + 1])) simple = false;
        }
        for (size_t j = 0; j < colons.len; ++j) {
            size_t c = colons.items[j];
            layout[c].slice_colon = true;
            layout[c].slice_spaced = !simple;
        }
    }

    array_free(&colons);
    array_free(&bounds);
    free(depth);

    // --- unary operators, spacing -----------------------------------------
    ARRAY(Frame) fr = {0};
    array_push(&fr, ((Frame){0}));
    for (size_t i = 0; i < n; i++) {
        const PythonFormatToken *cu = &tokens[i];
        // Decorators: the leading '@' is a prefix, not the matmul operator.
        bool decorator_at = i == 0 && cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "@");
        if (cu->kind == PY_FORMAT_OP &&
            (sv_eq_cstr(cu->text, "+") || sv_eq_cstr(cu->text, "-") || sv_eq_cstr(cu->text, "~") ||
             sv_eq_cstr(cu->text, "*") || sv_eq_cstr(cu->text, "**"))) {
            layout[i].unary = unary_context(tokens, i);
        }
        if (decorator_at) layout[i].unary = true;
        if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "**") && !layout[i].unary) {
            layout[i].tight_power = simple_power_operand(tokens, n, i - 1, -1) &&
                               i + 1 < n && simple_power_operand(tokens, n, i + 1, 1);
        }
        if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "=")) {
            const Frame *f = &fr.items[fr.len - 1];
            layout[i].kwarg_eq = f->open == '(' && (f->call || f->def) && !f->arg_annotated;
        }

        // Spacing relative to the previous token.
        if (i == 0) {
            layout[i].spaces = 0;
        } else {
            const PythonFormatToken *pv = &tokens[i - 1];
            int sp = 1;
            if (cu->kind == PY_FORMAT_COMMENT) {
                sp = 2;  // PEP 8's two spaces before an inline comment
            } else if (cu->kind == PY_FORMAT_OP && (sv_eq_cstr(cu->text, ",") || sv_eq_cstr(cu->text, ";"))) {
                sp = 0;
            } else if (cu->kind == PY_FORMAT_OP && closer(cu->text)) {
                sp = 0;
            } else if (pv->kind == PY_FORMAT_OP && opener(pv->text)) {
                sp = 0;
            } else if (layout[i - 1].unary) {
                sp = 0;
            } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, ".")) {
                // `from . import x` needs the space; `a.b` must not have one.
                sp = pv->kind == PY_FORMAT_KEYWORD ? 1 : 0;
            } else if (pv->kind == PY_FORMAT_OP && sv_eq_cstr(pv->text, ".")) {
                sp = cu->kind == PY_FORMAT_KEYWORD ? 1 : 0;
            } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, ":")) {
                sp = layout[i].slice_colon && layout[i].slice_spaced ? 1 : 0;
            } else if (pv->kind == PY_FORMAT_OP && sv_eq_cstr(pv->text, ":")) {
                sp = layout[i - 1].slice_colon && !layout[i - 1].slice_spaced ? 0 : 1;
            } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "=") && layout[i].kwarg_eq) {
                sp = 0;
            } else if (pv->kind == PY_FORMAT_OP && sv_eq_cstr(pv->text, "=") && layout[i - 1].kwarg_eq) {
                sp = 0;
            } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "**") && layout[i].tight_power) {
                sp = 0;
            } else if (pv->kind == PY_FORMAT_OP && sv_eq_cstr(pv->text, "**") && layout[i - 1].tight_power) {
                sp = 0;
            } else if (cu->kind == PY_FORMAT_OP &&
                       (sv_eq_cstr(cu->text, "(") || sv_eq_cstr(cu->text, "["))) {
                // Tight against the thing being called or subscripted, spaced
                // otherwise. This reads the classification made above rather
                // than re-deriving it from the previous token, so the
                // soft-keyword override reaches spacing too: `case (A | B):`
                // keeps its space, because that paren is a pattern group and
                // not a call to something named `case`.
                sp = layout[i].call_paren ? 0 : 1;
            } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, "{")) {
                sp = (pv->kind == PY_FORMAT_NAME || pv->kind == PY_FORMAT_NUMBER ||
                      pv->kind == PY_FORMAT_STRING ||
                      (pv->kind == PY_FORMAT_OP && closer(pv->text)))
                         ? 0
                         : 1;
            }
            layout[i].spaces = sp;
        }

        // Frame bookkeeping, after this token's own spacing is settled.
        if (cu->kind == PY_FORMAT_OP && opener(cu->text)) {
            Frame f = {0};
            f.open = cu->text.ptr[0];
            f.call = layout[i].call_paren;
            f.def = layout[i].def_paren;
            array_push(&fr, f);
        } else if (cu->kind == PY_FORMAT_OP && closer(cu->text)) {
            if (fr.len > 1) --fr.len;
        } else if (cu->kind == PY_FORMAT_KEYWORD && sv_eq_cstr(cu->text, "lambda")) {
            fr.items[fr.len - 1].lambda_pending++;
        } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, ",")) {
            fr.items[fr.len - 1].arg_annotated = false;
        } else if (cu->kind == PY_FORMAT_OP && sv_eq_cstr(cu->text, ":")) {
            // A lambda's colon is not an annotation, so it must not make the
            // following `=` in `f(key=lambda x: x, n=1)` grow spaces.
            if (fr.items[fr.len - 1].lambda_pending > 0) {
                fr.items[fr.len - 1].lambda_pending--;
            } else if (fr.items[fr.len - 1].def) {
                fr.items[fr.len - 1].arg_annotated = true;
            }
        }
    }
    array_free(&fr);
}

