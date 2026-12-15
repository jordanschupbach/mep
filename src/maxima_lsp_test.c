/* Windowless regression tests for the Maxima reader and language server. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "maxima_lsp_diagnostics.h"
#include "maxima_lsp_folds.h"
#include "maxima_lsp_navigation.h"
#include "maxima_lsp_presentation.h"
#include "maxima_lsp_signature.h"
#include "maxima_lsp_vocab.h"

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(condition) Check((condition), #condition, __LINE__)

typedef struct Lines {
    const StrView *items;
    size_t len;
} Lines;

#define LINES(...) ((Lines){(const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView)})

static MxDocument Parse(Lines lines) {
    MxDocument result = {0};
    mx_parse_document(lines.items, lines.len, &result);
    return result;
}

static MxLexResult Lex(Lines lines, bool collect) {
    MxLexResult result = {0};
    mx_lex(lines.items, lines.len, NULL, 0, collect, collect, &result);
    return result;
}

static MxLspIndex Lint(Lines lines) {
    MxDocument doc = Parse(lines);
    MxLspIndex result;
    mx_lsp_index_init(&result);
    mx_lsp_diagnose(&doc, (StrView){0}, &result);
    mx_document_free(&doc);
    return result;
}

static size_t CountCode(const MxLspIndex *result, const char *code) {
    size_t count = 0;
    for (size_t i = 0; i < result->diagnostics.len; ++i) {
        if (sv_eq_cstr(result->diagnostics.items[i].code, code)) ++count;
    }
    return count;
}

static size_t LintCount(Lines lines, const char *code) {
    MxLspIndex result = Lint(lines);
    const size_t count = code ? CountCode(&result, code) : result.diagnostics.len;
    mx_lsp_index_free(&result);
    return count;
}

static MxLspSeverity CheckSeverity(Lines lines, const char *code) {
    MxLspIndex result = Lint(lines);
    MxLspSeverity severity = 0;
    for (size_t i = 0; i < result.diagnostics.len; ++i) {
        if (sv_eq_cstr(result.diagnostics.items[i].code, code)) {
            severity = result.diagnostics.items[i].severity;
            break;
        }
    }
    mx_lsp_index_free(&result);
    return severity;
}

static StrView V(const Str *text) { return str_view(text); }

static void Render(Str *out, const MxDocument *doc, int node) {
    if (node < 0 || (size_t)node >= doc->nodes.len) {
        str_append_cstr(out, "<error>");
        return;
    }
    const MxAstNode *ast = &doc->nodes.items[node];
    switch (ast->kind) {
        case MX_READER_NUM:
        case MX_READER_IDENT:
        case MX_READER_LISP:
            str_append(out, ast->text);
            break;
        case MX_READER_STR:
            str_push(out, '"');
            str_append(out, ast->text);
            str_push(out, '"');
            break;
        case MX_READER_BINARY:
            str_push(out, '(');
            Render(out, doc, ast->kids.items[0]);
            str_push(out, ' ');
            str_append(out, ast->text);
            str_push(out, ' ');
            Render(out, doc, ast->kids.items[1]);
            str_push(out, ')');
            break;
        case MX_READER_UNARY:
            str_push(out, '(');
            str_append(out, ast->text);
            Render(out, doc, ast->kids.items[0]);
            str_push(out, ')');
            break;
        case MX_READER_POSTFIX:
            str_push(out, '(');
            Render(out, doc, ast->kids.items[0]);
            str_append(out, ast->text);
            str_push(out, ')');
            break;
        case MX_READER_QUOTE:
            str_append(out, ast->text);
            Render(out, doc, ast->kids.items[0]);
            break;
        case MX_READER_CALL:
        case MX_READER_INDEX:
            Render(out, doc, ast->kids.items[0]);
            str_push(out, ast->kind == MX_READER_CALL ? '(' : '[');
            for (size_t i = 0; i < ast->args.len; ++i) {
                if (i != 0) str_append_cstr(out, ", ");
                Render(out, doc, ast->args.items[i].value);
            }
            str_push(out, ast->kind == MX_READER_CALL ? ')' : ']');
            break;
        case MX_READER_LIST:
        case MX_READER_SET:
        case MX_READER_PAREN:
            str_push(out, ast->kind == MX_READER_LIST ? '[' : ast->kind == MX_READER_SET ? '{' : '(');
            for (size_t i = 0; i < ast->kids.len; ++i) {
                if (i != 0) str_append_cstr(out, ", ");
                Render(out, doc, ast->kids.items[i]);
            }
            str_push(out, ast->kind == MX_READER_LIST ? ']' : ast->kind == MX_READER_SET ? '}' : ')');
            break;
        case MX_READER_IF:
        case MX_READER_DO:
            str_append_cstr(out, ast->kind == MX_READER_IF ? "if" : "do");
            for (size_t i = 0; i < ast->args.len; ++i) {
                str_push(out, ' ');
                str_append(out, ast->args.items[i].name);
                str_push(out, ' ');
                Render(out, doc, ast->args.items[i].value);
            }
            break;
        case MX_READER_LABEL:
            str_append_cstr(out, "&&");
            str_append(out, ast->text);
            str_push(out, ' ');
            Render(out, doc, ast->kids.items[1]);
            break;
        case MX_READER_LISP_ESC: str_append_cstr(out, ":lisp"); break;
        case MX_READER_ERROR: str_append_cstr(out, "<error>"); break;
    }
}

static bool RenderIs(const MxDocument *doc, int node, const char *expected) {
    Str rendered = STR_INIT;
    Render(&rendered, doc, node);
    const bool same = sv_eq_cstr(V(&rendered), expected);
    str_free(&rendered);
    return same;
}

static bool ShapeIs(const char *source, const char *expected) {
    const StrView line = sv_from_cstr(source);
    MxDocument doc = Parse((Lines){&line, 1});
    const bool same = doc.statements.len ? RenderIs(&doc, doc.statements.items[0].node, expected)
                                         : strcmp(expected, "<none>") == 0;
    mx_document_free(&doc);
    return same;
}

static size_t SignatureCount(StrView rest) {
    size_t count = 0;
    StrView form;
    while (maxima_lsp_next_signature(&rest, &form)) ++count;
    return count;
}

static size_t ParameterCount(StrView signature) {
    StrView rest = maxima_lsp_signature_body(signature), param;
    size_t count = 0;
    while (maxima_lsp_next_parameter(&rest, &param)) ++count;
    return count;
}

int main(void) {
    // --- The reader: tokens ------------------------------------------
    {
        MxLexResult input = Lex(LINES(SV_LIT("f(x) := x^2$"), SV_LIT("/* a /* nested */ comment */ g : 1;")), true);

        CHECK(input.errors.len == 0);
        // A nested comment is one comment: Maxima counts depth, and a
        // reader that stopped at the first `*/` would read the rest of
        // the line as code.
        CHECK(input.comments.len == 1);
        CHECK(input.tokens.items[0].kind == MX_LEX_IDENT && sv_eq_cstr(input.tokens.items[0].text, "f"));
        // `$` and `;` are terminators, not operators.
        bool saw_dollar = false;
        for (size_t i = 0; i < input.tokens.len; ++i) {
            if (input.tokens.items[i].kind == MX_LEX_DOLLAR) saw_dollar = true;
        }
        CHECK(saw_dollar);
        mx_lex_free(&input);
    }
    {
        // Numbers, in every shape Maxima's own scanner accepts.
        const char *const literals[] = {"1", "1.5", ".5", "1.", "1e3", "1.5e-3", "1.5b0", "2d0", "3s1", "4l2", "5f3"};
        for (size_t i = 0; i < sizeof(literals) / sizeof(literals[0]); ++i) {
            const char *literal = literals[i];
            Str text = str_printf("%s$", literal);
            MxLexResult input = Lex(LINES(V(&text)), false);
            CHECK(input.tokens.items[0].kind == MX_LEX_NUM);
            CHECK(sv_eq_cstr(input.tokens.items[0].text, literal));
            mx_lex_free(&input);
            str_free(&text);
        }
        // `2.3.4` is two numbers touching, which is exactly why Maxima
        // rejects it: the dot before a digit starts a number.
        MxLexResult input = Lex(LINES(SV_LIT("2.3.4$")), false);

        CHECK(input.tokens.len >= 2);
        CHECK(input.tokens.items[0].kind == MX_LEX_NUM && sv_eq_cstr(input.tokens.items[0].text, "2.3"));
        CHECK(input.tokens.items[1].kind == MX_LEX_NUM && sv_eq_cstr(input.tokens.items[1].text, ".4"));
        mx_lex_free(&input);
    }
    {
        // A backslash at end of line is deleted before anything else sees
        // it -- inside a name, inside a number, or between tokens.
        MxDocument joined = Parse(LINES(SV_LIT("ab\\"), SV_LIT("cd : 1$")));
        CHECK(joined.errors.len == 0);
        CHECK(RenderIs(&joined, joined.statements.items[0].node, "(abcd : 1)"));
        MxDocument split_number = Parse(LINES(SV_LIT("x : 123\\"), SV_LIT("456$")));
        CHECK(split_number.errors.len == 0);
        CHECK(RenderIs(&split_number, split_number.statements.items[0].node, "(x : 123456)"));
        mx_document_free(&split_number);
        mx_document_free(&joined);
    }
    {
        // A form feed is whitespace: Maxima's own packages put page
        // breaks between sections.
        MxDocument parse = Parse(LINES(SV_LIT("x : 1$"), SV_LIT("\f"), SV_LIT("y : 2$")));
        CHECK(parse.errors.len == 0);
        CHECK(parse.statements.len == 2);
        mx_document_free(&parse);
    }
    {
        // An escaped character is part of the name, which is how a
        // Maxima symbol can contain a space.
        MxLexResult input = Lex(LINES(SV_LIT("a\\ b : 1$")), false);

        CHECK(input.tokens.items[0].kind == MX_LEX_IDENT);
        CHECK(sv_eq_cstr(input.tokens.items[0].text, "a b"));
        mx_lex_free(&input);
    }

    // --- The reader: precedence --------------------------------------
    {
        // Maxima's own binding powers, asserted through the parse.
        CHECK(ShapeIs("a + b * c$", "(a + (b * c))"));
        CHECK(ShapeIs("a * b + c$", "((a * b) + c)"));
        // `^` is right-associative and binds tighter than unary minus,
        // so `-x^2` is the negation of a square.
        CHECK(ShapeIs("a^b^c$", "(a ^ (b ^ c))"));
        CHECK(ShapeIs("-x^2$", "(-(x ^ 2))"));
        // ... but looser than nothing else: `-a*b` negates `a`.
        CHECK(ShapeIs("-a*b$", "((-a) * b)"));
        CHECK(ShapeIs("1 - 2 - 3$", "((1 - 2) - 3)"));
        CHECK(ShapeIs("2/3/4$", "((2 / 3) / 4)"));
        // Assignment groups to the right and swallows everything to its
        // right up to the terminator.
        CHECK(ShapeIs("a : b : c$", "(a : (b : c))"));
        CHECK(ShapeIs("a : b + c$", "(a : (b + c))"));
        // A comparison is looser than arithmetic, `and` looser than a
        // comparison, `or` loosest of the three.
        CHECK(ShapeIs("a + b < c and d$", "(((a + b) < c) and d)"));
        CHECK(ShapeIs("a and b or c$", "((a and b) or c)"));
        CHECK(ShapeIs("not a and b$", "((nota) and b)"));
        // Postfix factorial binds tighter than arithmetic.
        CHECK(ShapeIs("2*n!$", "(2 * (n!))"));
        // The non-commutative product sits between `*` and `^`.
        CHECK(ShapeIs("a . b + c$", "((a . b) + c)"));
        CHECK(ShapeIs("a . b^2$", "(a . (b ^ 2))"));
    }
    {
        // A comma at statement level is Maxima's `ev` shorthand; inside
        // an argument list it separates arguments.
        CHECK(ShapeIs("integrate(x, x), x = 2$", "(integrate(x, x) , (x = 2))"));
        CHECK(ShapeIs("f(a, b)$", "f(a, b)"));
        // Subscripts and calls chain left to right.
        CHECK(ShapeIs("m[1][2]$", "m[1][2]"));
        CHECK(ShapeIs("f(x)[1]$", "f(x)[1]"));
    }
    {
        // Quoting: `'x` is a symbol and `''x` is an extra evaluation.
        CHECK(ShapeIs("'x$", "'x"));
        CHECK(ShapeIs("''x$", "''x"));
        CHECK(ShapeIs("?gensym$", "?gensym"));
    }

    // --- The reader: statements and loops ----------------------------
    {
        MxDocument parse = Parse(LINES(SV_LIT("if a then b elseif c then d else e$")));
        CHECK(parse.errors.len == 0);
        CHECK(RenderIs(&parse, parse.statements.items[0].node, "if cond a then b cond c then d else e"));
        mx_document_free(&parse);
    }
    {
        // Every loop is one construct with a bag of clauses. `for i : 1`
        // is `for i from 1` -- inside a loop header, `:` is not an
        // assignment.
        CHECK(ShapeIs("for i : 1 thru 10 step 2 do f(i)$", "do for i from 1 thru 10 step 2 do f(i)"));
        CHECK(ShapeIs("for x in L do f(x)$", "do for x in L do f(x)"));
        CHECK(ShapeIs("while a < b do c$", "do while (a < b) do c"));
        CHECK(ShapeIs("do f()$", "do do f()"));
    }
    {
        // `name && expr` tags a statement, and the tag is not a use of
        // anything.
        MxDocument parse = Parse(LINES(SV_LIT("myrule&& f(x) := x$")));
        CHECK(parse.errors.len == 0);
        CHECK(parse.statements.len == 1);
        CHECK(parse.nodes.items[parse.statements.items[0].node].kind == MX_READER_LABEL);
        mx_document_free(&parse);
    }
    {
        // `:lisp` drops into the host Lisp for the rest of the line and
        // is not read as Maxima.
        MxDocument parse = Parse(LINES(SV_LIT(":lisp (defun foo (x) (* x x))"), SV_LIT("y : 1$")));
        CHECK(parse.errors.len == 0);
        CHECK(parse.statements.len == 2);
        CHECK(parse.nodes.items[parse.statements.items[0].node].kind == MX_READER_LISP_ESC);
        mx_document_free(&parse);
    }
    {
        // `in` is an ordinary name outside a loop header -- it is the one
        // loop word Maxima gives no prefix meaning, and its
        // physical-units package really does write `in : 0.0254 *
        // meter`. `from` is not: Maxima rejects `from : 2` too, because
        // `from` does start a loop.
        MxDocument parse = Parse(LINES(SV_LIT("in : 1$"), SV_LIT("print(in + 1)$")));
        CHECK(parse.errors.len == 0);
        CHECK(RenderIs(&parse, parse.statements.items[0].node, "(in : 1)"));
        MxDocument invalid = Parse(LINES(SV_LIT("from : 2$")));
        CHECK(invalid.errors.len != 0);
        mx_document_free(&invalid);
        mx_document_free(&parse);
    }

    // --- The reader: errors and recovery -----------------------------
    {
        // Every statement needs a terminator; the file ending without
        // one is the mistake Maxima's own error message is worst at
        // explaining.
        CHECK(LintCount(LINES(SV_LIT("x : 1")), "missing-terminator") != 0);
        CHECK(LintCount(LINES(SV_LIT("x : 1$")), "missing-terminator") == 0);
        // Two statements run together produce one report, not a cascade.
        MxLspIndex run_on = Lint(LINES(SV_LIT("a : 1"), SV_LIT("b : 2$")));
        CHECK(CountCode(&run_on, "syntax-error") != 0);
        CHECK(CountCode(&run_on, "syntax-error") == 1);
        // A bad statement does not lose the rest of the file.
        MxDocument recovered = Parse(LINES(SV_LIT("a : ($"), SV_LIT("b : 2$"), SV_LIT("c : 3$")));
        CHECK(recovered.errors.len != 0);
        CHECK(recovered.statements.len >= 2);
        mx_document_free(&recovered);
        mx_lsp_index_free(&run_on);
    }
    {
        // Juxtaposition: `8(3*x)` and `1[t]` are what a dropped operator
        // looks like, and Maxima refuses both outright. Found by
        // mutation testing -- deleting the `+` from an expression
        // produced exactly this and nothing here noticed.
        CHECK(LintCount(LINES(SV_LIT("e : (5*y^2)/8(3*x*y)/4$")), "syntax-error") != 0);
        CHECK(LintCount(LINES(SV_LIT("e : f(1[t, 0, 1])$")), "syntax-error") != 0);
        CHECK(LintCount(LINES(SV_LIT("e : 8*(3*x)$")), "syntax-error") == 0);
    }
    {
        // `(f)(x) := ...` is `f(x) := ...`: Maxima's reader collapses a
        // one-expression parenthesis away, so this is a definition and
        // not a shape to complain about.
        CHECK(LintCount(LINES(SV_LIT("(square)(x) := x^2$")), "bad-definition-lhs") == 0);
        CHECK(LintCount(LINES(SV_LIT("(t) := sin(t)$")), "bad-definition-lhs") == 0);
    }
    {
        CHECK(LintCount(LINES(SV_LIT("f(x := x^2$")), "unclosed-paren") != 0);
        CHECK(LintCount(LINES(SV_LIT("L : [1, 2$")), "unclosed-bracket") != 0);
        CHECK(LintCount(LINES(SV_LIT("s : \"unterminated$")), "unterminated-string") != 0);
        CHECK(LintCount(LINES(SV_LIT("/* never closed"), SV_LIT("x : 1$")), "unterminated-comment") != 0);
        CHECK(LintCount(LINES(SV_LIT("if a b$")), "missing-then") != 0);
        CHECK(LintCount(LINES(SV_LIT("for i : 1 thru 3 f(i)$")), "missing-do") != 0);
        CHECK(LintCount(LINES(SV_LIT(";")), "empty-statement") != 0);
    }
    {
        // An operator nothing declares is read as an operator anyway and
        // reported once, not once per use: the spelling is nearly always
        // one a package the file loads brings in.
        MxLspIndex diags = Lint(LINES(SV_LIT("a ~ b$"), SV_LIT("c ~ d$"), SV_LIT("e ~ f$")));
        CHECK(CountCode(&diags, "undeclared-operator") == 1);
        CHECK(diags.diagnostics.items[0].severity == MX_LSP_INFORMATION);
        CHECK(CountCode(&diags, "syntax-error") == 0);
        mx_lsp_index_free(&diags);
    }
    {
        // A file that declares its own operator is read with it, and says
        // nothing.
        const Lines lines = LINES(SV_LIT("infix(\"~~\")$"), SV_LIT("a ~~ b$"));
        CHECK(LintCount(lines, NULL) == 0);
        MxDocument parse = Parse(lines);
        CHECK(parse.operators.len == 1);
        CHECK(sv_eq_cstr(parse.operators.items[0].text, "~~"));
        CHECK(RenderIs(&parse, parse.statements.items[1].node, "(a ~~ b)"));
        // A declared prefix operator takes an operand; an undeclared
        // word never does, because that is what a missing `;` looks
        // like.
        MxDocument prefixed = Parse(LINES(SV_LIT("prefix(\"grad\")$"), SV_LIT("grad f$")));
        CHECK(prefixed.errors.len == 0);
        CHECK(RenderIs(&prefixed, prefixed.statements.items[1].node, "(gradf)"));
        CHECK(LintCount(LINES(SV_LIT("print(1)$"), SV_LIT("foo bar$")), "syntax-error") != 0);
        mx_document_free(&prefixed);
        mx_document_free(&parse);
    }
    {
        // `load("vect.mac")` is a declaration of `~` written somewhere
        // else, and the reader follows it.
        const Lines lines = LINES(SV_LIT("load(\"vect.mac\")$"), SV_LIT("a ~ b$"));
        MxDocument parse = Parse(lines);
        CHECK(parse.errors.len == 0);
        CHECK(RenderIs(&parse, parse.statements.items[1].node, "(a ~ b)"));
        CHECK(LintCount(lines, "undeclared-operator") == 0);
        mx_document_free(&parse);
    }

    // --- Diagnostics: scope ------------------------------------------
    {
        // A block local nobody reads is worth saying; one that was given
        // a value is not, because Maxima binds globals dynamically and
        // `block([ratprint : false], ...)` is how a caller passes a
        // setting to a callee.
        CHECK(LintCount(LINES(SV_LIT("f() := block([unused], 1)$")), "unused-local") != 0);
        CHECK(LintCount(LINES(SV_LIT("f() := block([used], used : 1, used)$")), "unused-local") == 0);
        CHECK(LintCount(LINES(SV_LIT("f() := block([ratprint : false], g())$")), "unused-local") == 0);
        // Declaring a loop variable local and then looping over it is the
        // idiom, not a leftover.
        CHECK(LintCount(LINES(SV_LIT("f(n) := block([i], for i : 1 thru n do print(i))$")), "unused-local") == 0);
        // So is declaring a name local and then defining a function of
        // that name.
        CHECK(LintCount(LINES(SV_LIT("block(local(g), g(x) := x^2, g(2))$")), "unused-local") == 0);
        // A parameter is part of an interface, so an unused one is never
        // reported.
        CHECK(LintCount(LINES(SV_LIT("f(x, t) := x^2$")), "unused-parameter") == 0);
        // Destructuring assignment writes each name in the list.
        CHECK(LintCount(LINES(SV_LIT("f(p) := block([a, b], [a, b] : p, a + b)$")), "unused-local") == 0);
    }
    {
        // A name bound by makelist/sum/product over its own expression.
        CHECK(LintCount(LINES(SV_LIT("L : makelist(i^2, i, 1, 10)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("s : sum(k, k, 1, n)$")), NULL) == 0);
        // `buildq` binds its list over the template *and* reads the
        // names out here.
        CHECK(LintCount(LINES(SV_LIT("f(x) := block([y : x], buildq([y], y + 1))$")), "unused-local") == 0);
    }
    {
        // Duplicates in a parameter list or a local list.
        CHECK(LintCount(LINES(SV_LIT("f(x, x) := x$")), "duplicate-parameter") != 0);
        CHECK(LintCount(LINES(SV_LIT("f() := block([a, a], a : 1, a)$")), "duplicate-local") != 0);
    }

    // --- Diagnostics: the traps the language sets --------------------
    {
        // Assigning to a constant fails at run time, and it is the one
        // assignment Maxima refuses.
        CHECK(LintCount(LINES(SV_LIT("%pi : 3$")), "assign-to-protected") != 0);
        CHECK(CheckSeverity(LINES(SV_LIT("%pi : 3$")), "assign-to-protected") == MX_LSP_ERROR);
        CHECK(LintCount(LINES(SV_LIT("pi : 3$")), "assign-to-protected") == 0);
    }
    {
        // `=` in a statement position builds an equation and throws it
        // away; `:` is the assignment. Only where the value is actually
        // discarded -- the last expression of a block is its value.
        CHECK(LintCount(LINES(SV_LIT("f() := block([], x = 1, 2)$")), "equation-as-statement") != 0);
        CHECK(LintCount(LINES(SV_LIT("f() := block([], 2, x = 1)$")), "equation-as-statement") == 0);
        CHECK(LintCount(LINES(SV_LIT("solve(x^2 = 1, x)$")), "equation-as-statement") == 0);
    }
    {
        // Maxima's own loop-clause collision table.
        CHECK(LintCount(LINES(SV_LIT("for x in L step 2 do f(x)$")), "loop-clause-conflict") != 0);
        CHECK(LintCount(LINES(SV_LIT("for i : 1 thru 3 step 2 next i+1 do f(i)$")), "loop-clause-conflict") != 0);
        CHECK(LintCount(LINES(SV_LIT("for i : 1 thru 3 step 2 do f(i)$")), "loop-clause-conflict") == 0);
        CHECK(LintCount(LINES(SV_LIT("for i : 1 while i < 3 unless done do f(i)$")), "loop-clause-conflict") == 0);
    }
    {
        // A definition whose left side is not a name, a call or a
        // subscript is one Maxima refuses outright.
        CHECK(LintCount(LINES(SV_LIT("1 + 2 := 3$")), "bad-definition-lhs") != 0);
        CHECK(LintCount(LINES(SV_LIT("f(x) := x$")), "bad-definition-lhs") == 0);
        CHECK(LintCount(LINES(SV_LIT("f[i] := i^2$")), "bad-definition-lhs") == 0);
        CHECK(LintCount(LINES(SV_LIT("f(x) ::= buildq([x], x^2)$")), "bad-definition-lhs") == 0);
    }
    {
        // Calling a function this file defines with the wrong number of
        // arguments.
        CHECK(LintCount(LINES(SV_LIT("f(x) := x^2$"), SV_LIT("f(1, 2)$")), "wrong-argument-count") != 0);
        CHECK(LintCount(LINES(SV_LIT("f(x) := x^2$"), SV_LIT("f(1)$")), "wrong-argument-count") == 0);
        // A default makes an argument optional; a `[rest]` parameter
        // makes every count acceptable.
        CHECK(LintCount(LINES(SV_LIT("f(x, y : 1) := x + y$"), SV_LIT("f(1)$")), "wrong-argument-count") == 0);
        CHECK(LintCount(LINES(SV_LIT("f([args]) := args$"), SV_LIT("f(1, 2, 3)$")), "wrong-argument-count") == 0);
        // A call inside something that does not evaluate its arguments is
        // syntax, not a call.
        CHECK(LintCount(LINES(SV_LIT("f(a, b, c) := a$"), SV_LIT("gentran(while f(x) > 0 do x : x + 1)$")), "wrong-argument-count") == 0);
        // A file that takes definitions away again cannot be checked
        // against the definition that is still visible here.
        CHECK(LintCount(LINES(SV_LIT("f(x) := x^2$"), SV_LIT("kill(f)$"), SV_LIT("f(1, 2)$")), "wrong-argument-count") == 0);
        // Nothing is ever checked against the manual's own argument
        // lists: they are a sample, and `return()` is the proof.
        CHECK(LintCount(LINES(SV_LIT("f() := block([], return(), 1)$")), "wrong-argument-count") == 0);
        CHECK(LintCount(LINES(SV_LIT("x : subst(a = b, e)$")), "wrong-argument-count") == 0);
    }
    {
        // Code after a `return` in the same block never runs.
        CHECK(LintCount(LINES(SV_LIT("f() := block([], return(1), 2)$")), "unreachable-after-return") != 0);
        CHECK(LintCount(LINES(SV_LIT("f() := block([], if a then return(1), 2)$")), "unreachable-after-return") == 0);
    }
    {
        // An unknown *name* is not an error in a computer-algebra
        // system: `f(x)` with no `f` is a noun expression, and the
        // mathematics is full of them.
        CHECK(LintCount(LINES(SV_LIT("e : myfunc(x) + otherfunc(y)$")), "unknown-function") == 0);
        // A name used once, one edit from a core name, in a file that
        // loads nothing, is the one case worth mentioning.
        CHECK(LintCount(LINES(SV_LIT("y : intergrate(x^2, x)$")), "unknown-function") != 0 ||
              LintCount(LINES(SV_LIT("y : integrat(x^2, x)$")), "unknown-function") != 0);
        // ... and a file that loads a package is not that case.
        CHECK(LintCount(LINES(SV_LIT("load(mypackage)$"), SV_LIT("y : integrat(x^2, x)$")), "unknown-function") == 0);
    }
    {
        // Quiet on ordinary, correct Maxima.
        CHECK(LintCount(LINES(SV_LIT("/* the golden ratio */"), SV_LIT("phi : (1 + sqrt(5)) / 2$"), SV_LIT("float(phi)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("f(x) := x^2 + 1$"), SV_LIT("integrate(f(x), x, 0, 1)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("m : matrix([1, 2], [3, 4])$"), SV_LIT("m . m$"), SV_LIT("determinant(m)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("declare(n, integer)$"), SV_LIT("assume(n > 0)$"), SV_LIT("is(n > 0)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("L : [1, 2, 3]$"), SV_LIT("map(lambda([u], u^2), L)$")), NULL) == 0);
        CHECK(LintCount(LINES(SV_LIT("plot2d(sin(x), [x, 0, 2*%pi])$")), NULL) == 0);
    }

    // --- Hover --------------------------------------------------------
    {
        const Lines lines = LINES(SV_LIT("y : integrate(x^2, x)$"));
        MxLspHover hover = mx_lsp_hover(lines.items, lines.len, 0, 6);
        CHECK(hover.found);
        CHECK(sv_find(V(&hover.text), SV_LIT("integrate"), 0) != SV_NPOS);
        CHECK(hover.range.col == 4 && hover.range.end_col == 13);
        str_free(&hover.text);
    }
    {
        const Lines lines = LINES(SV_LIT("foo(x, y) := x + y$"), SV_LIT("foo(1, 2)$"));
        MxLspHover hover = mx_lsp_hover(lines.items, lines.len, 1, 1);
        CHECK(hover.found);
        CHECK(sv_find(V(&hover.text), SV_LIT("foo(x, y)"), 0) != SV_NPOS);
        str_free(&hover.text);
    }
    {
        const Lines lines = LINES(SV_LIT("e : alpha + beta$"));
        MxLspHover hover = mx_lsp_hover(lines.items, lines.len, 0, 5);
        CHECK(hover.found);
        CHECK(sv_find(V(&hover.text), SV_LIT("symbol"), 0) != SV_NPOS);
        str_free(&hover.text);
    }
    {
        const Lines lines = LINES(SV_LIT("x : 1$"), SV_LIT("x = 1$"), SV_LIT("c : %pi$"));
        MxLspHover assignment = mx_lsp_hover(lines.items, lines.len, 0, 2);
        CHECK(assignment.found && sv_find(V(&assignment.text), SV_LIT("Assignment"), 0) != SV_NPOS);
        str_free(&assignment.text);
        MxLspHover equation = mx_lsp_hover(lines.items, lines.len, 1, 2);
        CHECK(equation.found && sv_find(V(&equation.text), SV_LIT("equation"), 0) != SV_NPOS);
        str_free(&equation.text);
        MxLspHover constant = mx_lsp_hover(lines.items, lines.len, 2, 5);
        CHECK(constant.found && sv_find(V(&constant.text), SV_LIT("circle"), 0) != SV_NPOS);
        str_free(&constant.text);
    }

    // --- Completion ---------------------------------------------------
    {
        const Lines lines = LINES(SV_LIT("myvariable : 1$"), SV_LIT("myv"));
        MxLspCompletions result = mx_lsp_completions(lines.items, lines.len, 1, 3);
        CHECK(result.items.len != 0);
        CHECK(sv_eq_cstr(result.items.items[0].label, "myvariable"));
        CHECK(result.replace_start == 0 && result.replace_end == 3);
        mx_lsp_completions_free(&result);
    }
    {
        const Lines lines = LINES(SV_LIT("f(x) := block([integrate_this], integ)$"));
        MxLspCompletions result = mx_lsp_completions(lines.items, lines.len, 0, 36);
        CHECK(result.items.len != 0);
        CHECK(sv_eq_cstr(result.items.items[0].label, "integrate_this"));
        bool has_builtin = false;
        for (size_t i = 0; i < result.items.len; ++i) {
            if (sv_eq_cstr(result.items.items[i].label, "integrate")) has_builtin = true;
        }
        CHECK(has_builtin);
        mx_lsp_completions_free(&result);
    }
    {
        const Lines lines = LINES(SV_LIT("tri"));
        MxLspCompletions result = mx_lsp_completions(lines.items, lines.len, 0, 3);
        for (size_t i = 0; i < result.items.len; ++i)
            CHECK(sv_find_char(result.items.items[i].label, '\n', 0) == SV_NPOS);
        mx_lsp_completions_free(&result);
    }

    // --- Symbols, folds, definition, references -----------------------
    {
        const Lines lines = LINES(SV_LIT("/* ---------- Helpers ---------- */"), SV_LIT("square(x) := x^2$"),
                                  SV_LIT("cube[i] := i^3$"), SV_LIT("limit_value : 10$"));
        MxLspSymbols result = mx_lsp_symbols(lines.items, lines.len);
        CHECK(result.items.len == 4);
        const MxLspSymbol *syms = result.items.items;
        CHECK(syms[0].kind == MX_SYMBOL_NAMESPACE);
        CHECK(sv_eq_cstr(syms[0].name, "Helpers"));
        CHECK(sv_eq_cstr(syms[1].name, "square") && syms[1].kind == MX_SYMBOL_FUNCTION);
        CHECK(sv_eq_cstr(syms[2].name, "cube") && syms[2].kind == MX_SYMBOL_ARRAY);
        CHECK(sv_eq_cstr(syms[3].name, "limit_value") && syms[3].kind == MX_SYMBOL_VARIABLE);
        CHECK(syms[1].parent == 0 && syms[3].parent == 0);
        mx_lsp_symbols_free(&result);
    }
    {
        MxDocument doc = Parse(LINES(SV_LIT("f(n) := block([acc : 0],"), SV_LIT("  for i : 1 thru n do"),
                                     SV_LIT("    acc : acc + i,"), SV_LIT("  acc)$")));
        MxLspFolds folds = mx_lsp_folds(&doc);
        CHECK(folds.len != 0);
        CHECK(folds.items[0].start_line == 0 && folds.items[0].end_line == 3);
        mx_lsp_folds_free(&folds);
        mx_document_free(&doc);
    }
    {
        const Lines lines = LINES(SV_LIT("helper(x) := x + 1$"), SV_LIT("y : helper(2)$"));
        MxLspLocation loc = mx_lsp_definition(lines.items, lines.len, 1, 5, (StrView){0});
        CHECK(loc.found);
        CHECK(loc.path.len == 0);
        CHECK(loc.range.line == 0 && loc.range.col == 0);
        str_free(&loc.path);
    }
    {
        const Lines lines = LINES(SV_LIT("count : 0$"), SV_LIT("count : count + 1$"), SV_LIT("print(count)$"));
        MxLspReferences refs = mx_lsp_references(lines.items, lines.len, 2, 7);
        CHECK(refs.len == 4);
        CHECK(refs.items[0].is_definition);
        bool saw_write = false, saw_read = false;
        for (size_t i = 0; i < refs.len; ++i) {
            const MxLspReference *ref = &refs.items[i];
            if (ref->range.line != 1) continue;
            if (ref->is_write) saw_write = true;
            else saw_read = true;
        }
        CHECK(saw_write && saw_read);
        mx_lsp_references_free(&refs);
    }
    {
        const Lines lines = LINES(SV_LIT("e : integrate(x^2, x)$"), SV_LIT("diff(e, x)$"));
        MxLspReferences refs = mx_lsp_references(lines.items, lines.len, 0, 14);
        CHECK(refs.len >= 3);
        mx_lsp_references_free(&refs);
    }

    // --- Signature help -----------------------------------------------
    {
        const Lines lines = LINES(SV_LIT("y : integrate(x^2, "));
        MxLspSignature sig = mx_lsp_signature_help(lines.items, lines.len, 0, 19);
        CHECK(sig.found);
        CHECK(sv_starts_with(V(&sig.label), SV_LIT("integrate(")));
        CHECK(sig.active_param == 1);
        CHECK(sig.alternatives.len != 0);
        mx_lsp_signature_free(&sig);
    }
    {
        const Lines lines = LINES(SV_LIT("mine(a, b) := a + b$"), SV_LIT("mine(1, "));
        MxLspSignature sig = mx_lsp_signature_help(lines.items, lines.len, 1, 8);
        CHECK(sig.found);
        CHECK(sv_eq_cstr(V(&sig.label), "mine(a, b)"));
        CHECK(sig.params.len == 2);
        CHECK(sig.active_param == 1);
        mx_lsp_signature_free(&sig);
    }
    {
        const Lines lines = LINES(SV_LIT("x : 1$"));
        MxLspSignature sig = mx_lsp_signature_help(lines.items, lines.len, 0, 5);
        CHECK(!sig.found);
        mx_lsp_signature_free(&sig);
    }

    // --- The generated vocabulary -------------------------------------
    {
        const MaximaBuiltinDecl *core = maxima_lsp_find_builtin("integrate", sizeof("integrate") - 1);
        const MaximaBuiltinDecl *decl = maxima_lsp_find_builtin("draw2d", sizeof("draw2d") - 1);
        CHECK(core != NULL && core->package[0] == '\0');
        CHECK(decl != NULL);
        CHECK(strcmp(decl->package, "draw") == 0);
        const StrView missing = SV_LIT("definitely_not_a_maxima_name");
        CHECK(maxima_lsp_find_builtin(missing.ptr, missing.len) == NULL);
        CHECK(kMaximaBuiltinNameCount == kMaximaBuiltinDeclCount);
        for (size_t i = 0; i < kMaximaBuiltinNameCount; ++i) {
            CHECK(strcmp(kMaximaBuiltinNames[i], kMaximaBuiltinDecls[i].name) == 0);
            if (i != 0) CHECK(strcmp(kMaximaBuiltinNames[i - 1], kMaximaBuiltinNames[i]) < 0);
        }
    }
    {
        CHECK(maxima_lsp_is_protected_name("%pi", 3));
        CHECK(!maxima_lsp_is_protected_name("x", 1));
        CHECK(maxima_lsp_find_vocab(":", 1) != NULL);
        CHECK(maxima_lsp_find_vocab("block", 5) != NULL);
        CHECK(maxima_lsp_find_vocab("not_a_name", sizeof("not_a_name") - 1) == NULL);
        for (size_t i = 0; i < kMaximaLspKeywordsCount; ++i) {
            const MaximaLspVocabEntry *e = &kMaximaLspKeywords[i];
            CHECK(e->name[0] != '\0' && e->doc[0] != '\0');
        }
        for (size_t i = 0; i < kMaximaLspOperatorsCount; ++i) {
            const StrView name = sv_from_cstr(kMaximaLspOperators[i].name);
            CHECK(mx_lex_find_operator(name) != NULL || sv_eq_cstr(name, ",") || sv_eq_cstr(name, "$") ||
                  sv_eq_cstr(name, ";") || sv_eq_cstr(name, "'") || sv_eq_cstr(name, "''") || sv_eq_cstr(name, "&&"));
        }
    }
    {
        CHECK(SignatureCount(SV_LIT("f(a) | f(a, b)")) == 2);
        CHECK(ParameterCount(SV_LIT("integrate(expr, x, a, b)")) == 4);
        CHECK(ParameterCount(SV_LIT("block([v], expr)")) == 2);
        CHECK(ParameterCount(SV_LIT("reset")) == 0);
    }

    printf("maxima-lsp tests passed\n");
    return 0;
}
