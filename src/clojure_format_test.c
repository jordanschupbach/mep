// Coverage for clojure_format.h/.c: mep's own Clojure formatter
// (cljfmt's layout). Each case is an input/expected pair, checked once for
// the layout and once fed back through Format() to prove it is a fixed
// point.
//
// `mep-clojure-format-test --format FILE...` prints each file formatted
// instead (the reason a file was left alone on stderr), which is how the
// formatter is compared with cljfmt on a corpus.

#include "clojure_format.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
static void check(bool condition, const char *expr, int line) {
    if (!condition) {
        fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
        abort();
    }
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static void same(const char *src, const char *want) {
    checks++;
    CljFormatResult r = clj_format(sv_from_cstr(src));
    if (!r.ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%s\n", r.error_line, str_cstr(&r.error), src);
        abort();
    }
    if (!sv_eq_cstr(str_view(&r.text), want)) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s", src, want, str_cstr(&r.text));
        abort();
    }
    CljFormatResult again = clj_format(str_view(&r.text));
    if (!again.ok || !sv_eq(str_view(&again.text), str_view(&r.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s", str_cstr(&r.text),
                str_cstr(&again.text));
        abort();
    }
    clj_format_result_free(&again);
    clj_format_result_free(&r);
}
static void unchanged(const char *src) {
    same(src, src);
}
static int format_files(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        Str src = STR_INIT;
        fs_read_file(argv[k], &src);
        CljFormatResult r = clj_format(str_view(&src));
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %s\n", argv[k], r.error_line, str_cstr(&r.error));
            status = 1;
        }
        fwrite(str_cstr(&r.text), 1, r.text.len, stdout);
        clj_format_result_free(&r);
        str_free(&src);
    }
    return status;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);

    // --- indentation ------------------------------------------------------------
    same("(defn foo [x]\n(let [a 1\nb 2]\n(+ a b x)\n)\n)\n",
         "(defn foo [x]\n  (let [a 1\n        b 2]\n    (+ a b x)))\n");
    // A call's arguments: under the first, or one column in.
    same("(foo a\nb\n   c)\n", "(foo a\n     b\n     c)\n");
    same("(foo\na\nb)\n", "(foo\n a\n b)\n");
    // :block rules: a body two columns in once the fixed arguments are on the head's line.
    same("(when x\ny)\n", "(when x\n  y)\n");
    same("(if x\ny\nz)\n", "(if x\n  y\n  z)\n");
    same("(let\n[a 1]\na)\n", "(let\n [a 1]\n  a)\n");
    // :inner rules, and the def.../with-... patterns.
    same("(defn f\n[x]\nx)\n", "(defn f\n  [x]\n  x)\n");
    same("(defsomething x\ny)\n", "(defsomething x\n  y)\n");
    same("(default-thing x\ny)\n", "(default-thing x\n               y)\n");
    same("(with-whatever [x]\ny)\n", "(with-whatever [x]\n  y)\n");
    same("(s/defn f [x]\nx)\n", "(s/defn f [x]\n  x)\n");
    // Nested :inner: a protocol's methods, letfn's functions.
    same("(defprotocol P\n(m [this]\n\"doc\"))\n", "(defprotocol P\n  (m [this]\n    \"doc\"))\n");
    same("(letfn [(f [x]\nx)]\n(f 1))\n", "(letfn [(f [x]\n          x)]\n  (f 1))\n");
    // Collections: under the first element.
    same("[a\nb]\n{:a 1\n:b 2}\n#{a\nb}\n", "[a\n b]\n{:a 1\n :b 2}\n#{a\n  b}\n");
    // #( is one column wider.
    same("#(foo %\n%)\n", "#(foo %\n      %)\n");
    // Threading forms are plain calls.
    same("(-> x\n(assoc :a 1)\n  (dissoc :b))\n", "(-> x\n    (assoc :a 1)\n    (dissoc :b))\n");
    // Top-level forms go to column 0.
    same("  (foo)\n  (bar)\n", "  (foo)\n(bar)\n");

    // --- whitespace ---------------------------------------------------------------
    same("( foo  1 )\n", "(foo  1)\n"); // inner runs of spaces stay (cljfmt's default)
    same("(foo(bar)\"x\"[y])\n", "(foo (bar) \"x\" [y])\n");
    same("(foo)   \n", "(foo)\n");
    same("(a)\n\n\n\n(b)\n", "(a)\n\n(b)\n");
    same("@ (deref-me)\n#_ (gone)\n", "@(deref-me)\n#_(gone)\n");
    unchanged("`(~ @x)\n");              // `~ @x` must not become `~@x`
    unchanged("#inst \"2020-01-01\"\n"); // a tagged literal keeps its space
    unchanged("{:a 1, :b 2}\n");         // commas between elements stay

    // --- left as they are -----------------------------------------------------------
    unchanged("(def s \"a\n   b\")\n"); // a string's lines
    unchanged("(foo\n    ;; a comment where it was\n bar)\n");
    unchanged("(ns a.b\n  (:require [clojure.string :as str]))\n");
    // A comment before a closer keeps its line; the closer comes back.
    same("(foo ; c\n)\n", "(foo ; c\n )\n");

    // --- refused ----------------------------------------------------------------------
    checks++;
    CljFormatResult bad = clj_format(SV_LIT("(defn f [x]\n  (+ x 1)\n"));
    CHECK(!bad.ok);
    CHECK(sv_eq_cstr(str_view(&bad.text), "(defn f [x]\n  (+ x 1)\n"));
    CHECK(bad.error_line == 1);
    clj_format_result_free(&bad);

    printf("mep-clojure-format-test: %d checks passed\n", checks);
    return 0;
}
