// Windowless test for scheme_lsp_analysis.c -- the analysis half of mep's own
// Scheme language server (`mep-scheme-lsp`) -- and the reader under it
// (scheme_reader.h). Drives the pure functions directly: no process, no
// JSON-RPC client. CHECK(), never assert(): the Release build strips
// assert().

#include "scheme_lsp.h"
#include "indexed_lsp_test.h"
#include "test_workspace.h"

static IndexedDiagnostics Diags(const char *src) {
    return indexed_diagnostics(query(analyze(sv_from_cstr(src), ""), 0, 0));
}
static int Count(IndexedDiagnostics ds, const char *code) {
    int n = 0;
    for (size_t i = 0; i < ds.len; i++)
        if (sv_eq_cstr(ds.items[i].code, code)) n++;
    return n;
}
static const IndexedDiagnostic *Find(IndexedDiagnostics ds, const char *code) {
    for (size_t i = 0; i < ds.len; i++)
        if (sv_eq_cstr(ds.items[i].code, code)) return &ds.items[i];
    return NULL;
}
static StrView Verdict(const char *src) {
    SchemeReadResult r = scheme_read(sv_from_cstr(src));
    Str out = {0};
    if (!r.errors.len)
        str_append_cstr(&out, "ok");
    else {
        SchemeReadError e = r.errors.items[0];
        if (e.guile_line) str_appendf(&out, "%d:%d: ", e.guile_line, e.guile_col);
        str_append(&out, e.message);
    }
    scheme_read_free(&r);
    return keep(out);
}
static IndexedStrings single(StrView value) {
    IndexedStrings v = {0};
    arena_push(&arena, &v, value);
    return v;
}
static StrView fixture_path(Str root, const char *path) {
    return keep(path_join(str_view(&root), sv_from_cstr(path)));
}
static IndexedEdits format_text(const char *src, Str *err) {
    return indexed_formatter.edits(&arena, sv_from_cstr(src), SV_LIT(""), 100, -1, -1, err);
}
static void TestReader(void) {
    // Each expectation is what Guile's `read` reports on the same input
    // (tools/ts_grammar_diff/scheme_read.scm FILE).
    CHECK(sv_eq_cstr(Verdict("(define (f x) (* x x))\n"), "ok"));
    CHECK(sv_eq_cstr(Verdict("(a b"), "1:5: unexpected end of input while searching for: )"));
    CHECK(sv_eq_cstr(Verdict("(a b))"), "1:7: unexpected \")\""));
    CHECK(sv_eq_cstr(Verdict("(a ]"), "1:5: mismatched close paren: ]"));
    CHECK(sv_eq_cstr(Verdict("\"abc"), "1:5: unexpected end of input while reading string"));
    CHECK(sv_eq_cstr(Verdict("#\\foo"), "1:6: unknown character name foo"));
    CHECK(sv_eq_cstr(Verdict("#|x"), "1:4: unterminated `#| ... |#' comment"));
    CHECK(sv_eq_cstr(Verdict("\t(a"), "1:11: unexpected end of input while searching for: )"));
    // Numbers are what string->number accepts; everything else is a symbol.
    CHECK(scheme_is_number(SV_LIT("1e10")) && scheme_is_number(SV_LIT("#x1F")) && scheme_is_number(SV_LIT("-1/2")) &&
          scheme_is_number(SV_LIT("+inf.0")));
    CHECK(!scheme_is_number(SV_LIT("1+")) && !scheme_is_number(SV_LIT("...")) && !scheme_is_number(SV_LIT("inf.0")) &&
          !scheme_is_number(SV_LIT("1/0x")));
    // Directives and Guix's G-expressions.
    CHECK(sv_eq_cstr(Verdict("#!r6rs\n(a)"), "ok"));
    CHECK(sv_eq_cstr(Verdict("#!/usr/bin/guile\n!#\n(a)"), "ok"));
    CHECK(sv_eq_cstr(Verdict("#~(a #$b #$@c)"), "ok"));
    SchemeReadResult r = scheme_read(SV_LIT("(a . b) 'c #(1 2) #u8(3)"));
    CHECK(!r.errors.len && r.top.len == 4);
    CHECK(scheme_at(&r, r.top.items[0])->dotted && scheme_at(&r, r.top.items[1])->kind == SCM_PREFIX);
    CHECK(scheme_at(&r, r.top.items[2])->kind == SCM_VECTOR && scheme_at(&r, r.top.items[3])->kind == SCM_BYTEVECTOR);
    CHECK(scheme_is_number(SV_LIT("+nan.0")));
    scheme_read_free(&r);
}

static void TestReaderDiagnostics(void) {
    const IndexedDiagnostics ds = Diags("(define (f x)\n  (+ x 1)\n");
    const IndexedDiagnostic *d = Find(ds, "unbalanced-paren");
    CHECK(d && d->severity == 1 && d->range.line == 0 && d->range.col == 0);
    CHECK(indexed_diagnostic_fails(*d));
    CHECK(sv_eq_cstr(keep(indexed_format_diagnostic("a.scm", *d)),
                     "a.scm:1:1: error: unexpected end of input while searching for: ) [unbalanced-paren]"));
    CHECK(Count(Diags("(a))"), "unexpected-close") == 1);
}

static void TestDuplicates(void) {
    CHECK(Count(Diags("(let ((a 1) (a 2)) a)"), "duplicate-binding") == 1);
    CHECK(Count(Diags("(letrec ((a 1) (a 2)) a)"), "duplicate-binding") == 1);
    CHECK(Count(Diags("(lambda (a a) a)"), "duplicate-binding") == 1);
    CHECK(Count(Diags("(define (f x x) x)"), "duplicate-binding") == 1);
    CHECK(Count(Diags("(do ((i 0 (+ i 1)) (i 1)) (#t i))"), "duplicate-binding") == 1);
    CHECK(Count(Diags("(define (f) (define a 1) (define a 2) a)"), "duplicate-binding") == 1);
    // let* rebinds legally, a top-level redefinition is allowed, and only
    // one cond-expand clause is expanded.
    CHECK(Count(Diags("(let* ((a 1) (a 2)) a)"), "duplicate-binding") == 0);
    CHECK(Count(Diags("(define a 1)\n(define a 2)"), "duplicate-binding") == 0);
    CHECK(Count(Diags("(define (f)\n (cond-expand (guile (define a 1)) (else (define a 2)))\n a)"),
                "duplicate-binding") == 0);
    const IndexedDiagnostics ds = Diags("(let ((a 1) (a 2)) a)");
    CHECK(sv_eq_cstr(Find(ds, "duplicate-binding")->message, "let: duplicate bound variable: a"));
}

static void TestUnused(void) {
    IndexedDiagnostics ds = Diags("(define (f)\n  (let ((x 1) (y 2))\n    y))");
    CHECK(Count(ds, "unused-variable") == 1);
    const IndexedDiagnostic *d = Find(ds, "unused-variable");
    CHECK(d->range.line == 1 && d->range.col == 9 && sv_eq_cstr(d->message, "unused variable x") && d->unnecessary);
    CHECK(Count(Diags("(define (f) (let ((_x 1)) 2))"), "unused-variable") == 0);
    // A parameter is a hint: a callback implements someone else's interface.
    ds = Diags("(define (f a b) a)");
    d = Find(ds, "unused-parameter");
    CHECK(d && d->severity == 4 && !indexed_diagnostic_fails(*d));
    CHECK(Count(Diags("(define (f) (define (g) 1) 2)"), "unused-definition") == 1);
    // Uses that only a model of the special forms sees.
    CHECK(Count(Diags("(define (f) (let ((x 1)) `(a ,x)))"), "unused-variable") == 0);
    CHECK(Count(Diags("(define (f) (let ((x 1)) #~(a #$x)))"), "unused-variable") == 0);
    CHECK(Count(Diags("(define (f) (let ((x 1)) (define-syntax m (syntax-rules () ((_) x))) (m)))"),
                "unused-variable") == 0);
    CHECK(Count(Diags("(define (f l) (let ((x 1)) (match l ((a . b) (+ a x)))))"), "unused-variable") == 0);
    CHECK(Count(Diags("(define (f) (let ((x 1)) (include \"g.scm\")))"), "unused-variable") == 0);
    // Quoted data is not a use.
    CHECK(Count(Diags("(define (f) (let ((x 1)) 'x))"), "unused-variable") == 1);
    // and-let* bindings are tests.
    CHECK(Count(Diags("(define (f a) (and-let* ((x (car a))) #t))"), "unused-variable") == 0);
    // Exported top-level names are never unused, nor are top-level ones at all.
    CHECK((!Diags("(define-module (a b) #:export (f))\n(define (f) 1)\n(define g 2)").len));
    // After a reader error the tree is a guess: no lints past it.
    CHECK(Count(Diags("(define (f) (let ((x 1)) 2)) #\\nosuchchar (define (g) (let ((y 1)) 2))"), "unused-variable") ==
          1);
}

static void TestArity(void) {
    // Procedures the file defines.
    IndexedDiagnostics ds = Diags("(define (f a b) (+ a b))\n(f 1)");
    const IndexedDiagnostic *d = Find(ds, "wrong-arity");
    CHECK(d && d->severity == 2 && sv_eq_cstr(d->message, "f takes 2 arguments, given 1"));
    CHECK(d->range.line == 1 && d->range.col == 1 && d->range.end_col == 2);
    CHECK(Count(Diags("(define (f a . r) a)\n(f 1 2 3)"), "wrong-arity") == 0);
    CHECK(sv_eq_cstr(Find(Diags("(define (f a . r) a)\n(f)"), "wrong-arity")->message,
                     "f takes at least 1 argument, given 0"));
    CHECK(Count(Diags("(define* (f a #:optional b) a)\n(f 1 2)"), "wrong-arity") == 0);
    CHECK(sv_eq_cstr(Find(Diags("(define* (f a #:optional b) a)\n(f 1 2 3)"), "wrong-arity")->message,
                     "f takes 1 or 2 arguments, given 3"));
    CHECK(Count(Diags("(define* (f a #:key b) a)\n(f 1 #:b 2)"), "wrong-arity") == 0);
    CHECK(sv_eq_cstr(Find(Diags("(define f (case-lambda ((a) a) ((a b c) a)))\n(f 1 2)"), "wrong-arity")->message,
                     "f takes 1 or 3 arguments, given 2"));
    CHECK(Count(Diags("(define (g) (let loop ((i 0) (acc '())) (loop 1)))"), "wrong-arity") == 1);
    CHECK(Count(Diags("(define-record-type <p> (make-p x y) p? (x p-x))\n(make-p 1)\n(p-x)"), "wrong-arity") == 2);
    // Reassigned, redefined or shadowed: not judged.
    CHECK(Count(Diags("(define (f a) a)\n(set! f car)\n(f 1 2)"), "wrong-arity") == 0);
    CHECK(Count(Diags("(define (f a) a)\n(define (f a b) a)\n(f 1 2)"), "wrong-arity") == 0);
    CHECK(Count(Diags("(define (f a) a)\n(let ((f list)) (f 1 2))"), "wrong-arity") == 0);
    // Guile's own procedures, when the file says what it imports.
    CHECK(sv_eq_cstr(Find(Diags("(use-modules (srfi srfi-1))\n(car 1 2)"), "wrong-arity")->message,
                     "car takes 1 argument, given 2"));
    CHECK(Count(Diags("(use-modules (srfi srfi-1))\n(assoc 1 '() eq?)"), "wrong-arity") == 0); // srfi-1's assoc
    CHECK(Count(Diags("(define-module (a) #:use-module (ice-9 match))\n(assoc 1 '() eq?)"), "wrong-arity") == 1);
    CHECK(Count(Diags("(car 1 2)"), "wrong-arity") == 0); // no imports declared: maybe another Scheme
    CHECK(Count(Diags("(use-modules (my private module))\n(car 1 2)"), "wrong-arity") == 0);
    CHECK(Count(Diags("(import (scheme base))\n(car 1 2)"), "wrong-arity") == 1);
    CHECK(Count(Diags("(use-modules (web uri))\n(build-uri 'http #:host \"x\")"), "wrong-arity") == 0);
    // A macro's operands are not calls.
    CHECK(Count(Diags("(define (f a) a)\n(define-syntax m (syntax-rules () ((_ x) 1)))\n(m (f 1 2))"), "wrong-arity") ==
          0);
    CHECK(Count(Diags("(use-modules (srfi srfi-1))\n(parameterize ((current-output-port p)) 1)"), "wrong-arity") == 0);
}

static void TestNavigation(void) {
    const char *src = "(define (square x)\n  (* x x))\n(define y (square 3))\n";
    const IndexedDocument *doc = analyze(sv_from_cstr(src), "");
    // Definition of `square` from its use on line 2.
    const IndexedLocations defs = indexed_definition(query(doc, 2, 12));
    CHECK(defs.len == 1 && defs.items[0].range.line == 0 && defs.items[0].range.col == 9);
    const IndexedReferences refs = indexed_references(query(doc, 0, 10));
    CHECK(refs.len == 2 && refs.items[0].is_definition && !refs.items[1].is_definition);
    // Parameter references stay in their lambda.
    CHECK(indexed_references(query(doc, 1, 5)).len == 3);
    const IndexedRenameTarget t = indexed_prepare_rename(query(doc, 2, 12));
    CHECK(t.found && sv_eq_cstr(t.placeholder, "square"));
    Str err = {0};
    const IndexedEdits edits = indexed_rename(query(doc, 2, 12), SV_LIT("sq"), &err);
    CHECK((!err.len) && edits.len == 2 && sv_eq_cstr(edits.items[1].new_text, "sq"));
    CHECK((!indexed_rename(query(doc, 2, 12), SV_LIT("a b"), &err).len) && !(!err.len));
    str_free(&err);
    CHECK((!indexed_rename(query(doc, 2, 12), SV_LIT("12"), &err).len) && !(!err.len));
    str_free(&err);
    CHECK(!indexed_prepare_rename(query(doc, 1, 3)).found); // `*` is Guile's
    // Exports follow a rename.
    const IndexedDocument *doc2 = analyze(sv_from_cstr("(define-module (m) #:export (f))\n(define (f) 1)"), "");
    CHECK(indexed_references(query(doc2, 1, 9)).len == 2);
}

static void TestHoverSignature(void) {
    const IndexedDocument *doc =
        analyze(sv_from_cstr("(use-modules (srfi srfi-1))\n(define (f a b) a)\n(f 1 2)\n(fold + 0 l)\n"), "");
    IndexedHover h = indexed_hover(query(doc, 2, 1));
    CHECK(h.found && sv_find(h.text, SV_LIT("(f a b)"), 0) != SV_NPOS);
    h = indexed_hover(query(doc, 3, 2));
    CHECK(h.found && sv_find(h.text, SV_LIT("(fold "), 0) != SV_NPOS &&
          sv_find(h.text, SV_LIT("srfi srfi-1"), 0) != SV_NPOS);
    h = indexed_hover(query(doc, 1, 12)); // parameter a
    CHECK(h.found && sv_find(h.text, SV_LIT("parameter of f"), 0) != SV_NPOS);
    IndexedSignature s = indexed_signature(query(doc, 2, 3));
    CHECK(s.found && sv_eq_cstr(s.label, "(f a b)") && s.params.len == 2 && s.active_param == 0);
    s = indexed_signature(query(doc, 2, 5));
    CHECK(s.found && s.active_param == 1);
    s = indexed_signature(query(doc, 3, 6));
    CHECK(s.found && sv_find(s.label, SV_LIT("(fold "), 0) == 0);
}

static void TestCompletion(void) {
    const IndexedDocument *doc =
        analyze(sv_from_cstr("(define (alpha-beta x)\n  (let ((alpha-gamma 1))\n    (alpha"), "");
    const IndexedCompletions items = indexed_completions(query(doc, 2, 10));
    bool fn = false, local = false;
    for (size_t i = 0; i < items.len; i++) {
        IndexedCompletion it = items.items[i];
        if (sv_eq_cstr(it.label, "alpha-beta")) fn = it.kind == 3;
        if (sv_eq_cstr(it.label, "alpha-gamma")) local = true;
        CHECK(it.replace_start == 5 && it.replace_end == 10);
    }
    CHECK(fn && local);
    const IndexedDocument *doc2 = analyze(sv_from_cstr("(call-with-cur"), "");
    CHECK(has_label(indexed_completions(query(doc2, 0, 14)), "call-with-current-continuation"));
    CHECK((!indexed_completions(query(doc2, 0, 0)).len) ||
          indexed_completions(query(doc2, 0, 0)).items[0].label.len > 0);
}

static void TestSymbolsFolds(void) {
    const char *src = "(define-module (demo core)\n"
                      "  #:export (square))\n"
                      ";; one\n"
                      ";; two\n"
                      "(define depth 3)\n"
                      "(define (square x)\n"
                      "  (* x x))\n"
                      "(define-syntax swap!\n"
                      "  (syntax-rules () ((_ a b) (let ((t a)) (set! a b) (set! b t)))))\n"
                      "(define-record-type point (make-point x y) point? (x point-x) (y point-y))\n";
    const IndexedDocument *doc = analyze(sv_from_cstr(src), "");
    const IndexedSymbols syms = indexed_symbols(query(doc, 0, 0));
    CHECK(syms.len == 7);
    CHECK(sv_eq_cstr(syms.items[0].name, "(demo core)") && syms.items[0].kind == 2);
    CHECK(sv_eq_cstr(syms.items[1].name, "depth") && syms.items[1].kind == 13);
    CHECK(sv_eq_cstr(syms.items[2].name, "square") && syms.items[2].kind == 12);
    CHECK(sv_eq_cstr(syms.items[3].name, "swap!") && sv_eq_cstr(syms.items[4].name, "point") &&
          syms.items[4].kind == 5);
    CHECK(sv_eq_cstr(syms.items[5].name, "x") && syms.items[5].parent == 4 && syms.items[5].kind == 8);
    const IndexedFolds folds = indexed_folds(query(doc, 0, 0));
    bool module = false, comment = false, fn = false;
    for (size_t i = 0; i < folds.len; i++) {
        IndexedFold f = folds.items[i];
        if (f.start_line == 0 && f.end_line == 1) module = true;
        if (f.start_line == 2 && f.end_line == 3 && sv_eq_cstr(f.kind, "comment")) comment = true;
        if (f.start_line == 5 && f.end_line == 6) fn = true;
    }
    CHECK(module && comment && fn);
}

static void TestRobustness(void) {
    // Every query on every prefix of a file must not crash.
    const char *src = "#!/usr/bin/env guile\n!#\n"
                      "(define-module (demo) #:use-module (ice-9 match) #:export (run))\n"
                      "(define* (run args #:key (verbose? #f))\n"
                      "  (let loop ((xs args) (n 0))\n"
                      "    (match xs\n"
                      "      (() n)\n"
                      "      (((? string? s) . rest) (loop rest (+ n (string-length s))))\n"
                      "      ((_ . rest) (loop rest n)))))\n"
                      "(define-syntax-rule (twice e) (begin e e))\n"
                      "(receive (q r) (floor/ 7 2) `(,q . ,r))\n"
                      "#;(ignored) #| block |# #(1 2) #u8(1 2) #~(a #$b)\n";
    for (size_t n = 0; n <= strlen(src); n++) {
        reset_documents();
        StrView input = sv_make(src, n);
        IndexedStrings lines = indexed_lines(&arena, input);
        IndexedDocument *doc = analyze(input, "");
        const int last = (int)lines.len - 1;
        const int col = (int)lines.items[last].len;
        indexed_diagnostics(query(doc, 0, 0));
        indexed_completions(query(doc, last, col));
        indexed_hover(query(doc, last, col));
        indexed_signature(query(doc, last, col));
        indexed_definition(query(doc, last, col));
        indexed_references(query(doc, last, col));
        indexed_prepare_rename(query(doc, last, col));
        indexed_symbols(query(doc, 0, 0));
        indexed_folds(query(doc, 0, 0));
    }
    CHECK(true);
}

static void TestFormat(void) {
    Str err = {0};
    // One edit over the changed lines: the body gets scheme-mode's two columns.
    const IndexedEdits e = format_text("(define (f x)\n(+ x 1))", &err);
    CHECK((!err.len));
    CHECK(e.len == 1);
    CHECK(e.len == 1 && sv_find(e.items[0].new_text, SV_LIT("  (+ x 1))"), 0) != SV_NPOS);
    CHECK((!format_text("(define (f x)\n  (+ x 1))", &err).len));
    // A file that does not read is left alone, with the reason.
    CHECK((!format_text("(define (f x)\n  (+ x 1)", &err).len));
    CHECK(!(!err.len));
    str_free(&err);
}

// Docstrings: the file's own procedures, and the definitions of the modules
// it uses (a/b.scm on the search path) and the files it loads.
static void TestDocstringsAndModules(void) {
    const IndexedDocument *own =
        analyze(sv_from_cstr("(define (twice x)\n  \"Doubles X.\\nTwo lines.\"\n  (* 2 x))\n"
                             "(define half (lambda (x) \"Halves X.\" (/ x 2)))\n"
                             "(define (only-string) \"not a docstring\")\n(twice (half 4))\n(only-string)"),
                "");
    const IndexedHover h = indexed_hover(query(own, 5, 2));
    CHECK(h.found && sv_find(h.text, SV_LIT("Doubles X.\nTwo lines."), 0) != SV_NPOS);
    CHECK(sv_find(indexed_hover(query(own, 5, 9)).text, SV_LIT("Halves X."), 0) != SV_NPOS);
    CHECK(sv_find(indexed_hover(query(own, 6, 2)).text, SV_LIT("not a docstring"), 0) == SV_NPOS);
    CHECK(sv_find(indexed_signature(query(own, 5, 7)).documentation, SV_LIT("Doubles X."), 0) != SV_NPOS);

    Str root = test_workspace();
    test_write_file(
        root, "site/datamunge/stats.scm",
        "(define-module (datamunge stats)\n  #:export (mean))\n\n(define* (mean values #:optional weights)\n"
        "  \"Arithmetic mean of VALUES.\n\nWEIGHTS, when given, weight each value.\"\n  (/ (apply + values) "
        "(length values)))\n");
    test_write_file(root, "proj/helpers.scm", "(define (helper y)\n  \"Helps with Y.\"\n  y)\n");

    StrView main_path = fixture_path(root, "proj/main.scm");
    StrView uri = indexed_concat(&arena, SV_LIT("file://"), main_path);
    const IndexedDocument *doc =
        analyze(sv_from_cstr("(add-to-load-path \"../site\")\n(use-modules (datamunge stats))\n"
                             "(load \"helpers.scm\")\n(display (mean '(1 2 3)))\n(helper 1)\n"),
                scheme_uri_to_path(&arena, uri).ptr);

    IndexedStrings files = scheme_search_files(query(doc, 0, 0));
    CHECK(files.len == 2 && sv_eq(files.items[0], fixture_path(root, "proj/../site/datamunge/stats.scm")));
    const IndexedHover m = indexed_hover(query(doc, 3, 10));
    CHECK(m.found && sv_find(m.text, SV_LIT("(mean values #:optional weights)"), 0) != SV_NPOS);
    CHECK(sv_find(m.text, SV_LIT("Arithmetic mean of VALUES."), 0) != SV_NPOS &&
          sv_find(m.text, SV_LIT("stats.scm:4"), 0) != SV_NPOS);
    CHECK(sv_find(indexed_hover(query(doc, 4, 2)).text, SV_LIT("Helps with Y."), 0) != SV_NPOS);
    const IndexedSignature sh = indexed_signature(query(doc, 3, 15));
    CHECK(sh.found && sv_eq_cstr(sh.label, "(mean values #:optional weights)") &&
          sv_find(sh.documentation, SV_LIT("WEIGHTS"), 0) != SV_NPOS);
    // Vocabulary names still come from the vocabulary.
    CHECK(sv_find(indexed_hover(query(doc, 3, 2)).text, SV_LIT("display"), 0) != SV_NPOS);
    // The server-wide directories.
    const IndexedDocument *bare =
        analyze(sv_from_cstr("(use-modules (datamunge stats))\n(mean '(1))"), fixture_path(root, "x.scm").ptr);
    CHECK(sv_find(indexed_hover(query(bare, 1, 2)).text, SV_LIT("Arithmetic mean"), 0) == SV_NPOS);
    set_workspace(fixture_path(root, "site").ptr);
    CHECK(sv_find(indexed_hover(query(bare, 1, 2)).text, SV_LIT("Arithmetic mean"), 0) != SV_NPOS);
    set_workspace(NULL);

    IndexedStrings dirs = single(fixture_path(root, "site"));
    StrView stats = fixture_path(root, "site/datamunge/stats.scm");
    CHECK(sv_eq(scheme_module_file(&arena, SV_LIT("(datamunge stats)"), dirs), stats));
    CHECK(!scheme_module_file(&arena, SV_LIT("datamunge nope"), dirs).len);
    SchemeDefDoc d = scheme_find_definition(&arena, workspace, SV_LIT("mean"), single(stats));
    CHECK(d.found && d.exported && d.line == 3 && sv_find(d.doc, SV_LIT("weight each value"), 0) != SV_NPOS);

    CHECK(!scheme_find_definition(&arena, workspace, SV_LIT("nope"), files).found);
    CHECK(has(scheme_vocab_doc(&arena, SV_LIT("string-split")), "string-split"));
    CHECK(!scheme_vocab_doc(&arena, SV_LIT("nope_nothing")).len);
    CHECK(sv_eq_cstr(scheme_uri_to_path(&arena, SV_LIT("file:///a%20b/c.scm")), "/a b/c.scm"));
    test_workspace_free(&root);
}

// GOOPS: define-class and define-generic take their documentation from the
// comments above them, also when GOOPS is imported with #:prefix (Rosetta's
// generated modules), and Rosetta's documented generic -- a documented
// (define (f self . args) "doc" ...) rebound by (define f (%documented ...)) --
// keeps its docstring.
static void TestGoopsDocs(void) {

    Str root = test_workspace();
    test_write_file(root, "site/shapes.scm",
                    "(define-module (shapes)\n  #:use-module ((oop goops) #:prefix goops:)\n"
                    "  #:export (<shape> <circle> area perimeter))\n\n"
                    ";; A shape.\n;;\n;; Construct with:\n;;   (make <shape>)\n(goops:define-class <shape> ())\n\n"
                    ";; A circle.\n(goops:define-class <circle> (<shape>) (r #:init-keyword #:r))\n\n"
                    "(define (area self . args)\n  \"The area of a shape.\"\n  (core:apply %g:area self args))\n"
                    "(define area (%documented area %g:area #f))\n\n"
                    ";; Not this one.\n\n;; The perimeter of a shape.\n(goops:define-generic perimeter)\n");
    const IndexedDocument *doc =
        analyze(sv_from_cstr("(use-modules (oop goops) (shapes))\n(define c (make <circle> #:r 1.0))\n"
                             "(area c)\n(perimeter c)\n(make <shape>)\n"),
                fixture_path(root, "main.scm").ptr);
    set_workspace(fixture_path(root, "site").ptr);
    const IndexedHover circle = indexed_hover(query(doc, 1, 18));
    CHECK(circle.found && sv_find(circle.text, SV_LIT("A circle."), 0) != SV_NPOS &&
          sv_find(circle.text, SV_LIT("*class*"), 0) != SV_NPOS);
    const IndexedHover shape = indexed_hover(query(doc, 4, 8));
    CHECK(sv_find(shape.text, SV_LIT("A shape.\n\nConstruct with:\n  (make <shape>)"), 0) != SV_NPOS);
    const IndexedHover area = indexed_hover(query(doc, 2, 2));
    CHECK(sv_find(area.text, SV_LIT("(area self . args)"), 0) != SV_NPOS &&
          sv_find(area.text, SV_LIT("The area of a shape."), 0) != SV_NPOS);
    const IndexedHover perimeter = indexed_hover(query(doc, 3, 2));
    CHECK(sv_find(perimeter.text, SV_LIT("The perimeter of a shape."), 0) != SV_NPOS &&
          sv_find(perimeter.text, SV_LIT("Not this one"), 0) == SV_NPOS &&
          sv_find(perimeter.text, SV_LIT("*generic*"), 0) != SV_NPOS);
    set_workspace(NULL);
    // In the file itself, unprefixed.
    const IndexedDocument *own =
        analyze(sv_from_cstr("(use-modules (oop goops))\n;; Points in the plane.\n(define-class <point> ())\n"
                             ";; Distance to the origin.\n(define-generic norm)\n(make <point>)\n(norm 1)\n"),
                "");
    CHECK(sv_find(indexed_hover(query(own, 5, 8)).text, SV_LIT("Points in the plane."), 0) != SV_NPOS);
    CHECK(sv_find(indexed_hover(query(own, 6, 2)).text, SV_LIT("Distance to the origin."), 0) != SV_NPOS);

    CHECK(sv_eq_cstr(
        scheme_find_definition(&arena, workspace, SV_LIT("<shape>"), single(fixture_path(root, "site/shapes.scm")))
            .kind,
        "class"));
    test_workspace_free(&root);
}
int main(void) {
    workspace = indexed_workspace_new();
    TestReader();
    TestReaderDiagnostics();
    TestDuplicates();
    TestUnused();
    TestArity();
    TestNavigation();
    TestHoverSignature();
    TestCompletion();
    TestSymbolsFolds();
    TestRobustness();
    TestFormat();
    TestDocstringsAndModules();
    TestGoopsDocs();
    reset_documents();
    indexed_workspace_free(workspace);
    printf("scheme_lsp_test: %d checks passed\n", checks);
    return 0;
}
