#include "base/thread.h"
#include "lisp_lsp_library_asd.h"
#include "lisp_lsp_library_source.h"
// Windowless reader, diagnostics, editing and ASDF project tests.
#include "lisp_lsp.h"
#include "lisp_indent.h"
#include "lisp_lsp_lambda.h"
#include "lisp_lsp_library.h"
#include "lisp_lsp_library_doc.h"
#include "test_lines.h"
#include "test_workspace.h"
#include <string.h>
#include <time.h>
#include <utime.h>

static int g_checks_run;
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        g_checks_run++;                                                                                                \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #expr, __FILE__, __LINE__);                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

// Results live through one test. Keep the underlying C objects and release
// them together so comparisons can use multiple query results.
typedef struct Case Case;
struct Case {
    Case *next;
    StrView *src;
    LispReaderTree tree;
    LispDocumentDiagnostics diags;
    LispDocumentCompletions items;
    LispDocumentSignature signature;
    LispScopeReferences refs;
    LispRenameResult rename;
    LispDocumentSymbols symbols;
    LispDocumentFolds folds;
    Str text;
};
static Case *cases;
static Case *source(Lines lines) {
    Case *c = calloc(1, sizeof(*c));
    if (!c) abort();
    c->next = cases;
    cases = c;
    c->src = test_line_views(lines);
    return c;
}
static void clear_cases(void) {
    while (cases) {
        Case *c = cases;
        cases = c->next;
        lisp_reader_tree_free(&c->tree);
        lisp_lsp_diagnostics_free(&c->diags);
        lisp_lsp_completions_free(&c->items);
        lisp_lsp_signature_free(&c->signature);
        array_free(&c->refs);
        lisp_lsp_rename_result_free(&c->rename);
        lisp_lsp_document_symbols_free(&c->symbols);
        array_free(&c->folds);
        str_free(&c->text);
        free(c->src);
        free(c);
    }
}
static bool eq(Str s, const char *t) {
    return sv_eq_cstr(str_view(&s), t);
}
static bool contains(Str s, const char *t) {
    return strstr(str_cstr(&s), t) != NULL;
}
static LispReaderTree read_lines(Lines lines) {
    Case *c = source(lines);
    c->tree = lisp_reader_read(c->src, lines.len);
    return c->tree;
}
static LispDocumentDiagnostics diagnostics(Lines lines) {
    Case *c = source(lines);
    c->diags = lisp_lsp_diagnostics(c->src, lines.len);
    return c->diags;
}
static size_t count_code(LispDocumentDiagnostics ds, const char *code) {
    size_t n = 0;
    for (size_t i = 0; i < ds.len; i++)
        if (eq(ds.items[i].code, code)) n++;
    return n;
}
static bool has_code(Lines lines, const char *code) {
    return count_code(diagnostics(lines), code) > 0;
}
static LispDocumentDiagnostic find_code(Lines lines, const char *code) {
    LispDocumentDiagnostics ds = diagnostics(lines);
    for (size_t i = 0; i < ds.len; i++)
        if (eq(ds.items[i].code, code)) return ds.items[i];
    return (LispDocumentDiagnostic){0};
}
static bool read_error(Lines lines, const char *code) {
    LispReaderTree tree = read_lines(lines);
    for (size_t i = 0; i < tree.errors.len; i++)
        if (eq(tree.errors.items[i].code, code)) return true;
    return false;
}
static void render(Str *out, const LispReaderTree *r, int node) {
    const LispReaderNode *n = &r->nodes.items[node];
    switch (n->kind) {
        case LISP_READER_SYMBOL:
            if (n->uninterned)
                str_append_cstr(out, "#:");
            else if (eq(n->package, "KEYWORD"))
                str_push(out, ':');
            else if (n->package.len) {
                str_append(out, str_view(&n->package));
                str_append_cstr(out, n->internal ? "::" : ":");
            }
            str_append(out, str_view(&n->name));
            break;
        case LISP_READER_STRING:
            str_push(out, '"');
            str_append(out, str_view(&n->name));
            str_push(out, '"');
            break;
        case LISP_READER_LIST:
        case LISP_READER_VECTOR:
            if (n->kind == LISP_READER_VECTOR) str_push(out, '#');
            str_push(out, '(');
            for (size_t i = 0; i < n->kids.len; i++) {
                if (i) str_push(out, ' ');
                if (n->dotted && i + 1 == n->kids.len) str_append_cstr(out, ". ");
                render(out, r, n->kids.items[i]);
            }
            str_push(out, ')');
            break;
        default:
            str_append(out, str_view(&n->text));
            if (n->kids.len) render(out, r, n->kids.items[0]);
            if (n->kind == LISP_READER_FEATURE) {
                str_push(out, ' ');
                if (n->kids.len > 1) render(out, r, n->kids.items[1]);
            }
    }
}
static Str read_one(const char *text) {
    Case *c = source(LINES(text));
    c->tree = lisp_reader_read(c->src, 1);
    if (!c->tree.top.len) str_append_cstr(&c->text, "<nothing>");
    for (size_t i = 0; i < c->tree.top.len; i++) {
        if (i) str_append_cstr(&c->text, " | ");
        render(&c->text, &c->tree, c->tree.top.items[i]);
    }
    return c->text;
}
static LispReaderNodeKind kind_of(const char *text) {
    LispReaderTree tree = read_lines(LINES(text));
    return tree.top.len ? tree.nodes.items[tree.top.items[0]].kind : LISP_READER_ERROR;
}
static LispDocumentSymbols symbols(Lines lines) {
    Case *c = source(lines);
    c->symbols = lisp_lsp_document_symbols(c->src, lines.len);
    return c->symbols;
}
static const LispDocumentSymbol *find_symbol(LispDocumentSymbols syms, const char *name) {
    for (size_t i = 0; i < syms.len; i++)
        if (eq(syms.items[i].name, name)) return &syms.items[i];
    return NULL;
}
static LispDocumentFolds folds_for(Lines lines) {
    Case *c = source(lines);
    c->folds = lisp_lsp_document_folds(c->src, lines.len);
    return c->folds;
}
static bool has_fold(LispDocumentFolds folds, int a, int b, bool comment) {
    for (size_t i = 0; i < folds.len; i++) {
        LispDocumentFold f = folds.items[i];
        if (f.start_line == a && f.end_line == b && f.comment == comment) return true;
    }
    return false;
}
static LispDocumentDefinition definition(Lines lines, int line, int col, const char *path) {
    Case *c = source(lines);
    LispDocumentDefinition d = lisp_lsp_definition(c->src, lines.len, line, col, sv_from_cstr(path));
    c->text = d.path;
    return d;
}
static LispScopeReferences references(Lines lines, int line, int col) {
    Case *c = source(lines);
    c->refs = lisp_lsp_references(c->src, lines.len, line, col);
    return c->refs;
}
static LispRenameTarget prepare(Lines lines, int line, int col) {
    Case *c = source(lines);
    LispRenameTarget target = lisp_lsp_prepare_rename(c->src, lines.len, line, col);
    c->text = target.placeholder;
    return target;
}
static LispRenameResult rename_at(Lines lines, int line, int col, const char *name) {
    Case *c = source(lines);
    c->rename = lisp_lsp_rename(c->src, lines.len, line, col, sv_from_cstr(name));
    return c->rename;
}
static LispDocumentSignature signature(Lines lines, int line, int col, const char *path) {
    Case *c = source(lines);
    c->signature = lisp_lsp_signature(c->src, lines.len, line, col, sv_from_cstr(path));
    return c->signature;
}
static LispDocumentCompletions completions(Lines lines, int line, int col, const char *path) {
    Case *c = source(lines);
    c->items = lisp_lsp_completions(c->src, lines.len, line, col, sv_from_cstr(path));
    return c->items;
}
static bool offers(LispDocumentCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (eq(items.items[i].label, label)) return true;
    return false;
}
static LispDocumentHover hover(Lines lines, int line, int col, const char *path) {
    Case *c = source(lines);
    LispDocumentHover h = lisp_lsp_hover(c->src, lines.len, line, col, sv_from_cstr(path));
    c->text = h.text;
    return h;
}
static int indent(Lines lines, int line) {
    Case *c = source(lines);
    return lisp_indent_for_line(c->src, lines.len, line);
}
static void check_indent(Lines expected) {
    Case *c = source(expected);
    StrView *flat = test_line_views(expected);
    for (size_t i = 0; i < expected.len; i++)
        flat[i] = sv_from_cstr(expected.items[i] + strspn(expected.items[i], " "));
    StrList got = lisp_reindent_lines(flat, expected.len);
    free(flat);
    for (size_t i = 0; i < expected.len; i++) {
        if (!eq(got.items[i], expected.items[i]))
            fprintf(stderr, "indent line %zu: got [%s] want [%s]\n", i, str_cstr(&got.items[i]), expected.items[i]);
        CHECK(eq(got.items[i], expected.items[i]));
    }
    strlist_free(&got);
    for (size_t i = 1; i < expected.len; i++) {
        size_t b = strspn(expected.items[i], " ");
        if (expected.items[i][b]) CHECK(lisp_indent_for_line(c->src, expected.len, (int)i) == (int)b);
    }
}
static LispDocumentEdit format_lines(Lines lines) {
    Case *c = source(lines);
    LispDocumentEdit edit = lisp_lsp_document_format(c->src, lines.len);
    c->text = edit.text;
    return edit;
}
static Str lint_message(const char *path, LispCallSeverity severity) {
    Case *c = source(LINES());
    c->text = lisp_lsp_format_diagnostic(sv_from_cstr(path), (LispReaderRange){.line = 4, .col = 2}, severity,
                                         SV_LIT("unused-variable"), SV_LIT("`x` is never used."));
    return c->text;
}

static void TestReaderAtoms(void) {
    CHECK(eq(read_one("(a b . c)"), "(A B . C)"));
    CHECK(eq(read_one("#(1 2 3)"), "#(1 2 3)"));
    CHECK(eq(read_one("'x `(a ,b ,@c) #'f"), "'X | `(A ,B ,@C) | #'F"));
    CHECK(eq(read_one("\"a\\\"b\\\\c\""), "\"a\"b\\c\""));
    // Numbers, by the standard's token syntax.
    const Lines nums = LINES("42", "-17", "+3", "1.", "-1/2", "3/4", "1.5", ".5", "1e10", "1.5d0", "-2.5f-3", "6.02E23",
                             "#x1F", "#b101", "#o17", "#36rZZ");
    for (size_t j = 0; j < nums.len; j++) {
        const char *num = nums.items[j];
        CHECK(kind_of(num) == LISP_READER_NUMBER);
    }
    const Lines syms = LINES("1+", "1-", "+", "-", "...a", "a.b", "1a", "a#b", "+inf", "1/2/3", ".5.", "e10");
    for (size_t j = 0; j < syms.len; j++) {
        const char *sym = syms.items[j];
        CHECK(kind_of(sym) == LISP_READER_SYMBOL);
    }
    CHECK(lisp_reader_is_number(SV_LIT("1.")) && !lisp_reader_is_number(SV_LIT(".")));
    // Characters: the first character is taken whatever it is.
    CHECK(eq(read_one("(#\\( #\\) #\\; #\\\" #\\Space #\\a)"), "(#\\( #\\) #\\; #\\\" #\\Space #\\a)"));
    CHECK(kind_of("#\\Newline") == LISP_READER_CHARACTER);
    // Symbols: case, packages, escapes.
    CHECK(eq(read_one("foo"), "FOO"));
    CHECK(eq(read_one("cl:car"), "CL:CAR"));
    CHECK(eq(read_one("pkg::internal"), "PKG::INTERNAL"));
    CHECK(eq(read_one(":key"), ":KEY"));
    CHECK(eq(read_one("#:gensym"), "#:GENSYM"));
    CHECK(eq(read_one("|Foo Bar|"), "Foo Bar"));
    CHECK(eq(read_one("a\\ b"), "A B"));
    CHECK(eq(read_one("|a|b"), "aB"));
    {
        const LispReaderTree r = read_lines(LINES("(defun Foo-Bar ())"));
        const LispReaderNode name = r.nodes.items[r.nodes.items[r.top.items[0]].kids.items[1]];
        CHECK(eq(name.name, "FOO-BAR"));
        CHECK(eq(name.text, "Foo-Bar")); // the original spelling survives
    }
    {
        const LispReaderTree r = read_lines(LINES("  alexandria:flatten"));
        const LispReaderNode s = r.nodes.items[r.top.items[0]];
        CHECK(eq(s.package, "ALEXANDRIA") && eq(s.name, "FLATTEN"));
        CHECK(s.range.col == 2 && s.name_col == 13);
    }
    // Dispatch macros that take a form.
    CHECK(eq(read_one("#p\"/tmp/x\""), "#P\"/tmp/x\""));
    CHECK(eq(read_one("#S(point :x 1)"), "#S(POINT :X 1)"));
    CHECK(eq(read_one("#2A((1 2) (3 4))"), "#2A((1 2) (3 4))"));
    CHECK(eq(read_one("#c(1 2)"), "#C(1 2)"));
    CHECK(eq(read_one("#1=(a . #1#)"), "#1=(A . #1#)"));
    CHECK(eq(read_one("#.(+ 1 2)"), "#.(+ 1 2)"));
    CHECK(kind_of("#*1011") == LISP_READER_BIT_VECTOR);
    // SBCL's package-local form syntax.
    CHECK(kind_of("sb-kernel::(foo bar)") == LISP_READER_DISPATCH);
}

static void TestReaderComments(void) {
    const LispReaderTree r = read_lines(LINES("; one", "a #| outer #| inner |# still |# b", "#|", "x|#", "c"));
    CHECK(r.errors.len == 0);
    CHECK(r.top.len == 3);
    CHECK(r.comments.len == 3);
    CHECK(r.comments.items[1].block && r.comments.items[2].block);
    CHECK(r.comments.items[2].range.line == 2 && r.comments.items[2].range.end_line == 3);
    // A shebang line is a comment.
    CHECK(read_lines(LINES("#!/usr/bin/sbcl --script", "(print 1)")).errors.len == 0);
}

static void TestReaderFeatures(void) {
    const LispReaderTree r = read_lines(LINES("(list #+sbcl a #-(or ccl ecl) b #+(or) (broken #< form))"));
    CHECK(r.errors.len == 0); // nothing inside a feature-conditional form is a reader error
    const LispReaderNode l = r.nodes.items[r.top.items[0]];
    CHECK(l.kids.len == 4);
    const LispReaderNode f = r.nodes.items[l.kids.items[1]];
    CHECK(f.kind == LISP_READER_FEATURE && eq(f.text, "#+"));
    CHECK(eq(r.nodes.items[f.kids.items[0]].package, "KEYWORD")); // features read as keywords
    CHECK(r.nodes.items[f.kids.items[1]].conditional);
    Str rendered = {0};
    render(&rendered, &r, l.kids.items[2]);
    CHECK(eq(rendered, "#-(:OR :CCL :ECL) B"));
    str_free(&rendered);
}

static void TestReaderErrors(void) {
    // Every one recorded, none fatal.
    CHECK(read_error(LINES("(defun f (x)", "  (+ x 1)"), "unbalanced-paren"));
    CHECK(read_error(LINES("(a))"), "stray-close-paren"));
    CHECK(read_error(LINES("(print \"abc)"), "unterminated-string"));
    CHECK(read_error(LINES("#| never closed", "(a)"), "unterminated-comment"));
    CHECK(read_error(LINES("|abc"), "unterminated-escape"));
    CHECK(read_error(LINES("#?foo"), "unknown-dispatch"));
    CHECK(read_error(LINES("#xZZ"), "bad-number"));
    CHECK(read_error(LINES("1/0"), "bad-number"));
    CHECK(read_error(LINES("#b102"), "bad-number"));
    CHECK(read_error(LINES("a:b:c"), "bad-symbol"));
    CHECK(read_error(LINES("(. a)"), "bad-dot"));
    CHECK(read_error(LINES("(a . b c)"), "bad-dot"));
    CHECK(read_error(LINES(".."), "bad-dot"));
    CHECK(read_error(LINES("(list ,x)"), "comma-outside-backquote"));
    CHECK(!read_error(LINES("`(list ,x ,@y)"), "comma-outside-backquote"));
    CHECK(read_error(LINES("(quote ')"), "missing-form"));
    CHECK(read_error(LINES("#<foo>"), "unreadable-object"));
    CHECK(read_error(LINES("#\\Spcae"), "unknown-character-name"));
    CHECK(!read_error(LINES("#\\Greek_Small_Letter_Alpha #\\U+03BB #\\Caron #\\Nul"), "unknown-character-name"));
    // A dotted pair with platform-dependent tails is fine.
    CHECK(read_lines(LINES("(a . #+sbcl (b) #-sbcl (c))")).errors.len == 0);

    // Recovery: a missing paren does not swallow the next definition.
    const LispReaderTree r = read_lines(LINES("(defun f (x)", "  (let ((y x))", "    y)", "(defun g () 2)"));
    CHECK(r.top.len == 2);
    CHECK(r.errors.len == 1 && eq(r.errors.items[0].code, "unbalanced-paren"));
    CHECK(r.errors.items[0].range.line == 0);
    // ... but a balanced file that writes a definition at column 0 inside
    // an eval-when means it: no recovery, no error.
    const LispReaderTree ok = read_lines(LINES("(eval-when (:compile-toplevel)", "(defun h () 1))"));
    CHECK(ok.errors.len == 0 && ok.top.len == 1);

    // Nesting far past the limit costs a diagnostic, not the stack.
    char deep[10001] = {0};
    memset(deep, '(', 5000);
    memset(deep + 5000, ')', 5000);
    bool too_deep = read_error(LINES(deep), "too-deep");

    CHECK(too_deep);
    // Garbage never crashes.
    read_lines(LINES("#", "#\\", "\"", "|", ")))", "#+", "'", ",@", "#1=", "#(", "(."));
}

// --- Diagnostics ---------------------------------------------------------

static void TestUnusedVariables(void) {
    CHECK(has_code(LINES("(defun f (x y) x)"), "unused-variable"));
    CHECK(find_code(LINES("(defun f (x y) x)"), "unused-variable").range.col == 12);
    CHECK(!has_code(LINES("(defun f (x y) (declare (ignore y)) x)"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (x y) (declare (ignorable y)) x)"), "unused-variable"));
    CHECK(has_code(LINES("(let ((a 1) (b 2)) a)"), "unused-variable"));
    CHECK(has_code(LINES("(lambda (x) 1)"), "unused-variable"));
    CHECK(has_code(LINES("(multiple-value-bind (q r) (floor 7 2) q)"), "unused-variable"));
    CHECK(has_code(LINES("(handler-case (foo) (error (e) nil))"), "unused-variable"));
    CHECK(has_code(LINES("(defun f (&optional (x 1 x-p)) x)"), "unused-variable")); // the supplied-p
    CHECK(has_code(LINES("(let ((x 1)) (setq x 2))"), "unused-variable"));          // assigned, never read
    // Quiet on the idiomatic shapes.
    CHECK(!has_code(LINES("(defmethod area ((s square) unused) 0)"), "unused-variable")); // method parameters
    CHECK(!has_code(LINES("(dolist (x '(1 2)) (print 1))"), "unused-variable"));
    CHECK(!has_code(LINES("(dotimes (i 3) (print 1))"), "unused-variable"));
    CHECK(!has_code(LINES("(loop for x in '(1 2) count t)"), "unused-variable"));
    CHECK(!has_code(LINES("(let ((*print-pretty* nil)) (print 1))"), "unused-variable")); // a special binding
    CHECK(!has_code(LINES("(defvar *x* 1)", "(defun f () (let ((*x* 2)) (g)))"), "unused-variable"));
    CHECK(!has_code(LINES("(defmacro m (a) `(list ,a))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (x) (other-pkg:with-thing (x) 1))"), "unused-variable")); // a foreign macro
    CHECK(!has_code(LINES("(defun f (key s) (as-member (key s) 1))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (x) #+ccl (ccl:frob x) 1)"), "unused-variable")); // used on another platform
    CHECK(!has_code(LINES("(defun f (x) (let ((y x)) (declare (special y)) (g)))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (_x) 1)"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (n) (loop for i from 1 upto n collect i))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (count) (loop for i below count collect i))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (x) (macrolet ((m () 'x)) (m)))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (s) (pprint-logical-block (s nil) (write 1 :stream s)))"), "unused-variable"));
    CHECK(!has_code(LINES("(defun f (x) (with-foo-bar () 1))"), "unused-variable")); // may capture x by name
    // An ignored variable that is used.
    CHECK(has_code(LINES("(defun f (x) (declare (ignore x)) x)"), "used-ignored-variable"));
    CHECK(!has_code(LINES("(defun f (x) (declare (ignorable x)) x)"), "used-ignored-variable"));
    // Local functions.
    CHECK(has_code(LINES("(defun f () (flet ((g () 1)) 2))"), "unused-function"));
    CHECK(!has_code(LINES("(defun f () (flet ((g () 1)) (g)))"), "unused-function"));
    CHECK(!has_code(LINES("(defun f () (labels ((g () 1)) (mapcar #'g '(1))))"), "unused-function"));
}

static void TestShapeDiagnostics(void) {
    CHECK(has_code(LINES("(defun f (x x) x)"), "duplicate-parameter"));
    CHECK(has_code(LINES("(defun f (a &key a) a)"), "duplicate-parameter"));
    CHECK(!has_code(LINES("(defun f (a &aux (a (list a))) a)"), "duplicate-parameter")); // &aux rebinds legally
    CHECK(has_code(LINES("(let ((x 1) (x 2)) x)"), "duplicate-binding"));
    CHECK(!has_code(LINES("(let* ((x 1) (x (1+ x))) x)"), "duplicate-binding"));
    CHECK(has_code(LINES("(let ((x 1 2)) x)"), "malformed-binding"));
    CHECK(has_code(LINES("(let ((1 x)) x)"), "malformed-binding"));
    CHECK(has_code(LINES("(let x x)"), "malformed-binding"));
    CHECK(!has_code(LINES("(let (x (y) (z 1)) (list x y z))"), "malformed-binding"));
    CHECK(!has_code(LINES("(let ((x #+sbcl 1 #-sbcl 2)) x)"), "malformed-binding"));
    CHECK(has_code(LINES("(let ((t 1)) t)"), "bind-constant"));
    CHECK(has_code(LINES("(defun f (:key) 1)"), "bind-constant"));
    CHECK(has_code(LINES("(defun f (&key a &optional b) (list a b))"), "malformed-lambda-list"));
    CHECK(has_code(LINES("(defun f (&rest) 1)"), "malformed-lambda-list"));
    CHECK(has_code(LINES("(defun f (&rest a b) (list a b))"), "malformed-lambda-list"));
    CHECK(!has_code(LINES("(defmacro m ((a b) &body body &environment env) (list a b body env))"),
                    "malformed-lambda-list"));
    CHECK(has_code(LINES("(defun f (a &optional b &key c) (list a b c))"), "optional-and-key"));
    CHECK(find_code(LINES("(defun f (a &optional b &key c) (list a b c))"), "optional-and-key").severity ==
          LISP_CALL_INFORMATION);
    CHECK(!has_code(LINES("(defun f (a &optional b) (list a b))"), "optional-and-key"));
    CHECK(has_code(LINES("(if a b c d)"), "if-arity"));
    CHECK(has_code(LINES("(if a)"), "if-arity"));
    CHECK(!has_code(LINES("(if a b)"), "if-arity"));
    CHECK(!has_code(LINES("(if a #+sbcl b #-sbcl c d)"), "if-arity"));
    CHECK(has_code(LINES("(setf a 1 b)"), "odd-setf-args"));
    CHECK(!has_code(LINES("(setf a 1 b 2)"), "odd-setf-args"));
    CHECK(has_code(LINES("(defun f (x) (print x) (declare (fixnum x)) x)"), "misplaced-declare"));
    CHECK(has_code(LINES("(progn (declare (special x)) 1)"), "misplaced-declare"));
    CHECK(has_code(LINES("(when t (declare (optimize speed)) 1)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(defun f (x) \"Doc.\" (declare (fixnum x)) x)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(defun f (x) (declare (fixnum x)) \"Doc.\" x)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(let ((x 1)) (declare (fixnum x)) (declare (optimize speed)) x)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(dolist (x l) #-genera (declare (string x)) (print x))"), "misplaced-declare"));
    CHECK(!has_code(LINES("(defun f (x) (declare #.*opt*) x)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(my:with-thing (x) (declare (ignore x)) 1)"), "misplaced-declare"));
    CHECK(!has_code(LINES("(with-open-file (s \"f\") (declare (stream s)) (read s))"), "misplaced-declare"));
}

static void TestCallDiagnostics(void) {
    // CL functions, from the generated lambda lists.
    CHECK(has_code(LINES("(car)"), "wrong-arg-count"));
    CHECK(has_code(LINES("(car a b)"), "wrong-arg-count"));
    CHECK(has_code(LINES("(gethash k)"), "wrong-arg-count"));
    CHECK(!has_code(LINES("(gethash k h)", "(gethash k h 0)", "(list)", "(+ 1 2 3 4)", "(format t \"~a\" 1 2)"),
                    "wrong-arg-count"));
    CHECK(has_code(LINES("(make-hash-table :test)"), "odd-keyword-args"));
    CHECK(!has_code(LINES("(make-hash-table :test 'equal :size 10)"), "odd-keyword-args"));
    CHECK(has_code(LINES("(write-string s :start 1)"), "odd-keyword-args")); // the &optional stream ate :start
    CHECK(!has_code(LINES("(list 1 #+sbcl 2)", "(car #+sbcl a #-sbcl b)"), "wrong-arg-count"));
    // File-local definitions.
    const Lines local = LINES("(defun area (w h &optional (d 1)) (* w h d))", "(area 1)", "(area 1 2)", "(area 1 2 3)",
                              "(area 1 2 3 4)");
    CHECK(count_code(diagnostics(local), "wrong-arg-count") == 2);
    CHECK(has_code(LINES("(defun f (&key a b) (list a b))", "(f :c 1)"), "unknown-keyword"));
    CHECK(!has_code(LINES("(defun f (&key a b) (list a b))", "(f :a 1 :b 2)"), "unknown-keyword"));
    CHECK(!has_code(LINES("(defun f (&key a &allow-other-keys) a)", "(f :c 1)"), "unknown-keyword"));
    CHECK(!has_code(LINES("(defun f (&key a) a)", "(f :c 1 :allow-other-keys t)"), "unknown-keyword"));
    CHECK(!has_code(LINES("(defun f (&key ((:the-key k))) k)", "(f :the-key 1)"), "unknown-keyword"));
    CHECK(has_code(LINES("(defmacro m (a &body b) (list a b))", "(m)"), "wrong-arg-count"));
    CHECK(!has_code(LINES("(defmacro m (a &body b) (list a b))", "(m 1 2 3 4)"), "wrong-arg-count"));
    CHECK(has_code(LINES("(defun f () (flet ((g (x) x)) (g)))"), "wrong-arg-count"));
    const Lines incomplete_macro = LINES("(define-modify-macro incomplete)", "(incomplete)");
    CHECK(count_code(diagnostics(incomplete_macro), "wrong-arg-count") == 1);
    CHECK(definition(incomplete_macro, 1, 2, "").found);
    CHECK(has_code(LINES("(define-modify-macro complete (amount) +)", "(complete)"), "wrong-arg-count"));
    // A name defined twice has no single lambda list to check against.
    CHECK(
        !has_code(LINES("#+sbcl (defun f (a) a)", "#-sbcl (defun f (a b) (list a b))", "(f 1 2)"), "wrong-arg-count"));
    // Structures and classes define functions too.
    CHECK(has_code(LINES("(defstruct point x y)", "(point-x)"), "wrong-arg-count"));
    CHECK(has_code(LINES("(defstruct point x y)", "(make-point :z 1)"), "unknown-keyword"));
    CHECK(!has_code(LINES("(defstruct point x y)", "(make-point :x 1 :y 2)", "(point-p 1)", "(copy-point p)"),
                    "wrong-arg-count"));
    CHECK(!has_code(LINES("(defstruct (point (:constructor new-point (x y))) x y)", "(new-point 1 2)"),
                    "wrong-arg-count"));

    // eq on numbers and characters.
    CHECK(has_code(LINES("(eq x 1.5)"), "eq-on-number"));
    CHECK(find_code(LINES("(eq x 1.5)"), "eq-on-number").severity == LISP_CALL_WARNING);
    CHECK(find_code(LINES("(eq x 1)"), "eq-on-number").severity == LISP_CALL_INFORMATION);
    CHECK(has_code(LINES("(eq #\\a c)"), "eq-on-number"));
    CHECK(!has_code(LINES("(eql x 1)", "(eq x 'a)", "(eq x nil)"), "eq-on-number"));
    // Quoting what evaluates to itself.
    CHECK(has_code(LINES("(print ':foo)"), "quoted-self-evaluating"));
    CHECK(has_code(LINES("(print '42)"), "quoted-self-evaluating"));
    CHECK(has_code(LINES("(print '\"s\")"), "quoted-self-evaluating"));
    CHECK(!has_code(LINES("(print 'foo)", "(print '(1 2))", "(print 'nil)", "`(a ',b)"), "quoted-self-evaluating"));
    CHECK(!has_code(LINES("(print '(:a 1))"), "quoted-self-evaluating"));
    // case keys.
    CHECK(has_code(LINES("(case x ('a 1))"), "quoted-case-key"));
    CHECK(has_code(LINES("(case x (('a 'b) 1))"), "quoted-case-key"));
    CHECK(!has_code(LINES("(case x (a 1) ((b c) 2) (otherwise 3))"), "quoted-case-key"));
    // Redefinition.
    CHECK(has_code(LINES("(defun f () 1)", "(defun f () 2)"), "redefinition"));
    CHECK(find_code(LINES("(defun f () 1)", "(defun f () 2)"), "redefinition").range.line == 1);
    CHECK(!has_code(LINES("#+sbcl (defun f () 1)", "#-sbcl (defun f () 2)"), "redefinition"));
    CHECK(!has_code(LINES("(defgeneric f (x))", "(defmethod f ((x t)) 1)", "(defmethod f ((x integer)) 2)"),
                    "redefinition"));
    CHECK(!has_code(LINES("(in-package :a)", "(defun f () 1)", "(in-package :b)", "(defun f () 2)"), "redefinition"));
}

static void TestNamingDiagnostics(void) {
    CHECK(has_code(LINES("(defvar counter 0)"), "defvar-naming"));
    CHECK(find_code(LINES("(defvar counter 0)"), "defvar-naming").severity == LISP_CALL_HINT);
    CHECK(!has_code(LINES("(defvar *counter* 0)", "(defparameter *limit* 10)"), "defvar-naming"));
    CHECK(has_code(LINES("(defconstant pi2 6.28)"), "defconstant-naming"));
    CHECK(!has_code(LINES("(defconstant +pi2+ 6.28)"), "defconstant-naming"));
    // A file with its own consistent house style is not nagged.
    CHECK(!has_code(LINES("(defconstant a 1)", "(defconstant b 2)", "(defconstant c 3)"), "defconstant-naming"));

    CHECK(has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (let ((*depth* 0)) (g)))",
                         "(defun g () 1)"),
                   "lexical-earmuffs"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defvar *depth* 0)",
                          "(defun f () (let ((*depth* 1)) (g)))", "(defun g () 1)"),
                    "lexical-earmuffs"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)",
                          "(defun f () (let ((*print-base* 16)) (print 1)))"),
                    "lexical-earmuffs"));
    // Unknown in CL-USER: an implementation's special may be inherited.
    CHECK(!has_code(LINES("(defun f () (let ((*stepper-hook* 0)) (g)))", "(defun g () 1)"), "lexical-earmuffs"));
}

static void TestNameCalibration(void) {
    const Lines own = LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (frobnicate 1))");
    CHECK(has_code(own, "undefined-function"));
    // CL-USER: only a near-miss of a known name is reported there.
    CHECK(has_code(LINES("(defun f (l) (mapcr #'1+ l))"), "undefined-function"));
    CHECK(
        contains(find_code(LINES("(defun f (l) (mapcr #'1+ l))"), "undefined-function").message, "Did you mean `mapc"));
    CHECK(!has_code(LINES("(defun f () (frobnicate 1))"), "undefined-function"));
    CHECK(!has_code(LINES("(exit)", "(sb-ext:quit)"), "undefined-function"));
    // The file's package is defined elsewhere: nothing is known.
    CHECK(!has_code(LINES("(in-package :somewhere)", "(defun f () (frobnicate 1))"), "undefined-function"));
    // Uses another package: nothing is known.
    CHECK(
        !has_code(LINES("(defpackage :demo (:use :cl :alexandria))", "(in-package :demo)", "(defun f () (flatten 1))"),
                  "undefined-function"));
    // :import-from names are known.
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl) (:import-from :alexandria #:flatten))", "(in-package :demo)",
                          "(defun f () (flatten 1))"),
                    "undefined-function"));
    // Defined anywhere in the file, in any order, or locally.
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (g) (h))",
                          "(defun g () 1)", "(defmacro h () 2)", "(defun k () (flet ((local () 1)) (local)))"),
                    "undefined-function"));
    // More than five unknown names: part of something bigger.
    CHECK(!has_code(
        LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (a1) (a2) (a3) (a4) (a5) (a6))"),
        "undefined-function"));
    // Defined dynamically.
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)",
                          "(defmacro define-thing (n) `(defun ,n () 1))", "(define-thing zap)", "(defun f () (zap))"),
                    "undefined-function"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(setf (fdefinition 'zap) #'car)",
                          "(defun f () (zap 1))"),
                    "undefined-function"));
    // Not under a feature for another platform.
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () #+ccl (frob 1) 2)"),
                    "undefined-function"));
    // CALL-NEXT-METHOD is every method's.
    CHECK(
        !has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defmethod m (x) (call-next-method))"),
                  "undefined-function"));

    // setq of a name nothing binds.
    CHECK(has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (setq total 1))"),
                   "setq-undefined"));
    CHECK(!has_code(
        LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defvar total 0)", "(defun f () (setq total 1))"),
        "setq-undefined"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f (x) (setq x 1) x)"),
                    "setq-undefined"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)", "(defun f () (setf *elsewhere* 1))"),
                    "setq-undefined"));
    CHECK(!has_code(LINES("(defpackage :demo (:use :cl))", "(in-package :demo)",
                          "(defun f (o) (with-slots (total) o (setf total 1)))"),
                    "setq-undefined"));
    CHECK(!has_code(LINES("(in-package :elsewhere)", "(defun f () (setq total 1))"), "setq-undefined"));
}

static void TestReaderDiagnosticsAndReadtables(void) {
    CHECK(has_code(LINES("(defun f ("), "unbalanced-paren"));
    CHECK(has_code(LINES("#[1 2]"), "unknown-dispatch"));
    // A file that installs its own reader macros reads them fine.
    CHECK(!has_code(LINES("(named-readtables:in-readtable :interpol)", "#?\"x\""), "unknown-dispatch"));
    CHECK(!has_code(LINES("(set-dispatch-macro-character #\\# #\\? #'reader)", "#?x"), "unknown-dispatch"));
    CHECK(!has_code(LINES("(ccl::foo #_malloc #$O_RDONLY)"), "unknown-dispatch"));
}

static void TestCleanFile(void) {
    // An idiomatic file is entirely quiet.
    const Lines clean =
        LINES(";;;; demo.lisp", "(defpackage #:demo", "  (:use #:cl)", "  (:export #:area #:shape))",
              "(in-package #:demo)", "", "(defvar *registry* (make-hash-table :test 'equal))",
              "(defconstant +golden+ 1.618d0)", "", "(defclass shape ()",
              "  ((name :initarg :name :initform \"?\" :accessor shape-name)))", "", "(defgeneric area (shape)",
              "  (:documentation \"The area.\")", "  (:method ((s shape)) (declare (ignore s)) 0))", "",
              "(defstruct (circle (:conc-name c-)) (r 1 :type real))", "", "(defmethod area :around ((s shape))",
              "  (let ((result (call-next-method)))", "    (if (numberp result) result 0)))", "",
              "(defun register (s &key (key (shape-name s)) force)", "  \"Remember S.\"", "  (declare (type shape s))",
              "  (when (or force (not (gethash key *registry*)))", "    (setf (gethash key *registry*) s))",
              "  (loop for k being the hash-keys of *registry* using (hash-value v)",
              "        when (eq v s) collect k into keys", "        finally (return (values keys (length keys)))))", "",
              "(defun circle-area (c)", "  (* pi (expt (c-r c) 2)))", "", "(defun walk (tree fn)",
              "  (labels ((rec (x depth)", "             (cond ((null x) nil)",
              "                   ((consp x) (rec (car x) (1+ depth)) (rec (cdr x) depth))",
              "                   (t (funcall fn x depth)))))", "    (rec tree 0)))", "", "(defun safe-div (a b)",
              "  (handler-case (/ a b)", "    (division-by-zero () nil)", "    (:no-error (q) q)))", "",
              "(defun parse (string)", "  (with-input-from-string (in string)",
              "    (destructuring-bind (op &rest args) (read in)",
              "      (multiple-value-bind (n ok) (values (length args) t)", "        (list op n ok)))))", "",
              "(defmacro with-timing ((var) &body body)", "  (let ((start (gensym)))",
              "    `(let ((,start (get-internal-real-time)))", "       (multiple-value-prog1 (progn ,@body)",
              "         (setf ,var (- (get-internal-real-time) ,start))))))", "", "(defun timed (thunk)",
              "  (let ((elapsed 0))", "    (with-timing (elapsed) (funcall thunk))", "    elapsed))", "",
              "(defun counts (list)", "  (let ((table (make-hash-table)))", "    (dolist (x list table)",
              "      (incf (gethash x table 0)))))", "", "(defun f2 (x)", "  (block outer", "    (tagbody", "     top",
              "       (when (> x 10) (return-from outer x))", "       (incf x)", "       (go top))))", "",
              "(defun classify (x)", "  (typecase x", "    (integer :int)", "    #+sbcl (sb-ext:word :word)",
              "    (t (ecase (type-of x) (symbol :sym)))))", "", "(defun do-sum (n)", "  (do ((i 0 (1+ i))",
              "       (acc 0 (+ acc i)))", "      ((>= i n) acc)))", );
    const LispDocumentDiagnostics diags = diagnostics(clean);
    for (size_t j = 0; j < diags.len; j++)
        fprintf(stderr, "unexpected: %s: %s\n", str_cstr(&diags.items[j].code), str_cstr(&diags.items[j].message));
    CHECK(diags.len == 0);
}

// --- Editor features -------------------------------------------------------

static void TestSymbols(void) {
    const Lines doc = LINES(";;;; Shapes",                                         // 0
                            "(defclass shape () ((name :accessor shape-name) w))", // 1
                            "(defstruct point x (y 0))",                           // 2
                            ";;;; Functions",                                      // 3
                            "(defun area (s) s)",                                  // 4
                            "(defmethod area ((s point)) 0)",                      // 5
                            "(defgeneric perimeter (s))",                          // 6
                            "(defmacro with-x (&body b) b)",                       // 7
                            "(defvar *v* 1)",                                      // 8
                            "(defconstant +c+ 2)",                                 // 9
                            "(defun (setf thing) (v o) (list v o))",               // 10
                            "(eval-when (:compile-toplevel) (defun hidden () 1))", // 11
                            "#+(or) (defun dead () 1)",                            // 12
                            "(define-condition oops (error) ())",                  // 13
                            "(deftype index () 'fixnum)",                          // 14
                            "(in-package :foo)",                                   // 15
    );
    const LispDocumentSymbols syms = symbols(doc);

    CHECK(find_symbol(syms, "Shapes") != NULL && find_symbol(syms, "Shapes")->kind == LISP_DOCUMENT_NAMESPACE);
    CHECK(find_symbol(syms, "Functions") != NULL);
    CHECK(find_symbol(syms, "shape") != NULL && find_symbol(syms, "shape")->kind == LISP_DOCUMENT_CLASS);
    const LispDocumentSymbol *name_slot = find_symbol(syms, "name");
    CHECK(name_slot != NULL && name_slot->kind == LISP_DOCUMENT_FIELD);
    CHECK(eq(syms.items[(size_t)name_slot->parent].name, "shape"));
    CHECK(find_symbol(syms, "w") != NULL && find_symbol(syms, "w")->kind == LISP_DOCUMENT_FIELD);
    CHECK(find_symbol(syms, "point") != NULL && find_symbol(syms, "point")->kind == LISP_DOCUMENT_STRUCT);
    CHECK(find_symbol(syms, "y") != NULL && find_symbol(syms, "y")->kind == LISP_DOCUMENT_FIELD);
    const LispDocumentSymbol *area = find_symbol(syms, "area");
    CHECK(area != NULL && area->kind == LISP_DOCUMENT_FUNCTION && eq(area->detail, "(s)"));
    CHECK(eq(syms.items[(size_t)area->parent].name, "Functions"));
    bool method = false;
    for (size_t j = 0; j < syms.len; j++) {
        const LispDocumentSymbol s = syms.items[j];
        if (eq(s.name, "area") && s.kind == LISP_DOCUMENT_METHOD && eq(s.detail, "(point)")) method = true;
    }
    CHECK(method);
    CHECK(find_symbol(syms, "perimeter")->kind == LISP_DOCUMENT_INTERFACE);
    CHECK(find_symbol(syms, "with-x")->kind == LISP_DOCUMENT_FUNCTION);
    CHECK(find_symbol(syms, "*v*")->kind == LISP_DOCUMENT_VARIABLE);
    CHECK(find_symbol(syms, "+c+")->kind == LISP_DOCUMENT_CONSTANT);
    CHECK(find_symbol(syms, "(setf thing)") != NULL);
    CHECK(find_symbol(syms, "hidden") != NULL);
    CHECK(find_symbol(syms, "dead") == NULL);
    CHECK(find_symbol(syms, "oops")->kind == LISP_DOCUMENT_CLASS);
    CHECK(find_symbol(syms, "index")->kind == LISP_DOCUMENT_TYPE_PARAMETER);
    CHECK(find_symbol(syms, ":foo")->kind == LISP_DOCUMENT_PACKAGE);
    CHECK(find_symbol(syms, "area")->selection.line == 4 && find_symbol(syms, "area")->selection.col == 7);
}

static void TestFolds(void) {
    const Lines doc = LINES(";; one",         // 0
                            ";; two",         // 1
                            "(defun f (x)",   // 2
                            "  (let ((y x))", // 3
                            "    y))",        // 4
                            "#| block",       // 5
                            "   comment |#",  // 6
                            "(a) ; trailing", // 7
                            "; lone",         // 8
    );
    const LispDocumentFolds folds = folds_for(doc);
    CHECK(has_fold(folds, 0, 1, true));
    CHECK(has_fold(folds, 2, 4, false));
    CHECK(has_fold(folds, 3, 4, false));
    CHECK(has_fold(folds, 5, 6, true));
    for (size_t i = 0; i < folds.len; i++)
        CHECK(folds.items[i].start_line != 7 && folds.items[i].start_line != 8);
}

static void TestDefinitionReferencesRename(void) {
    const Lines doc = LINES("(defun helper (n) (* n 2))",                    // 0
                            "(defun main (list)",                            // 1
                            "  (let ((n 1))",                                // 2
                            "    (setq n (helper n))",                       // 3
                            "    (mapcar #'helper list)",                    // 4
                            "    (funcall 'helper n)))",                     // 5
                            "(defun other (n) (block b (return-from b n)))", // 6
    );
    // The local `n` on line 3 goes to the let binding, not the parameter of helper.
    LispDocumentDefinition loc = definition(doc, 3, 11, "");
    CHECK(loc.found && loc.range.line == 2 && loc.range.col == 9);
    loc = definition(doc, 3, 14, ""); // helper
    CHECK(loc.found && loc.range.line == 0 && loc.range.col == 7);
    loc = definition(doc, 5, 15, ""); // 'helper (quoted) falls back to the definition
    CHECK(loc.found && loc.range.line == 0);
    loc = definition(doc, 6, 39, ""); // return-from b
    CHECK(loc.found && loc.range.line == 6 && loc.range.col == 24);
    CHECK(!definition(doc, 4, 6, "").found); // mapcar is CL's

    const LispScopeReferences refs = references(doc, 2, 9);
    CHECK(refs.len == 4); // binding, setq target, helper's argument, funcall argument
    CHECK(refs.items[0].definition);
    CHECK(refs.items[1].write);
    const LispScopeReferences fn = references(doc, 0, 8);
    CHECK(fn.len == 4); // defun, call, #'helper, 'helper
    const LispScopeReferences cl = references(doc, 4, 6);
    CHECK(cl.len == 1);

    LispRenameTarget t = prepare(doc, 2, 9);
    CHECK(t.found && eq(t.placeholder, "n"));
    CHECK(!prepare(doc, 4, 6).found); // mapcar
    LispRenameResult edits = rename_at(doc, 2, 9, "count");
    CHECK(!edits.error.len && edits.references.len == 4);
    for (size_t i = 0; i < edits.references.len; i++) {
        LispReaderRange range = edits.references.items[i].range;
        CHECK(range.line >= 2 && range.line <= 5);
    }
    edits = rename_at(doc, 0, 8, "twice");
    CHECK(edits.references.len == 4);
    edits = rename_at(doc, 2, 9, "two words");
    CHECK(!edits.references.len && edits.error.len);
    edits = rename_at(doc, 2, 9, "pkg:x");
    CHECK(!edits.references.len && edits.error.len);

    // Declarations follow a rename.
    const Lines decl = LINES("(defun f (x) (declare (ignorable x)) x)");
    CHECK(rename_at(decl, 0, 10, "y").references.len == 3);
    // A package prefix is kept: only the name part is replaced.
    const Lines qual = LINES("(defun f () 1)", "(cl-user::f)");
    edits = rename_at(qual, 0, 7, "g");
    CHECK(edits.references.len == 2 && edits.references.items[1].range.col == 10);
}

static void TestSignatureHelp(void) {
    const Lines doc = LINES("(defun area (w h &optional (d 1) &key unit) (list w h d unit))", "(area 1 2 3 :unit :m)",
                            "(gethash k table ", "(make-hash-table :test 'eql :size ");
    LispDocumentSignature sig = signature(doc, 1, 6, "");
    CHECK(sig.found && eq(sig.label, "(area w h &optional (d 1) &key unit)"));
    CHECK(sig.parameters.params.len == 4);
    CHECK(sig.parameters.active == 0);
    CHECK(signature(doc, 1, 10, "").parameters.active == 2); // the optional d
    CHECK(signature(doc, 1, 13, "").parameters.active == 3); // on :unit
    CHECK(signature(doc, 1, 19, "").parameters.active == 3); // its value
    sig = signature(doc, 2, 17, "");
    CHECK(sig.found && eq(sig.label, "(gethash key hash-table &optional default)"));
    CHECK(sig.parameters.active == 2);
    sig = signature(doc, 3, 34, "");
    CHECK(sig.found && sv_starts_with(str_view(&sig.parameters.params.items[sig.parameters.active]), SV_LIT("(size")));
    CHECK(!signature(doc, 1, 2, "").found); // on the operator itself
}

static void TestCompletionAndHover(void) {
    const Lines doc = LINES("(defun my-helper (alpha) alpha)", "(defun g (beta)", "  (let ((gamma 1))", "    (my-h",
                            "    (mapc", "    (make-hash-table :te", "    ga", "    (MAPC");

    LispDocumentCompletions items = completions(doc, 3, 9, "");
    CHECK(offers(items, "my-helper"));
    CHECK(items.items[0].replace_start == 5 && items.items[0].replace_end == 9);
    items = completions(doc, 4, 9, "");
    CHECK(offers(items, "mapcar") && offers(items, "mapcan"));
    items = completions(doc, 5, 24, "");
    CHECK(items.len && eq(items.items[0].label, "test"));
    items = completions(doc, 6, 6, "");
    CHECK(offers(items, "gamma"));
    items = completions(doc, 7, 9, "");
    bool upper = false;
    for (size_t j = 0; j < items.len; j++) {
        LispDocumentCompletion i = items.items[j];
        upper = upper || (eq(i.label, "mapcar") && eq(i.insert_text, "MAPCAR"));
    }
    CHECK(upper); // typed in upper case, inserted in upper case
    CHECK(eq(completions(doc, 3, 9, "").items[0].insert_text, "my-helper"));

    LispDocumentHover h = hover(doc, 3, 3, ""); // nothing known: my-h is a prefix
    (void)h;
    h = hover(LINES("(gethash k h)"), 0, 3, "");
    CHECK(h.found && contains(h.text, "(gethash key hash-table &optional default)"));
    h = hover(LINES("(defun f (x) \"Doubles X.\" (* x 2))", "(f 1)"), 1, 1, "");
    CHECK(h.found && contains(h.text, "Doubles X.") && contains(h.text, "(f x)"));
    h = hover(LINES("(loop for x in l collect x)"), 0, 7, "");
    CHECK(h.found && contains(h.text, "loop keyword"));
    h = hover(LINES("(defun f (&key a) a)"), 0, 11, "");
    CHECK(h.found && contains(h.text, "lambda-list keyword"));
    h = hover(LINES("(let ((x 1)) x)"), 0, 13, "");
    CHECK(h.found && contains(h.text, "lexical variable"));
    h = hover(LINES("(if a b)"), 0, 2, "");
    CHECK(h.found && contains(h.text, "special operator"));
}

// --- Indentation ---------------------------------------------------------

static void TestIndentation(void) {
    check_indent(LINES("(defun foo (x y", "            &optional z)", "  \"Doc.\"", "  (let ((a 1)", "        (b 2))",
                       "    (when (> a b)", "      (print a))", "    (list 1 2", "          3)", "    (funcall",
                       "     #'foo", "     1)))", ));
    check_indent(LINES("(cond ((= x 1)", "       (bar x))", "      (t", "       (baz y)))", ));
    check_indent(LINES("(flet ((helper (q)", "         (* q 2)))", "  (handler-case (helper 1)", "    (error (e)",
                       "      (print e))))", ));
    check_indent(LINES("(multiple-value-bind (q r)", "    (floor 10 3)", "  (list q r))", ));
    check_indent(
        LINES("(defclass point ()", "  ((x :initarg :x", "      :accessor x))", "  (:documentation \"pt\"))", ));
    check_indent(LINES("(loop for i from 0 below 10", "      collect i)", ));
    check_indent(LINES("'(a b", "  c)", ));
    check_indent(LINES("`(defun ,name ()", "   (body))", ));
    check_indent(LINES("(defmethod area :around ((s square))", "  (call-next-method))", ));
    check_indent(LINES("(case x", "  (:a (one)", "      (two))", "  (t 3))", ));
    check_indent(LINES("(alexandria:when-let ((x (foo)))", "  x)", ));
    // Lambda lists continue two past the last &keyword (Emacs's
    // lisp-lambda-list-keyword-parameter-indentation); `&allow-other-keys))'
    // is not a keyword to its regexp, which wants a blank after it.
    check_indent(LINES("(defgeneric create (regex &key case-insensitive", "                            multi-line",
                       "                            &allow-other-keys))", ));
    // LOOP: every line of an extended loop six past its paren, as Emacs does.
    check_indent(LINES("(loop for x in list", "      do (print x)", "      (print 2)", "      collect x)", ));
    check_indent(LINES("(cond", "  ((a) b)", "  (t c))", ));
    check_indent(LINES("(deftest copy.1", "    (let ((a 1))", "      a)", "  1)", ));
    check_indent(LINES("(defvar *x*", "  1", "  \"Doc.\")", ));
    check_indent(LINES("(asdf:defsystem \"demo\"", "    :depends-on (:alexandria)", "    :components ((:file \"a\")",
                       "                 (:file \"b\")))", ));
    check_indent(LINES("(destructuring-bind", "      (a b)", "    list", "  (+ a b))", ));
    check_indent(LINES("(list #\\( a", "      b)", ));
    // Strings and block comments are never touched.
    const Lines text = LINES("(defun f ()", "  \"First line", "        stays here\"", "#| x", "      y |#", "1)");
    StrList out = lisp_reindent_lines(source(text)->src, text.len);
    CHECK(eq(out.items[2], text.items[2]) && eq(out.items[4], text.items[4]));
    strlist_free(&out);
    Lines margins = LINES("(defun f ()", ";;; top", "      ; margin", ";; inner", "1)");
    StrList comments = lisp_reindent_lines(source(margins)->src, margins.len);
    CHECK(eq(comments.items[1], ";;; top") && eq(comments.items[2], "      ; margin") &&
          eq(comments.items[3], "  ;; inner"));
    strlist_free(&comments);
    StrList blank = lisp_reindent_lines(source(LINES("(a", "   ", "b)"))->src, 3);
    CHECK(!blank.items[1].len);
    strlist_free(&blank);

    // Incomplete code above: just count open forms.
    CHECK(indent(LINES("(defun f (x)", "  (let ((y 1))", ""), 2) == 4);
    CHECK(indent(LINES("(defun f (x)", ""), 1) == 2);
    CHECK(indent(LINES("(foo bar", ""), 1) == 5);
    CHECK(indent(LINES("(foo", ""), 1) == 1);
    CHECK(indent(LINES("(a))) (b", ""), 1) == 0);       // stray parens close the form, as in Emacs
    CHECK(indent(LINES("  (print \"abc", ""), 1) == 2); // inside a string: the previous margin
    CHECK(indent(LINES("(a)", ""), 1) == 0);
    CHECK(indent(LINES(), 0) == 0);
    // Formatting is lisp_format.h's formatter, as one edit over the lines that changed.
    LispDocumentEdit edit = format_lines(LINES("(defun f ( )", "1", "  )", "(g)  "));
    CHECK(edit.changed && edit.range.line == 0 && edit.range.end_line == 4 &&
          eq(edit.text, "(defun f ()\n  1)\n(g)\n"));
    CHECK(!format_lines(LINES("(defun f ()", "  1)")).changed);
    CHECK(!format_lines(LINES("(defun f ()", "1")).changed);
}

// --- CLI ----------------------------------------------------------------------

static void TestLintFormat(void) {
    CHECK(eq(lint_message("src/a.lisp", LISP_CALL_WARNING),
             "src/a.lisp:5:3: warning: `x` is never used. [unused-variable]"));
    Str msg = lint_message("-", LISP_CALL_WARNING);
    CHECK(sv_starts_with(str_view(&msg), SV_LIT("<stdin>:5:3:")));
    CHECK(lisp_lsp_diagnostic_fails(LISP_CALL_WARNING));
    CHECK(contains(lint_message("a", LISP_CALL_HINT), ": hint: "));
    CHECK(!lisp_lsp_diagnostic_fails(LISP_CALL_HINT));
    CHECK(contains(lint_message("a", LISP_CALL_INFORMATION), ": info: "));
    CHECK(contains(lint_message("a", LISP_CALL_ERROR), ": error: "));
}

static void TestTables(void) {
    CHECK(kLispClDeclCount == 978);
    for (size_t i = 1; i < kLispClDeclCount; i++)
        CHECK(strcmp(kLispClDecls[i - 1].name, kLispClDecls[i].name) < 0);
    const LispClDecl *d = lisp_lsp_find_cl("MAKE-HASH-TABLE");
    CHECK(d && lisp_lsp_cl_has_kind(d, SV_LIT("function")));
    CHECK(lisp_lsp_cl_has_kind(lisp_lsp_find_cl("LIST"), SV_LIT("class")));
    CHECK(lisp_lsp_cl_has_kind(lisp_lsp_find_cl("IF"), SV_LIT("special-operator")));
    CHECK(!lisp_lsp_find_cl("NOT-A-CL-SYMBOL"));
    LispLspVocab vocab = lisp_lsp_vocab(LISP_LSP_VOCAB_SPECIAL_FORMS);
    CHECK(vocab.count == 25);
    for (size_t i = 0; i < vocab.count; i++)
        CHECK(lisp_lsp_cl_has_kind(lisp_lsp_find_cl(vocab.entries[i].name), SV_LIT("special-operator")));
    CHECK(lisp_lsp_find_vocab(SV_LIT("&KEY")) && lisp_lsp_find_loop_keyword(SV_LIT("COLLECT")));
    LispLspLambdaShape s = lisp_lsp_lambda_text(SV_LIT("key hash-table &optional default"));
    CHECK(s.required == 2 && s.optional == 1 && !s.rest && !s.key);
    strlist_free(&s.keys);
    LispLspLambdaShape k = lisp_lsp_lambda_text(SV_LIT("&key (test 'eql) ((:size sz) 7) &allow-other-keys"));
    CHECK(k.key && k.allow_other_keys && k.keys.len == 2 && eq(k.keys.items[0], "TEST") && eq(k.keys.items[1], "SIZE"));
    strlist_free(&k.keys);
    s = lisp_lsp_lambda_text(SV_LIT("&whole w name &body b"));
    CHECK(s.required == 1);
    strlist_free(&s.keys);
    StrList parts = lisp_lsp_lambda_split(SV_LIT("(a b) &key (c \"x y\")"));
    CHECK(parts.len == 3 && eq(parts.items[2], "(c \"x y\")"));
    strlist_free(&parts);
}

// --- Project libraries (lisp_lsp_library.h) ----------------------------

const char kDmAsd[] = ";;;; Generated by Rosetta.\n"
                      "(asdf:defsystem \"datamunge\"\n"
                      "  :depends-on (\"cffi\")\n"
                      "  :components ((:module \"src\" :components ((:file \"package\") (:file \"datamunge\")))))\n";

const char kDmPackage[] =
    "(defpackage #:datamunge\n"
    "  (:use)\n"
    "  (:nicknames #:dm)\n"
    "  (:documentation \"Native C++ module `datamunge`, bound by Rosetta.\")\n"
    "  (:export #:base #:dual #:make-dual #:expr #:make-expr #:leaf #:make-leaf #:multiply #:value\n"
    "           #:add #:kind #:+golden+ #:ref))\n"
    "(defpackage #:datamunge.rosetta (:use #:common-lisp))\n";

const char kDmSource[] = "(in-package #:datamunge.rosetta)\n"
                         "\n"
                         "(defun %call (id self args) (list id self args))\n"
                         "\n"
                         "(defclass datamunge:base () ()\n"
                         "  (:documentation \"Base of every value.\"))\n"
                         "\n"
                         "(defclass datamunge:dual (datamunge:base) ()\n"
                         "  (:documentation \"A dual number.\n"
                         "\n"
                         "Constructors:\n"
                         "  (make-dual value derivative)\"))\n"
                         "\n"
                         "(defclass datamunge:expr (datamunge:base) ()\n"
                         "  (:documentation \"An expression.\"))\n"
                         "\n"
                         "(defclass datamunge:leaf (datamunge:dual) ()\n"
                         "  (:documentation \"A leaf dual.\"))\n"
                         "\n"
                         "(defun datamunge:make-dual (value derivative)\n"
                         "  \"A dual number.\n"
                         "\n"
                         "  (make-dual value derivative) → dual\n"
                         "    value       double-float  the value\n"
                         "    derivative  double-float  its derivative\"\n"
                         "  (%call 1 nil (list value derivative)))\n"
                         "\n"
                         "(defun datamunge:make-expr (x)\n"
                         "  \"An expression.\n"
                         "\n"
                         "  (make-expr x) → expr\"\n"
                         "  (%call 2 nil (list x)))\n"
                         "\n"
                         "(defun datamunge:make-leaf ()\n"
                         "  \"A leaf.\n"
                         "\n"
                         "  (make-leaf) → leaf\"\n"
                         "  (%call 3 nil nil))\n"
                         "\n"
                         "(defgeneric datamunge:multiply (self &rest args)\n"
                         "  (:documentation \"Methods: dual, expr.\"))\n"
                         "\n"
                         "(defmethod datamunge:multiply ((self datamunge:dual) &rest args)\n"
                         "  \"Multiplies two duals.\n"
                         "\n"
                         "  (multiply dual other) → dual\"\n"
                         "  (%call 4 self args))\n"
                         "\n"
                         "(defmethod datamunge:multiply ((self datamunge:expr) &rest args)\n"
                         "  \"Multiplies two expressions.\n"
                         "\n"
                         "  (multiply expr other) → expr\"\n"
                         "  (%call 5 self args))\n"
                         "\n"
                         "(defgeneric datamunge:value (self &rest args)\n"
                         "  (:documentation \"Methods: dual (field).\"))\n"
                         "\n"
                         "(defmethod datamunge:value ((self datamunge:dual) &rest args)\n"
                         "  \"The value.\n"
                         "\n"
                         "  (value dual) → double-float\"\n"
                         "  (%call 6 self args))\n"
                         "\n"
                         "(defmethod (setf datamunge:value) (new (self datamunge:dual) &rest args)\n"
                         "  (%call 7 self (cons new args)))\n"
                         "\n"
                         "(defun datamunge:add (a &optional (b nil b-p) (c nil c-p))\n"
                         "  \"Adds three integers.\n"
                         "\n"
                         "  (add a &optional (b 10) (c 100)) → integer\n"
                         "    a  integer  first term\n"
                         "    → the sum\n"
                         "\n"
                         "Errors (signalled as DATAMUNGE:NATIVE-ERROR):\n"
                         "  std::out_of_range: never\"\n"
                         "  (%call 8 nil (cond (c-p (list a b c)) (b-p (list a b)) (t (list a)))))\n"
                         "\n"
                         "(deftype datamunge:kind ()\n"
                         "  \"Kinds.\n"
                         "\n"
                         "Values: :small (0), :large (1).\"\n"
                         "  '(member :small :large))\n"
                         "\n"
                         "(defconstant datamunge:+golden+ 1.618d0\n"
                         "  \"The golden ratio.\")\n";

static const char *project_path(Str root, const char *name) {
    Case *c = source(LINES());
    c->text = path_join(str_view(&root), sv_from_cstr(name));
    return str_cstr(&c->text);
}
static void rewrite_source(Str root, const char *text, int delay) {
    const char *relative = "lib/dm/src/datamunge.lisp";
    test_write_file(root, relative, text);
    time_t stamp = time(NULL) + delay;
#ifdef _WIN32
    struct _utimbuf times = {stamp, stamp};
    if (_utime(project_path(root, relative), &times)) abort();
#else
    struct utimbuf times = {stamp, stamp};
    if (utime(project_path(root, relative), &times)) abort();
#endif
}
static void set_library(const char *dir) {
#ifdef _WIN32
    if (_putenv_s("MEP_LISP_LIBRARY", dir ? dir : "")) abort();
#else
    if (dir ? setenv("MEP_LISP_LIBRARY", dir, 1) : unsetenv("MEP_LISP_LIBRARY")) abort();
#endif
}
static int Find(Lines lines, const char *needle, int nth) {
    for (size_t i = 0; i < lines.len; i++) {
        const char *start = lines.items[i];
        for (const char *p = strstr(start, needle); p; p = strstr(p + 1, needle))
            if (!nth--) return (int)i * 1000 + (int)(p - start);
    }
    return -1;
}
static LispDocumentHover HoverOn(Lines lines, const char *path, const char *needle, int offset, int nth) {
    int at = Find(lines, needle, nth);
    CHECK(at >= 0);
    return hover(lines, at / 1000, at % 1000 + offset, path);
}

static void TestProjectLibrary(void) {
    Str base = test_workspace();
    Str root = path_join(str_view(&base), SV_LIT("project"));
    test_write_file(root, ".git/HEAD", "");
    test_write_file(root, "lib/dm/datamunge.asd", kDmAsd);
    test_write_file(root, "lib/dm/src/package.lisp", kDmPackage);
    test_write_file(root, "lib/dm/src/datamunge.lisp", kDmSource);
    test_write_file(root, "build/other/datamunge.asd", "(asdf:defsystem \"datamunge\" :components ((:file \"x\")))");
    const char *user = project_path(root, "examples/autodiff_ex.lisp");
    StrList asds = lisp_lib_document_asds(sv_from_cstr(user));

    CHECK(asds.len == 1 && contains(asds.items[0], "lib/dm/datamunge.asd"));
    const StrView asd_lines[] = {
        SV_LIT("(asdf:defsystem \"datamunge\" :components "
               "((:module \"src\" :components ((:file \"package\") (:file \"datamunge\")))))"),
    };
    strlist_free(&asds);
    LispAsdSystems systems = lisp_lib_parse_asd(asd_lines, 1, sv_from_cstr(project_path(root, "lib/dm/datamunge.asd")));

    CHECK(systems.len == 1 && sv_eq_cstr(str_view(&systems.items[0].name), "datamunge") &&
          systems.items[0].files.len == 2 && contains(systems.items[0].files.items[1], "lib/dm/src/datamunge.lisp"));
    lisp_lib_asd_free(&systems);

    // The index of one file.
    {
        ARRAY(StrView) lines = {0};
        for (const char *p = kDmSource; *p;) {
            const char *end = strchr(p, '\n');
            if (!end) break;
            array_push(&lines, sv_make(p, (size_t)(end - p)));
            p = end + 1;
        }
        LispLibSource src_index = lisp_lib_index_source(lines.items, lines.len);
        array_free(&lines);

        int methods = 0;
        bool setf = false;
        for (size_t i = 0; i < src_index.defs.len; ++i) {
            const LispLibSourceDef d = src_index.defs.items[i];
            Str name = d.name;
            if (d.kind == LISP_LIB_METHOD && eq(name, "MULTIPLY")) methods++;
            if (eq(name, "(SETF VALUE)") && eq(d.specializer, "DUAL")) setf = true;
            if (eq(name, "MAKE-DUAL")) CHECK(eq(d.returns, "DUAL") && eq(d.package, "DATAMUNGE"));
            if (eq(name, "%CALL")) CHECK(eq(d.package, "DATAMUNGE.ROSETTA"));
            if (eq(name, "LEAF")) CHECK(d.supers.len == 1 && eq(d.supers.items[0], "DUAL"));
        }
        lisp_lib_source_free(&src_index);
        CHECK(methods == 2 && setf);
        StrList signatures = lisp_lib_doc_signatures(
            SV_LIT("Adds.\n\n  (add a &optional (b 10)) → integer\n    a  integer"), SV_LIT("add"));
        CHECK(signatures.len == 1 && eq(signatures.items[0], "a &optional (b 10)"));
        strlist_free(&signatures);
        Str md = lisp_lib_doc_markdown(SV_LIT("Adds.\n\n  (add a) → integer\n    a  integer\n\nMore."));
        CHECK(eq(md, "Adds.\n\n\140\140\140lisp\n(add a) → integer\n  a  integer\n\140\140\140\n\nMore."));
        str_free(&md);
    }

    // Global nickname: hover shows the docstring as markdown.
    const Lines user_lines = LINES(
        "(asdf:load-system \"datamunge\")", "(defpackage #:demo (:use #:cl) (:local-nicknames (#:d #:datamunge)))",
        "(in-package #:demo)", "(print (dm:add 1 2))", "(print (d:make-dual 2 1))", "(print datamunge:+golden+)",
        "(defun f (x) (d:multiply x x))",
        "(list (d:make-expr 1) (d:make-expr 2) (d:make-expr 3) (typep 1 'd:kind) (make-instance 'd:dual))", );
    LispDocumentHover h = HoverOn(user_lines, user, "dm:add", 4, 0);
    CHECK(h.found && h.markdown && contains(h.text, "**function** `datamunge:add`") &&
          contains(h.text, "Adds three integers.") && contains(h.text, "```lisp\n(add a &optional (b 10)") &&
          contains(h.text, "System `datamunge`"));
    // Local nickname.
    h = HoverOn(user_lines, user, "d:make-dual", 4, 0);
    CHECK(h.found && contains(h.text, "`datamunge:make-dual`") &&
          contains(h.text, "(make-dual value derivative) → dual"));
    // The package prefix itself.
    h = HoverOn(user_lines, user, "dm:add", 0, 0);
    CHECK(h.found && contains(h.text, "**package** `DATAMUNGE`") && contains(h.text, "bound by Rosetta"));
    h = HoverOn(user_lines, user, "datamunge:+golden+", 12, 0);
    CHECK(h.found && contains(h.text, "**constant**") && contains(h.text, "1.618d0") &&
          contains(h.text, "golden ratio"));
    // A generic function: the class the file mentions most (expr) wins over source order (dual).
    h = HoverOn(user_lines, user, "d:multiply", 4, 0);
    CHECK(h.found && contains(h.text, "**generic function** `datamunge:multiply` — method on `expr`") &&
          contains(h.text, "Multiplies two expressions.") && contains(h.text, "*Also a method of `dual`.*"));
    // A class: its doc, constructor and methods.
    h = HoverOn(user_lines, user, "'d:dual", 5, 0);
    CHECK(h.found && contains(h.text, "**class** `datamunge:dual` — subclass of `base`") &&
          contains(h.text, "A dual number.") && contains(h.text, "*Methods:* `multiply`, `value`"));
    // A deftype enum.
    h = HoverOn(user_lines, user, "'d:kind", 4, 0);
    CHECK(h.found && contains(h.text, "**type** `datamunge:kind`") && contains(h.text, "Values: :small (0)") &&
          contains(h.text, "(member :small :large)"));
    // No undefined-function (or any) report for library names.
    CHECK(diagnostics(user_lines).len == 0);

    // The receiver's class decides, when the file binds it from a constructor.
    const char *let_lines_items[32];
    memcpy(let_lines_items, user_lines.items, user_lines.len * sizeof(*let_lines_items));
    Lines let_lines = {let_lines_items, user_lines.len};
    let_lines_items[let_lines.len++] = "(let ((a (d:make-dual 2 1))) (d:multiply a a))";
    h = HoverOn(let_lines, user, "(d:multiply a", 5, 0);
    CHECK(h.found && contains(h.text, "method on `dual`") && contains(h.text, "Multiplies two duals.") &&
          contains(h.text, "receiver's class `dual`"));
    let_lines_items[let_lines.len++] = "(defparameter *e* (d:make-expr 3))";
    let_lines_items[let_lines.len++] = "(defparameter *l* (d:make-leaf))";
    let_lines_items[let_lines.len++] = "(d:multiply *l* *e*)";
    h = HoverOn(let_lines, user, "(d:multiply *l*", 5, 0); // leaf inherits dual's method
    CHECK(h.found && contains(h.text, "method on `dual`") &&
          contains(h.text, "Inherited by the receiver's class `leaf`") == false);
    CHECK(contains(h.text, "receiver's class `leaf`"));
    // A direct constructor call as receiver.
    let_lines_items[let_lines.len++] = "(d:multiply (d:make-dual 1 0) 2)";
    h = HoverOn(let_lines, user, "(d:multiply (d:make-dual", 5, 0);
    CHECK(h.found && contains(h.text, "method on `dual`"));
    // Go to definition: the library's source file.
    const int at = Find(let_lines, "(d:multiply a", 0);
    const LispDocumentDefinition loc = definition(let_lines, at / 1000, at % 1000 + 5, user);
    CHECK(loc.found && contains(loc.path, "datamunge.lisp") && loc.range.line > 0);

    // Completion after a nickname: the package's exports, with kinds and docs.
    const char *comp_items[32];
    memcpy(comp_items, user_lines.items, user_lines.len * sizeof(*comp_items));
    Lines comp = {comp_items, user_lines.len};
    comp_items[comp.len++] = "(d:mu";
    LispDocumentCompletions items = completions(comp, (int)comp.len - 1, 5, user);
    CHECK(items.len == 1 && eq(items.items[0].label, "multiply") && items.items[0].kind == LISP_COMPLETION_METHOD &&
          items.items[0].replace_start == 3 && items.items[0].replace_end == 5);
    comp_items[comp.len - 1] = "(dm:";
    items = completions(comp, (int)comp.len - 1, 4, user);
    bool add = false;
    bool kind = false;
    for (size_t j = 0; j < items.len; j++) {
        const LispDocumentCompletion it = items.items[j];
        if (eq(it.label, "add"))
            add = it.kind == LISP_COMPLETION_FUNCTION && contains(it.detail, "(add a &optional (b 10)") &&
                  eq(it.documentation, "Adds three integers.");
        if (eq(it.label, "kind")) kind = it.kind == LISP_COMPLETION_TYPE_PARAMETER;
        CHECK(!eq(it.label, "%call"));
    }
    CHECK(items.len == 13 && add && kind);
    comp_items[comp.len - 1] = "(datamunge.rosetta::%c";
    items = completions(comp, (int)comp.len - 1, 22, user);
    CHECK(items.len == 1 && eq(items.items[0].label, "%call"));
    comp_items[comp.len - 1] = "(nope:";
    CHECK(completions(comp, (int)comp.len - 1, 6, user).len == 0);

    // Signature help: the docstring's signature line, active parameter moving along.
    const char *sig_items[32];
    memcpy(sig_items, user_lines.items, user_lines.len * sizeof(*sig_items));
    Lines sig = {sig_items, user_lines.len};
    sig_items[sig.len++] = "(dm:add 1 ";
    const LispDocumentSignature s = signature(sig, (int)sig.len - 1, 10, user);
    CHECK(s.found && eq(s.label, "(dm:add a &optional (b 10) (c 100))") && s.parameters.active == 1 &&
          eq(s.documentation, "Adds three integers."));

    // A package that :uses the library: unqualified names resolve, and nothing is reported.
    const Lines use_lines = LINES("(defpackage #:demo2 (:use #:cl #:datamunge))", "(in-package #:demo2)",
                                  "(print (add 1 2))", "(print (frobnicate 1))", );
    h = HoverOn(use_lines, user, "(add", 1, 0);
    CHECK(h.found && contains(h.text, "`datamunge:add`"));
    CHECK(count_code(diagnostics(use_lines), "undefined-function") == 0);
    CHECK(!HoverOn(use_lines, user, "frobnicate", 1, 0).found);

    // A changed source is re-read.
    Str changed = str_from_cstr(kDmSource);
    memcpy(strstr(changed.ptr, "Adds three integers."), "Sums three integers.", 20);
    rewrite_source(root, str_cstr(&changed), 5);
    str_free(&changed);

    h = HoverOn(user_lines, user, "dm:add", 4, 0);
    CHECK(h.found && contains(h.text, "Sums three integers."));

    // No .asd anywhere: nothing found, nothing crashes; without a path neither.
    test_write_file(base, "bare/.git/HEAD", "");
    const char *bare_user = project_path(base, "bare/x.lisp");

    CHECK(!HoverOn(user_lines, bare_user, "dm:add", 4, 0).found);
    CHECK(!HoverOn(user_lines, "", "dm:add", 4, 0).found);
    CHECK(completions(comp, (int)comp.len - 1, 6, bare_user).len == 0);
    CHECK(diagnostics(user_lines).len == 0);

    // A system CMake generated under build/ is found once nothing else provides it.
    {
        Str gen = path_join(str_view(&base), SV_LIT("generated"));
        test_write_file(gen, ".git/HEAD", "");

        test_write_file(gen, "build/lisp/features.asd",
                        "(asdf:defsystem \"features\" :components ((:file \"features\")))");
        test_write_file(gen, "build/lisp/features.lisp",
                        "(defpackage #:features (:use) (:nicknames #:ft) (:export #:add))\n"
                        "(defun features:add (a b) \"Adds.\n\n  (add a b) → integer\" (+ a b))\n");
        const Lines g = LINES("(defpackage #:demo (:use #:cl) (:local-nicknames (#:f #:features)))", "(f:add 1 2)");
        h = HoverOn(g, project_path(gen, "examples/use.lisp"), "f:add", 3, 0);
        CHECK(h.found && contains(h.text, "`features:add`") && contains(h.text, "System `features`"));
        str_free(&gen);
    }

    // A system the project provides is indexed once, even when the document also names something
    // missing (so the build directories are searched) and build/ holds an installed copy of it.
    {
        Str dup = path_join(str_view(&base), SV_LIT("duplicated"));
        test_write_file(dup, ".git/HEAD", "");

        const char *asd = "(asdf:defsystem \"features\" :components ((:file \"features\")))";
        const char *lisp = "(defpackage #:features (:use) (:nicknames #:ft) (:export #:shape))\n"
                           "(defclass features:shape () () (:documentation \"A shape.\"))\n";
        test_write_file(dup, "src/lisp/features.asd", asd);
        test_write_file(dup, "src/lisp/features.lisp", lisp);
        test_write_file(dup, "build/prefix/share/features.asd", asd);
        test_write_file(dup, "build/prefix/share/features.lisp", lisp);
        const Lines g = LINES("(asdf:load-system \"features\")", "(print (list 'ft:shape 'nowhere:thing))");
        h = HoverOn(g, project_path(dup, "examples/use.lisp"), "ft:shape", 3, 0);
        CHECK(h.found && contains(h.text, "A shape.") &&
              !strstr(strstr(str_cstr(&h.text), "A shape.") + 1, "A shape."));
        str_free(&dup);
    }

    // $MEP_LISP_LIBRARY finds the system from outside the project.
    set_library(project_path(root, "lib"));
    CHECK(HoverOn(user_lines, bare_user, "dm:add", 4, 0).found);
    set_library(NULL);

    // Performance: a generated-size file (2000 methods on 200 classes) is read once per change.
    {
        Str big = str_from_cstr(kDmPackage);
        str_append_cstr(&big, "(in-package #:datamunge.rosetta)\n");
        for (int c = 0; c < 200; c++)
            str_appendf(&big, "(defclass datamunge:c%d (datamunge:base) ()\n  (:documentation \"Class %d.\"))\n", c, c);
        for (int g = 0; g < 400; g++)
            str_appendf(&big, "(defgeneric datamunge:g%d (self &rest args)\n  (:documentation \"Methods.\"))\n", g);
        for (int m = 0; m < 2000; m++) {
            int c = (m + m / 400) % 200;
            str_appendf(&big,
                        "(defmethod datamunge:g%d ((self datamunge:c%d) &rest args)\n  \"Method %d.\n\n  (g%d c%d x) → "
                        "double-float\n    x  double-float  an argument\"\n  (%%call %d self args))\n",
                        m % 400, c, m, m % 400, c, m);
        }
        rewrite_source(root, str_cstr(&big), 10);

        const Lines big_user = LINES("(print (dm:g7 (dm:make-c9)))");
        int64_t t0 = time_monotonic_ns();
        h = HoverOn(big_user, user, "dm:g7", 4, 0);
        int64_t t1 = time_monotonic_ns();
        for (int i = 0; i < 20; i++)
            h = HoverOn(big_user, user, "dm:g7", 4, 0);
        int64_t t2 = time_monotonic_ns();
        CHECK(h.found && contains(h.text, "method on `c9`") && contains(h.text, "Method 807.") &&
              contains(h.text, "receiver's class `c9`; also a method of `c7`, `c8`, `c10`, `c11`.*") &&
              contains(h.text, "Not exported from `DATAMUNGE`"));
        double first = (double)(t1 - t0) / 1e6;
        double again = (double)(t2 - t1) / 2e7;
        size_t n = 0;
        for (size_t i = 0; i < big.len; i++)
            if (big.ptr[i] == '\n') n++;
        printf("project library: %zu-line source indexed and hovered in %.1f ms, hover after that %.2f ms\n", n, first,
               again);
        str_free(&big);

        CHECK(again < first);
    }
    str_free(&root);
    test_workspace_free(&base);
}

int main(void) {
    TestReaderAtoms();
    clear_cases();
    TestReaderComments();
    clear_cases();
    TestReaderFeatures();
    clear_cases();
    TestReaderErrors();
    clear_cases();
    TestUnusedVariables();
    clear_cases();
    TestShapeDiagnostics();
    clear_cases();
    TestCallDiagnostics();
    clear_cases();
    TestNamingDiagnostics();
    clear_cases();
    TestNameCalibration();
    clear_cases();
    TestReaderDiagnosticsAndReadtables();
    clear_cases();
    TestCleanFile();
    clear_cases();
    TestSymbols();
    clear_cases();
    TestFolds();
    clear_cases();
    TestDefinitionReferencesRename();
    clear_cases();
    TestSignatureHelp();
    clear_cases();
    TestCompletionAndHover();
    clear_cases();
    TestIndentation();
    clear_cases();
    TestLintFormat();
    clear_cases();
    TestTables();
    clear_cases();
    TestProjectLibrary();
    clear_cases();
    printf("mep-lisp-lsp-test: all %d checks passed\n", g_checks_run);
    return 0;
}