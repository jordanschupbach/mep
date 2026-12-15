#include "lisp_format.h"

#include "lisp_format_lex.h"
#include "lisp_format_methods.h"
#include "lisp_format_scan.h"

// Models Emacs's lisp-indent-region and cl-indent.el over the syntax
// scanner, using a finished prefix and the original text still to indent.
typedef struct Engine {
    Str done;
    StrView rest;
    size_t rest_offset;
    long last_line_start;
    const LispFormatMethods *methods;
} Engine;

typedef enum IndKind { IND_NONE, IND_INT, IND_LIST } IndKind;

typedef struct Ind {
    IndKind kind;  // Only plain integer results are cached between lines.
    int col;
} Ind;

enum { MAX_PATH = 3 };

typedef struct IndentPath {
    int items[MAX_PATH];  // The search visits at most three enclosing forms.
    size_t len;
} IndentPath;

static const LispFormatMethod nil_method = {0};

static Ind int_indent(int col) { return (Ind){IND_INT, col}; }
static Ind list_indent(int col) { return (Ind){IND_LIST, col}; }

static LispScanText text_view(const Engine *engine) {
    return (LispScanText){str_view(&engine->done), sv_tail(engine->rest, engine->rest_offset)};
}

static long buffer_size(const Engine *engine) { return lisp_scan_size(text_view(engine)); }
static unsigned char at(const Engine *engine, long p) { return lisp_scan_at(text_view(engine), p); }
static long bol(const Engine *engine, long p) { return lisp_scan_bol(text_view(engine), p); }
static long eol(const Engine *engine, long p) { return lisp_scan_eol(text_view(engine), p); }
static int column(const Engine *engine, long p) { return lisp_scan_column(text_view(engine), p); }

static long next_line(const Engine *engine, long p) {
    long end = eol(engine, p);
    return end < buffer_size(engine) ? end + 1 : end;
}

static long backward_prefix_chars(const Engine *engine, long p) {
    while (p > 0) {
        unsigned char c = at(engine, p - 1);
        if (c != '\'' && c != '`' && c != ',' && c != '#' && c != '@') break;
        --p;
    }
    return p;
}

static long skip_blanks(const Engine *engine, long p) {
    while (p < buffer_size(engine) && (at(engine, p) == ' ' || at(engine, p) == '\t')) ++p;
    return p;
}

static long skip_form_space(const Engine *engine, long p) {
    while (p < buffer_size(engine)) {
        unsigned char c = at(engine, p);
        if (c != ' ' && c != '\t' && c != '\n') break;
        ++p;
    }
    return p;
}

static LispScanStop parse(const Engine *engine, long from, long to, int target, bool stop_before,
                          const LispScanState *old, bool stop_string_end) {
    return lisp_scan_parse(text_view(engine), from, to, target, stop_before, old, stop_string_end);
}

static long forward_sexp(const Engine *engine, long from) {
    return lisp_scan_forward_sexp(text_view(engine), from);
}

static long parse_stop_before(const Engine *engine, long from, long limit, int target) {
    LispScanStop stop = parse(engine, from, limit, target, true, NULL, false);
    lisp_scan_state_free(&stop.state);
    return stop.pos;
}

static long sexp_start(const Engine *engine, long from, long limit) {
    return parse_stop_before(engine, from, limit, 0);
}

static Ind common_lisp_indent(const Engine *engine, long ip, const LispScanState *st, int normal_col);
static Ind loop_part(const Engine *engine, const LispScanState *st);
static bool extended_loop(const Engine *engine, long loop_start);
static Ind lisp_259(const Engine *engine, const LispFormatMethod *method, IndentPath path,
                    const LispScanState *st, long ip, int sexp_col, Ind normal, int level);
static Ind call_function(const Engine *engine, StrView name, IndentPath path, const LispScanState *st,
                         long ip, int sexp_col, Ind normal, int level);
static Ind tagbody(const Engine *engine, IndentPath path, long ip, int sexp_col, Ind normal, int body);
static int lambda_list(const Engine *engine, long ip, int sexp_col, long cfs);

static Ind apply_spec(const Engine *engine, StrView spec, IndentPath path, const LispScanState *st,
                      long ip, int sexp_col, Ind normal, int level) {
    LispFormatMethod method = {0};
    if (!lisp_format_method_parse(spec, &method)) return (Ind){0};
    Ind result = lisp_259(engine, &method, path, st, ip, sexp_col, normal, level);
    lisp_format_method_free(&method);
    return result;
}

/** @brief `calculate-lisp-indent' for the line starting at `ip', given the parse state there. */
static Ind calculate(const Engine *engine, long ip, const LispScanState *input_state) {
    LispScanState st = lisp_scan_state_copy(input_state);
    long last_sexp = -1, containing = -1;
    bool retry = true;
    while (retry && st.depth > 0) {
        retry = false;
        last_sexp = st.last;
        containing = st.inner;
        if (containing < 0) break;
        if (last_sexp >= 0 && last_sexp > containing + 1) {
            // Is there a containing sexp after the last complete one?
            LispScanStop peek = parse(engine, last_sexp, ip, 0, false, NULL, false);
            if (peek.state.inner >= 0) {
                retry = true;
                lisp_scan_prepend_opens(&peek.state, &st);
                lisp_scan_state_free(&st);
                st = peek.state;
            } else {
                lisp_scan_state_free(&peek.state);
            }
        }
    }
    if (st.instr) {
        lisp_scan_state_free(&st);
        return (Ind){0};
    }
    if (retry || containing < 0) {
        lisp_scan_state_free(&st);
        return int_indent(0);
    }
    const long after_open = containing + 1;
    const bool ws_after_open = lisp_scan_syntax(at(engine, after_open)) == LISP_SCAN_WS;
    if (last_sexp < 0) {
        lisp_scan_state_free(&st);
        return int_indent(column(engine, after_open));  // right after the open paren
    }
    long pt = sexp_start(engine, after_open, last_sexp);
    if (at(engine, pt) == '(') {
        // The first element is a list: indent under it.
    } else if (next_line(engine, pt) > last_sexp) {
        // The first line inside the containing sexp: almost certainly a call.
        if (!(pt == last_sexp || ws_after_open)) {
            const long e = forward_sexp(engine, pt);
            if (e >= 0) pt = sexp_start(engine, e, last_sexp);
        }
        pt = backward_prefix_chars(engine, pt);
    } else {
        // Under the first sexp on the last sexp's line.
        pt = backward_prefix_chars(engine, sexp_start(engine, bol(engine, last_sexp), last_sexp));
    }
    const int normal = column(engine, pt);
    const Ind got = common_lisp_indent(engine, ip, &st, normal);
    lisp_scan_state_free(&st);
    if (got.kind != IND_NONE) return got;
    // A keyword under the keyword above it.
    if (at(engine, skip_blanks(engine, ip)) == ':') {
        // The starts (prefixes included) of the elements up to the last sexp,
        // which is what backward-sexp steps between.
        ARRAY(long) elts = {0};
        for (long q = after_open;;) {
            const long s = sexp_start(engine, q, last_sexp + 1);
            if (s > last_sexp || s >= buffer_size(engine)) break;
            array_push(&elts, backward_prefix_chars(engine, s));
            const long e = forward_sexp(engine, s);
            if (e <= s) break;
            q = e;
        }
        long pt2 = backward_prefix_chars(engine, last_sexp);
        int i = (int)(elts.len) - 1;
        while (i > 0 && elts.items[(size_t)(i)] > pt2) i--;
        bool ok = i >= 0;
        while (ok) {
            long q = pt2;
            while (q > 0 && (at(engine, q - 1) == ' ' || at(engine, q - 1) == '\t')) q--;
            if (q == bol(engine, q) || q == after_open) break;
            if (i <= 0) {
                ok = false;
                break;
            }
            i--;
            pt2 = elts.items[(size_t)(i)];
        }
        long keyword = -1;
        if (ok && pt2 > sexp_start(engine, after_open, pt2)) {
            if (at(engine, pt2) == ':') {
                keyword = pt2;
            } else if (i > 0) {
                const long prev = elts.items[(size_t)(i - 1)];
                if (bol(engine, pt2) < prev && at(engine, prev) == ':') keyword = prev;
            }
        }
        array_free(&elts);
        if (keyword >= 0) return int_indent(column(engine, keyword));
    }
    return int_indent(normal);
}

/** @brief `common-lisp-indent-function' (and its `-1'): the spec-driven column, or nothing. */
static Ind common_lisp_indent(const Engine *engine, long ip, const LispScanState *st, int normal_col) {
    const long c1 = st->inner;
    if (c1 + 4 < buffer_size(engine) && at(engine, c1) == '(' && lisp_scan_lower(at(engine, c1 + 1)) == 'l' && lisp_scan_lower(at(engine, c1 + 2)) == 'o' &&
        lisp_scan_lower(at(engine, c1 + 3)) == 'o' && lisp_scan_lower(at(engine, c1 + 4)) == 'p') {
        return loop_part(engine, st);
    }
    // common-lisp-indent-function-1
    Ind normal = int_indent(normal_col);
    IndentPath path = {0};  // Outermost level first.
    Ind calculated = {0}, tentative = {0};
    const long cfs = st->inner;
    const int sexp_col = column(engine, cfs);
    int open_index = (int)(st->opens.len) - 1;
    long containing = cfs;
    for (int depth = 0; calculated.kind == IND_NONE && depth < MAX_PATH;) {
        long p = parse_stop_before(engine, containing + 1, ip, 1);
        Str function = {0};
        const LispFormatMethod *method = NULL;
        if (p < buffer_size(engine) && lisp_scan_is_word_or_symbol(at(engine, p))) {
            const long e = forward_sexp(engine, p);
            const long end = e >= 0 ? e : p;
            for (long q = p; q < end; q++) str_push(&function, lisp_scan_lower(at(engine, q)));
            method = lisp_format_methods_find(engine->methods, str_view(&function));
            // The package prefix: `sb-c:defknown' is `defknown'. (A name Emacs
            // has interned keeps its colon; the only one that matters here.)
            if (!method && !sv_eq_cstr(str_view(&function), ":default-char")) {
                for (size_t k = 0; k + 1 < function.len; k++) {
                    if (function.ptr[k] == ':' && function.ptr[k + 1] != ':') {
                        str_erase(&function, 0, k + 1);
                        method = lisp_format_methods_find(engine->methods, str_view(&function));
                        break;
                    }
                }
            }
        }
        const bool has_function = function.len != 0;
        // How far into the containing form is the current form?
        int n = 0;
        if (p < ip) {
            for (;;) {
                const long e = forward_sexp(engine, p);
                if (e < 0) break;
                p = e;
                if (p >= ip) break;
                p = parse_stop_before(engine, p, ip, 1);
                n++;
            }
        }
        memmove(path.items + 1, path.items, path.len * sizeof(path.items[0]));
        path.items[0] = n;
        ++path.len;
        bool tentative_defun = false;
        LispFormatMethod with_method = {0};
        if (has_function && !method && path.len == 1) {
            if (sv_starts_with(str_view(&function), SV_LIT("def"))) {
                tentative_defun = true;
            } else if (sv_starts_with(str_view(&function), SV_LIT("with-")) || sv_starts_with(str_view(&function), SV_LIT("without-")) ||
                       sv_starts_with(str_view(&function), SV_LIT("do-"))) {
                lisp_format_method_parse(SV_LIT("(&lambda &body)"), &with_method);
                method = &with_method;
            }
        }
        const unsigned char before = containing > 0 ? at(engine, containing - 1) : 0;
        const unsigned char before2 = containing > 1 ? at(engine, containing - 2) : 0;
        // A backquote substitution: tentatively where it is, and no further up
        // than this level -- but its own spec still applies (that cond
        // clause's test is nil, so cl-indent falls through to the others).
        const bool substitution = before == ',' || (before == '@' && before2 == ',');
        if (substitution) {
            tentative = normal;
            depth = MAX_PATH;
        }
        if (before == '\'' && before2 != '#') {
            calculated = int_indent(1 + sexp_col);  // a quoted list
        } else if (before == '#') {
            calculated = int_indent(1 + sexp_col);  // a vector
        } else if (!method) {
            if (tentative_defun) {
                tentative = lisp_259(engine, lisp_format_defun_method(), path, st, ip, sexp_col, normal, open_index);
                normal = tentative;
            }
        } else if (method->kind == LISP_FMT_METHOD_INT) {
            const int m = method->indent;
            if (path.len > 1) {
                calculated = normal;
            } else if (path.items[0] <= m) {
                calculated = list_indent(sexp_col + 4);  // a distinguished form
            } else if (path.items[0] == m + 1) {
                calculated = int_indent(sexp_col + 2);  // the first body form
            } else {
                calculated = normal;
            }
        } else if (method->kind == LISP_FMT_METHOD_SYMBOL) {
            calculated = call_function(engine, str_view(&method->name), path, st, ip, sexp_col, normal, open_index);
        } else {
            calculated = lisp_259(engine, method, path, st, ip, sexp_col, normal, open_index);
        }
        str_free(&function);
        lisp_format_method_free(&with_method);
        if (calculated.kind != IND_NONE) break;
        // backward-up-list
        if (depth >= MAX_PATH) break;
        if (open_index <= 0) break;
        open_index--;
        containing = st->opens.items[(size_t)(open_index)];
        depth++;
    }
    return calculated.kind != IND_NONE ? calculated : tentative;
}

/** @brief `common-lisp-loop-part-indentation': six past the paren in an extended loop, one in a simple one. */
static Ind loop_part(const Engine *engine, const LispScanState *st) {
    const int loop_col = column(engine, st->inner);
    return list_indent(loop_col + (extended_loop(engine, st->inner) ? 6 : 1));
}

/** @brief `lisp-extended-loop-p': the form after `loop' starts with a word or a colon. */
static bool extended_loop(const Engine *engine, long loop_start) {
    const long e1 = forward_sexp(engine, loop_start + 1);
    if (e1 < 0) return true;
    const long e2 = forward_sexp(engine, e1);
    if (e2 < 0 || e2 >= buffer_size(engine)) return true;
    const long s = backward_prefix_chars(engine, sexp_start(engine, e1, e2));
    const unsigned char c = at(engine, s);
    return c == ':' || lisp_scan_syntax(c) == LISP_SCAN_WORD;
}

/** @brief `lisp-indent-259': a cl-indent method applied to a path of element indices, outermost first. */
Ind lisp_259(const Engine *engine, const LispFormatMethod *method_in, IndentPath path, const LispScanState *st, long ip, int sexp_col,
                    Ind normal, int level) {
    if (method_in->kind != LISP_FMT_METHOD_LIST) return (Ind){0};
    const LispFormatMethodList *m = &method_in->items;
    size_t mi = 0;
    size_t pi = 0;
    while (pi < path.len) {
        int n = path.items[pi] - 1;
        pi++;
        const bool last = pi >= path.len;
        bool tail = false;
        for (;;) {
            const LispFormatMethod *tem = mi < m->len ? &m->items[mi] : &nil_method;
            const bool is_sym = tem->kind == LISP_FMT_METHOD_SYMBOL;
            if (tail && tem->kind == LISP_FMT_METHOD_INT) return normal;
            if (is_sym && sv_eq_cstr(str_view(&tem->name), "&body")) return (n == 0 && last) ? int_indent(sexp_col + 2) : normal;
            if (is_sym && sv_eq_cstr(str_view(&tem->name), "&rest")) {
                tail = n > 0;
                n = 0;
                mi++;
                continue;
            }
            if (n > 0) {
                n = n - 1;
                mi++;
                continue;
            }
            if (tem->kind == LISP_FMT_METHOD_NIL) return normal.kind == IND_LIST ? normal : list_indent(normal.col);
            if (is_sym && sv_eq_cstr(str_view(&tem->name), "&lambda")) {
                if (last) return list_indent(sexp_col + 4);
                if (pi + 1 == path.len) return list_indent(lambda_list(engine, ip, sexp_col, st->inner));
                return normal;
            }
            if (tem->kind == LISP_FMT_METHOD_INT) return last ? list_indent(sexp_col + tem->indent) : normal;
            if (is_sym) return call_function(engine, str_view(&tem->name), path, st, ip, sexp_col, normal, level);
            // (&whole X . rest): descend, or indent the list itself by X.
            if (!last) {
                m = &tem->items;
                mi = 2;
                break;
            }
            const LispFormatMethod *w = tem->items.len > 1 ? &tem->items.items[1] : &nil_method;
            if (tail) return normal;
            if (w->kind == LISP_FMT_METHOD_NIL) return list_indent(normal.col);
            if (w->kind == LISP_FMT_METHOD_INT) return list_indent(sexp_col + w->indent);
            return call_function(engine, str_view(&w->name), path, st, ip, sexp_col, normal, level);
        }
    }
    return (Ind){0};
}

/** @brief The cl-indent functions a method can name: tagbody, do, defmethod and the lambda hack. */
static Ind call_function(const Engine *engine, StrView name, IndentPath path, const LispScanState *st, long ip,
                         int sexp_col, Ind normal, int level) {
    if (sv_eq_cstr(name, "lisp-indent-tagbody")) return tagbody(engine, path, ip, sexp_col, normal, 3);
    if (sv_eq_cstr(name, "lisp-indent-do")) {
        if (path.items[0] >= 3) return tagbody(engine, path, ip, sexp_col, normal, 2);
        return apply_spec(engine, SV_LIT("((&whole nil &rest) (&whole nil &rest 1))"),
                          path, st, ip, sexp_col, normal, level);
    }
    if (sv_eq_cstr(name, "lisp-indent-defmethod")) {
        // The qualifiers of the top-level form (beginning-of-defun's, not
        // necessarily this defmethod's) each count as one more argument.
        // Emacs looks for that form from the end of the method's sexp being
        // indented, which in a file not yet indented can be a line of the
        // method's own body sitting in column 0; the outermost open paren is
        // what it finds in an indented file, and keeps the result the same
        // the second time round.
        int nqual = 0;
        if (path.items[0] >= 3) {
            long q = st->opens.items[0] + 1;
            long e = forward_sexp(engine, q);
            if (e >= 0) e = forward_sexp(engine, e);
            if (e >= 0) {
                q = skip_form_space(engine, e);
                while (q < buffer_size(engine) && lisp_scan_is_word_or_symbol(at(engine, q))) {
                    nqual++;
                    const long f = forward_sexp(engine, q);
                    if (f < 0) break;
                    q = skip_form_space(engine, f);
                }
            }
        }
        Str spec = str_from_cstr("(4");
        for (int k = 0; k < nqual; k++) str_append_cstr(&spec, " 4");
        str_append_cstr(&spec, " &lambda &body)");
        Ind result = apply_spec(engine, str_view(&spec), path, st, ip, sexp_col, normal, level);
        str_free(&spec);
        return result;
    }
    if (sv_eq_cstr(name, "lisp-indent-function-lambda-hack")) {
        if (path.len > 1 || path.items[0] > 3) return normal;
        // Under `function' rather than `lambda' in (function (lambda ...)).
        if (level <= 0) return int_indent(sexp_col + 2);
        long q = st->opens.items[(size_t)(level - 1)] + 1;
        const long q0 = q;
        if (q + 5 <= buffer_size(engine) && lisp_scan_lower(at(engine, q)) == 'l' && lisp_scan_lower(at(engine, q + 1)) == 'i' && lisp_scan_lower(at(engine, q + 2)) == 's' &&
            lisp_scan_lower(at(engine, q + 3)) == 'p' && at(engine, q + 4) == ':') {
            q += 5;
            while (q < buffer_size(engine) && at(engine, q) == ':') q++;
        }
        static const char kFunction[] = "function";
        bool match = q + 8 < buffer_size(engine);
        for (int k = 0; match && k < 8; k++) match = lisp_scan_lower(at(engine, q + k)) == kFunction[k];
        if (match) return int_indent(2 - 1 + column(engine, q0));
        return int_indent(sexp_col + 2);
    }
    return (Ind){0};
}

/** @brief `lisp-indent-tagbody': tags one column in, statements `body' columns in. */
static Ind tagbody(const Engine *engine, IndentPath path, long ip, int sexp_col, Ind normal, int body) {
    if (path.len > 1) return normal;
    const long q = skip_blanks(engine, ip);
    if (q < buffer_size(engine) && lisp_scan_is_word_or_symbol(at(engine, q))) return list_indent(sexp_col + 1);
    return list_indent(sexp_col + body);
}

/** @brief Matches lisp-indent-lambda-list-keywords-regexp at `p', ending no later than `limit'. */
static bool lambda_keyword_at(const Engine *engine, long p, long limit, long *end) {
    static const char *const kWords[] = {"optional", "rest", "key", "allow-other-keys", "aux",
                                         "whole",    "body", "environment"};
    if (at(engine, p) != '&') return false;
    for (size_t i = 0; i < sizeof kWords / sizeof kWords[0]; ++i) {
        const char *w = kWords[i];
        long q = p + 1;
        bool ok = true;
        for (const char *c = w; *c && ok; c++, q++) ok = q < buffer_size(engine) && lisp_scan_lower(at(engine, q)) == *c;
        if (!ok) continue;
        if (q < buffer_size(engine) && (at(engine, q) == ' ' || at(engine, q) == '\t') && q + 1 <= limit) {
            *end = q + 1;
            return true;
        }
        if ((q >= buffer_size(engine) || at(engine, q) == '\n') && q <= limit) {
            *end = q;
            return true;
        }
    }
    return false;
}

/** @brief `lisp-indent-lambda-list': a keyword one past the paren, anything else two past the last keyword. */
static int lambda_list(const Engine *engine, long ip, int sexp_col, long cfs) {
    long end = 0;
    const long first = skip_blanks(engine, ip);
    if (lambda_keyword_at(engine, first, LONG_MAX, &end)) return sexp_col + 1;
    const long origin = ip - 1;  // the end of the line before
    for (long s = origin; s >= cfs && s >= 0; s--) {
        if (lambda_keyword_at(engine, s, origin, &end)) return column(engine, s) + 2;
    }
    return sexp_col + 1;
}

static StrView take_line(Engine *engine) {
    engine->last_line_start = (long)engine->done.len;
    size_t end = sv_find_char(engine->rest, '\n', engine->rest_offset);
    end = end == SV_NPOS ? engine->rest.len : end + 1;
    StrView line = sv_sub(engine->rest, engine->rest_offset, end - engine->rest_offset);
    engine->rest_offset = end;
    return line;
}

/** @brief The first remaining line, with its new margin. */
static void commit_line(Engine *engine, Ind indent, const LispScanState *at_start) {
    StrView line = take_line(engine);
    if (at_start->instr || at_start->comment > 0) {
        str_append(&engine->done, line);
        return;
    }

    size_t margin = 0;
    while (margin < line.len && (line.ptr[margin] == ' ' || line.ptr[margin] == '\t')) ++margin;
    StrView body = sv_tail(line, margin);
    if (!body.len || body.ptr[0] == '\n') {
        str_append(&engine->done, body);
        return;
    }

    // Keep the column of single-semicolon and header comments, and of
    // a block comment that continues onto another line.
    bool keep = indent.kind == IND_NONE;
    if (body.ptr[0] == ';')
        keep = keep || sv_starts_with(body, SV_LIT(";;;")) || body.len < 2 || body.ptr[1] != ';';
    if (sv_starts_with(body, SV_LIT("#|"))) {
        int nest = 0;
        for (size_t i = 0; i + 1 < body.len && body.ptr[i] != '\n'; ++i) {
            if (body.ptr[i] == '#' && body.ptr[i + 1] == '|') {
                ++nest;
                ++i;
            } else if (body.ptr[i] == '|' && body.ptr[i + 1] == '#') {
                if (--nest == 0) break;
                ++i;
            }
        }
        if (nest > 0) keep = true;
    }

    int col = indent.col;
    if (keep) {
        col = 0;
        for (size_t i = 0; i < margin; ++i) col = line.ptr[i] == '\t' ? (col / 8 + 1) * 8 : col + 1;
    }
    if (col > 0) {
        size_t start = engine->done.len;
        str_reserve(&engine->done, start + (size_t)col);
        memset(engine->done.ptr + start, ' ', (size_t)col);
        engine->done.len += (size_t)col;
        engine->done.ptr[engine->done.len] = '\0';
    }
    str_append(&engine->done, body);
}

static void commit_verbatim(Engine *engine, long upto) {
    while (engine->rest_offset < engine->rest.len && (long)engine->done.len < upto) {
        StrView line = take_line(engine);
        str_append(&engine->done, line);
    }
}

/** @brief Emacs's lisp-indent-region, with a cached column at each depth. */
static Str indent_region(StrView text, const LispFormatMethods *methods) {
    Engine engine = {.rest = text, .methods = methods};
    LispScanState state = LISP_SCAN_STATE_INIT;
    commit_line(&engine, calculate(&engine, 0, &state), &state);
    ARRAY(int) columns = {0};
    array_push(&columns, -1);
    long parse_point = 0;
    for (;;) {
        int indent_depth = state.depth;
        int depth = indent_depth;
        long line_end = eol(&engine, engine.last_line_start);
        for (;;) {
            long last = state.last;
            LispScanStop scan = parse(&engine, parse_point, line_end, LISP_SCAN_NO_TARGET, false, &state, false);
            lisp_scan_state_free(&state);
            state = scan.state;
            if (state.last < 0 && depth == state.depth) state.last = last;
            depth = state.depth;
            if (line_end >= buffer_size(&engine) || !state.instr) break;

            // Preserve the complete lines inside a multi-line string.
            long string_start = state.comstr;
            scan = parse(&engine, line_end, buffer_size(&engine), LISP_SCAN_NO_TARGET, false, &state, true);
            lisp_scan_state_free(&state);
            state = scan.state;
            state.last = string_start;
            depth = state.depth;
            parse_point = scan.pos;
            commit_verbatim(&engine, scan.pos);
            line_end = eol(&engine, scan.pos);
            if (state.instr) break;
        }
        parse_point = line_end;
        int delta = depth - indent_depth;
        if (delta < 0) {
            size_t removed = (size_t)(-(long long)delta);
            columns.len = removed < columns.len ? columns.len - removed : 0;
        } else {
            for (int i = 0; i < delta; ++i) array_push(&columns, -1);
        }
        if (line_end >= buffer_size(&engine) || engine.rest_offset >= engine.rest.len) break;

        Ind indent;
        if (!columns.len) {
            lisp_scan_state_free(&state);
            indent = list_indent(0);
        } else if (array_last(&columns) >= 0) {
            indent = int_indent(array_last(&columns));
        } else {
            indent = calculate(&engine, line_end + 1, &state);
            if (indent.kind == IND_INT) array_last(&columns) = indent.col;
        }
        commit_line(&engine, indent, &state);
    }
    commit_verbatim(&engine, LONG_MAX);
    array_free(&columns);
    lisp_scan_state_free(&state);
    return engine.done;
}

static void init_methods(LispFormatMethods *methods, const LispFormatRule *rules, size_t rule_count) {
    lisp_format_methods_init(methods);
    for (size_t i = 0; i < rule_count; ++i) lisp_format_methods_set(methods, rules[i].name, rules[i].spec);
}

LispFormatResult lisp_format(StrView input, const LispFormatRule *rules, size_t rule_count) {
    LispFormatResult result = {0};
    LispFormatLexed before = lisp_format_lex(input);
    if (before.error) {
        result.error = str_from_cstr(before.error);
        result.error_line = before.error_line;
        result.text = str_from(input);
        lisp_format_lex_free(&before);
        return result;
    }

    Str gaps = lisp_format_fix_gaps(input, &before.tokens);
    Str formatted = lisp_format_reindent(str_view(&gaps), rules, rule_count);
    str_free(&gaps);
    LispFormatLexed after = lisp_format_lex(str_view(&formatted));
    result.ok = !after.error && lisp_format_same_tokens(str_view(&formatted), &after.tokens, input, &before.tokens);
    lisp_format_lex_free(&after);
    lisp_format_lex_free(&before);
    if (result.ok) {
        result.text = formatted;
    } else {
        str_free(&formatted);
        result.text = str_from(input);
        result.error = str_from_cstr("could not lay this file out without changing it; left as it is");
    }
    return result;
}

void lisp_format_free(LispFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (LispFormatResult){0};
}

Str lisp_format_reindent(StrView text, const LispFormatRule *rules, size_t rule_count) {
    LispFormatMethods methods;
    init_methods(&methods, rules, rule_count);
    Str result = indent_region(text, &methods);
    lisp_format_methods_free(&methods);
    return result;
}

int lisp_format_indent_line(StrView text, int line, const LispFormatRule *rules, size_t rule_count) {
    if (line <= 0) return 0;
    size_t start = 0;
    for (int i = 0; i < line; ++i) {
        size_t newline = sv_find_char(text, '\n', start);
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
    LispFormatMethods methods;
    init_methods(&methods, rules, rule_count);
    Engine engine = {.rest = text, .methods = &methods};
    LispScanStop scan = parse(&engine, 0, (long)start, LISP_SCAN_NO_TARGET, false, NULL, false);
    Ind indent = {0};
    if (!scan.state.instr && scan.state.comment <= 0) indent = calculate(&engine, (long)start, &scan.state);
    lisp_scan_state_free(&scan.state);
    lisp_format_methods_free(&methods);
    return indent.kind == IND_NONE ? -1 : indent.col;
}
