#include "cpp_format_annotate.h"

// `override`, `final` and the GNU/MSVC spellings are not keywords, but they
// behave like trailing qualifiers everywhere this cares.
static bool trailing_qualifier(const CppFmtAnnotatedToken *t) {
    if (t->lex.kind == CPP_FMT_KEYWORD) {
        return sv_eq_cstr(t->lex.text, "const") || sv_eq_cstr(t->lex.text, "volatile") || sv_eq_cstr(t->lex.text, "noexcept") ||
               sv_eq_cstr(t->lex.text, "throw") || sv_eq_cstr(t->lex.text, "requires");
    }
    return t->lex.kind == CPP_FMT_IDENT && (sv_eq_cstr(t->lex.text, "override") || sv_eq_cstr(t->lex.text, "final"));
}



static bool is_comment(const CppFmtAnnotatedToken *t) {
    return t->lex.kind == CPP_FMT_LINE_COMMENT || t->lex.kind == CPP_FMT_BLOCK_COMMENT;
}

// Previous significant token, refusing to look across a preprocessor
// boundary: a `#define`'s tokens are not context for the code before it and
// vice versa.
static size_t prev_tok(const CppFmtAnnotatedToken *t, size_t i) {
    const bool pp = t[i].lex.pp;
    if (pp && t[i].lex.pp_lead) return SV_NPOS;
    while (i > 0) {
        i--;
        if (is_comment(&t[i])) continue;
        if (t[i].lex.pp != pp) return SV_NPOS;
        return i;
    }
    return SV_NPOS;
}

static size_t next_tok(const CppFmtAnnotatedToken *t, size_t n, size_t i) {
    const bool pp = t[i].lex.pp;
    for (size_t j = i + 1; j < n; j++) {
        if (is_comment(&t[j])) continue;
        if (t[j].lex.pp != pp) return SV_NPOS;
        if (t[j].lex.pp_lead) return SV_NPOS;
        return j;
    }
    return SV_NPOS;
}

static bool ends_operand(const CppFmtAnnotatedToken *x) {
    switch (x->lex.kind) {
        case CPP_FMT_IDENT:
        case CPP_FMT_NUMBER:
        case CPP_FMT_STRING:
        case CPP_FMT_CHAR:
        case CPP_FMT_HEADER_NAME:
            return true;
        case CPP_FMT_KEYWORD:
            return sv_eq_cstr(x->lex.text, "this") || sv_eq_cstr(x->lex.text, "true") || sv_eq_cstr(x->lex.text, "false") ||
                   sv_eq_cstr(x->lex.text, "nullptr") || cpp_fmt_type_keyword(x->lex.text);
        case CPP_FMT_PUNCT:
            if (x->style.tmpl_close) return true;
            if (sv_eq_cstr(x->lex.text, "++") || sv_eq_cstr(x->lex.text, "--")) return x->style.postfix;
            // The `)` of `if (c)` ends the head, not a value: what follows is
            // a fresh statement, so `while (x) --n;` decrements rather than
            // post-decrementing the condition.
            if (sv_eq_cstr(x->lex.text, ")")) return x->style.ctx != CPP_FMT_PAREN_CONTROL && x->style.ctx != CPP_FMT_PAREN_CATCH;
            return sv_eq_cstr(x->lex.text, "]") || sv_eq_cstr(x->lex.text, "}") || sv_eq_cstr(x->lex.text, "...");
        default:
            return false;
    }
}

// A token that can legally follow the `>` of a template argument list. Used
// only to make the `<` guess less wrong; a literal right after the `>` is the
// giveaway that this was a comparison all along.
static bool can_follow_template_close(const CppFmtAnnotatedToken *x) {
    if (x->lex.kind == CPP_FMT_NUMBER || x->lex.kind == CPP_FMT_STRING || x->lex.kind == CPP_FMT_CHAR) return false;
    if (x->lex.kind == CPP_FMT_IDENT || x->lex.kind == CPP_FMT_KEYWORD) return true;
    static const char *const ok[] = {"(", ")", "[", "]", "{", "}", ";", ",", ":", "::",
                                     "*",  "&", "&&", "=", "...", ">", ">>", "->", ".", "<"};
    for (size_t i = 0; i < sizeof(ok) / sizeof(*ok); i++) {
        if (sv_eq_cstr(x->lex.text, ok[i])) return true;
    }
    return false;
}

// Is the `<` at `i` a template argument list? Scans forward for a plausible
// `>`, refusing on anything that cannot appear between them. The comparison
// operators in the refusal list are what keeps `if (a < b && c > d)` from
// being read as a template -- which is exactly the shape that fools every
// token-level formatter that does not check for it.
static bool try_template(const CppFmtAnnotatedToken *t, size_t n, size_t i) {
    size_t prev = prev_tok(t, i);
    if (prev == SV_NPOS) return false;
    const CppFmtAnnotatedToken *p = &t[prev];
    if (p->lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(p->lex.text, "template")) return true;
    if (p->lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(p->lex.text, "operator")) return false;
    if (p->style.op_name) return false;
    bool head_ok = p->lex.kind == CPP_FMT_IDENT || p->style.tmpl_close ||
                   (p->lex.kind == CPP_FMT_KEYWORD &&
                    (sv_eq_cstr(p->lex.text, "typename") || sv_eq_cstr(p->lex.text, "class") || sv_eq_cstr(p->lex.text, "struct") ||
                     sv_eq_cstr(p->lex.text, "enum") || sv_eq_cstr(p->lex.text, "decltype") || sv_eq_cstr(p->lex.text, "requires")));
    if (!head_ok) return false;

    int angle = 1;
    int guard = 0;
    for (size_t j = i + 1; j < n && guard < 512; j++, guard++) {
        const CppFmtAnnotatedToken *x = &t[j];
        if (x->lex.kind == CPP_FMT_LINE_COMMENT) return false;
        if (x->lex.kind == CPP_FMT_BLOCK_COMMENT) continue;
        if (x->lex.pp != t[i].lex.pp || x->lex.pp_lead) return false;
        if (x->lex.kind != CPP_FMT_PUNCT) continue;
        const StrView s = x->lex.text;
        if (sv_eq_cstr(s, "(") || sv_eq_cstr(s, "[") || sv_eq_cstr(s, "{")) {
            // Skip a balanced group; anything unbalanced means this was not a
            // template argument list.
            int d = 0;
            size_t k = j;
            for (; k < n; k++) {
                if (t[k].lex.kind != CPP_FMT_PUNCT) continue;
                if (sv_eq_cstr(t[k].lex.text, "(") || sv_eq_cstr(t[k].lex.text, "[") || sv_eq_cstr(t[k].lex.text, "{")) d++;
                else if (sv_eq_cstr(t[k].lex.text, ")") || sv_eq_cstr(t[k].lex.text, "]") || sv_eq_cstr(t[k].lex.text, "}")) {
                    if (--d == 0) break;
                }
            }
            if (k >= n) return false;
            j = k;
            continue;
        }
        if (sv_eq_cstr(s, ")") || sv_eq_cstr(s, "]") || sv_eq_cstr(s, "}") || sv_eq_cstr(s, ";")) return false;
        if (sv_eq_cstr(s, "&&") || sv_eq_cstr(s, "||") || sv_eq_cstr(s, "==") || sv_eq_cstr(s, "!=") || sv_eq_cstr(s, "<=") || sv_eq_cstr(s, ">=") ||
            sv_eq_cstr(s, "?") || sv_eq_cstr(s, ">>=") || sv_eq_cstr(s, "<<=")) {
            return false;
        }
        if (sv_eq_cstr(s, "<")) {
            angle++;
            continue;
        }
        if (sv_eq_cstr(s, ">")) {
            if (--angle == 0) {
                size_t after = next_tok(t, n, j);
                return after == SV_NPOS || can_follow_template_close(&t[after]);
            }
            continue;
        }
        if (sv_eq_cstr(s, ">>")) {
            // `>>` closes two levels. Seen from the inner `<` of
            // `map<int, vector<int>>` only one of them is ours, and the other
            // belongs to an enclosing list -- which still means ours closes
            // here, so `angle` going negative is not a refusal.
            angle -= 2;
            if (angle <= 0) {
                size_t after = next_tok(t, n, j);
                return after == SV_NPOS || can_follow_template_close(&t[after]);
            }
            continue;
        }
    }
    return false;
}

typedef struct Frame {
    char open;  // '(', '[', '{', '<', or 0 for the file scope
    size_t idx;
    unsigned char kind;

    // True when statements here can be declarations *and only* declarations
    // (file scope, a namespace body, a class body), which is what makes a
    // bare `Name(` there a declarator rather than a call.
    bool decl_only;
    bool is_switch;
    bool is_class;
    bool is_namespace;
    bool for_header;

    // Per-statement state, reset at every `;`, `{`, `}` and label.
    size_t stmt_start;
    size_t elem_start;  // stmt_start, or just after the last top-level comma
    bool seen_assign;
    bool lambda_pending;
    int ternary;
    StrView head;  // first structural keyword of the current statement
    // The first class/struct/union/enum/namespace at the statement's top
    // level. Separate from `head` because `typedef struct { ... } X;` gets
    // there first and would otherwise hide the aggregate that actually says
    // what the `{` opens.
    StrView agg;
} Frame;

// Do the tokens in [from, to) look like the type and name that precede a
// declarator -- `const std::string &`, `static Foo *`, `int` -- rather than
// the left operand of an expression?
static bool decl_prefix(const CppFmtAnnotatedToken *t, size_t from, size_t to, int *name_groups,
                bool *has_type_keyword) {
    int groups = 0;
    bool after_scope = false;  // the previous token was `::`, so this name continues one
    if (has_type_keyword) *has_type_keyword = false;
    for (size_t j = from; j < to; j++) {
        const CppFmtAnnotatedToken *x = &t[j];
        if (is_comment(x)) continue;
        if (x->style.tmpl_open) {
            if (x->style.match == SV_NPOS || x->style.match >= to) return false;
            j = x->style.match;
            continue;
        }
        if (x->lex.kind == CPP_FMT_IDENT || (x->lex.kind == CPP_FMT_KEYWORD && cpp_fmt_type_keyword(x->lex.text))) {
            if (x->lex.kind == CPP_FMT_KEYWORD && has_type_keyword) *has_type_keyword = true;
            if (!after_scope) groups++;
            after_scope = false;
            continue;
        }
        if (x->lex.kind == CPP_FMT_PUNCT &&
            (sv_eq_cstr(x->lex.text, "::") || sv_eq_cstr(x->lex.text, "*") || sv_eq_cstr(x->lex.text, "&") || sv_eq_cstr(x->lex.text, "&&") ||
             sv_eq_cstr(x->lex.text, "...") || sv_eq_cstr(x->lex.text, "~") || sv_eq_cstr(x->lex.text, "[") || sv_eq_cstr(x->lex.text, "]"))) {
            after_scope = sv_eq_cstr(x->lex.text, "::");  // keeps `a::b` one group
            continue;
        }
        return false;
    }
    if (name_groups) *name_groups = groups;
    return true;
}

// Is the `(` at `i` the parenthesized declarator of a function pointer or a
// reference-to-array -- `GType (*fn)(args)`, `int (&ref)[4]` -- rather than a
// call? The shape is unmistakable: it opens on a `*`/`&`, holds nothing but a
// name, and is immediately followed by another `(` or a `[`.
static bool is_fn_ptr_paren(const CppFmtAnnotatedToken *t, size_t n, size_t i) {
    size_t j = next_tok(t, n, i);
    if (j == SV_NPOS) return false;
    if (t[j].lex.kind != CPP_FMT_PUNCT || (!sv_eq_cstr(t[j].lex.text, "*") && !sv_eq_cstr(t[j].lex.text, "&") && !sv_eq_cstr(t[j].lex.text, "&&"))) {
        return false;
    }
    while (j != SV_NPOS && t[j].lex.kind == CPP_FMT_PUNCT &&
           (sv_eq_cstr(t[j].lex.text, "*") || sv_eq_cstr(t[j].lex.text, "&") || sv_eq_cstr(t[j].lex.text, "&&") || sv_eq_cstr(t[j].lex.text, "::"))) {
        j = next_tok(t, n, j);
    }
    while (j != SV_NPOS && (t[j].lex.kind == CPP_FMT_IDENT ||
                          (t[j].lex.kind == CPP_FMT_KEYWORD && cpp_fmt_type_keyword(t[j].lex.text)))) {
        j = next_tok(t, n, j);
    }
    if (j == SV_NPOS || !sv_eq_cstr(t[j].lex.text, ")")) return false;
    size_t after = next_tok(t, n, j);
    return after != SV_NPOS && (sv_eq_cstr(t[after].lex.text, "(") || sv_eq_cstr(t[after].lex.text, "["));
}

static void mark_operator_name(CppFmtAnnotatedToken *t, size_t n, size_t i) {
    size_t j = next_tok(t, n, i);
    if (j == SV_NPOS) return;
    CppFmtAnnotatedToken *a = &t[j];
    if (a->lex.kind == CPP_FMT_KEYWORD && (sv_eq_cstr(a->lex.text, "new") || sv_eq_cstr(a->lex.text, "delete"))) {
        size_t k = next_tok(t, n, j);
        if (k != SV_NPOS && sv_eq_cstr(t[k].lex.text, "[")) {
            size_t l = next_tok(t, n, k);
            if (l != SV_NPOS && sv_eq_cstr(t[l].lex.text, "]")) {
                t[k].style.op_name = true;
                t[l].style.op_name = true;
            }
        }
        return;
    }
    if (a->lex.kind != CPP_FMT_PUNCT && a->lex.kind != CPP_FMT_STRING) return;
    a->style.op_name = true;
    if (sv_eq_cstr(a->lex.text, "(") || sv_eq_cstr(a->lex.text, "[")) {
        size_t k = next_tok(t, n, j);
        const char *want = sv_eq_cstr(a->lex.text, "(") ? ")" : "]";
        if (k != SV_NPOS && sv_eq_cstr(t[k].lex.text, want)) t[k].style.op_name = true;
    }
    if (a->lex.kind == CPP_FMT_STRING) {
        // operator""_suffix: the suffix identifier binds to the "".
        size_t k = next_tok(t, n, j);
        if (k != SV_NPOS && t[k].lex.kind == CPP_FMT_IDENT) t[k].style.op_name = true;
    }
}

// Contents that make a `(...)` a C-style cast rather than a grouping paren.
// Deliberately conservative: a type keyword or a trailing `*`/`&` has to be
// in there, so `(Foo)x` keeps its space and only the unmistakable casts lose
// it. Guessing "cast" on a grouping paren would run two operands together
// (`(a)-b`), which reads as a different expression even though it is not one.
static bool looks_like_cast(const CppFmtAnnotatedToken *t, size_t open, size_t close) {
    if (close <= open + 1) return false;
    bool has_type = false;
    size_t last = SV_NPOS;
    for (size_t j = open + 1; j < close; j++) {
        const CppFmtAnnotatedToken *x = &t[j];
        if (is_comment(x)) continue;
        last = j;
        if (x->style.tmpl_open) {
            if (x->style.match == SV_NPOS || x->style.match >= close) return false;
            j = x->style.match;
            has_type = true;
            continue;
        }
        if (x->lex.kind == CPP_FMT_KEYWORD) {
            if (!cpp_fmt_type_keyword(x->lex.text)) return false;
            has_type = true;
            continue;
        }
        if (x->lex.kind == CPP_FMT_IDENT) continue;
        if (x->lex.kind == CPP_FMT_PUNCT &&
            (sv_eq_cstr(x->lex.text, "*") || sv_eq_cstr(x->lex.text, "&") || sv_eq_cstr(x->lex.text, "::") || sv_eq_cstr(x->lex.text, "[") ||
             sv_eq_cstr(x->lex.text, "]"))) {
            continue;
        }
        return false;
    }
    if (last != SV_NPOS && (sv_eq_cstr(t[last].lex.text, "*") || sv_eq_cstr(t[last].lex.text, "&"))) has_type = true;
    return has_type;
}

static void reset_stmt(Frame *frame, size_t next) {
    frame->stmt_start = next;
    frame->elem_start = next;
    frame->seen_assign = false;
    frame->lambda_pending = false;
    frame->ternary = 0;
    frame->head = (StrView){0};
    frame->agg = (StrView){0};
}

static void annotate(CppFmtAnnotatedToken *t, size_t n) {
    ARRAY(Frame) stack = {0};
    array_push(&stack, ((Frame){.idx = SV_NPOS, .decl_only = true}));

    for (size_t i = 0; i < n; i++) {
        CppFmtAnnotatedToken *tk = &t[i];
        if (is_comment(tk)) continue;
        if (tk->style.op_name) {
            // Already claimed as part of an `operator@` name; it is spelling,
            // not structure, so it never opens a bracket frame.
            continue;
        }
        Frame *f = &array_last(&stack);
        if (i == 0 || f->stmt_start > i) reset_stmt(&array_last(&stack), i);

        if (tk->lex.pp) {
            // Directives are re-spaced but never restructured, so all they
            // need is the local operator/pointer shape plus the one place
            // where whitespace is load-bearing.
            if (tk->lex.pp_lead) {
                size_t name = next_tok(t, n, i);
                if (name != SV_NPOS && t[name].lex.kind != CPP_FMT_PUNCT) {
                    size_t after = next_tok(t, n, name);
                    bool define = sv_eq_cstr(t[name].lex.text, "define");
                    if (define && after != SV_NPOS) {
                        size_t mac = after;
                        size_t paren = next_tok(t, n, mac);
                        if (paren != SV_NPOS && sv_eq_cstr(t[paren].lex.text, "(")) {
                            bool adjacent = t[mac].lex.off + t[mac].lex.text.len == t[paren].lex.off;
                            t[paren].style.no_space_before = adjacent;
                            t[paren].style.force_space_before = !adjacent;
                            if (adjacent) {
                                // The body begins after the parameter list;
                                // without a space it reads as a call.
                                size_t cl = paren;
                                int d = 0;
                                for (; cl < n && t[cl].lex.pp; cl++) {
                                    if (sv_eq_cstr(t[cl].lex.text, "(")) d++;
                                    else if (sv_eq_cstr(t[cl].lex.text, ")") && --d == 0) break;
                                }
                                if (cl < n && sv_eq_cstr(t[cl].lex.text, ")")) {
                                    size_t body = next_tok(t, n, cl);
                                    if (body != SV_NPOS) t[body].style.force_space_before = true;
                                }
                            }
                        }
                    }
                }
            }
            size_t p = prev_tok(t, i);
            if (tk->lex.kind == CPP_FMT_PUNCT) {
                const StrView s = tk->lex.text;
                if (sv_eq_cstr(s, "*") || sv_eq_cstr(s, "&") || sv_eq_cstr(s, "&&") || sv_eq_cstr(s, "+") || sv_eq_cstr(s, "-") || sv_eq_cstr(s, "!") ||
                    sv_eq_cstr(s, "~") || sv_eq_cstr(s, "++") || sv_eq_cstr(s, "--")) {
                    bool operand = p != SV_NPOS && ends_operand(&t[p]);
                    if (!operand) {
                        tk->style.unary = true;
                    } else if (sv_eq_cstr(s, "++") || sv_eq_cstr(s, "--")) {
                        tk->style.postfix = true;
                    }
                }
            }
            continue;
        }

        if (tk->lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(tk->lex.text, "operator")) {
            mark_operator_name(t, n, i);
        }

        const size_t p = prev_tok(t, i);
        const bool after_operand = p != SV_NPOS && ends_operand(&t[p]);

        if (tk->lex.kind == CPP_FMT_KEYWORD && !f->agg.len &&
            (sv_eq_cstr(tk->lex.text, "class") || sv_eq_cstr(tk->lex.text, "struct") || sv_eq_cstr(tk->lex.text, "union") ||
             sv_eq_cstr(tk->lex.text, "enum") || sv_eq_cstr(tk->lex.text, "namespace"))) {
            f->agg = tk->lex.text;
        }
        if (tk->lex.kind == CPP_FMT_KEYWORD && !f->head.len) {
            static const char *const heads[] = {"namespace", "class",  "struct", "union",
                                                "enum",      "extern", "typedef", "using",
                                                "if",        "for",    "while",  "switch",
                                                "do",        "try",    "catch",  "else",
                                                "return",    "case",   "default", "public",
                                                "private",   "protected", "template", "friend",
                                                "static",    "inline", "const",  "explicit",
                                                "virtual",   "constexpr", "throw", "delete",
                                                "new",       "goto",   "break",  "continue"};
            for (size_t j = 0; j < sizeof(heads) / sizeof(*heads); j++) {
                if (sv_eq_cstr(tk->lex.text, heads[j])) {
                    // `template <...>` is a prefix; the structural keyword is
                    // whatever comes after it, so do not let it win.
                    if (!sv_eq_cstr(tk->lex.text, "template")) f->head = tk->lex.text;
                    break;
                }
            }
        }

        if (tk->lex.kind != CPP_FMT_PUNCT) continue;
        const StrView s = tk->lex.text;

        // --- template angle brackets -------------------------------------
        if (sv_eq_cstr(s, "<") && try_template(t, n, i)) {
            tk->style.tmpl_open = true;
            Frame nf = {0};
            nf.open = '<';
            nf.idx = i;
            nf.decl_only = false;
            nf.stmt_start = i + 1;
            nf.elem_start = i + 1;
            array_push(&stack, nf);
            continue;
        }
        if ((sv_eq_cstr(s, ">") || sv_eq_cstr(s, ">>")) && stack.len > 1) {
            int want = (sv_eq_cstr(s, ">>")) ? 2 : 1;
            int have = 0;
            for (size_t k = stack.len; k-- > 1 && have < want;) {
                if (stack.items[k].open != '<') break;
                have++;
            }
            if (have == want) {
                tk->style.tmpl_close = true;
                // A `template <...>` header ends the statement: what follows
                // is the declaration it introduces, and reading that from its
                // own start is what makes its parameter list a declarator --
                // and so its `&` a reference rather than a bitwise and.
                size_t open_idx = array_last(&stack).idx;
                size_t kw = prev_tok(t, open_idx);
                bool header = want == 1 && kw != SV_NPOS && t[kw].lex.kind == CPP_FMT_KEYWORD &&
                              sv_eq_cstr(t[kw].lex.text, "template");
                for (int k = 0; k < want; k++) {
                    t[array_last(&stack).idx].style.match = i;
                    tk->style.match = array_last(&stack).idx;  // the innermost `<` it closes
                    stack.len--;
                }
                if (header) reset_stmt(&array_last(&stack), i + 1);
                continue;
            }
        }

        // --- brackets ----------------------------------------------------
        if (sv_eq_cstr(s, "(") || sv_eq_cstr(s, "[") || sv_eq_cstr(s, "{")) {
            Frame nf = {0};
            nf.open = s.ptr[0];
            nf.idx = i;
            nf.stmt_start = i + 1;
            nf.elem_start = i + 1;
            nf.decl_only = false;
            if (sv_eq_cstr(s, "(")) {
                // `operator bool()`, `operator new(size_t)`: the paren belongs
                // to the declarator, not to the keyword spelling the name.
                size_t q = p == SV_NPOS ? SV_NPOS : prev_tok(t, p);
                bool after_op_name =
                    q != SV_NPOS && t[q].lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(t[q].lex.text, "operator");
                if (after_op_name) {
                    tk->style.ctx = CPP_FMT_PAREN_DECL;
                    nf.decl_only = true;
                } else if (p != SV_NPOS && is_fn_ptr_paren(t, n, i)) {
                    // `GType (*fn)(args)` and `int (&ref)[4]`: the paren is
                    // part of the declarator, not a call, and reads as one
                    // only with a space in front of it.
                    tk->style.ctx = CPP_FMT_PAREN_FN_PTR;
                    nf.decl_only = true;
                } else if (p != SV_NPOS && sv_eq_cstr(t[p].lex.text, ")") && t[p].style.match != SV_NPOS &&
                           t[t[p].style.match].style.ctx == CPP_FMT_PAREN_FN_PTR) {
                    tk->style.ctx = CPP_FMT_PAREN_DECL;  // the parameters of that pointer
                    nf.decl_only = true;
                } else if (p != SV_NPOS && t[p].lex.kind == CPP_FMT_KEYWORD &&
                           cpp_fmt_control_keyword(t[p].lex.text)) {
                    tk->style.ctx = sv_eq_cstr(t[p].lex.text, "catch") ? CPP_FMT_PAREN_CATCH : CPP_FMT_PAREN_CONTROL;
                    nf.for_header = sv_eq_cstr(t[p].lex.text, "for");
                } else if (p != SV_NPOS && t[p].lex.kind == CPP_FMT_KEYWORD &&
                           cpp_fmt_function_like_keyword(t[p].lex.text)) {
                    tk->style.ctx = CPP_FMT_PAREN_CALL;
                } else if (p != SV_NPOS && t[p].lex.kind == CPP_FMT_KEYWORD &&
                           !(sv_eq_cstr(t[p].lex.text, "this") || sv_eq_cstr(t[p].lex.text, "true") ||
                             sv_eq_cstr(t[p].lex.text, "false") || sv_eq_cstr(t[p].lex.text, "nullptr"))) {
                    tk->style.ctx = CPP_FMT_PAREN_GROUP;
                } else if (p != SV_NPOS && (t[p].lex.kind == CPP_FMT_IDENT || sv_eq_cstr(t[p].lex.text, ")") ||
                                          sv_eq_cstr(t[p].lex.text, "]") || t[p].style.tmpl_close || t[p].style.op_name)) {
                    tk->style.ctx = CPP_FMT_PAREN_CALL;
                    if (!f->seen_assign) {
                        int groups = 0;
                        bool declish = t[p].style.op_name ||
                                       (t[p].lex.kind == CPP_FMT_IDENT &&
                                        decl_prefix(t, f->stmt_start, i, &groups, NULL) &&
                                        (groups >= 2 || f->decl_only));
                        if (declish) {
                            tk->style.ctx = CPP_FMT_PAREN_DECL;
                            nf.decl_only = true;
                        }
                    }
                } else {
                    tk->style.ctx = CPP_FMT_PAREN_GROUP;
                }
            } else if (sv_eq_cstr(s, "[")) {
                size_t nx = next_tok(t, n, i);
                if (p != SV_NPOS && sv_eq_cstr(t[p].lex.text, "[") && t[p].style.ctx == CPP_FMT_BRACKET_ATTR) {
                    tk->style.ctx = CPP_FMT_BRACKET_ATTR;
                } else if (nx != SV_NPOS && sv_eq_cstr(t[nx].lex.text, "[") && !after_operand) {
                    tk->style.ctx = CPP_FMT_BRACKET_ATTR;
                } else if (after_operand) {
                    tk->style.ctx = CPP_FMT_BRACKET_SUB;
                } else {
                    tk->style.ctx = CPP_FMT_BRACKET_LAMBDA;
                }
            } else {
                // `{`: block or braced-init-list. See cpp_format.h -- getting
                // this wrong costs layout, never meaning.
                bool block;
                const bool by_lambda = f->lambda_pending;
                if (f->lambda_pending) {
                    block = true;
                    f->lambda_pending = false;
                } else if (p == SV_NPOS) {
                    block = true;
                } else if (t[p].lex.kind == CPP_FMT_PUNCT &&
                           (sv_eq_cstr(t[p].lex.text, "=") || sv_eq_cstr(t[p].lex.text, ",") || sv_eq_cstr(t[p].lex.text, "(") ||
                            sv_eq_cstr(t[p].lex.text, "[") || sv_eq_cstr(t[p].lex.text, "?") ||
                            (sv_eq_cstr(t[p].lex.text, "{") && t[p].style.ctx == CPP_FMT_BRACE_INIT))) {
                    block = false;
                } else if (t[p].lex.kind == CPP_FMT_KEYWORD &&
                           (sv_eq_cstr(t[p].lex.text, "return") || sv_eq_cstr(t[p].lex.text, "new") ||
                            sv_eq_cstr(t[p].lex.text, "delete") || sv_eq_cstr(t[p].lex.text, "throw") ||
                            sv_eq_cstr(t[p].lex.text, "case") || sv_eq_cstr(t[p].lex.text, "co_return") ||
                            sv_eq_cstr(t[p].lex.text, "co_yield") || sv_eq_cstr(t[p].lex.text, "co_await"))) {
                    block = false;
                } else if (sv_eq_cstr(t[p].lex.text, ")")) {
                    size_t op = t[p].style.match;
                    if (op != SV_NPOS && (t[op].style.ctx == CPP_FMT_PAREN_CONTROL || t[op].style.ctx == CPP_FMT_PAREN_CATCH)) {
                        block = true;
                    } else {
                        block = !f->seen_assign;
                    }
                } else if (sv_eq_cstr(t[p].lex.text, "]")) {
                    size_t op = t[p].style.match;
                    block = op != SV_NPOS && t[op].style.ctx == CPP_FMT_BRACKET_LAMBDA;
                } else if (t[p].lex.kind == CPP_FMT_KEYWORD) {
                    block = !(sv_eq_cstr(t[p].lex.text, "sizeof") || sv_eq_cstr(t[p].lex.text, "alignof"));
                } else if (t[p].lex.kind == CPP_FMT_STRING) {
                    block = true;  // extern "C" {
                } else if (t[p].lex.kind == CPP_FMT_IDENT || t[p].style.tmpl_close || sv_eq_cstr(t[p].lex.text, "::")) {
                    block = f->agg.len || sv_eq_cstr(f->head, "extern");
                } else if (f->open == '(' || f->open == '[' ||
                           (f->open == '{' && f->kind == CPP_FMT_BRACE_INIT)) {
                    block = false;
                } else {
                    block = true;
                }
                if ((f->open == '(' || f->open == '[') && !by_lambda) {
                    // Inside an expression nothing but a lambda body is a
                    // block, and a lambda body was already caught above --
                    // either by the pending flag its `[...]` set, or, for a
                    // capture list with no parameter list, right here.
                    if (!(p != SV_NPOS && sv_eq_cstr(t[p].lex.text, "]") && t[p].style.match != SV_NPOS &&
                          t[t[p].style.match].style.ctx == CPP_FMT_BRACKET_LAMBDA)) {
                        block = false;
                    }
                }
                tk->style.ctx = block ? CPP_FMT_BRACE_BLOCK : CPP_FMT_BRACE_INIT;
                nf.kind = tk->style.ctx;
                if (block) {
                    nf.is_switch = sv_eq_cstr(f->head, "switch");
                    tk->style.brace_head = nf.is_switch ? 1 : 0;
                    nf.is_class = sv_eq_cstr(f->agg, "class") || sv_eq_cstr(f->agg, "struct") ||
                                  sv_eq_cstr(f->agg, "union") || sv_eq_cstr(f->agg, "enum");
                    nf.is_namespace = sv_eq_cstr(f->agg, "namespace") ||
                                      (sv_eq_cstr(f->head, "extern") && p != SV_NPOS &&
                                       t[p].lex.kind == CPP_FMT_STRING);
                    nf.decl_only = nf.is_class || nf.is_namespace;
                    if (nf.is_namespace) tk->style.brace_head = 3;
                    else if (sv_eq_cstr(f->agg, "enum")) tk->style.brace_head = 5;
                    else if (nf.is_class) tk->style.brace_head = 2;
                    else if (sv_eq_cstr(f->head, "do")) tk->style.brace_head = 4;
                }
            }
            nf.kind = tk->style.ctx;
            if (stack.len < CPP_FMT_MAX_NEST) array_push(&stack, nf);
            continue;
        }

        if (sv_eq_cstr(s, ")") || sv_eq_cstr(s, "]") || sv_eq_cstr(s, "}")) {
            char want = sv_eq_cstr(s, ")") ? '(' : (sv_eq_cstr(s, "]") ? '[' : '{');
            // Drop any template frames that never found their `>`: the guess
            // was wrong, so un-guess it rather than leave the stack skewed.
            while (stack.len > 1 && array_last(&stack).open == '<') {
                t[array_last(&stack).idx].style.tmpl_open = false;
                stack.len--;
            }
            if (stack.len > 1 && array_last(&stack).open == want) {
                size_t open = array_last(&stack).idx;
                bool lambda = array_last(&stack).kind == CPP_FMT_BRACKET_LAMBDA;
                t[open].style.match = i;
                tk->style.match = open;
                tk->style.ctx = t[open].style.ctx;
                stack.len--;
                f = &array_last(&stack);
                if (want == '(' && t[open].style.ctx == CPP_FMT_PAREN_GROUP && !after_operand) {
                    size_t before = prev_tok(t, open);
                    size_t after = next_tok(t, n, i);
                    bool lhs_ok = before == SV_NPOS || !ends_operand(&t[before]);
                    bool rhs_ok = after != SV_NPOS && (ends_operand(&t[after]) ||
                                                     sv_eq_cstr(t[after].lex.text, "(") ||
                                                     sv_eq_cstr(t[after].lex.text, "~") ||
                                                     sv_eq_cstr(t[after].lex.text, "!") ||
                                                     sv_eq_cstr(t[after].lex.text, "-") ||
                                                     sv_eq_cstr(t[after].lex.text, "+") ||
                                                     sv_eq_cstr(t[after].lex.text, "*") ||
                                                     sv_eq_cstr(t[after].lex.text, "&") ||
                                                     sv_eq_cstr(t[after].lex.text, "++") ||
                                                     sv_eq_cstr(t[after].lex.text, "--"));
                    if (lhs_ok && rhs_ok && looks_like_cast(t, open, i)) {
                        t[open].style.ctx = CPP_FMT_PAREN_CAST;
                        tk->style.ctx = CPP_FMT_PAREN_CAST;
                    }
                }
                if (lambda) f->lambda_pending = true;
                if (want == '{' && t[open].style.ctx == CPP_FMT_BRACE_BLOCK) reset_stmt(&array_last(&stack), i + 1);
                if (want == '(' &&
                    (t[open].style.ctx == CPP_FMT_PAREN_CONTROL || t[open].style.ctx == CPP_FMT_PAREN_CATCH)) {
                    // The body is a fresh element -- `if (c) Foo *p = q;`
                    // declares -- but the statement's head keyword still has
                    // to survive, because `switch (x) {` reads it to know the
                    // block it is about to open is a switch.
                    f->elem_start = i + 1;
                    f->seen_assign = false;
                    f->lambda_pending = false;
                    f->ternary = 0;
                }
            }
            continue;
        }

        // --- statement structure -----------------------------------------
        if (sv_eq_cstr(s, ";")) {
            if (!f->for_header) reset_stmt(&array_last(&stack), i + 1);
            continue;
        }
        if (sv_eq_cstr(s, ",")) {
            f->elem_start = i + 1;
            f->lambda_pending = false;
            continue;
        }
        if (sv_eq_cstr(s, "?")) {
            f->ternary++;
            continue;
        }
        if (sv_eq_cstr(s, ":")) {
            if (f->ternary > 0) {
                f->ternary--;
                tk->style.ctx = CPP_FMT_COLON_TERNARY;
                continue;
            }
            bool label = false;
            size_t start = f->stmt_start;
            if (sv_eq_cstr(f->head, "case") || sv_eq_cstr(f->head, "default")) {
                label = true;
            } else if ((sv_eq_cstr(f->head, "public") || sv_eq_cstr(f->head, "private") ||
                        sv_eq_cstr(f->head, "protected"))) {
                label = true;
            } else if (start < i) {
                // A goto label is a lone identifier followed by the colon.
                size_t only = SV_NPOS;
                bool single = true;
                for (size_t j = start; j < i; j++) {
                    if (is_comment(&t[j])) continue;
                    if (only != SV_NPOS) {
                        single = false;
                        break;
                    }
                    only = j;
                }
                label = single && only != SV_NPOS && t[only].lex.kind == CPP_FMT_IDENT &&
                        f->open == '{' && f->kind == CPP_FMT_BRACE_BLOCK && !f->is_class;
            }
            if (label) {
                tk->style.ctx = CPP_FMT_COLON_LABEL;
                reset_stmt(&array_last(&stack), i + 1);
                continue;
            }
            if (f->agg.len && !sv_eq_cstr(f->agg, "namespace")) {
                tk->style.ctx = CPP_FMT_COLON_BASE;
            } else if (p != SV_NPOS && (sv_eq_cstr(t[p].lex.text, ")") || trailing_qualifier(&t[p])) &&
                       f->open != '(' && !f->for_header) {
                tk->style.ctx = CPP_FMT_COLON_CTOR_INIT;
            }
            continue;
        }
        if (sv_eq_cstr(s, "=") && !f->seen_assign) {
            f->seen_assign = true;
            continue;
        }

        // --- unary / pointer / postfix -----------------------------------
        if (sv_eq_cstr(s, "+") || sv_eq_cstr(s, "-") || sv_eq_cstr(s, "!") || sv_eq_cstr(s, "~")) {
            if (!after_operand) tk->style.unary = true;
            continue;
        }
        if (sv_eq_cstr(s, "++") || sv_eq_cstr(s, "--")) {
            if (after_operand) tk->style.postfix = true;
            else tk->style.unary = true;
            continue;
        }
        if (sv_eq_cstr(s, "*") || sv_eq_cstr(s, "&") || sv_eq_cstr(s, "&&")) {
            size_t nx = next_tok(t, n, i);
            if (!after_operand) {
                bool type_prev = p != SV_NPOS && t[p].lex.kind == CPP_FMT_KEYWORD &&
                                 cpp_fmt_type_keyword(t[p].lex.text);
                tk->style.pointer = type_prev;
                tk->style.unary = !type_prev;
                continue;
            }
            if (p != SV_NPOS && t[p].lex.kind == CPP_FMT_KEYWORD && cpp_fmt_type_keyword(t[p].lex.text)) {
                tk->style.pointer = true;
                continue;
            }
            if (nx != SV_NPOS) {
                const StrView nt = t[nx].lex.text;
                if (t[nx].lex.kind == CPP_FMT_PUNCT &&
                    (sv_eq_cstr(nt, ")") || sv_eq_cstr(nt, ",") || sv_eq_cstr(nt, ";") || sv_eq_cstr(nt, "*") || sv_eq_cstr(nt, "&") ||
                     sv_eq_cstr(nt, "&&") || sv_eq_cstr(nt, "...") || sv_eq_cstr(nt, "[") || sv_eq_cstr(nt, "{"))) {
                    tk->style.pointer = true;
                    continue;
                }
                if (t[nx].style.tmpl_close) {
                    tk->style.pointer = true;
                    continue;
                }
                bool name_next = t[nx].lex.kind == CPP_FMT_IDENT ||
                                 (t[nx].lex.kind == CPP_FMT_KEYWORD &&
                                  (cpp_fmt_type_keyword(t[nx].lex.text) || sv_eq_cstr(t[nx].lex.text, "operator"))) ||
                                 (t[nx].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(t[nx].lex.text, "~"));
                if (name_next) {
                    bool decl_here = f->open == '{' ? f->kind == CPP_FMT_BRACE_BLOCK : false;
                    if (f->open == 0) decl_here = true;
                    if (f->open == '(' &&
                        (t[f->idx].style.ctx == CPP_FMT_PAREN_DECL || t[f->idx].style.ctx == CPP_FMT_PAREN_CATCH)) {
                        decl_here = true;
                    }
                    if (f->open == '<') decl_here = true;
                    int groups = 0;
                    bool has_type = false;
                    bool prefix_ok = decl_prefix(t, f->elem_start, i, &groups, &has_type);
                    // An `if`/`while`/`for` head can declare too, but there
                    // `Name * name` is far more often a multiplication, so it
                    // takes an actual type keyword (`if (const Foo *p = q)`)
                    // to be read as a declarator.
                    if (!decl_here && f->open == '(' && t[f->idx].style.ctx == CPP_FMT_PAREN_CONTROL) {
                        decl_here = has_type;
                    }
                    if (decl_here && !f->seen_assign && prefix_ok && groups >= 1) {
                        tk->style.pointer = true;
                    }
                }
            }
            continue;
        }
    }

    // Unclosed template guesses at end of file: take them back.
    while (stack.len > 1) {
        if (array_last(&stack).open == '<') t[array_last(&stack).idx].style.tmpl_open = false;
        stack.len--;
    }
    array_free(&stack);
}


CppFmtAnnotatedTokens cpp_fmt_annotate(const CppFmtLexTokens *tokens) {
    CppFmtAnnotatedTokens result = {0};
    array_reserve(&result, tokens->len);
    for (size_t i = 0; i < tokens->len; i++) {
        CppFmtAnnotatedToken token = {.lex = tokens->items[i], .style = {.match = SV_NPOS}};
        array_push(&result, token);
    }
    annotate(result.items, result.len);
    return result;
}
