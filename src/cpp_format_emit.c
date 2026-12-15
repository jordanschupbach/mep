#include "cpp_format_emit.h"

enum { MAX_SPLIT_DEPTH = 64 };

typedef struct Emitter {
    const CppFmtAnnotatedToken *tokens;
    const CppFormatOptions *options;
    CppFmtEmission output;
    Str current;
    int line;
} Emitter;

typedef struct TokenRange { size_t first, second; } TokenRange;

static bool split_assign(Emitter *emitter, size_t lo, size_t hi, int cont, int depth);
static bool split_bracket(Emitter *emitter, size_t lo, size_t hi, int cont, int depth);
static bool split_operator(Emitter *emitter, size_t lo, size_t hi, int cont, int depth);
static int top_op_class(const Emitter *emitter, size_t lo, size_t hi);

static StrView trim_end(StrView text) {
    while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) text.len--;
    return text;
}

static void append_out(Emitter *emitter, StrView text) {
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') emitter->line++;
    }
    str_append(&emitter->output.text, text);
}

static void add_spaces(Str *text, int count) {
    for (int i = 0; i < count; i++) str_push(text, ' ');
}

static void set_indent(Emitter *emitter, int indent) {
    str_clear(&emitter->current);
    add_spaces(&emitter->current, indent);
}

static void flush(Emitter *emitter) {
    append_out(emitter, trim_end(str_view(&emitter->current)));
    append_out(emitter, SV_LIT("\n"));
    str_clear(&emitter->current);
}

static void break_line(Emitter *emitter, int indent) {
    flush(emitter);
    set_indent(emitter, indent);
}

static void add(Emitter *emitter, StrView text) { str_append(&emitter->current, text); }

static void add_owned(Emitter *emitter, Str text) {
    add(emitter, str_view(&text));
    str_free(&text);
}

static int col(const Emitter *emitter) {
    const StrView text = str_view(&emitter->current);
    const size_t newline = sv_rfind_char(text, '\n');
    return cpp_fmt_width(newline == SV_NPOS ? text : sv_tail(text, newline + 1));
}

static int width(Str text) { return cpp_fmt_width(str_view(&text)); }

static bool has_newline(const Str *text) { return sv_find_char(str_view(text), '\n', 0) != SV_NPOS; }

static CppFmtSpacingToken spacing(const CppFmtAnnotatedToken *token) {
    return (CppFmtSpacingToken){token->lex.kind, token->lex.text, token->lex.pp, token->lex.pp_lead, &token->style};
}

static void add_sep(Emitter *emitter, size_t i) {
    const int count = cpp_fmt_spacing(spacing(&emitter->tokens[i - 1]), spacing(&emitter->tokens[i]),
                                      emitter->options->spaces_before_trailing_comment);
    add_spaces(&emitter->current, count);
}

static int op_class(const Emitter *emitter, size_t i) {
    return cpp_fmt_operator_class(spacing(&emitter->tokens[i]));
}

static Str render(const Emitter *emitter, size_t lo, size_t hi) {
    return cpp_fmt_render_flat(emitter->tokens, lo, hi, emitter->options->spaces_before_trailing_comment);
}

static bool has_interior_line_comment(const Emitter *emitter, size_t lo, size_t hi) {
    return cpp_fmt_interior_line_comment(emitter->tokens, lo, hi);
}

static bool has_magic_comma(const Emitter *emitter, size_t lo, size_t hi) {
    return cpp_fmt_has_magic_comma(emitter->tokens, lo, hi);
}

static bool magic_comma(const Emitter *emitter, size_t open, size_t close) {
    return cpp_fmt_magic_comma(emitter->tokens, open, close);
}

static bool is_open(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{");
}

static bool is_close(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}");
}

static bool comment(const CppFmtAnnotatedToken *token) {
    return token->lex.kind == CPP_FMT_LINE_COMMENT || token->lex.kind == CPP_FMT_BLOCK_COMMENT;
}

static void emit_range(Emitter *emitter, size_t lo, size_t hi, int cont, int depth) {
    if (lo >= hi) return;
    // Honor explicit breaks before any width-based flattening or splitting.
    // Iterate over them so a long fluent chain cannot exhaust the recursion
    // budget. Each subrange has no interior explicit break of its own.
    size_t start = lo;
    for (size_t j = lo; j + 1 < hi; j++) {
        if (!emitter->tokens[j].lex.continuation_after) continue;
        emit_range(emitter, start, j + 1, cont, depth + 1);
        add(emitter, SV_LIT(" \\"));
        break_line(emitter, cont);
        start = j + 1;
    }
    if (start != lo) {
        emit_range(emitter, start, hi, cont, depth + 1);
        return;
    }
    if (depth > MAX_SPLIT_DEPTH) {
        add_owned(emitter, render(emitter, lo, hi));
        return;
    }
    if (!has_interior_line_comment(emitter, lo, hi) && !has_magic_comma(emitter, lo, hi)) {
        Str flat = render(emitter, lo, hi);
        const bool fits = has_newline(&flat) || col(emitter) + width(flat) <= emitter->options->column_limit;
        if (fits) add(emitter, str_view(&flat));
        str_free(&flat);
        if (fits) return;
    }
    // A member initializer list always breaks before its colon when the line
    // has to break at all: `Foo::Foo(int a)` / `    : a_(a) {`.
    for (size_t j = lo + 1; j < hi; j++) {
        // From lo + 1: the colon has to have something in front of it on this
        // line, or splitting at it is not a split and the recursion below
        // never gets anywhere.
        if (emitter->tokens[j].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(emitter->tokens[j].lex.text, ":") && emitter->tokens[j].style.ctx == CPP_FMT_COLON_CTOR_INIT) {
            emit_range(emitter, lo, j, cont, depth + 1);
            break_line(emitter, cont);
            emit_range(emitter, j, hi, cont + emitter->options->continuation_indent, depth + 1);
            return;
        }
    }
    // Breaking after `=` and dropping the whole right-hand side one indent in
    // beats every other split when there is an assignment to break at -- it is
    // what clang-format's penalties come out to, and it keeps the interesting
    // half of the statement whole.
    if (split_assign(emitter, lo, hi, cont, depth)) return;
    // A low-precedence operator at the top level is a better place to break
    // than any bracket inside it: `a && b` splits at the `&&`, not inside
    // whatever subscript happens to sit furthest right.
    int op = top_op_class(emitter, lo, hi);
    if (op >= 0 && op <= 8 && split_operator(emitter, lo, hi, cont, depth)) return;
    if (split_bracket(emitter, lo, hi, cont, depth)) return;
    if (op >= 0 && split_operator(emitter, lo, hi, cont, depth)) return;
    // Nothing to split at. A too-long string literal, a lone identifier, a
    // comment: emit it over the limit rather than mangle it.
    if (has_interior_line_comment(emitter, lo, hi)) {
        // Nothing to split at, but a `//` swallows the rest of its line, so
        // the stream has to be broken at every one of them regardless.
        bool at_start = true;
        for (size_t j = lo; j < hi; j++) {
            if (!at_start) add_sep(emitter, j);
            add(emitter, emitter->tokens[j].lex.text);
            at_start = false;
            if (emitter->tokens[j].lex.kind == CPP_FMT_LINE_COMMENT && j + 1 < hi) {
                break_line(emitter, cont);
                at_start = true;
            }
        }
        return;
    }
    add_owned(emitter, render(emitter, lo, hi));
}

// Advance to the next token belonging to the range's top level.
static size_t next_top(const Emitter *emitter, size_t *cursor, size_t hi, int *depth) {
    while (*cursor < hi) {
        const size_t i = (*cursor)++;
        const CppFmtAnnotatedToken *token = &emitter->tokens[i];
        if (token->style.op_name) continue;
        const StrView text = token->lex.text;
        if (token->style.tmpl_open || (token->lex.kind == CPP_FMT_PUNCT && is_open(text))) {
            (*depth)++;
        } else if (token->style.tmpl_close || (token->lex.kind == CPP_FMT_PUNCT && is_close(text))) {
            *depth -= token->style.tmpl_close && sv_eq_cstr(text, ">>") ? 2 : 1;
            if (*depth < 0) *depth = 0;
        } else if (!*depth) {
            return i;
        }
    }
    return SV_NPOS;
}

static int top_op_class(const Emitter *emitter, size_t lo, size_t hi) {
    int best = -1;
    int depth = 0;
    for (size_t cursor = lo, i; (i = next_top(emitter, &cursor, hi, &depth)) != SV_NPOS;) {
        if (i == lo) continue;
        const int c = op_class(emitter, i);
        if (c >= 0 && (best < 0 || c < best)) best = c;
    }
    return best;
}

static bool split_bracket(Emitter *emitter, size_t lo, size_t hi, int cont, int depth) {
    // Keep the widest fitting top-level pair, preferring rightmost on a tie.
    size_t open = SV_NPOS, close = SV_NPOS;
    int best_score = -1;
    int nesting = 0;
    for (size_t j = lo; j < hi; j++) {
        const CppFmtAnnotatedToken *token = &emitter->tokens[j];
        const StrView text = token->lex.text;
        if (token->style.op_name) continue;
        const bool opens = token->style.tmpl_open || (token->lex.kind == CPP_FMT_PUNCT && is_open(text));
        const size_t match = token->style.match;
        if (opens && nesting == 0 && match < hi && match > j) {
            const size_t left = j;
            j = match;
            if (match <= left + 1 || has_interior_line_comment(emitter, lo, left + 1)) continue;
            Str head = render(emitter, lo, left + 1);
            const bool fits = !has_newline(&head) && col(emitter) + width(head) <= emitter->options->column_limit;
            str_free(&head);
            if (!fits) continue;
            Str body = render(emitter, left + 1, match);
            int score = width(body);
            str_free(&body);
            if (token->style.ctx == CPP_FMT_BRACKET_SUB) score -= 1000;
            if (magic_comma(emitter, left, match)) score += 1000;
            if (score >= best_score) {
                best_score = score;
                open = left;
                close = match;
            }
            continue;
        }
        if (opens) nesting++;
        else if (token->style.tmpl_close) nesting -= sv_eq_cstr(text, ">>") ? 2 : 1;
        else if (token->lex.kind == CPP_FMT_PUNCT && is_close(text)) nesting--;
        if (nesting < 0) nesting = 0;
    }

    if (open == SV_NPOS) return false;

    add_owned(emitter, render(emitter, lo, open + 1));
    const int align = col(emitter);
    const bool magic = magic_comma(emitter, open, close);
    const bool forced = magic || has_interior_line_comment(emitter, open + 1, close);

    // Elements, each carrying its own trailing comma.
    ARRAY(TokenRange) elems = {0};
    size_t es = open + 1;
    int comma_depth = 0;
    for (size_t cursor = open + 1, j; (j = next_top(emitter, &cursor, close, &comma_depth)) != SV_NPOS;) {
        if (emitter->tokens[j].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(emitter->tokens[j].lex.text, ",")) {
            // A `//` comment written after the comma is that element's, not
            // the next one's -- it is on that line and has to stay there.
            size_t end = j + 1;
            while (end < close && emitter->tokens[end].lex.kind == CPP_FMT_LINE_COMMENT &&
                   emitter->tokens[end].lex.newlines_before == 0) {
                end++;
            }
            array_push(&elems, ((TokenRange){es, end}));
            es = end;
        }
    }
    if (es < close) array_push(&elems, ((TokenRange){es, close}));
    if (!elems.len) {
        array_free(&elems);
        return false;
    }

    int widest = 0;
    for (size_t i = 0; i < elems.len; i++) {
        const TokenRange e = elems.items[i];
        Str f = render(emitter, e.first, e.second);
        if (!has_newline(&f) && width(f) > widest) widest = width(f);
        str_free(&f);
    }
    // Align the continuation under the open bracket when there is room for it
    // (clang-format's AlignAfterOpenBracket: Align); otherwise break straight
    // after the bracket and hang everything one continuation indent in.
    const bool aligned = !magic && align + (widest < 24 ? widest : 24) <= emitter->options->column_limit &&
                         align <= emitter->options->column_limit - 8;
    const int elem_indent = aligned ? align : cont;
    if (!aligned) break_line(emitter, elem_indent);

    bool at_start = true;
    for (size_t k = 0; k < elems.len; k++) {
        const TokenRange e = elems.items[k];
        if (k == 0 && at_start && aligned) add_sep(emitter, e.first);
        // Never decide the break from a flat form that will not be emitted:
        // an element carrying its own magic comma, or a `//`, measures short
        // and then explodes anyway.
        bool flatten = !has_interior_line_comment(emitter, e.first, e.second) &&
                       !has_magic_comma(emitter, e.first, e.second);
        Str f = flatten ? render(emitter, e.first, e.second) : (Str){0};
        bool fits = f.len && !has_newline(&f) &&
                    col(emitter) + (at_start ? 0 : 1) + width(f) <= emitter->options->column_limit;
        str_free(&f);
        if (!at_start && (forced || !fits)) {
            break_line(emitter, elem_indent);
        } else if (!at_start) {
            add_sep(emitter, e.first);
        }
        emit_range(emitter, e.first, e.second, elem_indent, depth + 1);
        at_start = false;
        // A `//` comment swallows the rest of its line, so whatever comes
        // next has to start a new one. This is the one break the splitter is
        // not free to skip.
        if (emitter->tokens[e.second - 1].lex.kind == CPP_FMT_LINE_COMMENT && k + 1 < elems.len) {
            break_line(emitter, elem_indent);
            at_start = true;
        }
    }
    // A braced initializer that had to hang puts its `}` back at the
    // statement's own indent; a call's `)` stays with the last argument.
    const bool init_list = emitter->tokens[open].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(emitter->tokens[open].lex.text, "{") &&
                           emitter->tokens[open].style.ctx == CPP_FMT_BRACE_INIT;
    if (emitter->tokens[close - 1].lex.kind == CPP_FMT_LINE_COMMENT || (!aligned && init_list)) {
        break_line(emitter, aligned ? elem_indent : cont - emitter->options->continuation_indent);
    } else {
        add_sep(emitter, close);
    }
    emit_range(emitter, close, hi, cont, depth + 1);
    array_free(&elems);
    return true;
}

static bool split_operator(Emitter *emitter, size_t lo, size_t hi, int cont, int depth) {
    const int best = top_op_class(emitter, lo, hi);
    if (best < 0) return false;
    const bool before = best == 0;  // ternary operators start the next line
    ARRAY(TokenRange) segs = {0};
    size_t start = lo;
    int op_depth = 0;
    for (size_t cursor = lo, i; (i = next_top(emitter, &cursor, hi, &op_depth)) != SV_NPOS;) {
        if (i == lo || op_class(emitter, i) != best) continue;
        const size_t cut = before ? i : i + 1;
        if (cut <= start) continue;
        array_push(&segs, ((TokenRange){start, cut}));
        start = cut;
    }
    if (start < hi) array_push(&segs, ((TokenRange){start, hi}));
    if (segs.len < 2) {
        array_free(&segs);
        return false;
    }

    // Bin-pack the operands the same way an argument list is packed, rather
    // than putting one per line: `a || b || c || d` that overruns by six
    // columns should lose one line, not four.
    for (size_t k = 0; k < segs.len; k++) {
        if (k > 0) {
            bool flatten = !has_interior_line_comment(emitter, segs.items[k].first, segs.items[k].second) &&
                           !has_magic_comma(emitter, segs.items[k].first, segs.items[k].second);
            Str f = flatten ? render(emitter, segs.items[k].first, segs.items[k].second) : (Str){0};
            // Everything after a `//` is part of it, so a segment that ended
            // in one takes the rest of the line with it whatever it measures.
            bool after_comment = emitter->tokens[segs.items[k].first - 1].lex.kind == CPP_FMT_LINE_COMMENT;
            bool fits = !after_comment && f.len && !has_newline(&f) &&
                        col(emitter) + 1 + width(f) <= emitter->options->column_limit;
            str_free(&f);
            if (fits) {
                add_sep(emitter, segs.items[k].first);
            } else {
                break_line(emitter, cont);
            }
        }
        emit_range(emitter, segs.items[k].first, segs.items[k].second, cont, depth + 1);
    }
    array_free(&segs);
    return true;
}

// Break after the `=` of an assignment and put the right-hand side on its own
// line, one continuation indent in.
static bool split_assign(Emitter *emitter, size_t lo, size_t hi, int cont, int depth) {
    size_t at = SV_NPOS;
    int assign_depth = 0;
    for (size_t cursor = lo, j; (j = next_top(emitter, &cursor, hi, &assign_depth)) != SV_NPOS;) {
        if (j == lo || emitter->tokens[j].lex.kind != CPP_FMT_PUNCT) continue;
        const StrView v = emitter->tokens[j].lex.text;
        if (sv_eq_cstr(v, "=") || sv_eq_cstr(v, "+=") || sv_eq_cstr(v, "-=") || sv_eq_cstr(v, "*=") || sv_eq_cstr(v, "/=") || sv_eq_cstr(v, "%=") ||
            sv_eq_cstr(v, "^=") || sv_eq_cstr(v, "&=") || sv_eq_cstr(v, "|=") || sv_eq_cstr(v, "<<=") || sv_eq_cstr(v, ">>=")) {
            at = j;
            break;
        }
    }
    if (at == SV_NPOS || at + 1 >= hi) return false;
    // `Thing t[] = {...}` keeps its `= {` on the first line and hangs the
    // list under it; stranding the brace on a line of its own is not how a
    // braced initializer is written.
    if (emitter->tokens[at + 1].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(emitter->tokens[at + 1].lex.text, "{") &&
        emitter->tokens[at + 1].style.ctx == CPP_FMT_BRACE_INIT) {
        return false;
    }
    if (has_interior_line_comment(emitter, lo, at + 1)) return false;
    Str head = render(emitter, lo, at + 1);
    const bool fits = !has_newline(&head) && col(emitter) + width(head) <= emitter->options->column_limit;
    str_free(&head);
    if (!fits) return false;
    emit_range(emitter, lo, at + 1, cont, depth + 1);
    break_line(emitter, cont);
    emit_range(emitter, at + 1, hi, cont, depth + 1);
    return true;
}

static void emit_line(Emitter *emitter, const CppFmtLine *l) {
    for (int k = 0; k < l->blanks; k++) append_out(emitter, SV_LIT("\n"));
    bool all_comments = !l->pp;
    for (size_t j = l->lo; all_comments && j < l->hi; j++) {
        if (!comment(&emitter->tokens[j])) all_comments = false;
    }
    if (all_comments) array_push(&emitter->output.standalone, emitter->line);
    if (l->pp) {
        if (l->verbatim) {
            StrView rest = l->raw;
            StrView part;
            while (sv_split_next(&rest, '\n', &part)) {
                append_out(emitter, trim_end(part));
                if (rest.ptr) append_out(emitter, SV_LIT("\n"));
            }
            append_out(emitter, SV_LIT("\n"));
            return;
        }
        str_clear(&emitter->current);
        add_owned(emitter, render(emitter, l->lo, l->hi));
        flush(emitter);
        return;
    }
    const int indent = l->level * emitter->options->indent_width;
    if (l->hi == l->lo + 1 && emitter->tokens[l->lo].lex.kind == CPP_FMT_BLOCK_COMMENT &&
        sv_find_char(emitter->tokens[l->lo].lex.text, '\n', 0) != SV_NPOS) {
        set_indent(emitter, indent);
        add_owned(emitter, cpp_fmt_reindent_comment(emitter->tokens[l->lo].lex.text, indent));
        if (emitter->tokens[l->hi - 1].lex.continuation_after) add(emitter, SV_LIT(" \\"));
        flush(emitter);
        return;
    }
    set_indent(emitter, indent);
    emit_range(emitter, l->lo, l->hi, indent + emitter->options->continuation_indent, 0);
    if (emitter->tokens[l->hi - 1].lex.continuation_after) add(emitter, SV_LIT(" \\"));
    flush(emitter);
}

CppFmtEmission cpp_fmt_emit(const CppFmtAnnotatedTokens *tokens, const CppFmtLines *lines,
                            const CppFormatOptions *options) {
    Emitter emitter = {.tokens = tokens->items, .options = options, .line = 1};
    for (size_t i = 0; i < lines->len;) {
        const size_t span = cpp_fmt_join_span(tokens->items, lines->items, lines->len, i, options->indent_width,
                                              options->column_limit, options->spaces_before_trailing_comment);
        CppFmtLine line = lines->items[i];
        line.hi = lines->items[i + span - 1].hi;
        emit_line(&emitter, &line);
        i += span;
    }
    str_free(&emitter.current);
    return emitter.output;
}
