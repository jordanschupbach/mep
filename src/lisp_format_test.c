// Coverage for lisp_format.h/.c: mep's own Common Lisp formatter
// (Emacs's common-lisp-indent-function layout). Each case is an
// input/expected pair, checked once for the layout and once fed back
// through Format() to prove it is a fixed point. The expected outputs of
// the first group are what tools/cl_indent_oracle.el (Emacs 30's
// indent-region plus mep's whitespace rules) produces for the same input.
//
// `mep-lisp-format-test --format FILE...` prints each file formatted
// instead (the reason a file was left alone on stderr), which is how the
// formatter is compared with Emacs on a corpus
// (tools/cl_format_compare.py).

#include "lisp_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static int checks;

static void same_with_rules(const char *source, const char *expected, const LispFormatRule *rules, size_t count) {
    ++checks;
    LispFormatResult result = lisp_format(sv_from_cstr(source), rules, count);
    if (!result.ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%s\n",
                result.error_line, str_cstr(&result.error), source);
        abort();
    }
    if (!sv_eq_cstr(str_view(&result.text), expected)) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s",
                source, expected, str_cstr(&result.text));
        abort();
    }
    LispFormatResult again = lisp_format(str_view(&result.text), rules, count);
    if (!again.ok || !sv_eq(str_view(&again.text), str_view(&result.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s",
                str_cstr(&result.text), str_cstr(&again.text));
        abort();
    }
    lisp_format_free(&again);
    lisp_format_free(&result);
}

static void same(const char *source, const char *expected) {
    same_with_rules(source, expected, NULL, 0);
}

static void refused(const char *source, int line) {
    ++checks;
    LispFormatResult result = lisp_format(sv_from_cstr(source), NULL, 0);
    if (result.ok || !sv_eq_cstr(str_view(&result.text), source) || result.error_line != line || !result.error.len) {
        fprintf(stderr, "NOT REFUSED AS EXPECTED (want line %d, got ok=%d line %d: %s)\n%s",
                line, result.ok, result.error_line, str_cstr(&result.error), source);
        abort();
    }
    lisp_format_free(&result);
}

static int format_files(int argc, char **argv) {
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        Str input = {0};
        fs_read_file(argv[i], &input);
        LispFormatResult result = lisp_format(str_view(&input), NULL, 0);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", argv[i], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        if (result.text.len) fwrite(result.text.ptr, 1, result.text.len, stdout);
        lisp_format_free(&result);
        str_free(&input);
    }
    return status;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);

    // --- as Emacs lays them out (tools/cl_indent_oracle.el) ------------------------------
    // defun body two in
    same("(defun foo (x)\n(let ((a 1)\n(b 2))\n(+ a b x)))\n",
         "(defun foo (x)\n  (let ((a 1)\n        (b 2))\n    (+ a b x)))\n");
    // call args under first
    same("(foo a\nb\n   c)\n",
         "(foo a\n     b\n     c)\n");
    // call args one in when none on the head's line
    same("(foo\na\nb)\n",
         "(foo\n a\n b)\n");
    // distinguished args four in
    same("(defun foo\n(x)\nx)\n",
         "(defun foo\n    (x)\n  x)\n");
    // when: 1 distinguished
    same("(when x\ny\nz)\n",
         "(when x\n  y\n  z)\n");
    // if: all alike
    same("(if x\ny\nz)\n",
         "(if x\n    y\n    z)\n");
    // let bindings
    same("(let ((a 1)\n(b 2))\na)\n",
         "(let ((a 1)\n      (b 2))\n  a)\n");
    // let bindings on their own line
    same("(let\n((a 1))\na)\n",
         "(let\n    ((a 1))\n  a)\n");
    // flet local functions
    same("(flet ((f (x)\nx)\n(g (y)\ny))\n(f 1))\n",
         "(flet ((f (x)\n         x)\n       (g (y)\n         y))\n  (f 1))\n");
    // cond clauses
    same("(cond ((a b)\nc)\n(t\nd))\n",
         "(cond ((a b)\n       c)\n      (t\n       d))\n");
    // case clauses
    same("(case x\n(1 a\nb)\n(t c))\n",
         "(case x\n  (1 a\n     b)\n  (t c))\n");
    // extended loop
    same("(loop for x in y\ndo (foo x)\ncollect x)\n",
         "(loop for x in y\n      do (foo x)\n      collect x)\n");
    // simple loop
    same("(loop\n(foo)\n(bar))\n",
         "(loop\n (foo)\n (bar))\n");
    // defmethod qualifier
    same("(defmethod foo :around ((x t))\n      (call-next-method))\n",
         "(defmethod foo :around ((x t))\n  (call-next-method))\n");
    // defmethod lambda list on its own line
    same("(defmethod foo :before\n  ((x t))\n   (bar))\n",
         "(defmethod foo :before\n    ((x t))\n  (bar))\n");
    // labels
    same("(labels ((f (x)\n(g x))\n(g (x)\nx))\n(f 1))\n",
         "(labels ((f (x)\n           (g x))\n         (g (x)\n           x))\n  (f 1))\n");
    // defclass slots and options
    same("(defclass point ()\n((x :initarg :x\n:reader x)\n(y :initarg :y))\n(:documentation \"A point.\"))\n",
         "(defclass point ()\n  ((x :initarg :x\n      :reader x)\n   (y :initarg :y))\n"
         "  (:documentation \"A point.\"))\n");
    // defpackage options
    same("(defpackage :foo\n(:use :cl)\n(:export #:bar\n#:baz))\n",
         "(defpackage :foo\n  (:use :cl)\n  (:export #:bar\n           #:baz))\n");
    // defstruct
    same("(defstruct (point (:constructor make-point (x y)))\nx\ny)\n",
         "(defstruct (point (:constructor make-point (x y)))\n  x\n  y)\n");
    // loop clause continued
    same("(loop for x in y\ndo (foo a\nb))\n",
         "(loop for x in y\n      do (foo a\n              b))\n");
    // function lambda hack
    same("(function (lambda (x)\nx))\n",
         "(function (lambda (x)\n  x))\n");
    // unwind-protect
    same("(unwind-protect\n(foo)\n(bar))\n",
         "(unwind-protect\n     (foo)\n  (bar))\n");
    // nested quoted data
    same("'((a 1)\n(b 2))\n",
         "'((a 1)\n  (b 2))\n");
    // lambda list keywords
    same("(defun foo (a b &key c\nd)\na)\n",
         "(defun foo (a b &key c\n                  d)\n  a)\n");
    // lambda list keyword line
    same("(defun foo (a b\n&optional c)\na)\n",
         "(defun foo (a b\n            &optional c)\n  a)\n");
    // quoted list
    same("'(a b\nc d)\n",
         "'(a b\n  c d)\n");
    // vector
    same("#(a b\nc)\n",
         "#(a b\n  c)\n");
    // backquote substitution keeps its spec
    same("`(progn ,@(when x\n(list y)))\n",
         "`(progn ,@(when x\n            (list y)))\n");
    // keywords under keywords
    same("(make-instance 'foo\n:a 1\n:b 2)\n",
         "(make-instance 'foo\n               :a 1\n               :b 2)\n");
    // keyword after keyword line
    same("(foo :a 1\n:b 2)\n",
         "(foo :a 1\n     :b 2)\n");
    // tagbody
    same("(tagbody\nstart\n(foo)\n(go start))\n",
         "(tagbody\n start\n   (foo)\n   (go start))\n");
    // def... is defun-like
    same("(defknown foo (x)\nbar)\n",
         "(defknown foo (x)\n  bar)\n");
    // package prefix ignored
    same("(sb-c:defknown foo (x)\nbar)\n",
         "(sb-c:defknown foo (x)\n  bar)\n");
    // with-... body
    same("(with-open-file (s p)\n(read s))\n",
         "(with-open-file (s p)\n  (read s))\n");
    // destructuring-bind
    same("(destructuring-bind (a b)\nx\n(list a b))\n",
         "(destructuring-bind (a b)\n    x\n  (list a b))\n");
    // multiple-value-bind
    same("(multiple-value-bind\n(a b)\n(floor x)\na)\n",
         "(multiple-value-bind\n      (a b)\n    (floor x)\n  a)\n");
    // handler-case clauses
    same("(handler-case (foo)\n(error (e)\n(print e)))\n",
         "(handler-case (foo)\n  (error (e)\n    (print e)))\n");
    // defgeneric :method
    same("(defgeneric foo (x)\n(:method ((x t))\nx))\n",
         "(defgeneric foo (x)\n  (:method ((x t))\n    x))\n");
    // function lambda
    same("(mapcar (lambda (x)\n(* x x))\nl)\n",
         "(mapcar (lambda (x)\n          (* x x))\n        l)\n");
    // do
    same("(do ((i 0 (1+ i)))\n((= i 3))\n(print i))\n",
         "(do ((i 0 (1+ i)))\n    ((= i 3))\n  (print i))\n");
    // top level forms to column zero
    same("  (foo)\n  (bar)\n",
         "(foo)\n(bar)\n");
    // no space inside parens
    same("( foo  1 )\n",
         "(foo  1)\n");
    // lone close paren joins
    same("(foo\n  bar\n  )\n",
         "(foo\n bar)\n");
    // close paren after a comment stays
    same("(foo ; c\n)\n",
         "(foo ; c\n )\n");
    // close parens with their own comment stay
    same("(progn\n(foo)\n) ; end of progn\n",
         "(progn\n  (foo)\n  ) ; end of progn\n");
    // trailing whitespace
    same("(foo)   \n(bar)\t\n",
         "(foo)\n(bar)\n");
    // blank lines: at most two
    same("(a)\n\n\n\n\n(b)\n",
         "(a)\n\n\n(b)\n");
    // end of file
    same("(a)\n\n\n",
         "(a)\n");
    // tabs in a kept line's margin
    same("(defun f ()\n\t;;; note\n  1)\n",
         "(defun f ()\n        ;;; note\n  1)\n");
    // string lines
    same("(defun f ()\n\"First line\n   second\"\n1)\n",
         "(defun f ()\n  \"First line\n   second\"\n  1)\n");
    // block comment lines
    same("(defun f ()\n#| one\n      two\n |#\n1)\n",
         "(defun f ()\n#| one\n      two\n |#\n  1)\n");
    // single-semicolon comment keeps its column
    same("(defun f ()\n       ; margin\n1)\n",
         "(defun f ()\n       ; margin\n  1)\n");
    // double-semicolon comment indents
    same("(defun f ()\n;; note\n1)\n",
         "(defun f ()\n  ;; note\n  1)\n");
    // character literals
    same("(list #\\( #\\Space #\\)\na)\n",
         "(list #\\( #\\Space #\\)\n      a)\n");
    // bar symbols
    same("(list |foo bar| ( baz )\na)\n",
         "(list |foo bar| (baz)\n      a)\n");
    // feature expressions
    same("(list #+sbcl a\n#-(or ccl ecl) b)\n",
         "(list #+sbcl a\n      #-(or ccl ecl) b)\n");

    // --- unlike Emacs, deliberately ---------------------------------------------------------
    // A defmethod's qualifiers are counted in its own top-level form: Emacs
    // looks from the end of the sexp being indented, finds the body line
    // still in column 0, and stops with a scan error (or, given other code
    // below, indents the body as a lambda list until run a second time).
    same("(defmethod foo :around ((x t))\n(call-next-method))\n",
         "(defmethod foo :around ((x t))\n  (call-next-method))\n");
    same("(defmethod foo :before\n((x t))\n(bar))\n", "(defmethod foo :before\n    ((x t))\n  (bar))\n");
    // Nothing inside a `#|' comment moves, nor the line it starts on.
    same("(progn\n      #| a\n  b |#\n(foo))\n", "(progn\n      #| a\n  b |#\n  (foo))\n");
    // But a `#|...|#' that closes on its line is code-like.
    same("(progn\n      #|a|# (foo))\n", "(progn\n  #|a|# (foo))\n");

    // --- the caller's own specs -------------------------------------------------------------
    {
        const LispFormatRule rules[] = {
            {SV_LIT("My-Body"), SV_LIT("(&body)")},
            {SV_LIT("define-thing"), SV_LIT("defun")},
            {SV_LIT("my-let"), SV_LIT("let")},
            {SV_LIT("my-when"), SV_LIT("1")},
            {SV_LIT("when"), SV_LIT("")},  // Back to an ordinary call.
        };
        const size_t count = sizeof rules / sizeof rules[0];
        same_with_rules("(my-when x\ny)\n", "(my-when x\n  y)\n", rules, count);
        same_with_rules("(my-let ((a 1)\n(b 2))\na)\n", "(my-let ((a 1)\n         (b 2))\n  a)\n", rules, count);
        same_with_rules("(define-thing foo (x)\nx)\n", "(define-thing foo (x)\n  x)\n", rules, count);
        same_with_rules("(my-body\nx)\n", "(my-body\n  x)\n", rules, count);
        same_with_rules("(when x\ny)\n", "(when x\n      y)\n", rules, count);
    }

    // --- refused ------------------------------------------------------------------------------
    refused("(defun f (x)\n  (+ x 1)\n", 1);
    refused("(a)\n(b))\n", 2);
    refused("(a\n \"b)\n", 2);
    refused("#| never closed\n(a)\n", 1);
    refused("(list |a b)\n", 1);
    same("", "");
    same("  \n\n", "");

    // --- one line at a time (the Enter key) ---------------------------------------------------
    checks++;
    CHECK(lisp_format_indent_line(SV_LIT("(defun f (x)\n"), 1, NULL, 0) == 2);
    CHECK(lisp_format_indent_line(SV_LIT("(foo bar\n"), 1, NULL, 0) == 5);
    CHECK(lisp_format_indent_line(SV_LIT("(foo\n"), 1, NULL, 0) == 1);
    CHECK(lisp_format_indent_line(SV_LIT("(let ((a 1))\n"), 1, NULL, 0) == 2);
    CHECK(lisp_format_indent_line(SV_LIT("(loop for x in y\n"), 1, NULL, 0) == 6);
    CHECK(lisp_format_indent_line(SV_LIT("(a)\n"), 1, NULL, 0) == 0);
    CHECK(lisp_format_indent_line(SV_LIT("(print \"abc\n"), 1, NULL, 0) == -1);  // inside a string
    CHECK(lisp_format_indent_line(SV_LIT("#| x\n"), 1, NULL, 0) == -1);          // inside a block comment
    // Re-indentation only: nothing but leading blanks changes.
    Str reindented = lisp_format_reindent(SV_LIT("(defun f ( x )\n1 )   \n   \n"), NULL, 0);
    CHECK(sv_eq_cstr(str_view(&reindented), "(defun f ( x )\n  1 )   \n\n"));
    str_free(&reindented);

    printf("mep-lisp-format-test: %d checks passed\n", checks);
    return 0;
}
