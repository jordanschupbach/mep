// Coverage for mep's own Clojure language server: the reader
// (clojure_reader.h), the analysis and every feature (clojure_lsp.h),
// driven directly -- no process, no JSON-RPC, no JVM.
//
// `mep-clojure-lsp-test --read-check` reads the paths named on stdin and
// prints each one's first reader error (`path\tERR\tline\tmessage`, or
// `path\tOK`), the format tools/clojure_reader_check.clj prints for the
// JVM's reader -- the two outputs are compared on a corpus.

#include "clojure_lsp.h"
#include "base/fs.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int checks;
static void check(bool condition, const char *expr, int line) {
    checks++;
    if (!condition) {
        fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
        abort();
    }
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef ARRAY(StrView) Lines;
static Lines split(StrView text) {
    Lines l = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line))
        array_push(&l, line);
    return l;
}
#define L(text) split(SV_LIT(text))
#define DOC(l) (l).items, (l).len
#define kNs "(ns a.b\n  (:require [clojure.string :as str]))\n"
#define kBare "(ns a.b)\n"
#define PATH SV_LIT("src/a/b.clj")

static bool read_error(const char *src, const char *expected) {
    Lines l = split(sv_from_cstr(src));
    CljReadResult r = clj_read(DOC(l), false);
    bool matches = r.errors.len ? sv_eq_cstr(str_view(&r.errors.items[0].message), expected) : !*expected;
    clj_read_result_free(&r);
    array_free(&l);
    return matches;
}

static bool has_code(const char *src, StrView path, const char *code) {
    Lines l = split(sv_from_cstr(src));
    CljLspDiagnostics d = clj_lsp_diagnostics(DOC(l), path, NULL);
    bool found = false;
    for (size_t i = 0; i < d.len; i++)
        if (!code || !strcmp(d.items[i].code, code)) found = true;
    clj_lsp_diagnostics_free(&d);
    array_free(&l);
    return found;
}
// --- the reader ------------------------------------------------------------------------

static void TestReader(void) {
    // Clojure 1.12's own messages.
    CHECK(read_error("(defn f [x]\n", "EOF while reading, starting at line 1"));
    CHECK(read_error(")", "Unmatched delimiter: )"));
    CHECK(read_error("(]", "Unmatched delimiter: ]"));
    CHECK(read_error("{:a 1 :b}", "Map literal must contain an even number of forms"));
    CHECK(read_error("{:a 1 :a 2}", "Duplicate key: :a"));
    CHECK(read_error("#{1 1}", "Duplicate key: 1"));
    CHECK(read_error("a:", "Invalid token: a:"));
    CHECK(read_error("::", "Invalid token: ::"));
    CHECK(read_error("08", "Invalid number: 08"));
    CHECK(read_error("1.5.5", "Invalid number: 1.5.5"));
    CHECK(read_error("\\abc", "Unsupported character: \\abc"));
    CHECK(read_error("\"\\q\"", "Unsupported escape character: \\q"));
    CHECK(read_error("\"abc", "EOF while reading string"));
    CHECK(read_error("^1 x", "Metadata must be Symbol,Keyword,String,Vector or Map"));
    CHECK(read_error("^:a 1", "Metadata can only be applied to IMetas"));
    CHECK(read_error("#?(clj 1)", "Feature should be a keyword: clj"));
    CHECK(read_error("#?(:clj)", "read-cond starting on line 1 requires an even number of forms"));
    CHECK(read_error("#?(:cljs)", "")); // a branch not taken needs no form
    CHECK(read_error("`~@x", "splice not in list"));
    CHECK(read_error("#(#(%))", "Nested #()s are not allowed"));
    CHECK(read_error("##Foo", "Unknown symbolic value: ##Foo"));
    CHECK(read_error("#\"(a\"", "Unclosed group near index 2"));
    CHECK(read_error("#uuid 1", "#uuid data reader expected string"));
    // What reads.
    CHECK(read_error(":1 clojure.core// #inst \"2020\" #foo/bar 1 [#?@(:clj [1 2])] 3#?(:clj 4)", ""));
    CHECK(read_error("{#?(:clj :a :cljs :b) 1 #?(:cljs :a :clj :c) 2}", "")); // the :clj branch decides
    CHECK(read_error("{#?(:clj :a) 1 #?(:cljs :b) 2}", "Map literal must contain an even number of forms"));
    CHECK(read_error("(a #_ b c) #! shebang\n 2r1010 36rZZ 1/2 1e5M 0x1F \\u00e9 \\newline", ""));
    // Recovery: a forgotten paren is closed at the next (def at column 0.

    Lines l = L("(defn f [x]\n  (+ x 1)\n(defn g [] 2)");
    CljReadResult r = clj_read(DOC(l), true);
    CHECK(r.errors.len == 1);
    CHECK(r.top.len == 2);
    clj_read_result_free(&r);
    array_free(&l);
}

static void TestDiagnostics(void) {
    // The compiler's errors.
    CHECK(has_code(kNs "(defn f [] (frobnicate 1))", PATH, "unresolved-symbol"));
    CHECK(has_code(kNs "(defn f [] (strr/join []))", PATH, "unresolved-namespace"));
    CHECK(has_code(kNs "(defn f [] (str/joinn []))", PATH, "unresolved-var"));
    CHECK(has_code(kNs "(defn f [] (g))\n(defn g [] 1)", PATH, "use-before-definition"));
    CHECK(!has_code(kNs "(declare g)\n(defn f [] (g))\n(defn g [] 1)", PATH, "use-before-definition"));
    CHECK(has_code(kNs "(inc 1 2)", PATH, "invalid-arity"));
    CHECK(has_code(kNs "(defn f [x] x)\n(f 1 2)", PATH, "invalid-arity"));
    CHECK(!has_code(kNs "(-> 1 (+ 2) inc)", PATH, "invalid-arity")); // threading inserts the argument
    CHECK(has_code(kNs "(let [a] a)", PATH, "binding-shape"));
    CHECK(has_code(kNs "(if)", PATH, "if-shape"));
    CHECK(has_code(kNs "(defn f x)", PATH, "fn-shape"));
    CHECK(has_code("#?(:clj 1)", SV_LIT("src/x.clj"), "reader-conditional"));
    CHECK(!has_code("(ns x)\n#?(:clj 1)", SV_LIT("src/x.cljc"), "reader-conditional"));
    CHECK(has_code("(ns wrong.name)", SV_LIT("src/a/b.clj"), "namespace-name-mismatch"));
    // Names the file does not define are fine when they come from a macro it cannot see,
    // ClojureScript, Java, or what a form binds.
    CHECK(!has_code(kBare "(defn f [{:keys [a b]} & more] (for [x more :let [y x]] [a b y]))", PATH, NULL));
    CHECK(!has_code(kBare "(defn f [] (String/valueOf 1) (.toUpperCase \"a\") (java.util.Date.))", PATH, NULL));
    CHECK(!has_code(kBare "(defn f [] (try 1 (catch Exception e (str e))))", PATH, NULL));
    CHECK(!has_code("(ns a.b (:require [lib.m :as m]))\n(defn f [] (m/go-loop [x 1] (recur x)))", PATH,
                    "unresolved-symbol"));
    CHECK(!has_code("(ns a.b)\n(defn f [] (js/alert 1))", SV_LIT("src/a/b.cljs"), NULL));
    CHECK(!has_code(kBare "(defmacro m [x] `(foo ~x ~'bar))\n(m 1)", PATH, NULL));
    // A use above a def that takes over a core name means core's.
    CHECK(!has_code(kNs "(defn g [x] (name x))\n(defn name [x] x)", PATH, "use-before-definition"));
    // Unused things.
    CHECK(has_code(kNs "(defn f [x] (let [y 1] x))", PATH, "unused-binding"));
    CHECK(!has_code(kNs "(defn f [x] (let [_y 1] x))", PATH, "unused-binding"));
    CHECK(has_code("(ns a.b (:require [clojure.set :as set]))\n(defn f [] 1)", PATH, "unused-namespace"));
    CHECK(has_code("(ns a.b (:require [clojure.set :refer [union difference]]))\n(defn f [] (union))", PATH,
                   "unused-referred-var"));
    CHECK(has_code(kNs "(defn- h [] 1)", PATH, "unused-private-var"));
    CHECK(has_code(kNs "(def a 1)\n(def a 2)", PATH, "redefined-var"));
    CHECK(has_code(kNs "(defn f [x] \"doc\" x)", PATH, "misplaced-docstring"));
    CHECK(has_code(kNs "(replicate 2 :x)", PATH, "deprecated-var"));
    CHECK(has_code(kNs "(defn f [] (do 1))", PATH, "redundant-do"));
    CHECK(has_code(kNs "(defn f [x] (not (empty? x)))", PATH, "not-empty"));
    // Clojure's messages.

    Lines l = L(kBare "(frobnicate)");
    CljLspDiagnostics d = clj_lsp_diagnostics(DOC(l), PATH, NULL);
    CHECK(d.len == 1 &&
          sv_eq_cstr(str_view(&d.items[0].message), "Unable to resolve symbol: frobnicate in this context"));
    Str msg = clj_lsp_format_diagnostic(SV_LIT("x.clj"), &d.items[0]);
    CHECK(sv_eq_cstr(str_view(&msg),
                     "x.clj:2:2: error: Unable to resolve symbol: frobnicate in this context [unresolved-symbol]"));
    CHECK(clj_lsp_diagnostic_fails(&d.items[0]));
    str_free(&msg);
    clj_lsp_diagnostics_free(&d);
    array_free(&l);
}
static int after(Lines l, int line, const char *needle) {
    size_t pos = sv_find(l.items[line], sv_from_cstr(needle), 0);
    if (pos == SV_NPOS) abort();
    return (int)(pos + strlen(needle));
}
static bool label(Lines l, int line, const char *needle, const char *want, const CljProject *p) {
    CljLspCompletions g = clj_lsp_completions(DOC(l), line, after(l, line, needle), SV_LIT(""), p);
    bool found = false;
    for (size_t i = 0; i < g.len; i++)
        if (sv_eq_cstr(str_view(&g.items[i].label), want)) found = true;
    clj_lsp_completions_free(&g);
    return found;
}
static void TestCompletion(void) {
    Lines l = L(kNs "(defn helper [x] x)\n(defn f [alpha beta]\n  (let [gamma 1]\n    (he al ga str/jo ma :ke)))");
    CHECK(label(l, 5, "(he", "helper", NULL));
    CHECK(label(l, 5, " al", "alpha", NULL));
    CHECK(label(l, 5, " ga", "gamma", NULL));
    CHECK(label(l, 5, "str/jo", "str/join", NULL));
    CHECK(label(l, 5, " ma", "map", NULL));
    CHECK(label(l, 5, ":ke", ":keys", NULL));
    CljLspCompletions g = clj_lsp_completions(DOC(l), 5, after(l, 5, " ga"), SV_LIT(""), NULL);
    CHECK(g.len && sv_eq_cstr(str_view(&g.items[0].label), "gamma"));
    clj_lsp_completions_free(&g);
    array_free(&l);
    Lines r = L("(ns a.b\n  (:require [clojure.s]))");
    CHECK(label(r, 1, "clojure.s", "clojure.string", NULL));
    array_free(&r);
}
static void TestHoverAndSignatures(void) {
    Lines l = L(kNs "(defn add\n  \"Adds.\"\n  ([a] a)\n  ([a b] (+ a b)))\n(add 1 2)\n(str/join \",\" [])");
    CljLspHoverInfo h = clj_lsp_hover(DOC(l), 6, 1, PATH, NULL);
    CHECK(h.found && strstr(str_cstr(&h.text), "(add a b)") && strstr(str_cstr(&h.text), "Adds."));
    str_free(&h.text);
    h = clj_lsp_hover(DOC(l), 7, 2, PATH, NULL);
    CHECK(h.found && strstr(str_cstr(&h.text), "clojure.string") && strstr(str_cstr(&h.text), "(join coll)"));
    str_free(&h.text);
    h = clj_lsp_hover(DOC(l), 6, 7, PATH, NULL);
    CHECK(!h.found);
    str_free(&h.text);
    CljLspSignatureHelp s = clj_lsp_signatures(DOC(l), 6, 7, PATH, NULL);
    CHECK(s.found && s.signatures.len == 2 && s.active_signature == 1 && s.active_param == 1);
    CHECK(sv_eq_cstr(str_view(&s.signatures.items[1].label), "(add a b)"));
    clj_lsp_signature_help_free(&s);
    array_free(&l);
    l = L("(assoc {} :a ");
    s = clj_lsp_signatures(DOC(l), 0, 13, PATH, NULL);
    CHECK(s.found && sv_eq_cstr(str_view(&s.signatures.items[0].label), "(assoc map key val)") && s.active_param == 2);
    clj_lsp_signature_help_free(&s);
    array_free(&l);
}
static void TestSymbolsAndFolds(void) {
    Lines l = L(kNs "(defprotocol Shape\n  (area [s]))\n(defrecord Circle [r])\n(defmacro m [x] x)\n(def ^:private pi "
                    "3.14)\n(defn f [] 1)");
    CljLspSymbols syms = clj_lsp_symbols(DOC(l));
    CHECK(syms.len == 7);
    CljLspSymbol *v = syms.items;
    CHECK(sv_eq_cstr(str_view(&v[0].name), "a.b") && v[0].kind == CLJ_SYMBOL_NAMESPACE);
    CHECK(sv_eq_cstr(str_view(&v[1].name), "Shape") && v[1].kind == CLJ_SYMBOL_INTERFACE);
    CHECK(sv_eq_cstr(str_view(&v[2].name), "area") && v[2].parent == 1);
    CHECK(sv_eq_cstr(str_view(&v[3].name), "Circle") && v[3].kind == CLJ_SYMBOL_STRUCT);
    CHECK(sv_eq_cstr(str_view(&v[4].name), "m") && sv_eq_cstr(str_view(&v[4].detail), "macro"));
    clj_lsp_symbols_free(&syms);
    array_free(&l);
    l = L(";; a\n;; b\n(defn f []\n  1)");
    CljLspFolds folds = clj_lsp_folds(DOC(l));
    CHECK(folds.len == 2);
    array_free(&folds);
    array_free(&l);
}
static void TestNavigation(void) {
    Lines l = L(kNs "(defn helper [x] x)\n(defn f [a]\n  (let [b (helper a)]\n    (helper b)))");
    CljLspLocation d = clj_lsp_definition(DOC(l), 5, 6, PATH, NULL);
    CHECK(d.found && d.range.line == 2 && d.range.col == 6);
    str_free(&d.path);
    d = clj_lsp_definition(DOC(l), 5, 12, PATH, NULL);
    CHECK(d.found && d.range.line == 4 && d.range.col == 8);
    str_free(&d.path);
    CljLspReferences refs = clj_lsp_references(DOC(l), 2, 7, PATH);
    CHECK(refs.len == 3);
    array_free(&refs);
    Str err = {0};
    CljLspTextEdits e = clj_lsp_rename(DOC(l), 2, 7, SV_LIT("assist"), &err, PATH);
    CHECK(!err.len && e.len == 3);
    clj_lsp_text_edits_free(&e);
    e = clj_lsp_rename(DOC(l), 3, 9, SV_LIT("alpha"), &err, PATH);
    CHECK(!err.len && e.len == 2);
    clj_lsp_text_edits_free(&e);
    e = clj_lsp_rename(DOC(l), 2, 7, SV_LIT("x y"), &err, PATH);
    CHECK(!e.len && err.len);
    clj_lsp_text_edits_free(&e);
    str_free(&err);
    CljLspRenameTarget target = clj_lsp_prepare_rename(DOC(l), 4, 3, PATH);
    CHECK(!target.found);
    str_free(&target.placeholder);
    array_free(&l);
    CljProject p;
    clj_project_init(&p);
    l = L("(ns lib.util)\n(defn twice\n  \"Doubles.\"\n  [x] (* 2 x))");
    clj_project_add_file(&p, SV_LIT("/w/src/lib/util.clj"), DOC(l));
    array_free(&l);
    l = L("(ns app.core (:require [lib.util :as u]))\n(u/twice 1 2)");
    StrView path = SV_LIT("/w/src/app/core.clj");
    d = clj_lsp_definition(DOC(l), 1, 3, path, &p);
    CHECK(d.found && sv_eq_cstr(str_view(&d.path), "/w/src/lib/util.clj") && d.range.line == 1);
    str_free(&d.path);
    CljLspHoverInfo h = clj_lsp_hover(DOC(l), 1, 3, path, &p);
    CHECK(strstr(str_cstr(&h.text), "Doubles.") != NULL);
    str_free(&h.text);
    CljLspDiagnostics ds = clj_lsp_diagnostics(DOC(l), path, &p);
    bool arity = false;
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, "invalid-arity")) arity = true;
    CHECK(arity);
    clj_lsp_diagnostics_free(&ds);
    array_free(&l);
    l = L("(ns app.core (:require [lib.util :as u]))\n(u/tw");
    CHECK(label(l, 1, "u/tw", "u/twice", &p));
    array_free(&l);
    clj_project_free(&p);
}
static void TestVocabulary(void) {
    const CljCoreName *v = clj_lsp_core_var(SV_LIT("clojure.core"), SV_LIT("map"));
    CHECK(v && !strcmp(v->kind, "function") && strstr(v->arglists, "[f coll]"));
    v = clj_lsp_core_var(SV_LIT(""), SV_LIT("if"));
    CHECK(v && !strcmp(v->kind, "special"));
    v = clj_lsp_core_var(SV_LIT("clojure.core"), SV_LIT("when"));
    CHECK(v && !strcmp(v->kind, "macro"));
    v = clj_lsp_core_var(SV_LIT("clojure.core"), SV_LIT("deref-future"));
    CHECK(v && v->is_private);
    size_t count;
    clj_lsp_namespace_vars(SV_LIT("clojure.string"), &count);
    CHECK(count > 15);
}
static int ReadCheck(void) {
    Str path = {0};
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF && !path.len) break;
        if (c != '\n' && c != EOF) {
            str_push(&path, (char)c);
            continue;
        }
        Str src = {0};
        fs_read_file(str_cstr(&path), &src);
        Lines l = split(str_view(&src));
        CljReadResult r = clj_read(DOC(l), false);
        if (!r.errors.len)
            printf("%s\tOK\n", str_cstr(&path));
        else
            printf("%s\tERR\t%d\t%s\n", str_cstr(&path), r.errors.items[0].range.line + 1,
                   str_cstr(&r.errors.items[0].message));
        clj_read_result_free(&r);
        array_free(&l);
        str_free(&src);
        str_clear(&path);
    }
    str_free(&path);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--read-check") == 0) return ReadCheck();
    TestReader();
    TestDiagnostics();
    TestCompletion();
    TestHoverAndSignatures();
    TestSymbolsAndFolds();
    TestNavigation();
    TestVocabulary();
    printf("clojure lsp tests passed (%d checks)\n", checks);
    return 0;
}
