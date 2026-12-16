// Windowless test for math_tex.c -- the parse half of mep's LaTeX-math
// engine, behind every `$..$`/`\(..\)`/`$$..$$`/`\[..\]` span an org or HTML
// document is rendered with. The layout half (ui_math.c) needs font metrics
// and is not reachable from here; everything this file checks is a pure
// function of the source text.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "math_tex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// TeX sets a literal `-` as U+2212 MINUS SIGN, not as the ASCII hyphen
// the byte would draw as in a proportional face -- so every expectation
// below that contains a minus writes it through this.
#define kMinus "\xe2\x88\x92"

// Every tree parse() makes and every string flatten() makes lives until
// free_all() at the end of main, as the C++ temporaries lived until the
// end of their full expression -- so a check can chain them freely.
typedef ARRAY(TexMathNode *) NodePtrArray;
typedef ARRAY(char *) CharPtrArray;
static NodePtrArray g_trees = ARRAY_INIT;
static CharPtrArray g_strings = ARRAY_INIT;

static const TexMathNode *parse(const char *src) {
    TexMathNode *n = malloc(sizeof *n);
    if (!n) abort();
    *n = tex_math_parse(sv_from_cstr(src));
    array_push(&g_trees, n);
    return n;
}

static void free_all(void) {
    for (size_t k = 0; k < g_trees.len; k++) {
        tex_math_node_free(g_trees.items[k]);
        free(g_trees.items[k]);
    }
    array_free(&g_trees);
    for (size_t k = 0; k < g_strings.len; k++) free(g_strings.items[k]);
    array_free(&g_strings);
}

// The concatenated literal text of a subtree, in document order -- enough
// to say "this parsed into these glyphs" without walking the tree by hand
// in every check. Whitespace between atoms is gone by this point (the
// parser drops it; the *layout* is what decides how much air goes between
// two atoms, from their classes), so an expectation below never has any.
// A Space node -- an explicit `\,`/`\;` -- shows as `_`.
static void flatten_into(const TexMathNode *n, Str *out) {
    if (n->kind == TEX_MATH_FRAC) {
        str_append_cstr(out, "(");
        flatten_into(&n->children.items[0], out);
        str_append_cstr(out, ")");
        str_append_cstr(out, n->frac_bar ? "/" : "atop");
        str_append_cstr(out, "(");
        flatten_into(&n->children.items[1], out);
        str_append_cstr(out, ")");
        return;
    }
    if (n->kind == TEX_MATH_SQRT) {
        str_append_cstr(out, "sqrt(");
        flatten_into(&n->children.items[0], out);
        str_append_cstr(out, ")");
        return;
    }
    if (n->kind == TEX_MATH_SPACE) {
        str_append_cstr(out, "_");
        return;
    }
    if (n->kind == TEX_MATH_FENCED) {
        str_append(out, str_view(&n->open_delim));
        flatten_into(&n->children.items[0], out);
        str_append(out, str_view(&n->close_delim));
        return;
    }
    if (n->kind == TEX_MATH_ACCENT) {
        str_append_cstr(out, "acc(");
        flatten_into(&n->children.items[0], out);
        str_append_cstr(out, ")");
        return;
    }
    if (n->kind == TEX_MATH_MATRIX) {
        str_append_cstr(out, "[");
        for (size_t k = 0; k < n->cells.len; k++) {
            if (k != 0) str_append_cstr(out, (k % (size_t)n->cols == 0) ? ";" : ",");
            flatten_into(&n->cells.items[k], out);
        }
        str_append_cstr(out, "]");
        return;
    }
    str_append(out, str_view(&n->text));
    for (size_t k = 0; k < n->children.len; k++) flatten_into(&n->children.items[k], out);
    if (n->sup.len != 0) {
        str_append_cstr(out, "^{");
        flatten_into(&n->sup.items[0], out);
        str_append_cstr(out, "}");
    }
    if (n->sub.len != 0) {
        str_append_cstr(out, "_{");
        flatten_into(&n->sub.items[0], out);
        str_append_cstr(out, "}");
    }
}

static const char *flatten(const TexMathNode *n) {
    Str out = STR_INIT;
    flatten_into(n, &out);
    char *s = str_take(&out);
    if (!s) {
        s = malloc(1);
        if (!s) abort();
        s[0] = '\0';
    }
    array_push(&g_strings, s);
    return s;
}

// flatten(parse(src)) == want.
static bool flat_is(const char *src, const char *want) { return strcmp(flatten(parse(src)), want) == 0; }

// The one term of a row that a single-atom expression parses to.
static const TexMathNode *only_term(const TexMathNode *row) {
    check(row->kind == TEX_MATH_ROW, "row->kind == TEX_MATH_ROW", __LINE__);
    check(row->children.len == 1, "row->children.len == 1", __LINE__);
    return &row->children.items[0];
}

static bool sv_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

static float width_of(const char *src) { return parse(src)->children.items[1].space_em; }

// MathRowClasses: the row's terms' classes, unary Bins demoted. `out`
// holds at least 8 entries; every row below is shorter.
static size_t row_classes(const TexMathNode *row, TexMathClass *out) {
    tex_math_row_classes(row->children.items, row->children.len, out);
    return row->children.len;
}

int main(void) {
    // --- Symbols, scripts and the basics -----------------------------
    {
        // A Greek command becomes its own glyph, not its name.
        CHECK(flat_is("\\alpha", "\xce\xb1"));
        CHECK(flat_is("\\infty", "\xe2\x88\x9e"));
        // Scripts attach to the atom before them, braced or not.
        CHECK(flat_is("x^2", "x^{2}"));
        CHECK(flat_is("x_i^{2n}", "x^{2n}_{i}"));
        CHECK(flat_is("e^{-x^2}", "e^{" kMinus "x^{2}}"));
        // \frac and \sqrt, with the "one token or a braced group" rule.
        CHECK(flat_is("\\frac{a+b}{c}", "(a+b)/(c)"));
        CHECK(flat_is("\\frac12", "(1)/(2)"));
        CHECK(flat_is("\\sqrt{x}", "sqrt(x)"));
        // An unknown command shows its name rather than vanishing, so a
        // macro this engine does not know is at least legible.
        CHECK(flat_is("\\wobble", "wobble"));
        // A bare variable slants and a digit does not; TeX's own Greek
        // convention is lowercase italic, uppercase upright.
        CHECK(only_term(parse("x"))->face == TEX_MATH_ITALIC);
        CHECK(only_term(parse("2"))->face == TEX_MATH_UPRIGHT);
        CHECK(only_term(parse("\\alpha"))->face == TEX_MATH_ITALIC);
        CHECK(only_term(parse("\\Gamma"))->face == TEX_MATH_UPRIGHT);
        CHECK(only_term(parse("\\infty"))->face == TEX_MATH_UPRIGHT);
        // Empty input is an empty row, not a crash.
        CHECK(parse("")->children.len == 0);
    }

    // --- \over: plain TeX's infix fraction ---------------------------
    {
        // This is the one Maxima's `tex()` writes every fraction with, so
        // without it an exported Maxima result rendered the word "over" in
        // the middle of the equation.
        const TexMathNode *over = parse("{{x^3}\\over{3}}");
        CHECK(strcmp(flatten(over), "(x^{3})/(3)") == 0);
        // Everything to the left of it is the numerator, however much
        // there is -- it is infix, not a two-argument command.
        CHECK(flat_is("a + b \\over c", "(a+b)/(c)"));
        // And it binds inside its own group only.
        CHECK(flat_is("1 + {a \\over b} + 2", "1+(a)/(b)+2"));
        // A real \frac still parses as one, side by side with it.
        CHECK(flat_is("{1 \\over 2} + \\frac{3}{4}", "(1)/(2)+(3)/(4)"));
    }

    // --- Spacing commands --------------------------------------------
    {
        // Each of these used to render as the stray glyph its name ends in
        // -- a `\;` came out as a semicolon, which Maxima's output is full
        // of. They are space now, and the `_` below is flatten's marker
        // for a Space node.
        CHECK(flat_is("a\\,b", "a_b"));
        CHECK(flat_is("a\\;b", "a_b"));
        CHECK(flat_is("a\\:b", "a_b"));
        CHECK(flat_is("a\\!b", "a_b"));
        CHECK(flat_is("a\\quad b", "a_b"));
        CHECK(flat_is("a\\qquad b", "a_b"));
        // TeX's own widths, in ems, thin < medium < thick < quad.
        CHECK(width_of("a\\,b") < width_of("a\\:b"));
        CHECK(width_of("a\\:b") < width_of("a\\;b"));
        CHECK(width_of("a\\;b") < width_of("a\\quad b"));
        // \! is the negative thin space.
        CHECK(width_of("a\\!b") < 0);
        // A literal escape is still the character itself, not a space.
        CHECK(flat_is("\\{x\\}", "{x}"));
        CHECK(flat_is("50\\%", "50%"));
    }

    // --- Atom classes ------------------------------------------------
    {
        CHECK(only_term(parse("+"))->cls == TEX_MATH_BIN);
        CHECK(only_term(parse("="))->cls == TEX_MATH_REL);
        CHECK(only_term(parse("\\leq"))->cls == TEX_MATH_REL);
        CHECK(only_term(parse("\\times"))->cls == TEX_MATH_BIN);
        CHECK(only_term(parse("\\int"))->cls == TEX_MATH_OP);
        CHECK(only_term(parse("("))->cls == TEX_MATH_OPEN);
        CHECK(only_term(parse(")"))->cls == TEX_MATH_CLOSE);
        CHECK(only_term(parse(","))->cls == TEX_MATH_PUNCT);
        CHECK(only_term(parse("x"))->cls == TEX_MATH_ORD);
        // `/` is Ord in TeX, not Bin: `a/b` sets tight where `a + b` does not.
        CHECK(only_term(parse("/"))->cls == TEX_MATH_ORD);
        // A brace written `\{` is a delimiter.
        CHECK(only_term(parse("\\{"))->cls == TEX_MATH_OPEN);
        // A `\left..\right` pair is one Inner atom wrapping its body,
        // not two loose delimiters -- that is what lets the layout stretch
        // the fences to whatever the body turned out to need.
        {
            // The row has to outlive the pointer: only_term hands back a
            // pointer *into* it (parse keeps every tree until the end).
            const TexMathNode *brace_row = parse("\\left\\{ x \\right\\}");
            const TexMathNode *fenced = only_term(brace_row);
            CHECK(fenced->kind == TEX_MATH_FENCED);
            CHECK(fenced->cls == TEX_MATH_INNER);
            CHECK(sv_is(&fenced->open_delim, "{"));
            CHECK(sv_is(&fenced->close_delim, "}"));
            CHECK(strcmp(flatten(fenced), "{x}") == 0);
        }
        // `\left.` is TeX's explicit "no delimiter on this side".
        CHECK(only_term(parse("\\left. x \\right|"))->open_delim.len == 0);
        // A Greek letter is ordinary, whatever else it looks like.
        CHECK(only_term(parse("\\pi"))->cls == TEX_MATH_ORD);
        // amsmath's paired bars are fences, unlike a bare `|`/`\vert`.
        CHECK(only_term(parse("\\lvert"))->cls == TEX_MATH_OPEN);
        CHECK(only_term(parse("\\rVert"))->cls == TEX_MATH_CLOSE);
        CHECK(flat_is("\\lvert x\\rvert", "|x|"));
        CHECK(only_term(parse("\\propto"))->cls == TEX_MATH_REL);
    }

    // --- Inter-atom spacing ------------------------------------------
    {
        // TeXbook chapter 18's table: thin/medium/thick around operators
        // and relations, nothing between ordinary atoms. This is what the
        // difference between `dx=\sqrt{\pi}` and `dx = \sqrt{\pi}` is made
        // of, and with none of it a formula reads as one long word.
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_ORD, false) == 0);
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_BIN, false) == 4);
        CHECK(tex_math_atom_space_units(TEX_MATH_BIN, TEX_MATH_ORD, false) == 4);
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_REL, false) == 5);
        CHECK(tex_math_atom_space_units(TEX_MATH_REL, TEX_MATH_ORD, false) == 5);
        CHECK(tex_math_atom_space_units(TEX_MATH_OP, TEX_MATH_ORD, false) == 3);
        // No space before a comma, a thin one after it.
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_PUNCT, false) == 0);
        CHECK(tex_math_atom_space_units(TEX_MATH_PUNCT, TEX_MATH_ORD, false) == 3);
        // Nothing hugs an opening delimiter from the inside.
        CHECK(tex_math_atom_space_units(TEX_MATH_OPEN, TEX_MATH_ORD, false) == 0);
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_CLOSE, false) == 0);
    }

    // --- Unary signs -------------------------------------------------
    {
        // TeX's rules 5 and 6: a `-` with nothing to bind on its left is a
        // sign, not a subtraction, and gets none of a Bin's air. This is
        // what keeps `\int_{-\infty}` and `e^{-x^2}` tight.
        TexMathClass cls[8];
        const TexMathNode *neg = parse("-x");
        size_t n = row_classes(neg, cls);
        CHECK(n == 2);
        CHECK(cls[0] == TEX_MATH_ORD);  // demoted from Bin
        // A real subtraction keeps its class.
        const TexMathNode *sub = parse("a-b");
        row_classes(sub, cls);
        CHECK(cls[1] == TEX_MATH_BIN);
        // After another operator or a relation, it is a sign again.
        row_classes(parse("a=-b"), cls);
        CHECK(cls[2] == TEX_MATH_ORD);
        row_classes(parse("a+-b"), cls);
        CHECK(cls[2] == TEX_MATH_ORD);
        row_classes(parse("(-b"), cls);
        CHECK(cls[1] == TEX_MATH_ORD);
        // Rule 6, the other side: a Bin with nothing to bind on its right.
        row_classes(parse("a+=b"), cls);
        CHECK(cls[1] == TEX_MATH_ORD);
        // An explicit space is glue, not an atom, so it is transparent to
        // both rules: this `+` is still a real binary operator.
        const TexMathNode *spaced = parse("a\\,+b");
        row_classes(spaced, cls);
        CHECK(spaced->children.items[1].kind == TEX_MATH_SPACE);
        CHECK(cls[2] == TEX_MATH_BIN);
    }

    // --- The expressions this was fixed for --------------------------
    {
        // examples/test.org's own three, end to end.
        CHECK(flat_is("\\alpha + \\beta = \\gamma", "\xce\xb1+\xce\xb2=\xce\xb3"));
        CHECK(flat_is("\\int_{-\\infty}^{\\infty} e^{-x^2} dx = \\sqrt{\\pi}",
                      "\xe2\x88\xab^{\xe2\x88\x9e}_{" kMinus "\xe2\x88\x9e}e^{" kMinus "x^{2}}dx=sqrt(\xcf\x80)"));
        // Maxima's `tex()` output, the one that used to read "over".
        CHECK(flat_is("\\int  \\, x^2 + y^2 dx = x\\,y^2+{{x^3}\\over{3}} + C",
                      "\xe2\x88\xab_x^{2}+y^{2}dx=x_y^{2}+(x^{3})/(3)+C"));
        // A malformed/half-typed expression still parses to something,
        // rather than stalling: the layout loop depends on that.
        CHECK(parse("\\frac{")->children.len != 0);
        CHECK(parse("^")->children.len != 0);
        CHECK(parse("{{{")->children.len != 0);
        CHECK(parse("\\over")->children.len == 1);
    }

    // --- \text and the face-changing commands ------------------------
    {
        // Whitespace inside \text is prose, and survives -- dropping it
        // ran "\text{for all }x" together as "forallx".
        CHECK(flat_is("\\text{for all }", "for all "));
        CHECK(flat_is("\\text{a b}x", "a bx"));
        // ... while \mathrm's argument is still maths, so its spaces go.
        CHECK(flat_is("\\mathrm{a b}", "ab"));
        // Every one of these sets its argument upright, which is the whole
        // point of writing them.
        static const char *const upright_srcs[] = {"\\text{d}", "\\mathrm{d}", "\\operatorname{d}"};
        for (size_t k = 0; k < sizeof upright_srcs / sizeof upright_srcs[0]; k++) {
            CHECK(only_term(parse(upright_srcs[k]))->children.items[0].face == TEX_MATH_UPRIGHT);
        }
        CHECK(only_term(parse("\\mathbf{v}"))->children.items[0].face == TEX_MATH_BOLD);
        // \mathbb picks the letterlike codepoint where Unicode has one --
        // `\mathbb{R}` is a real U+211D, not the letter R in some bold.
        CHECK(flat_is("\\mathbb{R}", "\xe2\x84\x9d"));
        // An unrecognised face command used to leave its own name in the
        // equation: `x \in \mathbb{R}` read "x ∈ mathbbR".
        CHECK(strstr(flatten(parse("\\mathbb{R}")), "mathbb") == NULL);
    }

    // --- Operator names ----------------------------------------------
    {
        // \sin is one upright operator, not three italic variables, and
        // carries an Op atom's spacing.
        const TexMathNode *sine_row = parse("\\sin");
        const TexMathNode *sine = only_term(sine_row);
        CHECK(strcmp(flatten(sine), "sin") == 0);
        CHECK(sine->cls == TEX_MATH_OP);
        CHECK(sine->children.items[0].face == TEX_MATH_UPRIGHT);
        CHECK(!sine->limits_above);
        // \lim and the big operators take their limits over/under in
        // display style; \int and \sin do not.
        CHECK(only_term(parse("\\lim"))->limits_above);
        CHECK(only_term(parse("\\sum"))->limits_above);
        CHECK(only_term(parse("\\sum"))->big_op);
        CHECK(only_term(parse("\\int"))->big_op);
        CHECK(!only_term(parse("\\int"))->limits_above);
        // \limits/\nolimits override that per use site.
        CHECK(!parse("\\sum\\nolimits_{i}")->children.items[0].limits_above);
        CHECK(parse("\\int\\limits_{0}^{1}")->children.items[0].limits_above);
    }

    // --- Accents, binomials, primes, environments ---------------------
    {
        CHECK(flat_is("\\hat{x}", "acc(x)"));
        CHECK(flat_is("\\overline{AB}", "acc(AB)"));
        CHECK(only_term(parse("\\underline{x}"))->accent_below);
        CHECK(!only_term(parse("\\overline{x}"))->accent_below);
        // A brace is not a rule, and its label stacks under/over it in
        // every style (not beside it as a subscript).
        const TexMathNode *brace = only_term(parse("\\underbrace{a+b}_{n}"));
        CHECK(brace->kind == TEX_MATH_ACCENT && brace->accent_brace && brace->accent_below && brace->limits_always);
        CHECK(brace->sub.len == 1 && strcmp(flatten(&brace->sub.items[0]), "n") == 0);
        CHECK(only_term(parse("\\overbrace{x}"))->accent_brace && !only_term(parse("\\overbrace{x}"))->accent_below);
        // \overset/\underset/\stackrel stack a note over (under) a base that
        // keeps its own class: `\overset{iid}{\sim}` is still a relation.
        const TexMathNode *over = only_term(parse("\\overset{\\text{iid}}{\\sim}"));
        CHECK(over->kind == TEX_MATH_ROW && over->cls == TEX_MATH_REL);
        CHECK(over->children.len == 1 && over->children.items[0].limits_always && over->children.items[0].sup.len == 1);
        CHECK(only_term(parse("\\underset{x}{\\max}"))->children.items[0].sub.len == 1);
        CHECK(only_term(parse("\\stackrel{d}{=}"))->cls == TEX_MATH_REL);
        // \binom is a bar-less fraction inside parentheses.
        CHECK(flat_is("\\binom{n}{k}", "((n)atop(k))"));
        // A prime binds like a superscript rather than sitting on the
        // baseline: `f'(x)` is f-prime-of-x.
        CHECK(flat_is("f'", "f^{\xe2\x80\xb2}"));
        // Matrix environments lay out as a grid rather than leaving
        // "begin{pmatrix}" in the middle of the equation.
        const TexMathNode *mat_row = parse("\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}");
        const TexMathNode *mat = only_term(mat_row);
        CHECK(mat->kind == TEX_MATH_FENCED);
        CHECK(sv_is(&mat->open_delim, "("));
        CHECK(mat->children.items[0].cols == 2);
        CHECK(mat->children.items[0].cells.len == 4);
        CHECK(strcmp(flatten(mat), "([a,b;c,d])") == 0);
        // amsmath's alignment environments alternate right/left columns, so
        // a third column (a right-hand comment) is flush right; `cases` is not.
        const TexMathNode *aligned_row = parse("\\begin{aligned} a &= b & \\text{why} \\\\ c &= d \\end{aligned}");
        CHECK(only_term(aligned_row)->cells_pair_align && only_term(aligned_row)->cols == 3);
        // A ragged `cases` still lays out, padded to the widest row.
        const TexMathNode *cases_row = parse("\\begin{cases} 1 & x > 0 \\\\ 0 \\end{cases}");
        const TexMathNode *cases = only_term(cases_row);
        CHECK(cases->children.items[0].cols == 2);
        CHECK(cases->children.items[0].cells.len == 4);
    }

    // --- Script-style spacing ----------------------------------------
    {
        // TeX drops the spacing table's parenthesized entries in script
        // and scriptscript style -- which is what keeps a `\sum_{i=1}^{n}`
        // subscript reading `i=1` rather than `i = 1` at a size where a
        // thick space is enormous.
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_REL, false) == 5);
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_REL, true) == 0);
        CHECK(tex_math_atom_space_units(TEX_MATH_ORD, TEX_MATH_BIN, true) == 0);
        // The un-parenthesized ones survive: an Op still gets its thin space.
        CHECK(tex_math_atom_space_units(TEX_MATH_OP, TEX_MATH_ORD, true) == 3);
        // An Inner atom (a \left..\right group, a fraction) spaces like
        // an Ord against its neighbours.
        CHECK(tex_math_atom_space_units(TEX_MATH_INNER, TEX_MATH_BIN, false) == 4);
    }

    free_all();
    printf("math_tex tests passed\n");
    return 0;
}
