// Coverage for maxima_format.c: mep's in-house Maxima formatter.
// Every case below is an input/expected-output pair checked twice --
// once for the formatting itself and once fed back through mx_format() to
// prove the result is a fixed point, since a formatter that keeps
// changing its own output is a formatter `gf` cannot be run twice on.
//
// The properties that matter most for something that rewrites the user's
// buffer in place get their own sections: a file it cannot read comes
// back byte-identical with ok == false, the tokens of the output always
// match the tokens of the input (mx_format()'s own self-check), and the
// things Maxima cannot afford to have rewritten -- a statement's `;`
// versus `$`, a string's escapes, a comment -- come through untouched.

#include "maxima_format_c.h"

#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static void format_checked(StrView source, int width, MxFormatResult *out) {
    const MxFormatOptions options = {width, 2};
    mx_format(source, &options, out);
    if (!out->ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%.*s\n", out->error_line,
                str_cstr(&out->error), (int)source.len, source.ptr);
        abort();
    }
}

// Check the expected spelling and then feed the result through the formatter again.
static void same(const char *source, const char *want, int width) {
    MxFormatResult got = {0}, again = {0};
    format_checked(sv_from_cstr(source), width, &got);
    if (!sv_eq(str_view(&got.text), sv_from_cstr(want))) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s", source, want, str_cstr(&got.text));
        abort();
    }
    format_checked(str_view(&got.text), width, &again);
    if (!sv_eq(str_view(&again.text), str_view(&got.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s", str_cstr(&got.text), str_cstr(&again.text));
        abort();
    }
    mx_format_result_free(&again);
    mx_format_result_free(&got);
}

static void unchanged(const char *source) { same(source, source, 80); }

int main(void) {
    // --- Spacing: structure is spaced, arithmetic is dense ------------
    {
        same("x:1$\n", "x : 1$\n", 80);
        same("f(x):=x^2+1$\n", "f(x) := x^2+1$\n", 80);
        same("y : a*b - c/d$\n", "y : a*b-c/d$\n", 80);
        // Comparisons, logic and equations are structure.
        same("p:a>0 and b#c$\n", "p : a > 0 and b # c$\n", 80);
        same("solve(x^2=1,x)$\n", "solve(x^2 = 1, x)$\n", 80);
        // A call's parenthesis is tight; its arguments are separated by
        // a space.
        same("f ( a , b )$\n", "f(a, b)$\n", 80);
        same("m[i,j]$\n", "m[i, j]$\n", 80);
        // The non-commutative product always keeps its spaces: `1 . 2`
        // written tight is the number 1.2.
        same("a.b$\n", "a . b$\n", 80);
        same("1 . 2$\n", "1 . 2$\n", 80);
        // Prefix and postfix operators are tight; `not` is a word.
        same("z : -x!$\n", "z : -x!$\n", 80);
        same("q : not  a$\n", "q : not a$\n", 80);
        same("v : 'f(x)$\n", "v : 'f(x)$\n", 80);
    }

    // --- The terminator is meaning, not layout ------------------------
    {
        // `;` displays the result and `$` does not, so neither is ever
        // rewritten into the other.
        same("a:1;\n", "a : 1;\n", 80);
        same("a:1$\n", "a : 1$\n", 80);
        same("a:1$ b:2;\n", "a : 1$\nb : 2;\n", 80);
    }

    // --- Literals come through exactly as written ---------------------
    {
        // A string's escapes are the author's: `"\n"` is the one-letter
        // string `n` in Maxima, and re-spelling it would be a change.
        unchanged("s : \"a\\\"b\"$\n");
        unchanged("s : \"tab\\there\"$\n");
        // Numbers keep their own spelling, bigfloats and all.
        unchanged("n : 1.5b0$\n");
        unchanged("n : .5$\n");
        unchanged("n : 1.5e-3$\n");
        // A `\`-escaped name is a name.
        unchanged("a\\ b : 1$\n");
        // A host-Lisp symbol is not Maxima's to reformat.
        unchanged("x : ?gensym$\n");
    }

    // --- Statements, blanks and comments ------------------------------
    {
        // Blank runs between statements collapse to one.
        same("a : 1$\n\n\n\nb : 2$\n", "a : 1$\n\nb : 2$\n", 80);
        // A comment on its own line stays on its own line, and the gap
        // between it and what it describes is kept.
        unchanged("/* about b */\nb : 2$\n");
        unchanged("/* about b */\n\nb : 2$\n");
        // A comment after code trails the statement it is on.
        same("b:2$ /* why */\n", "b : 2$ /* why */\n", 80);
        // A comment inside a construct is attached to what follows it,
        // which is what stops it being dropped when the call is
        // re-wrapped.
        same("f(a, /* second */ b)$\n",
             "f(\n"
             "  a,\n"
             "  /* second */\n"
             "  b)$\n", 80);
        // A multi-line comment keeps its own interior layout.
        unchanged("/* one\n   two */\nx : 1$\n");
    }

    // --- Breaking ------------------------------------------------------
    {
        // A block keeps its local list on the opening line and puts one
        // statement per line under it -- the shape `grind` prints and
        // the shape the shipped packages are written in.
        same("f(x,y):=block([a:1,b],a:x+y,if a>0 then b:a else b:-a,return(b))$\n",
             "f(x, y) := block([a : 1, b],\n"
             "  a : x+y,\n"
             "  if a > 0 then b : a else b : -a,\n"
             "  return(b))$\n", 80);
        // A call that does not fit packs its arguments to the margin.
        same("result : some_function(alpha, beta, gamma, delta, epsilon, zeta, eta, theta)$\n",
             "result : some_function(\n"
             "  alpha, beta, gamma, delta, epsilon, zeta, eta, theta)$\n",
             60);
        // A list is data: it packs rather than exploding one per line.
        same("L : [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18]$\n",
             "L : [\n"
             "  1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17,\n"
             "  18]$\n",
             60);
        // A long conditional breaks before each keyword.
        same("if first_condition_here then first_result_here else second_result_here$\n",
             "if first_condition_here\n"
             "  then first_result_here\n"
             "  else second_result_here$\n",
             40);
        // A loop keeps its clauses together and breaks its body.
        same("for i : 1 thru n do print(one_thing, another_thing, a_third_thing)$\n",
             "for i : 1 thru n do print(\n"
             "  one_thing, another_thing, a_third_thing)$\n",
             50);
        // An assignment whose right side has nowhere better to break
        // moves the right side down a line.
        same("some_long_variable_name : first_term+second_term+third_term$\n",
             "some_long_variable_name :\n"
             "  first_term+second_term+third_term$\n",
             40);
    }

    // --- Things the reader knows and a formatter must respect ---------
    {
        // A loop clause keeps the spelling it was written with: `for i :
        // 1` and `for i from 1` are the same loop, and rewriting one
        // into the other would change the tokens.
        unchanged("for i : 1 thru 3 do print(i)$\n");
        unchanged("for i from 1 thru 3 do print(i)$\n");
        // A `:lisp` line is host-Lisp source and is emitted verbatim.
        unchanged(":lisp (defun foo (x) (* x x))\n");
        // A `&&` statement tag survives.
        same("mytag&&f(x):=x$\n", "mytag && f(x) := x$\n", 80);
        // An operator the file declares for itself is read and printed
        // as one operator, not as two.
        same("infix(\"@@\")$\na@@b$\n", "infix(\"@@\")$\na @@ b$\n", 80);
        // ... and a declared operator that could weld itself onto the
        // next name gets the space that keeps it apart. `infix("/_")`
        // means `a/_b` would come back as `a /_ b`, so the division has
        // to be written with a space.
        same("infix(\"/_\", 150, 150)$\nx : tend/_u$\n", "infix(\"/_\", 150, 150)$\nx : tend /_ u$\n", 80);
        same("infix(\"/_\", 150, 150)$\nx : a/b$\n", "infix(\"/_\", 150, 150)$\nx : a/b$\n", 80);
    }

    // --- Refusals -----------------------------------------------------
    {
        // A file that cannot be read comes back byte-identical.
        const StrView broken = SV_LIT("f(x :=  $\n");
        MxFormatResult result = {0};
        mx_format(broken, NULL, &result);
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), broken));
        CHECK(result.error.len);
        CHECK(result.error_line > 0);

        // A missing terminator leaves the source unchanged.
        const StrView unterminated = SV_LIT("x : 1\n");
        mx_format(unterminated, NULL, &result);
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), unterminated));

        // The reader reports nesting beyond its limit.
        Str deep = {0};
        str_append(&deep, SV_LIT("x : "));
        for (int i = 0; i < 5000; ++i) str_push(&deep, '(');
        str_push(&deep, '1');
        for (int i = 0; i < 5000; ++i) str_push(&deep, ')');
        str_append(&deep, SV_LIT("$\n"));
        mx_format(str_view(&deep), NULL, &result);
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), str_view(&deep)));
        str_free(&deep);
        mx_format_result_free(&result);
    }

    // --- Empty and whitespace-only input ------------------------------
    {
        MxFormatResult result = {0};
        mx_format(SV_LIT(""), NULL, &result);
        CHECK(result.ok);
        CHECK(sv_eq(str_view(&result.text), SV_LIT("\n")));
        mx_format(SV_LIT("\n\n\n"), NULL, &result);
        CHECK(result.ok);
        CHECK(sv_eq(str_view(&result.text), SV_LIT("\n")));
        mx_format_result_free(&result);
        // A file of nothing but a comment keeps it.
        unchanged("/* nothing else here */\n");
    }

    printf("maxima_format tests passed\n");
    return 0;
}
