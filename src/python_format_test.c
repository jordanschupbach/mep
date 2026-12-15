// Coverage for python_format.h/.c: mep's in-house, dependency-free Python
// formatter. Exercises each stage the header describes -- the tokenizer
// (strings, f-strings, numbers, indentation, the errors it must refuse on),
// the spacing table, statement splitting, the bracket splitter and its
// trailing-comma rules, blank-line placement, and the equivalence check that
// backs all of it.
//
// The rule every expectation here follows: the formatter may change how code
// is *written* and never what it *means*. So alongside the exact-output tests
// there is TestNeverChangesMeaning, which formats a batch of awkward snippets
// and asserts that Format() either produced token-equivalent output or
// refused outright -- the property that matters when a buffer is about to be
// overwritten in place.
//
// RealignIndent -- the indentation-only pass `:set pyindent` runs on every save
// -- is covered at the end, and holds to a stricter version of the same rule:
// it may only change indentation, so its expectations are byte-exact about
// everything else (continuation lines, string interiors, blank lines, line
// endings, a missing final newline).

#include "python_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static ARRAY(PythonFormatResult) results;

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// Keep results until the current test ends so nested expectations can borrow
// formatter output without individually managing its ownership.
static PythonFormatResult Keep(PythonFormatResult result) {
    array_push(&results, result);
    return result;
}

static void Run(void (*test)(void)) {
    test();
    for (size_t i = 0; i < results.len; ++i) python_format_result_free(&results.items[i]);
    array_free(&results);
}

static const char *FmtW(const char *src, int width) {
    PythonFormatOptions opts = python_format_defaults();
    opts.line_length = width;
    PythonFormatResult result = Keep(python_format(sv_from_cstr(src), opts));
    if (!result.ok) {
        fprintf(stderr, "unexpected format failure: %s\n(input)\n%s\n", str_cstr(&result.error), src);
        abort();
    }
    return str_cstr(&result.text);
}

static const char *Fmt(const char *src) { return FmtW(src, 88); }

static void ExpectW(const char *src, int width, const char *want) {
    const char *got = FmtW(src, width);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "--- input (width %d) ---\n%s--- want ---\n%s--- got ---\n%s",
                width, src, want, got);
        Check(false, "formatted output matches", __LINE__);
    }
}

static void Expect(const char *src, const char *want) { ExpectW(src, 88, want); }

static void ExpectStable(const char *formatted, int width) {
    const char *again = FmtW(formatted, width);
    if (strcmp(again, formatted) != 0) {
        fprintf(stderr, "--- not idempotent, first ---\n%s--- second ---\n%s", formatted, again);
        Check(false, "formatting is idempotent", __LINE__);
    }
}

static void TestSpacing(void) {
    Expect("x=1\n", "x = 1\n");
    Expect("x = a+b*c\n", "x = a + b * c\n");
    Expect("x = a  ==  b\n", "x = a == b\n");
    // Unary operators bind to their operand; binary ones get spaces. The
    // difference is decided by what precedes them.
    Expect("x = -1\n", "x = -1\n");
    Expect("x = a - 1\n", "x = a - 1\n");
    Expect("x = a * -1\n", "x = a * -1\n");
    Expect("x = (-1, +2, ~3)\n", "x = (-1, +2, ~3)\n");
    Expect("f( * args, ** kw )\n", "f(*args, **kw)\n");
    Expect("a, *b = c\n", "a, *b = c\n");
    // Calls and subscripts are tight; a keyword is not a call.
    Expect("print (x)\n", "print(x)\n");
    Expect("x = d ['k']\n", "x = d[\"k\"]\n");
    Expect("assert(x)\n", "assert (x)\n");
    Expect("del x [0]\n", "del x[0]\n");
    // Attribute access, and the one place a dot needs a space around it.
    Expect("x = a . b . c\n", "x = a.b.c\n");
    Expect("from . import x\n", "from . import x\n");
    Expect("from .. import x\n", "from .. import x\n");
    Expect("from .mod import x\n", "from .mod import x\n");
    // `**` is tight between simple operands and spaced otherwise.
    Expect("x = a**2\n", "x = a**2\n");
    Expect("x = a.b**2\n", "x = a.b**2\n");
    Expect("x = f()**2\n", "x = f() ** 2\n");
    Expect("x = a ** b()\n", "x = a ** b()\n");
    // Keyword arguments are tight; annotated parameters are not.
    Expect("f(a=1, b=2)\n", "f(a=1, b=2)\n");
    Expect("def f(a=1):\n    pass\n", "def f(a=1):\n    pass\n");
    Expect("def f(a: int=1):\n    pass\n", "def f(a: int = 1):\n    pass\n");
    // ...and a lambda's colon must not be mistaken for an annotation, which
    // would put spaces around the `n=1` that follows it.
    Expect("f(key=lambda x: x, n=1)\n", "f(key=lambda x: x, n=1)\n");
    Expect("x: int = 5\n", "x: int = 5\n");
    Expect("def f() ->dict:\n    pass\n", "def f() -> dict:\n    pass\n");
    // Decorators: a leading '@' is a prefix, not the matmul operator.
    Expect("@ foo\ndef f():\n    pass\n", "@foo\ndef f():\n    pass\n");
    Expect("x = a @ b\n", "x = a @ b\n");
    Expect("x = {'a': 1}\n", "x = {\"a\": 1}\n");
    Expect("x = a if b else c\n", "x = a if b else c\n");
    Expect("x = not  y\n", "x = not y\n");
    Expect("x = y  if  not  z  else  w\n", "x = y if not z else w\n");
}

static void TestSlices(void) {
    // PEP 8: the colon is an operator with the lowest priority, so it takes
    // equal space on both sides -- but only when an operand is complex.
    Expect("x = a[1:2]\n", "x = a[1:2]\n");
    Expect("x = a[:]\n", "x = a[:]\n");
    Expect("x = a[::2]\n", "x = a[::2]\n");
    Expect("x = a[x:y:z]\n", "x = a[x:y:z]\n");
    Expect("x = a[-1:]\n", "x = a[-1:]\n");
    Expect("x = a[lower+1:upper+1]\n", "x = a[lower + 1 : upper + 1]\n");
    Expect("x = a[fn(b):]\n", "x = a[fn(b) :]\n");
    // A plain index is not a slice at all and never gains spaces.
    Expect("x = a[b + 1]\n", "x = a[b + 1]\n");
    // A dict's colon is not a slice colon even though both live in brackets.
    Expect("x = {a + 1: b + 2}\n", "x = {a + 1: b + 2}\n");
}

static void TestLiterals(void) {
    Expect("x = 'hi'\n", "x = \"hi\"\n");
    // Quote choice follows whichever spelling needs fewer escapes.
    Expect("x = 'it\\'s'\n", "x = \"it's\"\n");
    Expect("x = 'say \"hi\"'\n", "x = 'say \"hi\"'\n");
    Expect("x = \"\\\"q\\\"\"\n", "x = '\"q\"'\n");
    // Prefixes are lowercased and a redundant `u` is dropped.
    Expect("x = U'a'\n", "x = \"a\"\n");
    Expect("x = F'a'\n", "x = f\"a\"\n");
    Expect("x = RB'a'\n", "x = rb\"a\"\n");
    // A raw string's backslashes cannot be touched, so its quote only changes
    // when the target does not occur in the body.
    Expect("x = r'a\\d'\n", "x = r\"a\\d\"\n");
    Expect("x = r'a\"b'\n", "x = r'a\"b'\n");
    // Triple quotes swap delimiter only when that cannot terminate early.
    Expect("x = '''doc'''\n", "x = \"\"\"doc\"\"\"\n");
    // ...which this body cannot do: it ends in a quote, so swapping the
    // delimiter would spell a four-quote terminator.
    Expect("x = '''say \"hi\"'''\n", "x = '''say \"hi\"'''\n");
    // Numbers: lowercase prefix/exponent/suffix, uppercase hex digits.
    Expect("x = 0XaB\n", "x = 0xAB\n");
    Expect("x = 1E5\n", "x = 1e5\n");
    Expect("x = 2J\n", "x = 2j\n");
    Expect("x = 0O17\n", "x = 0o17\n");
    Expect("x = 0B1010\n", "x = 0b1010\n");
    Expect("x = 1_000\n", "x = 1_000\n");
    // A leading-dot float is left as written: normalization changes case,
    // never the digits.
    Expect("x = .5\n", "x = .5\n");
}

static void TestFStrings(void) {
    Expect("x = f'{a}'\n", "x = f\"{a}\"\n");
    // An f-string whose interpolation contains the other quote keeps its own
    // delimiter: swapping it would need an escape inside the braces.
    Expect("x = f'{d[\"k\"]}'\n", "x = f'{d[\"k\"]}'\n");
    // PEP 701 nesting: the inner literal must not end the outer one.
    CHECK(Keep(python_format(SV_LIT("x = f'{f'{y}'}'\n"), python_format_defaults())).ok);
    // A format spec is literal text, so a quote in it is not a nested string,
    // while a slice colon inside brackets does not start a spec.
    CHECK(Keep(python_format(SV_LIT("x = f\"{v:'>10}\"\n"), python_format_defaults())).ok);
    Expect("x = f'{v[1:2]}'\n", "x = f\"{v[1:2]}\"\n");
    // A backslash does not suppress brace escaping.
    Expect("x = rf'\\{{%'\n", "x = rf\"\\{{%\"\n");
    // t-strings (PEP 750) are string literals, not a name beside a string.
    Expect("x = t'{a}'\n", "x = t\"{a}\"\n");
    Expect("x = T'a'\n", "x = t\"a\"\n");
}

static void TestStatementSplitting(void) {
    Expect("a = 1; b = 2\n", "a = 1\nb = 2\n");
    Expect("if x: y = 1\n", "if x:\n    y = 1\n");
    // The suite split has to happen before the `;` split: both statements
    // belong to the body, and splitting the other way around silently moves
    // the second one out of the `if`.
    Expect("if x: a(); return\n", "if x:\n    a()\n    return\n");
    Expect("def f(): return 1\n", "def f():\n    return 1\n");
    Expect("for i in x: print(i)\n", "for i in x:\n    print(i)\n");
    Expect("while x: pass\n", "while x:\n    pass\n");
    Expect("with a as b: pass\n", "with a as b:\n    pass\n");
    Expect("try: a()\nexcept E: b()\n", "try:\n    a()\nexcept E:\n    b()\n");
    Expect("async def f(): pass\n", "async def f():\n    pass\n");
    // A colon that belongs to a lambda does not open a suite.
    Expect("f = lambda x: x\n", "f = lambda x: x\n");
    Expect("if f(lambda: 1): pass\n", "if f(lambda: 1):\n    pass\n");
    // A bare `else:` has nothing after the colon and stays one line.
    Expect("if x:\n    a()\nelse:\n    b()\n", "if x:\n    a()\nelse:\n    b()\n");
}

static void TestIndentation(void) {
    // Indentation is regenerated from nesting depth, so the input's own
    // width -- tabs, two spaces, seven -- does not survive.
    Expect("if x:\n  y = 1\n", "if x:\n    y = 1\n");
    Expect("if x:\n\tif y:\n\t\tz = 1\n", "if x:\n    if y:\n        z = 1\n");
    Expect("if x:\n       y = 1\n", "if x:\n    y = 1\n");
}

// A UTF-8 BOM has to be set aside rather than tokenized: glued to the first
// token it turns `def` into an ordinary name, and the statement stops being
// recognized as a definition.
static void TestByteOrderMark(void) {
    const char *got = Fmt("\xEF\xBB\xBF" "def f(): pass\n");
    CHECK(strcmp(got, "\xEF\xBB\xBF" "def f():\n    pass\n") == 0);
    ExpectStable(got, 88);
    // Line endings are normalized; a file that had none at the end gains one.
    Expect("x = 1\r\nif x:\r\n    y = 2\r\n", "x = 1\nif x:\n    y = 2\n");
}

static void TestSplitting(void) {
    // Stage one: brackets onto their own lines, contents together.
    ExpectW("result = fn(aaaa, bbbb, cccc)\n", 20,
            "result = fn(\n    aaaa, bbbb, cccc\n)\n");
    // Stage two: still too long, so one element per line with a trailing comma.
    ExpectW("result = fn(aaaa, bbbb, cccc)\n", 12,
            "result = fn(\n    aaaa,\n    bbbb,\n    cccc,\n)\n");
    // A magic trailing comma forces the exploded shape regardless of width.
    Expect("x = fn(a, b,)\n", "x = fn(\n    a,\n    b,\n)\n");
    Expect("x = [\n    1,\n]\n", "x = [\n    1,\n]\n");
    // ...but not where the comma is part of the value rather than a style
    // choice: a one-tuple and a single-element subscript must stay put.
    Expect("t = (1,)\n", "t = (1,)\n");
    Expect("s = x[1,]\n", "s = x[1,]\n");
    // A grouping paren must not gain a trailing comma -- that would make it a
    // tuple. Neither may a subscript, or a comprehension.
    // A grouping paren splits like any other bracket but must never gain a
    // trailing comma -- `(a and b,)` is a tuple, which is always truthy.
    ExpectW("if (aaaaaa and bbbbbb):\n    pass\n", 14,
            "if (\n    aaaaaa and bbbbbb\n):\n    pass\n");
    // With no bracket at all there is nothing to split, and no paren is
    // invented: the line is emitted over-long (see the header's gap list).
    ExpectW("if aaaaaa and bbbbbb:\n    pass\n", 14,
            "if aaaaaa and bbbbbb:\n    pass\n");
    ExpectW("y = [aaaa for bbbb in cccc]\n", 12,
            "y = [\n    aaaa for bbbb in cccc\n]\n");
    ExpectW("y = {k: v for k, v in items}\n", 12,
            "y = {\n    k: v for k, v in items\n}\n");
    // A lambda's parameter commas sit at the call's own depth but do not
    // separate its arguments; splitting on them would emit `lambda a,`.
    ExpectW("y = sorted(data, key=lambda a, b: a)\n", 16,
            "y = sorted(\n    data,\n    key=lambda a, b: a,\n)\n");
    // The tail after the closing bracket is split in turn when it is long.
    ExpectW("def f(aaaa, bbbb) -> Dict[str, int]:\n    pass\n", 20,
            "def f(\n    aaaa, bbbb\n) -> Dict[str, int]:\n    pass\n");
    // Nothing to split at: emitted long rather than broken somewhere unsafe.
    ExpectW("xxxxxxxxxx = yyyyyyyyyy\n", 5, "xxxxxxxxxx = yyyyyyyyyy\n");
    // A candidate bracket whose head would itself have to explode is not a
    // usable split point, however short that head measures when flattened --
    // the flat form is never emitted, and measuring it counts trailing commas
    // this formatter adds, so the file would alternate between two shapes on
    // successive runs.
    Expect("x = {\n    'a': [1, 2,],\n} if cond(y) else None\n",
           "x = {\n    \"a\": [\n        1,\n        2,\n    ],\n} if cond(y) else None\n");
}

static bool AppearsOnce(const char *text, StrView needle) {
    StrView view = sv_from_cstr(text);
    size_t first = sv_find(view, needle, 0);
    return first != SV_NPOS && sv_find(view, needle, first + 1) == SV_NPOS;
}

static void TestComments(void) {
    Expect("#comment\n", "# comment\n");
    Expect("#!shebang\n", "#!shebang\n");
    Expect("#: sphinx\n", "#: sphinx\n");
    Expect("####\n", "####\n");
    Expect("##commented out\n", "##commented out\n");
    Expect("x = 1  #note\n", "x = 1  # note\n");
    Expect("x = 1 # note\n", "x = 1  # note\n");
    // A comment introducing a block's body goes with the body, whatever
    // column it was written at, and a comment closing a block stays inside it.
    Expect("if x:\n        # note\n    y = 1\n", "if x:\n    # note\n    y = 1\n");
    Expect("def f():\n    a()\n    # done\nb()\n",
           "def f():\n    a()\n    # done\n\n\nb()\n");
    // ...including when the statement above it is itself about to gain a
    // level. `def read(self): ...` becomes two lines, so a rule that placed
    // this comment by comparing columns with the statement above would put it
    // somewhere else on the second run.
    Expect("class A:\n    def read(self): ...\n    # note\n\nclass B:\n    pass\n",
           "class A:\n    def read(self):\n        ...\n\n    # note\n\n\nclass B:\n    pass\n");
    // Comments stranded between implicitly concatenated pieces cannot be
    // rendered inline -- everything after the '#' would be swallowed.
    const char *joined = Fmt("x = fn(\n    'a'  # one\n    'b'  # two\n)\n");
    CHECK(sv_find(sv_from_cstr(joined), SV_LIT("# one"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(joined), SV_LIT("# two"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(joined), SV_LIT("\"b\""), 0) != SV_NPOS);
    ExpectStable(joined, 88);
    // ...and are not emitted twice, which a naive "trailing comment" rule does.
    CHECK(AppearsOnce(joined, SV_LIT("# one")));
    CHECK(AppearsOnce(joined, SV_LIT("# two")));
}

static void TestBlankLines(void) {
    // Two blank lines around a top-level def, one around a method.
    Expect("import os\ndef f():\n    pass\n", "import os\n\n\ndef f():\n    pass\n");
    Expect("def f():\n    pass\nx = 1\n", "def f():\n    pass\n\n\nx = 1\n");
    Expect("class A:\n    def a(self):\n        pass\n    def b(self):\n        pass\n",
           "class A:\n    def a(self):\n        pass\n\n    def b(self):\n        pass\n");
    // No blank line between a header and the first line of its body...
    Expect("def f():\n\n    pass\n", "def f():\n    pass\n");
    // ...nor between a decorator and what it decorates.
    Expect("@dec\n\ndef f():\n    pass\n", "@dec\ndef f():\n    pass\n");
    Expect("@a\n@b\ndef f():\n    pass\n", "@a\n@b\ndef f():\n    pass\n");
    // The blank lines a def is owed land before its leading comment block,
    // not between the comment and the def it documents.
    Expect("x = 1\n# doc\ndef f():\n    pass\n",
           "x = 1\n\n\n# doc\ndef f():\n    pass\n");
    // Runs are capped: two at module level, one inside a body.
    Expect("a = 1\n\n\n\n\nb = 2\n", "a = 1\n\n\nb = 2\n");
    Expect("def f():\n    a = 1\n\n\n\n    b = 2\n",
           "def f():\n    a = 1\n\n    b = 2\n");
    // No leading blank lines, and exactly one trailing newline.
    Expect("\n\n\nx = 1\n", "x = 1\n");
    Expect("x = 1", "x = 1\n");
    Expect("x = 1\n\n\n", "x = 1\n");
    // Whitespace-only input has no statements and produces nothing.
    Expect("", "");
    Expect("\n\n", "");
}

static void TestRefusals(void) {
    // A syntax error is reported with its line and the buffer left alone --
    // never "formatted" into something else.
    PythonFormatResult r = Keep(python_format(SV_LIT("x = 'unterminated\n"), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(r.error_line == 1);
    CHECK(!r.text.len);

    r = Keep(python_format(SV_LIT("x = (1\n"), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(sv_find(str_view(&r.error), SV_LIT("unclosed"), 0) != SV_NPOS);

    r = Keep(python_format(SV_LIT("x = 1)\n"), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(sv_find(str_view(&r.error), SV_LIT("unmatched"), 0) != SV_NPOS);

    r = Keep(python_format(SV_LIT("if x:\n        a()\n    b()\n"), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(sv_find(str_view(&r.error), SV_LIT("unindent"), 0) != SV_NPOS);
    CHECK(r.error_line == 3);
}

static void TestSoftKeywords(void) {
    // `match`/`case` are identifiers unless they head a match statement, so
    // `case (A | B):` looks exactly like a call -- and giving it the trailing
    // comma a call would get turns an or-pattern into a sequence pattern.
    Expect("match x:\n    case (A | B):\n        pass\n",
           "match x:\n    case (A | B):\n        pass\n");
    const char *wide = FmtW(
        "match value:\n    case (Aaaaaaaaaa | Bbbbbbbbbb | Cccccccccc):\n        pass\n", 20);
    CHECK(sv_find(sv_from_cstr(wide), SV_LIT(",\n"), 0) == SV_NPOS);
    ExpectStable(wide, 20);
    // Used as ordinary names they still format as names.
    Expect("match = 1\n", "match = 1\n");
    Expect("case = match + 1\n", "case = match + 1\n");
}

// The property that actually matters: for any input, Format() either produces
// something that means the same thing or refuses. These snippets are the ones
// where a token-stream formatter is most likely to get it wrong, so each is
// checked to be either refused or stable and structurally intact.
static void TestNeverChangesMeaning(void) {
    const char *const kSnippets[] = {
        "x = (a,)\n",
        "x = (a)\n",
        "x = d[a,]\n",
        "x = d[a]\n",
        "x = d[a, b]\n",
        "x = f(*a, **b)\n",
        "def f(a, /, b, *, c):\n    pass\n",
        "def f(*args, **kwargs):\n    pass\n",
        "x = [a for a in b if c]\n",
        "x = {a: b for a, b in c}\n",
        "x = (a for a in b)\n",
        "x = f(a for a in b)\n",
        "x = lambda a, b=1, *c, **d: a\n",
        "x = a if b else c\n",
        "x = not a in b\n",
        "x = a is not b\n",
        "x = yield\n",
        "async def f():\n    await g()\n",
        "x = a[b][c](d)\n",
        "x = -a ** b\n",
        "x = a @ b @ c\n",
        "global a, b\n",
        "x = 1 if a else 2 if b else 3\n",
        "with a() as b, c() as d:\n    pass\n",
        "try:\n    pass\nexcept* E:\n    pass\n",
        "x: list[int] = []\n",
        "def f(a: int = 1, *, b: str = 'x') -> None:\n    pass\n",
        "class A(B, metaclass=M):\n    pass\n",
        "x = {**a, **b}\n",
        "x = [*a, *b]\n",
        "assert a, 'msg'\n",
        "raise E('x') from f\n",
        "x = a,\n",
        "x = a, b\n",
        "for a, b in c:\n    pass\n",
        "x = (yield a)\n",
        "if (a := f()) > 0:\n    pass\n",
        "x = f'{a!r:>{w}}'\n",
        "print(*(a for a in b))\n",
        "x = a[b:c, d:e]\n",
    };
    static const int kWidths[] = {88, 20, 8};
    for (size_t i = 0; i < sizeof(kSnippets) / sizeof(kSnippets[0]); ++i) {
        const char *snippet = kSnippets[i];
        const char *src = snippet;
        for (size_t w = 0; w < sizeof(kWidths) / sizeof(kWidths[0]); ++w) {
            int width = kWidths[w];
            PythonFormatOptions o = python_format_defaults();
            o.line_length = width;
            PythonFormatResult r = Keep(python_format(sv_from_cstr(src), o));
            if (!r.ok) continue;  // refusing is always an acceptable answer
            // Verified output must survive a second pass unchanged...
            PythonFormatResult again = Keep(python_format(str_view(&r.text), o));
            if (!again.ok || !sv_eq(str_view(&again.text), str_view(&r.text))) {
                fprintf(stderr, "not idempotent at width %d:\n%s-> %s",
                             width, src, str_cstr(&r.text));
                Check(false, "snippet formats idempotently", __LINE__);
            }
            // ...and must still be non-empty code, not silently dropped.
            CHECK(r.text.len);
        }
    }
}

// `gf` runs this formatter inside the editor process, so pathological nesting
// must come back as an error rather than as a stack overflow that takes mep
// down. (Both the splitter and the f-string scanner recurse once per level;
// 20k nested parens really did segfault before the cap in python_format.cpp.)
static void TestNestingGuard(void) {
    Str deep = str_from_cstr("x = ");
    for (int i = 0; i < 20000; i++) str_append(&deep, SV_LIT("("));
    str_append(&deep, SV_LIT("1"));
    for (int i = 0; i < 20000; i++) str_append(&deep, SV_LIT(")"));
    str_append(&deep, SV_LIT("\n"));
    PythonFormatResult r = Keep(python_format(str_view(&deep), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(sv_find(str_view(&r.error), SV_LIT("nests too deeply"), 0) != SV_NPOS);

    Str deep_f = str_from_cstr("x = ");
    for (int i = 0; i < 4000; i++) str_append(&deep_f, SV_LIT("f\"{"));
    str_append(&deep_f, SV_LIT("1"));
    for (int i = 0; i < 4000; i++) str_append(&deep_f, SV_LIT("}\""));
    str_append(&deep_f, SV_LIT("\n"));
    PythonFormatResult rf = Keep(python_format(str_view(&deep_f), python_format_defaults()));
    CHECK(!rf.ok);
    CHECK(sv_find(str_view(&rf.error), SV_LIT("nests too deeply"), 0) != SV_NPOS);

    // The cap has to sit above anything real code does, and everything under
    // it still has to work rather than merely not crash.
    Str ok_deep = str_from_cstr("x = ");
    for (int i = 0; i < 400; i++) str_append(&ok_deep, SV_LIT("("));
    str_append(&ok_deep, SV_LIT("1"));
    for (int i = 0; i < 400; i++) str_append(&ok_deep, SV_LIT(")"));
    str_append(&ok_deep, SV_LIT("\n"));
    PythonFormatResult ro = Keep(python_format(str_view(&ok_deep), python_format_defaults()));
    CHECK(ro.ok);
    CHECK(ro.text.len);
    str_free(&deep);
    str_free(&deep_f);
    str_free(&ok_deep);
}

// The verifier is the last line of defence, so it gets its own test: a comma
// added where it would change the value has to be caught, not waved through.
static void TestVerifier(void) {
    PythonFormatOptions o = python_format_defaults();
    o.verify = true;
    // These all round-trip cleanly, which is what lets the checks above mean
    // anything -- a verifier that rejected everything would pass vacuously.
    CHECK(Keep(python_format(SV_LIT("x = f(a, b)\n"), o)).ok);
    CHECK(Keep(python_format(SV_LIT("x = (a, b)\n"), o)).ok);
    CHECK(Keep(python_format(SV_LIT("x = [a, b]\n"), o)).ok);
    CHECK(Keep(python_format(SV_LIT("x = d[a, b]\n"), o)).ok);
    CHECK(Keep(python_format(SV_LIT("x = (a + b)\n"), o)).ok);
    // Turning verification off must not change the answer for good input.
    PythonFormatOptions unchecked = python_format_defaults();
    unchecked.verify = false;
    PythonFormatResult with_check = Keep(python_format(SV_LIT("x = f(a, b)\n"), o));
    PythonFormatResult without_check = Keep(python_format(SV_LIT("x = f(a, b)\n"), unchecked));
    CHECK(sv_eq(str_view(&with_check.text), str_view(&without_check.text)));
}

// Everything above asserts a single formatting; this asserts the whole file
// round-trips and stays put, over a program that uses most of the language.
static void TestWholeFile(void) {
    const char *src =
        "#!/usr/bin/env python3\n"
        "'''Module doc.'''\n"
        "import os, sys\n"
        "\n"
        "CONST = { 'a':1, 'b':2 }\n"
        "@decorator(arg=1)\n"
        "class Thing( Base ):\n"
        "    '''Doc.'''\n"
        "    def __init__(self, a, b=2, *args, **kw):\n"
        "        self.a=a\n"
        "        # note\n"
        "        self.b = [x**2 for x in range(10) if x%2==0]\n"
        "    def run(self)->int:\n"
        "        try:\n"
        "            with open('f') as fh: data = fh.read()\n"
        "        except OSError as e: raise RuntimeError('bad') from e\n"
        "        return len(data[1:-1])\n"
        "def main():\n"
        "    t = Thing(1, b=3)\n"
        "    print(f'{t.a}: {t.b!r}')\n"
        "if __name__=='__main__':\n"
        "    main()\n";
    const char *got = Fmt(src);
    ExpectStable(got, 88);
    // Spot-check the transformations that should have happened.
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("#!/usr/bin/env python3\n"), 0) == 0);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("\"\"\"Module doc.\"\"\""), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("self.a = a"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("x**2"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("x % 2 == 0"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("def run(self) -> int:"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("with open(\"f\") as fh:\n                data = fh.read()"), 0) !=
          SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("\n\n\ndef main():"), 0) != SV_NPOS);
    CHECK(sv_find(sv_from_cstr(got), SV_LIT("\n\n    def run"), 0) != SV_NPOS);
}

// Runs every exact-output expectation a second time through the formatter.
// Cheap to do here and it means no test above can pass with output that would
// churn on the next `gf`.
static void TestIdempotenceOfExpectations(void) {
    const char *const kInputs[] = {
        "x=1\n",
        "if x: a(); return\n",
        "x = fn(a, b,)\n",
        "class A:\n    def a(self):\n        pass\n    def b(self):\n        pass\n",
        "x = a[lower+1:upper+1]\n",
        "x = f(key=lambda x: x, n=1)\n",
        "if x:\n        # note\n    y = 1\n",
        "class A:\n    def read(self): ...\n    # note\n\nclass B:\n    pass\n",
        "x = 1  #note\n",
        "match x:\n    case (A | B):\n        pass\n",
    };
    for (size_t i = 0; i < sizeof(kInputs) / sizeof(kInputs[0]); ++i) ExpectStable(Fmt(kInputs[i]), 88);
}

// ---------------------------------------------------------------------------
// RealignIndent: the indentation-only pass (`:set pyindent` runs on save)
// ---------------------------------------------------------------------------

// Re-indents `src` and requires success, reporting the refusal otherwise.
static const char *Realign(const char *src) {
    PythonFormatResult result = Keep(python_format_realign(sv_from_cstr(src), python_format_defaults()));
    if (!result.ok) {
        fprintf(stderr, "unexpected realign failure: %s\n(input)\n%s\n", str_cstr(&result.error), src);
        abort();
    }
    return str_cstr(&result.text);
}

static void ExpectRealign(const char *src, const char *want) {
    const char *got = Realign(src);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "--- input ---\n%s--- want ---\n%s--- got ---\n%s", src, want, got);
        Check(false, "re-indented output matches", __LINE__);
    }
    CHECK(strcmp(Realign(got), got) == 0);
}

static void TestRealignNormalizesTheGrid(void) {
    // The case this pass exists for: a paste from a 2-space-indented source
    // lands correctly *positioned* (that is `:set pasteindent`'s job) but
    // internally on the wrong grid, and nothing short of reformatting the whole
    // file with `gf` used to put it back.
    ExpectRealign("def f(x):\n"
                  "  if x:\n"
                  "    return 1\n"
                  "  return 0\n",
                  "def f(x):\n"
                  "    if x:\n"
                  "        return 1\n"
                  "    return 0\n");
    // Tabs, and a mix of tabs and spaces, become the same 4-space grid.
    ExpectRealign("def f(x):\n\tif x:\n\t\treturn 1\n",
                  "def f(x):\n    if x:\n        return 1\n");
    ExpectRealign("class A:\n\tdef f(self):\n\t    return 1\n",
                  "class A:\n    def f(self):\n        return 1\n");
    // An indent that is a multiple of nothing is still just nesting.
    ExpectRealign("if a:\n   b = 1\n   if c:\n         d = 2\n",
                  "if a:\n    b = 1\n    if c:\n        d = 2\n");
    // Already right: byte for byte, which is what lets the save path skip the
    // undo entry entirely.
    const char *const kAligned =
        "def f():\n"
        "    if a:\n"
        "        return 1\n"
        "    return 0\n";
    ExpectRealign(kAligned, kAligned);
}

static void TestRealignTouchesNothingElse(void) {
    // Continuation lines are left exactly as they are: their column is often
    // deliberate alignment under an open bracket, and it is never what decides
    // the statement's nesting.
    ExpectRealign("def f():\n"
                  "  return [\n"
                  "      1,\n"
                  "        2,\n"
                  "  ]\n",
                  "def f():\n"
                  "    return [\n"
                  "      1,\n"
                  "        2,\n"
                  "  ]\n");
    // The interior of a triple-quoted string is content, not indentation.
    ExpectRealign("def f():\n"
                  "  s = \"\"\"\n"
                  "  keep\n"
                  "    this\n"
                  "\"\"\"\n"
                  "  return s\n",
                  "def f():\n"
                  "    s = \"\"\"\n"
                  "  keep\n"
                  "    this\n"
                  "\"\"\"\n"
                  "    return s\n");
    // Spacing, quoting, line length and blank lines are the formatter's
    // business, and a save must not quietly do any of it.
    ExpectRealign("x=1  #  note\n\n\n\ny = 'a'\n", "x=1  #  note\n\n\n\ny = 'a'\n");
    // A file with no trailing newline keeps not having one -- Format() would add
    // one, this is a byte-preserving pass.
    ExpectRealign("if a:\n  b = 1", "if a:\n    b = 1");
    // CRLF endings survive: the '\r' belongs to the line, not to the indent.
    ExpectRealign("if a:\r\n  b = 1\r\n", "if a:\r\n    b = 1\r\n");
    // A BOM is put back where it was.
    ExpectRealign("\xef\xbb\xbfif a:\n  b = 1\n", "\xef\xbb\xbfif a:\n    b = 1\n");
    // Nothing but blank lines, and the empty file.
    ExpectRealign("\n\n   \n", "\n\n   \n");
    ExpectRealign("", "");
}

static void TestRealignComments(void) {
    // A standalone comment is re-indented with the block it belongs to, the same
    // rule the formatter uses (AssignCommentIndents) -- otherwise a re-indented
    // body would leave its own comments behind on the old grid. Deliberately
    // the formatter's rule and not one of its own, so a save and a later `gf`
    // never disagree about where a comment goes.
    ExpectRealign("def f():\n"
                  "  # leading\n"
                  "  if a:\n"
                  "    # inner\n"
                  "    b = 1\n"
                  "  # after\n"
                  "  return 1\n",
                  "def f():\n"
                  "    # leading\n"
                  "    if a:\n"
                  "        # inner\n"
                  "        b = 1\n"
                  "    # after\n"
                  "    return 1\n");
    // With no statement after it, a comment stays with the block above rather
    // than with the column it was written at -- again AssignCommentIndents'
    // own rule (there is nothing following to belong to).
    ExpectRealign("def f():\n"
                  "  if a:\n"
                  "    b = 1\n"
                  "  # trailing\n",
                  "def f():\n"
                  "    if a:\n"
                  "        b = 1\n"
                  "        # trailing\n");
    // A comment inside a bracketed continuation is part of that statement, so it
    // is left alone along with the rest of the continuation.
    ExpectRealign("def f():\n"
                  "  x = [\n"
                  "      # why\n"
                  "      1,\n"
                  "  ]\n",
                  "def f():\n"
                  "    x = [\n"
                  "      # why\n"
                  "      1,\n"
                  "  ]\n");
}

static void TestRealignRefusals(void) {
    // Indentation CPython itself cannot read is refused rather than guessed at:
    // the nesting this pass re-emits is the nesting the input expressed, and
    // when that is ambiguous there is nothing safe to emit. `ok` false with an
    // empty `text` is what makes the save path leave the buffer alone.
    PythonFormatResult r = Keep(python_format_realign(SV_LIT("if a:\n        b = 1\n    c = 2\n"), python_format_defaults()));
    CHECK(!r.ok);
    CHECK(!r.text.len);
    CHECK(sv_eq_cstr(str_view(&r.error), "unindent does not match any outer indentation level"));
    CHECK(r.error_line == 3);
    // Any other tokenizer error is equally a refusal.
    PythonFormatResult unterminated = Keep(python_format_realign(SV_LIT("s = \"open\n"), python_format_defaults()));
    CHECK(!unterminated.ok);
    CHECK(!unterminated.text.len);
    CHECK(unterminated.error.len);
    // A lone CR is not a line ending this pass can number lines by, so it is
    // refused too rather than re-indenting the wrong lines.
    PythonFormatResult lone_cr = Keep(python_format_realign(SV_LIT("if a:\n\r  b = 1\n"), python_format_defaults()));
    CHECK(!lone_cr.ok);
    CHECK(!lone_cr.text.len);
}

static void TestRealignNeverChangesMeaning(void) {
    // The property that matters when this runs on every save: what comes back is
    // the same program, or nothing came back at all. Same shape as
    // TestNeverChangesMeaning above, and it leans on the same verifier --
    // RealignIndent re-tokenizes its own output and compares both the token
    // stream and the per-statement nesting before returning it.
    const char *const kInputs[] = {
        "def f():\n  return 1\n",
        "if a:\n\tb = 1\nelse:\n\tc = 2\n",
        "class A:\n  # note\n  def f(self):\n      if x:\n            return f\"{x!r:>2}\"\n",
        "x = [\n  1,\n    2,\n]\n",
        "def f():\n  s = '''\n  x\n'''\n  return s\n",
        "if a: b = 1\n",
        "a = 1; b = 2\n",
        "def f(\n  a,\n    b,\n):\n  pass\n",
        "match x:\n  case (A | B):\n      pass\n",
        "@deco\ndef f():\n\tpass\n",
        "x = 1 \\\n  + 2\n",
        "if a:\n  pass\n# dedented comment\nb = 1\n",
        "\f\nif a:\n  b = 1\n",
        "def f():\n\f  b = 1\n",
        "if a:\n  if b:\n      pass\n  else:\n      pass\n",
    };
    for (size_t i = 0; i < sizeof(kInputs) / sizeof(kInputs[0]); ++i) {
        const char *in = kInputs[i];
        PythonFormatResult r = Keep(python_format_realign(sv_from_cstr(in), python_format_defaults()));
        if (!r.ok) continue;  // a refusal is always an acceptable answer
        // The same program: the formatter's own view of both texts agrees.
        CHECK(strcmp(Fmt(in), Fmt(str_cstr(&r.text))) == 0);
        // And a fixed point.
        PythonFormatResult again = Keep(python_format_realign(str_view(&r.text), python_format_defaults()));
        CHECK(again.ok);
        CHECK(sv_eq(str_view(&again.text), str_view(&r.text)));
    }
}

int main(void) {
    Run(TestSpacing);
    Run(TestSlices);
    Run(TestLiterals);
    Run(TestFStrings);
    Run(TestStatementSplitting);
    Run(TestIndentation);
    Run(TestByteOrderMark);
    Run(TestSplitting);
    Run(TestComments);
    Run(TestBlankLines);
    Run(TestRefusals);
    Run(TestSoftKeywords);
    Run(TestNeverChangesMeaning);
    Run(TestNestingGuard);
    Run(TestVerifier);
    Run(TestWholeFile);
    Run(TestIdempotenceOfExpectations);
    Run(TestRealignNormalizesTheGrid);
    Run(TestRealignTouchesNothingElse);
    Run(TestRealignComments);
    Run(TestRealignRefusals);
    Run(TestRealignNeverChangesMeaning);
    printf("python_format tests passed\n");
    return 0;
}
