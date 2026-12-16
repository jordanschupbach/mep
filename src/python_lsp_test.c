// Windowless regression tests for Python parsing and language services.
#include "python_lsp.h"
#include "python_lsp_vocab.h"
#include "test_lines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #expr, __FILE__, __LINE__);                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

// Keep borrowed names and trees alive until the end of each test.
typedef struct Case Case;
struct Case {
    Case *next;
    StrView *lines;
    PythonLspDocument doc;
    PythonTreeDiagnostics diagnostics;
    PythonCompletions completions;
    PythonReferences references;
    PythonSemanticTokens semantic;
    PythonSignature signature;
    PythonSymbols symbols;
    PythonFolds folds;
    Str text;
};
static Case *cases;
static Case *analyze(Lines src) {
    Case *c = calloc(1, sizeof(*c));
    CHECK(c);
    c->next = cases;
    cases = c;
    c->lines = test_line_views(src);
    python_lsp_document_init(&c->doc, (PythonLspSource){c->lines, src.len});
    return c;
}
static void clear_cases(void) {
    while (cases) {
        Case *c = cases;
        cases = c->next;
        python_lsp_tree_diagnostics_free(&c->diagnostics);
        python_lsp_completions_free(&c->completions);
        python_lsp_references_free(&c->references);
        python_semantic_tokens_free(&c->semantic);
        python_lsp_signature_free(&c->signature);
        python_lsp_symbols_free(&c->symbols);
        python_lsp_folds_free(&c->folds);
        str_free(&c->text);
        python_lsp_document_free(&c->doc);
        free(c->lines);
        free(c);
    }
}
static PythonLexResult parse_lines(Lines src) {
    return analyze(src)->doc.parse.lex;
}
static PythonTreeDiagnostics diagnostics(Lines src, StrView file, int limit) {
    Case *c = analyze(src);
    c->diagnostics = python_lsp_diagnostics(c->doc.source, &c->doc.parse, &c->doc.analysis, file, limit);
    return c->diagnostics;
}
static PythonTreeDiagnostics lint(Lines src) {
    return diagnostics(src, SV_LIT(""), 0);
}
static size_t count_code(PythonTreeDiagnostics ds, const char *code) {
    size_t n = 0;
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) n++;
    return n;
}
static bool reports(Lines src, const char *code) {
    return count_code(lint(src), code) > 0;
}
static PythonTreeDiagnostic find_code(PythonTreeDiagnostics ds, const char *code) {
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) return ds.items[i];
    fprintf(stderr, "Missing diagnostic %s\n", code);
    abort();
}
static bool offers(PythonCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (sv_eq_cstr(str_view(&items.items[i].label), label)) return true;
    return false;
}
static PythonCompletions completions(Lines src, int line, int col, PythonCompletionOptions opts) {
    if (line < 0 || (size_t)line >= src.len) return (PythonCompletions){0};
    Case *c = analyze(src);
    c->completions =
        python_lsp_completions(c->doc.source, &c->doc.parse, &c->doc.analysis, (PythonPosition){line, col}, &opts);
    return c->completions;
}
static PythonCompletions complete(Lines src, int line, int col) {
    return completions(src, line, col, (PythonCompletionOptions){0});
}
static PythonHover hover(Lines src, int line, int col) {
    Case *c = analyze(src);
    PythonHover h = python_lsp_hover(c->doc.source, &c->doc.parse, &c->doc.analysis, (PythonPosition){line, col});
    c->text = h.text;
    return h;
}
static StrView qualified(Lines src, int line, int col, PythonExternalReturnType lookup) {
    Case *c = analyze(src);
    c->text = python_lsp_qualified_name_at(&c->doc.analysis, &c->doc.parse, (PythonPosition){line, col}, lookup, NULL);
    return str_view(&c->text);
}
static StrView import_target(Lines src, int line, int col) {
    Case *c = analyze(src);
    c->text = python_lsp_import_target(c->doc.parse.module, c->lines, src.len, (PyPos){line, col});
    return str_view(&c->text);
}
static PythonDefinition definition(Lines src, int line, int col) {
    Case *c = analyze(src);
    PythonDefinition def =
        python_lsp_definition(&c->doc.analysis, &c->doc.parse, (PythonPosition){line, col}, SV_LIT(""), false);
    c->text = def.path;
    return def;
}
static PythonReferences references(Lines src, int line, int col) {
    Case *c = analyze(src);
    c->references = python_lsp_references(&c->doc.analysis, &c->doc.parse, (PythonPosition){line, col});
    return c->references;
}
static PythonSemanticTokens semantic(Lines src) {
    Case *c = analyze(src);
    c->semantic = python_semantic_tokens(c->lines, src.len);
    return c->semantic;
}
static PythonSymbols symbols(Lines src) {
    Case *c = analyze(src);
    c->symbols = python_lsp_symbols(c->doc.source, c->doc.parse.module);
    return c->symbols;
}
static bool has_symbol(PythonSymbols syms, const char *name) {
    for (size_t i = 0; i < syms.len; i++)
        if (sv_eq_cstr(syms.items[i].name, name)) return true;
    return false;
}
static PythonSymbol find_symbol(PythonSymbols syms, const char *name) {
    for (size_t i = 0; i < syms.len; i++)
        if (sv_eq_cstr(syms.items[i].name, name)) return syms.items[i];
    fprintf(stderr, "Missing symbol %s\n", name);
    abort();
}
static PythonFolds folds_for(Lines src) {
    Case *c = analyze(src);
    c->folds = python_lsp_folds(&c->doc.parse);
    return c->folds;
}
static PythonSignature signature(Lines src, int line, int col) {
    Case *c = analyze(src);
    c->signature = python_lsp_signature(&c->doc.analysis, &c->doc.parse.lex.tokens, (PythonPosition){line, col});
    return c->signature;
}

static Str last_query;
static int queries;
static bool numpy_members(const void *ctx, StrView name, PythonCompletionOffer offer, void *out) {
    (void)ctx;
    queries++;
    str_set(&last_query, name);
    if (!sv_eq_cstr(name, "numpy") && !sv_eq_cstr(name, "numpy.random")) return false;
    offer(out, SV_LIT("array"), 3, SV_LIT("(object)"), SV_LIT("Create an array."));
    offer(out, SV_LIT("random"), 9, SV_LIT("module"), SV_LIT(""));
    offer(out, SV_LIT("_private"), 6, SV_LIT("int"), SV_LIT(""));
    return true;
}
static bool modules(const void *ctx, StrView name, PythonCompletionOffer offer, void *out) {
    (void)ctx;
    str_set(&last_query, name);
    if (!name.len) {
        offer(out, SV_LIT("numpy"), 9, SV_LIT("package"), SV_LIT(""));
        offer(out, SV_LIT("_distutils_hack"), 9, SV_LIT("module"), SV_LIT(""));
    } else if (sv_eq_cstr(name, "numpy"))
        offer(out, SV_LIT("linalg"), 9, SV_LIT("package"), SV_LIT(""));
    else
        return false;
    return true;
}
static bool axes_members(const void *ctx, StrView name, PythonCompletionOffer offer, void *out) {
    (void)ctx;
    if (!sv_eq_cstr(name, "matplotlib.axes.Axes") && !sv_eq_cstr(name, "library.Axes")) return false;
    offer(out, SV_LIT("set_title"), 2, SV_LIT("(label)"), SV_LIT("Set a title."));
    return true;
}
static PythonType factory_type(const void *ctx, StrView name) {
    (void)ctx;
    queries++;
    PythonType type = {0};
    if (sv_eq_cstr(name, "library.make")) {
        python_type_append_element(&type)->qualified_name = str_from_cstr("library.Figure");
        python_type_append_element(&type)->qualified_name = str_from_cstr("library.Axes");
    } else if (sv_eq_cstr(name, "library.Axes"))
        type.qualified_name = str_from(name);
    return type;
}
static PythonType hyper_type(const void *ctx, StrView name) {
    (void)ctx;
    PythonType type = {0};
    if (sv_eq_cstr(name, "pkg.ext.HyperDual") || sv_starts_with(name, SV_LIT("pkg._ext.HyperDual.")))
        type.qualified_name = str_from_cstr("pkg._ext.HyperDual");
    return type;
}
static PythonType dual_type(const void *ctx, StrView name) {
    if (sv_eq_cstr(name, "pkg.ext.Dual")) return (PythonType){.qualified_name = str_from_cstr("pkg._ext.Dual")};
    return hyper_type(ctx, name);
}
static StrView param_type(const char *calls) {
    return qualified(LINES("from pkg import ext as dm", "def f(x0):", "    x0.add(x0)", calls), 2, 8, dual_type);
}
static StrView returned(Lines body) {
    const char **lines = calloc(body.len + 3, sizeof(*lines));
    CHECK(lines);
    lines[0] = "from pkg import ext as dm";
    lines[1] = "def g(c):";
    for (size_t i = 0; i < body.len; i++)
        lines[i + 2] = body.items[i];
    lines[body.len + 2] = "g(1).add(1)";
    StrView value = qualified((Lines){lines, body.len + 3}, (int)body.len + 2, 6, dual_type);
    free(lines);
    return value;
}

static StrView symbol_detail(PythonSymbol s) {
    return str_view(&s.detail);
}

// --- Tokenizer and parser ---------------------------------------------

static void TestTokenizer(void) {
    // Indentation is structure: the tokenizer must synthesize the
    // INDENT/DEDENT pair the grammar hangs everything else off.

    PythonLexResult lex =
        python_tokenize((StrView[]){SV_LIT("if x:"), SV_LIT("    y = 1"), SV_LIT("z = 2")}, 3, false, false, false);
    CHECK(!lex.errors.len);
    size_t indents = 0, dedents = 0;
    for (size_t i = 0; i < lex.tokens.len; i++) {
        if (lex.tokens.items[i].kind == PY_TOKEN_INDENT) indents++;
        if (lex.tokens.items[i].kind == PY_TOKEN_DEDENT) dedents++;
    }
    python_lex_result_free(&lex);

    CHECK(indents == 1);
    CHECK(dedents == 1);

    // A blank line and a comment line inside a suite must not close it.
    CHECK(parse_lines(LINES("def f():", "    a = 1", "", "    # note", "    return a")).errors.len == 0);

    // Implicit line joining inside brackets, explicit joining with a
    // backslash: neither ends the logical line.
    CHECK(parse_lines(LINES("x = [1,", "     2,", "     3]")).errors.len == 0);
    CHECK(parse_lines(LINES("x = 1 + \\", "    2")).errors.len == 0);

    // Strings: every prefix, both quote styles, and triple quotes that
    // swallow newlines whole.
    CHECK(parse_lines(LINES("a = r'\\d+'", "b = b\"bytes\"", "c = rb'raw'", "d = f\"{a}\"", "e = u'u'")).errors.len ==
          0);
    CHECK(parse_lines(LINES("s = '''", "spanning", "lines'''", "t = 1")).errors.len == 0);
    CHECK(parse_lines(LINES("s = 'unterminated")).errors.len == 1);
    CHECK(!strcmp(parse_lines(LINES("s = 'unterminated")).errors.items[0].code, "unterminated-string"));
    CHECK(!strcmp(parse_lines(LINES("s = '''never closed")).errors.items[0].code, "unterminated-string"));
    // A quote inside a replacement field is a nested literal (PEP 701),
    // not the end of the f-string.
    CHECK(parse_lines(LINES("x = f'{d['key']} tail'")).errors.len == 0);
    CHECK(parse_lines(LINES("x = f'{f' {inner}' if inner else ''} tail'")).errors.len == 0);

    // Numbers, including the ones that are not numbers at all.
    CHECK(
        parse_lines(LINES("a = 0xFF", "b = 0o17", "c = 0b1010", "d = 1_000_000", "e = 1.5e-3", "f = 3j")).errors.len ==
        0);
    CHECK(!strcmp(parse_lines(LINES("x = 0x")).errors.items[0].code, "invalid-number"));
    CHECK(!strcmp(parse_lines(LINES("x = 123abc")).errors.items[0].code, "invalid-number"));

    // Brackets, tabs and stray characters.
    CHECK(!strcmp(parse_lines(LINES("x = (1, 2")).errors.items[0].code, "unclosed-bracket"));
    CHECK(!strcmp(parse_lines(LINES("x = [1, 2)")).errors.items[0].code, "mismatched-bracket"));
    CHECK(!strcmp(parse_lines(LINES("x = 1 $ 2")).errors.items[0].code, "invalid-character"));
    CHECK(!strcmp(parse_lines(LINES("if x:", "    a = 1", "  b = 2")).errors.items[0].code, "bad-dedent"));

    // A token's span is what every squiggle is drawn from, so it has to
    // be exact.
    const PythonLexResult parsed = parse_lines(LINES("value = 42"));
    CHECK(parsed.tokens.items[0].kind == PY_TOKEN_NAME);
    CHECK(parsed.tokens.items[0].start.col == 0);
    CHECK(parsed.tokens.items[0].end.col == 5);
}

static void TestParserCoverage(void) {
    // Everything in this list is legal Python that a parser written from
    // the 3.8-era grammar would reject; each one earned its place by
    // being found in real code.
    const Lines modern = LINES(
        "from __future__ import annotations", "import asyncio", "", "type Alias = list[int]", "",
        "async def fetch(url: str, *, timeout: float = 1.0) -> bytes:", "    async with open(url) as f:",
        "        async for chunk in f:", "            await asyncio.sleep(0)", "    return b''", "",
        "def positional(a, b, /, c, *args, d=1, **kwargs):", "    return a, b, c, d, args, kwargs", "",
        "def matcher(command):", "    match command.split():", "        case [action]:", "            return action",
        "        case [action, obj] if obj:", "            return action, obj",
        "        case {'key': value, **rest}:", "            return value, rest",
        "        case Point(x=0, y=0) | None:", "            return None", "        case _:", "            return None",
        "", "def walrus(items):", "    if (n := len(items)) > 3:", "        return n",
        "    return [y for x in items if (y := x) is not None]", "", "class Point:", "    x: int = 0", "    y: int = 0",
        "", "def groups():", "    try:", "        pass", "    except* ValueError:", "        pass",
        "    with (open('a') as a, open('b') as b):", "        return a, b", "", "lam = lambda a, *, b=2: a + b",
        "cond = 1 if lam else 2", "sliced = [1, 2, 3][::2]", "nested = {k: [v for v in range(3)] for k in 'ab'}",
        "starred = [*sliced, *[1]]", "chained = 0 < len(sliced) <= 3", );
    const PythonLexResult parsed = parse_lines(modern);
    for (size_t j = 0; j < parsed.errors.len; j++) {
        const PythonLexError e = parsed.errors.items[j];
        fprintf(stderr, "unexpected parse error %d:%d %s: %s\n", e.start.line + 1, e.start.col, e.code,
                str_cstr(&e.message));
    }
    CHECK(parsed.errors.len == 0);
    CHECK(lint(modern).len == 0 || !count_code(lint(modern), "undefined-name"));

    // Python 2 gets told what it is, rather than a generic "invalid
    // syntax" -- the file it comes from is usually Python 2 throughout.
    CHECK(!strcmp(parse_lines(LINES("print 'hello'")).errors.items[0].code, "python2-print"));
    CHECK(!strcmp(parse_lines(LINES("try:", "    pass", "except ValueError, e:", "    pass")).errors.items[0].code,
                  "python2-except"));
    CHECK(!strcmp(parse_lines(LINES("x = 1 <> 2")).errors.items[0].code, "python2-ne"));
    CHECK(!strcmp(parse_lines(LINES("x = 10L")).errors.items[0].code, "python2-long"));
    // ... but Python 3.14's unparenthesized except list, which is spelled
    // the same way, is not Python 2.
    CHECK(parse_lines(LINES("try:", "    pass", "except ValueError, TypeError:", "    pass")).errors.len == 0);
    // `print(...)` and `match`/`type` as ordinary names stay ordinary.
    CHECK(parse_lines(LINES("print('hello')")).errors.len == 0);
    CHECK(parse_lines(LINES("match = re.match(p, s)", "type = 'a'", "case = 1")).errors.len == 0);

    // Recovery: a broken line must not cost the rest of the file.
    const PythonLexResult broken = parse_lines(
        LINES("def good():", "    return 1", "", "def bad(:", "    pass", "", "def also_good():", "    return 2"));
    CHECK(broken.errors.len != 0);
    CHECK(has_symbol(symbols(LINES("def good():", "    return 1", "", "def bad(:", "    pass", "",
                                   "def also_good():", "    return 2")),
                     "also_good"));

    // Pathological nesting is bounded rather than fatal.
    char deep[405] = "x = ";
    memset(deep + 4, '(', 400);
    CHECK(parse_lines(LINES(deep)).errors.len);
}

// --- Diagnostics ------------------------------------------------------

static void TestSyntaxDiagnostics(void) {
    // The bracket is the real mistake here, and it is what gets
    // reported -- the parser keeps one error per line, so the cascade of
    // complaints about the tokens after it stays out of the way.
    CHECK(reports(LINES("def f(:", "    pass"), "unclosed-bracket"));
    CHECK(reports(LINES("from os import"), "expected-name"));
    CHECK(count_code(lint(LINES("def f(:", "    pass")), "unclosed-bracket") == 1);
    CHECK(reports(LINES("if True:", "pass"), "expected-block"));
    CHECK(reports(LINES("try:", "    pass"), "try-without-except"));
    CHECK(reports(LINES("try:", "    pass", "except:", "    pass", "except ValueError:", "    pass"),
                  "except-after-bare"));
    // Both halves of a syntax error report at the error, and the
    // scope-derived checks stand down until the file parses -- a
    // half-typed line must not produce a screenful of undefined names.
    const PythonTreeDiagnostics mid_edit = lint(LINES("import os", "def f(:", "    return os.sep", "bogus_name"));
    CHECK(mid_edit.len != 0);
    CHECK(!count_code(mid_edit, "undefined-name"));
    CHECK(!count_code(mid_edit, "unused-import"));
}

static void TestUndefinedName(void) {
    CHECK(reports(LINES("x = undefined_thing"), "undefined-name"));
    CHECK(reports(LINES("def f():", "    return missing"), "undefined-name"));
    // Order does not matter at module level, and builtins are defined.
    CHECK(!reports(LINES("def f():", "    return helper()", "", "def helper():", "    return 1"), "undefined-name"));
    CHECK(!reports(LINES("print(len([1]), OSError, __name__, __file__)"), "undefined-name"));
    // Every binding form has to count as one.
    CHECK(!reports(LINES("import os", "print(os.sep)"), "undefined-name"));
    CHECK(!reports(LINES("from os import sep", "print(sep)"), "undefined-name"));
    CHECK(!reports(LINES("for item in []:", "    print(item)"), "undefined-name"));
    CHECK(!reports(LINES("with open('f') as fh:", "    print(fh)"), "undefined-name"));
    CHECK(!reports(LINES("try:", "    pass", "except OSError as err:", "    print(err)"), "undefined-name"));
    CHECK(!reports(LINES("print([y for y in range(3)])"), "undefined-name"));
    CHECK(!reports(LINES("def f(a, b=1, *rest, c, **kw):", "    return a, b, rest, c, kw"), "undefined-name"));
    CHECK(!reports(LINES("def f():", "    global counter", "    counter = 1", "", "def g():", "    return counter"),
                   "undefined-name"));
    CHECK(!reports(LINES("lam = lambda v: v + 1"), "undefined-name"));
    CHECK(!reports(LINES("def f(x):", "    match x:", "        case [a, b]:", "            return a + b"),
                   "undefined-name"));
    CHECK(!reports(LINES("import os", "name = f'{os.sep}'"), "undefined-name"));
    // A class body's names are visible to the body, not to methods
    // nested in it -- and a comprehension in a class body reads its
    // first iterable in the class scope, which is the only way it can
    // see a class variable at all.
    CHECK(reports(LINES("class C:", "    size = 1", "    def m(self):", "        return size"), "undefined-name"));
    CHECK(!reports(LINES("class C:", "    names = ['a']", "    upper = [n.upper() for n in names]"), "undefined-name"));
    // A star import makes the module's namespace unknowable, so the
    // check switches itself off rather than guessing.
    CHECK(!reports(LINES("from os.path import *", "print(join('a', 'b'))"), "undefined-name"));
    CHECK(reports(LINES("from os.path import *", "print(join('a', 'b'))"), "star-import"));
    // So does anything that writes the namespace at run time.
    CHECK(!reports(LINES("globals().update({'x': 1})", "print(x)"), "undefined-name"));
    // A string annotation is a forward reference, not a claim that the
    // name exists -- `Literal["w"]` would otherwise invent one.
    CHECK(!reports(LINES("from typing import Literal", "def f(mode: Literal['w']) -> None:", "    return None"),
                   "undefined-name"));
    CHECK(!reports(LINES("from mod import Node", "def f(n: 'Node') -> 'Node':", "    return n"), "unused-import"));
}

static void TestUnusedBindings(void) {
    CHECK(reports(LINES("import os"), "unused-import"));
    CHECK(reports(LINES("from os import sep"), "unused-import"));
    CHECK(!reports(LINES("import os", "print(os.sep)"), "unused-import"));
    // `import os.path` binds `os`, so using `os` uses the import.
    CHECK(!reports(LINES("import os.path", "print(os.path.sep)"), "unused-import"));
    CHECK(!reports(LINES("import numpy as np", "print(np)"), "unused-import"));
    // The conventions that make an unused import deliberate.
    CHECK(!reports(LINES("from __future__ import annotations"), "unused-import"));
    CHECK(!reports(LINES("import os", "__all__ = ['os']"), "unused-import"));
    CHECK(!count_code(diagnostics(LINES("from .core import Engine"), SV_LIT("__init__.py"), 0), "unused-import"));

    CHECK(reports(LINES("def f():", "    total = 1", "    return 2"), "unused-variable"));
    CHECK(!reports(LINES("def f():", "    total = 1", "    return total"), "unused-variable"));
    CHECK(!reports(LINES("total = 1"), "unused-variable")); // module level is a namespace, not a scratchpad
    CHECK(!reports(LINES("def f():", "    _unused = 1", "    return 2"), "unused-variable"));
    CHECK(!reports(LINES("def f(pair):", "    a, b = pair", "    return b"), "unused-variable"));
    CHECK(!reports(LINES("def f(x):", "    if x:", "        n = 1", "    else:", "        n = 2", "    return n"),
                   "unused-variable"));
    CHECK(!reports(LINES("def f():", "    global cache", "    cache = 1"), "unused-variable"));
    CHECK(!reports(LINES("def f(x):", "    x += 1", "    return x"), "unused-variable"));
}

static void TestRedefinition(void) {
    CHECK(reports(LINES("def f():", "    pass", "", "def f():", "    pass"), "redefinition"));
    CHECK(reports(LINES("import json", "import json"), "redefinition"));
    CHECK(!reports(LINES("def f():", "    pass", "", "print(f)", "", "def f():", "    pass"), "redefinition"));
    // The shapes that redefine a name on purpose.
    CHECK(!reports(LINES("try:", "    import ujson as json", "except ImportError:", "    import json", "print(json)"),
                   "redefinition"));
    CHECK(!reports(LINES("import os", "import os.path", "print(os.path)"), "redefinition"));
    CHECK(!reports(LINES("class C:", "    @property", "    def v(self):", "        return 1", "", "    @v.setter",
                         "    def v(self, x):", "        pass"),
                   "redefinition"));
    CHECK(!reports(LINES("from typing import overload", "@overload", "def f(x: int) -> int: ...", "@overload",
                         "def f(x: str) -> str: ...", "def f(x):", "    return x"),
                   "redefinition"));
    CHECK(!reports(LINES("x = 1", "x = 2"), "redefinition")); // a variable is not a definition
}

static void TestIdiomDiagnostics(void) {
    CHECK(reports(LINES("def f(items=[]):", "    return items"), "mutable-default"));
    CHECK(reports(LINES("def f(items=dict()):", "    return items"), "mutable-default"));
    CHECK(!reports(LINES("def f(items=None):", "    return items"), "mutable-default"));
    CHECK(!reports(LINES("def f(items=()):", "    return items"), "mutable-default"));

    CHECK(reports(LINES("x = 1", "if x is 'a':", "    pass"), "is-literal"));
    CHECK(reports(LINES("x = 1", "if x is 3:", "    pass"), "is-literal"));
    CHECK(!reports(LINES("x = 1", "if x is None:", "    pass"), "is-literal"));
    CHECK(reports(LINES("x = 1", "if x == None:", "    pass"), "compare-to-singleton"));
    CHECK(!reports(LINES("x = 1", "if x == 3:", "    pass"), "compare-to-singleton"));
    CHECK(reports(LINES("x = 1", "if type(x) == type(1):", "    pass"), "type-comparison"));

    CHECK(reports(LINES("try:", "    pass", "except:", "    pass"), "bare-except"));
    CHECK(!reports(LINES("try:", "    pass", "except Exception:", "    pass"), "bare-except"));
    CHECK(reports(LINES("try:", "    pass", "except OSError:", "    pass", "except OSError:", "    pass"),
                  "duplicate-except"));

    CHECK(reports(LINES("x = 1", "assert (x, 'message')"), "assert-tuple"));
    CHECK(!reports(LINES("x = 1", "assert x, 'message'"), "assert-tuple"));

    CHECK(reports(LINES("d = {'a': 1, 'a': 2}"), "duplicate-key"));
    CHECK(!reports(LINES("d = {'a': 1, 'b': 2}"), "duplicate-key"));
    CHECK(!reports(LINES("k = 'a'", "d = {k: 1, 'a': 2}"), "duplicate-key"));

    CHECK(reports(LINES("def f(a, a):", "    return a"), "duplicate-param"));
    CHECK(reports(LINES("def f():", "    return 1", "    print('dead')"), "unreachable"));
    CHECK(!reports(LINES("def f(x):", "    if x:", "        return 1", "    return 2"), "unreachable"));

    CHECK(reports(LINES("x = f''"), "f-string-without-placeholders"));
    CHECK(!reports(LINES("x = 1", "y = f'{x}'"), "f-string-without-placeholders"));

    CHECK(reports(LINES("def f():", "    raise NotImplemented"), "raise-not-implemented"));
    CHECK(!reports(LINES("def f():", "    raise NotImplementedError"), "raise-not-implemented"));

    CHECK(reports(LINES("def f(a, b):", "    a == b"), "no-effect"));
    CHECK(!reports(LINES("def f(a):", "    a.method()"), "no-effect"));
    CHECK(!reports(LINES("def f():", "    '''A docstring is not a dead expression.'''", "    ..."), "no-effect"));
    // The pytest idiom whose whole point is an expression that raises.
    CHECK(!reports(LINES("import pytest", "def test(a, b):", "    with pytest.raises(TypeError):", "        a + b"),
                   "no-effect"));

    CHECK(reports(LINES("def f():", "    try:", "        return 1", "    finally:", "        return 2"),
                  "return-in-finally"));
    CHECK(reports(LINES("list = [1]", "print(list)"), "shadow-builtin"));
    CHECK(!reports(LINES("class C:", "    def print(self):", "        pass"), "shadow-builtin"));
    CHECK(reports(LINES("l = 1", "print(l)"), "ambiguous-name"));
}

static void TestStructuralDiagnostics(void) {
    CHECK(reports(LINES("return 1"), "return-outside-function"));
    CHECK(reports(LINES("yield 1"), "yield-outside-function"));
    CHECK(reports(LINES("break"), "outside-loop"));
    CHECK(reports(LINES("nonlocal x"), "nonlocal-at-module"));
    CHECK(reports(LINES("def f():", "    await g()"), "await-outside-async"));
    CHECK(!reports(LINES("async def f():", "    await g()"), "await-outside-async"));
    CHECK(!reports(LINES("def f():", "    for i in range(3):", "        break", "    return i"), "outside-loop"));
    CHECK(!reports(LINES("def gen():", "    yield 1"), "yield-outside-function"));

    CHECK(reports(LINES("class C:", "    def m():", "        pass"), "no-self"));
    CHECK(!reports(LINES("class C:", "    @staticmethod", "    def m():", "        pass"), "no-self"));
    CHECK(!reports(LINES("class C:", "    def m(self):", "        pass"), "no-self"));
    CHECK(reports(LINES("class C:", "    def m(this):", "        pass"), "self-name"));
    CHECK(!reports(LINES("class C:", "    @classmethod", "    def m(cls):", "        pass"), "self-name"));
    CHECK(!reports(LINES("class C:", "    def __new__(cls):", "        pass"), "self-name"));
    CHECK(!reports(LINES("def free(value):", "    return value"), "self-name"));
    CHECK(reports(LINES("class C:", "    def __init__(self):", "        return self"), "init-returns-value"));
}

static void TestDiagnosticPositions(void) {
    const PythonTreeDiagnostics diags = lint(LINES("import os", "x = nope"));
    const PythonTreeDiagnostic undefined = find_code(diags, "undefined-name");
    CHECK(undefined.line == 1);
    CHECK(undefined.col_start == 4);
    CHECK(undefined.col_end == 8);
    CHECK(undefined.severity == PY_DIAG_ERROR);
    const PythonTreeDiagnostic unused = find_code(diags, "unused-import");
    CHECK(unused.line == 0);
    CHECK(unused.severity == PY_DIAG_WARNING);
    // Ascending order, so a client walking the list walks the file.
    for (size_t i = 1; i < diags.len; i++) {
        CHECK(diags.items[i - 1].line <= diags.items[i].line);
    }
    // The line-length hint is opt-in, and off by default.
    const Lines wide = LINES("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx = 1");
    CHECK(!reports(wide, "line-too-long"));
    CHECK(count_code(diagnostics(wide, SV_LIT(""), 20), "line-too-long"));
}

static void TestEmptyAndOddDocuments(void) {
    CHECK(lint(LINES()).len == 0);
    CHECK(lint(LINES("")).len == 0);
    CHECK(lint(LINES("", "", "")).len == 0);
    CHECK(lint(LINES("# just a comment")).len == 0);
    CHECK(symbols(LINES()).len == 0);
    CHECK(folds_for(LINES()).len == 0);
    CHECK(!hover(LINES(), 0, 0).text.len);
    (void)complete(LINES(), 0, 0); // no crash is the requirement
    CHECK(!definition(LINES(), 0, 0).found);
    CHECK(!references(LINES(), 0, 0).name.len);
    CHECK(!signature(LINES(), 0, 0).label.len);
    // Out-of-range positions are a client bug, not a server crash.
    CHECK(complete(LINES("x = 1"), 99, 0).len == 0);
    CHECK(!hover(LINES("x = 1"), 99, 99).text.len);
    CHECK(!hover(LINES("x = 1"), 0, 99).text.len);
}

// --- Completion -------------------------------------------------------

static void TestCompletion(void) {
    const Lines doc = LINES("import os",                      // 0
                            "import json",                    // 1
                            "from collections import deque",  // 2
                            "",                               // 3
                            "",                               // 4
                            "class Shape:",                   // 5
                            "    sides = 0",                  // 6
                            "",                               // 7
                            "    def __init__(self, name):",  // 8
                            "        self.name = name",       // 9
                            "",                               // 10
                            "    def area(self):",            // 11
                            "        return 0.0",             // 12
                            "",                               // 13
                            "",                               // 14
                            "def build(count):",              // 15
                            "    shapes = []",                // 16
                            "    text = 'hello'",             // 17
                            "    return shapes, text, count", // 18
    );
    // A plain prefix offers what is in scope, then builtins, then
    // keywords -- and filters on what has been typed.
    const PythonCompletions plain = complete(doc, 18, 11);
    CHECK(offers(plain, "shapes"));
    CHECK(offers(plain, "count"));
    CHECK(offers(plain, "build"));
    CHECK(offers(plain, "Shape"));
    CHECK(offers(plain, "sorted"));
    CHECK(offers(plain, "return"));
    CHECK(!offers(plain, "sides")); // a class variable is not in a function's scope

    const Lines typing = LINES("import os", "def f():", "    ret");
    const PythonCompletions filtered = complete(typing, 2, 7);
    CHECK(offers(filtered, "return"));
    CHECK(!offers(filtered, "os"));
    CHECK(filtered.items[0].replace_start == 4);
    CHECK(filtered.items[0].replace_end == 7);

    // A module's members come from the server's own table, so `os.`
    // works with no Python installed anywhere.
    const Lines module_dot = LINES("import os", "x = os.");
    const PythonCompletions members = complete(module_dot, 1, 7);
    CHECK(offers(members, "getcwd"));
    CHECK(offers(members, "environ"));
    CHECK(!offers(members, "print"));
    const Lines nested_dot = LINES("import os", "x = os.path.");
    CHECK(offers(complete(nested_dot, 1, 12), "join"));
    // A third-party module's members come from the external_members hook
    // (the server's interpreter), asked with the import's real dotted
    // path; the stdlib table never asks it, and private names wait for `_`.
    PythonCompletionOptions external = {.members = numpy_members};
    queries = 0;

    const Lines np_dot = LINES("import numpy as np", "import os", "x = np.");
    const PythonCompletions np_items = completions(np_dot, 2, 7, external);
    CHECK(offers(np_items, "array"));
    CHECK(offers(np_items, "random"));
    CHECK(!offers(np_items, "_private"));
    CHECK(queries == 1 && sv_eq_cstr(str_view(&last_query), "numpy"));
    CHECK(offers(completions(LINES("import numpy as np", "x = np._"), 1, 8, external), "_private"));
    CHECK(offers(completions(LINES("import numpy as np", "x = np.random."), 1, 14, external), "array"));
    CHECK(sv_eq_cstr(str_view(&last_query), "numpy.random"));
    queries = 0;

    CHECK(offers(completions(LINES("import os", "x = os."), 1, 7, external), "getcwd"));
    CHECK(!queries);
    // No answer from the hook keeps the "names this file already uses" fallback.
    CHECK(offers(completions(LINES("import pandas as pd", "pd.read_csv('a')", "pd."), 2, 3, external), "read_csv"));

    // Module names beyond the stdlib table come from external_modules:
    // "" for top-level modules, the package for `import numpy.<here>`.
    external.modules = modules;

    const PythonCompletions import_items = completions(LINES("import "), 0, 7, external);
    CHECK(offers(import_items, "numpy"));
    CHECK(offers(import_items, "itertools")); // the stdlib table still answers
    CHECK(!offers(import_items, "_distutils_hack"));
    CHECK(offers(completions(LINES("import nu"), 0, 9, external), "numpy"));
    CHECK(offers(completions(LINES("import numpy."), 0, 13, external), "linalg"));
    CHECK(sv_eq_cstr(str_view(&last_query), "numpy"));
    CHECK(offers(completions(LINES("import os, numpy.li"), 0, 19, external), "linalg"));
    CHECK(offers(completions(LINES("from numpy.l"), 0, 12, external), "linalg"));
    CHECK(offers(completions(LINES("from nu"), 0, 7, external), "numpy"));
    // `from numpy import <here>`: members and submodules both.
    const PythonCompletions from_numpy = completions(LINES("from numpy import "), 0, 18, external);
    CHECK(offers(from_numpy, "array"));
    CHECK(offers(from_numpy, "linalg"));
    // `import numpy as <here>` is naming an alias: nothing to offer.
    CHECK(completions(LINES("import numpy as n"), 0, 17, external).len == 0);

    const Lines from_import = LINES("from json import ");
    CHECK(offers(complete(from_import, 0, 17), "dumps"));
    const Lines import_line = LINES("import ");
    CHECK(offers(complete(import_line, 0, 7), "itertools"));

    // `self.` sees the class's own members and its bases'.
    const Lines self_dot = LINES("class Base:", "    def shared(self):", "        pass", "",
                                 "class C(Base):", "    def __init__(self):", "        self.field = 1", "",
                                 "    def m(self):", "        return self.");
    const PythonCompletions self_members = complete(self_dot, 9, 20);
    CHECK(offers(self_members, "field"));
    CHECK(offers(self_members, "m"));
    CHECK(offers(self_members, "shared"));

    // A local whose type is obvious from its assignment gets that type's
    // methods.
    const Lines str_dot = LINES("def f():", "    text = 'hello'", "    return text.");
    CHECK(offers(complete(str_dot, 2, 16), "upper"));
    const Lines instance_dot =
        LINES("class C:", "    def m(self):", "        pass", "", "def f():", "    c = C()", "    return c.");
    CHECK(offers(complete(instance_dot, 6, 13), "m"));

    // Context-specific lists.
    CHECK(offers(complete(LINES("raise "), 0, 6), "ValueError"));
    CHECK(offers(complete(LINES("class C:", "    def "), 1, 8), "__init__"));
    CHECK(offers(complete(LINES("@"), 0, 1), "property"));

    // Prose is not code.
    CHECK(complete(LINES("x = 1  # a comment about x"), 0, 20).len == 0);
    CHECK(complete(LINES("x = 'some string value'"), 0, 14).len == 0);
    // ... but an f-string's replacement field is.
    const Lines fstring = LINES("value = 1", "text = f'{val}'");
    CHECK(offers(complete(fstring, 1, 13), "value"));

    // Every item is single-line: mep's client splices insert_text into
    // one buffer line (see python_lsp.h).
    for (size_t j = 0; j < plain.len; j++) {
        const PythonCompletion item = plain.items[j];
        CHECK(!strchr(str_cstr(&item.insert_text), '\n'));
        CHECK(item.label.len != 0);
    }
}

// --- Hover ------------------------------------------------------------

static void TestHover(void) {
    const Lines doc = LINES("import os",                             // 0
                            "",                                      // 1
                            "",                                      // 2
                            "def greet(name, punctuation='!'):",     // 3
                            "    \"\"\"Say hello to someone.\"\"\"", // 4
                            "    return 'hi ' + name + punctuation", // 5
                            "",                                      // 6
                            "",                                      // 7
                            "class Greeter:",                        // 8
                            "    \"\"\"Greets people.\"\"\"",        // 9
                            "",                                      // 10
                            "    def __init__(self):",               // 11
                            "        self.count = 0",                // 12
                            "",                                      // 13
                            "",                                      // 14
                            "message = greet('world')",              // 15
                            "path = os.sep",                         // 16
    );
    const PythonHover fn = hover(doc, 15, 11);
    CHECK(fn.text.len);
    CHECK(strstr(str_cstr(&fn.text), "def greet(name, punctuation='!')"));
    CHECK(strstr(str_cstr(&fn.text), "Say hello to someone."));
    CHECK(fn.line == 15);
    CHECK(fn.col_start == 10);
    CHECK(fn.col_end == 15);

    const PythonHover param = hover(doc, 5, 22);
    CHECK(param.text.len);
    CHECK(strstr(str_cstr(&param.text), "parameter name"));

    const PythonHover cls = hover(LINES("class C:", "    pass", "x = C()"), 2, 4);
    CHECK(cls.text.len);
    CHECK(strstr(str_cstr(&cls.text), "class C"));

    // A builtin, a keyword and a module member all answer from the
    // server's own tables.
    const PythonHover builtin = hover(LINES("x = len([1])"), 0, 5);
    CHECK(builtin.text.len);
    CHECK(strstr(str_cstr(&builtin.text), "len"));
    const PythonHover keyword = hover(LINES("def f():", "    return 1"), 1, 6);
    CHECK(keyword.text.len);
    CHECK(strstr(str_cstr(&keyword.text), "keyword"));
    const PythonHover member = hover(doc, 16, 11);
    CHECK(member.text.len);

    const Lines rich = LINES("def document(value):", "    \"\"\"A summary.", "", "    Parameters", "    ----------",
                             "    value : int", "        An indented parameter description.", "", "    - First item.",
                             "      - Nested item.", "", "    Examples", "    --------", "    >>> document(42)",
                             "    42", "    \"\"\"", "    return value", "document(1)", );
    const PythonHover full_doc = hover(rich, 17, 4);
    CHECK(full_doc.text.len);
    CHECK(strstr(str_cstr(&full_doc.text), "Parameters\n----------\nvalue : int\n    An indented"));
    CHECK(strstr(str_cstr(&full_doc.text), "- First item.\n  - Nested item."));
    CHECK(strstr(str_cstr(&full_doc.text), ">>> document(42)\n42"));

    // Nothing to say is said with silence, not with a guess.
    CHECK(!hover(LINES("x = 1  # comment"), 0, 12).text.len);
    CHECK(!hover(LINES("import mystery", "mystery.thing"), 1, 10).text.len);
}

static void TestQualifiedName(void) {
    const Lines doc = LINES("import numpy as np",            // 0
                            "import matplotlib.pyplot",      // 1
                            "from scipy import stats as st", // 2
                            "from .local import helper",     // 3
                            "x = np.linalg.norm(v)",         // 4
                            "matplotlib.pyplot.plot(x)",     // 5
                            "st.norm",                       // 6
                            "helper()",                      // 7
                            "y = 1",                         // 8
                            "y.real",                        // 9
                            "np.zeros(3).shape",             // 10
                            "s = 'np.array'",                // 11
    );
    CHECK(sv_eq_cstr(qualified(doc, 4, 5, NULL), "numpy"));
    CHECK(sv_eq_cstr(qualified(doc, 4, 9, NULL), "numpy.linalg"));
    CHECK(sv_eq_cstr(qualified(doc, 4, 15, NULL), "numpy.linalg.norm"));
    CHECK(sv_eq_cstr(qualified(doc, 5, 20, NULL), "matplotlib.pyplot.plot"));
    CHECK(sv_eq_cstr(qualified(doc, 5, 2, NULL), "matplotlib"));
    CHECK(sv_eq_cstr(qualified(doc, 6, 4, NULL), "scipy.stats.norm"));
    CHECK(sv_eq_cstr(qualified(doc, 0, 8, NULL), "numpy"));
    CHECK(sv_eq_cstr(qualified(doc, 0, 16, NULL), "numpy")); // the `as` name has its own span
    CHECK(sv_eq_cstr(qualified(doc, 2, 28, NULL), "scipy.stats"));

    // What an import statement names under the cursor, for go-to-definition.
    const Lines imports = LINES("from pydatamunge.sub import datamunge as dm", // 0
                                "import os.path as osp, sys",                  // 1
                                "from . import sibling",                       // 2
                                "x = 1",                                       // 3
                                "if x:",                                       // 4
                                "    import json");                            // 5
    CHECK(sv_eq_cstr(import_target(imports, 0, 7), "pydatamunge"));
    CHECK(sv_eq_cstr(import_target(imports, 0, 18), "pydatamunge.sub"));
    CHECK(sv_eq_cstr(import_target(imports, 0, 30), "pydatamunge.sub.datamunge"));
    CHECK(sv_eq_cstr(import_target(imports, 0, 41), "pydatamunge.sub.datamunge"));
    CHECK(import_target(imports, 0, 23).len == 0); // the `import` keyword
    CHECK(sv_eq_cstr(import_target(imports, 1, 7), "os"));
    CHECK(sv_eq_cstr(import_target(imports, 1, 11), "os.path"));
    CHECK(sv_eq_cstr(import_target(imports, 1, 19), "os.path"));
    CHECK(sv_eq_cstr(import_target(imports, 1, 24), "sys"));
    CHECK(import_target(imports, 2, 15).len == 0); // relative
    CHECK(import_target(imports, 3, 0).len == 0);
    CHECK(sv_eq_cstr(import_target(imports, 5, 12), "json"));
    // Relative imports, locals, call results and string text name nothing.
    CHECK(sv_eq_cstr(qualified(doc, 7, 2, NULL), ""));
    CHECK(sv_eq_cstr(qualified(doc, 9, 3, NULL), ""));
    CHECK(sv_eq_cstr(qualified(doc, 10, 14, NULL), ""));
    CHECK(sv_eq_cstr(qualified(doc, 11, 8, NULL), ""));
    CHECK(sv_eq_cstr(qualified(LINES(), 0, 0, NULL), ""));
}

static void TestFactoryResults(void) {
    const Lines plot = LINES("import matplotlib.pyplot as plt", "(fig, ax) = plt.subplots(1, 1)",
                             "ax.set_title('My plot')", "fig.savefig('plot.png')", "saved = ax", "ax = unknown()",
                             "saved.set_xlabel('x')", "ax.set_title('unknown')", );
    CHECK(sv_eq_cstr(qualified(plot, 2, 6, NULL), "matplotlib.axes.Axes.set_title"));
    CHECK(sv_eq_cstr(qualified(plot, 3, 6, NULL), "matplotlib.figure.Figure.savefig"));
    CHECK(sv_eq_cstr(qualified(plot, 6, 9, NULL), "matplotlib.axes.Axes.set_xlabel"));
    CHECK(qualified(plot, 7, 6, NULL).len == 0);

    CHECK(sv_eq_cstr(qualified(LINES("from matplotlib.pyplot import subplots as make",
                                     "f, a = "
                                     "make()",
                                     "a.set_title('title')"),
                               2, 5, NULL),
                     "matplotlib.axes.Axes.set_title"));
    CHECK(sv_eq_cstr(qualified(LINES("from matplotlib.pyplot import subplots as make",
                                     "f, a = "
                                     "make(ncols=1, nrows=1)",
                                     "a.set_title('title')"),
                               2, 5, NULL),
                     "matplotlib.axes.Axes.set_title"));
    CHECK(sv_eq_cstr(qualified(LINES("from matplotlib.pyplot import subplots as make",
                                     "f, a = "
                                     "make(2, 1)",
                                     "a.set_title('title')"),
                               2, 5, NULL),
                     "numpy.ndarray.set_title"));
    CHECK(sv_eq_cstr(qualified(LINES("from matplotlib.pyplot import subplots as make",
                                     "f, a = "
                                     "make(squeeze=False)",
                                     "a.set_title('title')"),
                               2, 5, NULL),
                     "numpy.ndarray.set_title"));
    CHECK(qualified(LINES("from matplotlib.pyplot import subplots as make",
                          "f, a = "
                          "make(nrows=count)",
                          "a.set_title('title')"),
                    2, 5, NULL)
              .len == 0);
    CHECK(qualified(LINES("from matplotlib.pyplot import subplots as make",
                          "f, a = "
                          "make(**kwargs)",
                          "a.set_title('title')"),
                    2, 5, NULL)
              .len == 0);
    CHECK(qualified(LINES("from matplotlib.pyplot import subplots as make",
                          "f, a = "
                          "make(*shape)",
                          "a.set_title('title')"),
                    2, 5, NULL)
              .len == 0);
    CHECK(sv_eq_cstr(qualified(LINES("import matplotlib.pyplot as plt", "def draw():", "    (fig, ax) = plt.subplots(",
                                     "        1, 1)", "    ax.set_title('title')"),
                               4, 11, NULL),
                     "matplotlib.axes.Axes.set_title"));
    CHECK(qualified(LINES("import custom as plt", "fig, ax = plt.subplots(1, 1)", "ax.set_title('title')"), 2, 5, NULL)
              .len == 0);

    queries = 0;
    PythonCompletionOptions opts = {.return_type = factory_type};

    const Lines factory = LINES("import library as lib", "unused = lib.unrelated()", "pair = lib.make()",
                                "[fig, ax] = pair", "ax.set_title('plot')", "pair[0].savefig('plot.png')");
    (void)lint(factory);
    CHECK(queries == 0);
    CHECK(sv_eq_cstr(qualified(factory, 4, 6, opts.return_type), "library.Axes.set_title"));
    CHECK(queries == 1); // Unrelated assignments must not trigger interpreter work.
    CHECK(sv_eq_cstr(qualified(factory, 5, 10, opts.return_type), "library.Figure.savefig"));
    CHECK(sv_eq_cstr(
        qualified(LINES("from library import Axes", "ax = Axes()", "ax.set_title('x')"), 2, 6, opts.return_type),
        "library.Axes.set_title"));
    CHECK(
        qualified(LINES("import library as lib", "fig, *axes = lib.make()", "fig.savefig('x')"), 2, 6, opts.return_type)
            .len == 0);
    CHECK(qualified(LINES("import library as lib", "a, b, c = lib.make()", "a.method()"), 2, 4, opts.return_type).len ==
          0);
    CHECK(qualified(LINES("a = b", "b = a", "a.method()"), 2, 4, opts.return_type).len == 0);
    CHECK(sv_eq_cstr(
        qualified(LINES("import library as lib", "(ax, (fig, other)) = (lib.Axes(), lib.make())", "fig.savefig('x')"),
                  2, 6, opts.return_type),
        "library.Figure.savefig"));

    opts.members = axes_members;

    CHECK(offers(completions(LINES("import matplotlib.pyplot as plt", "fig, ax = plt.subplots()", "ax."), 2, 3, opts),
                 "set_title"));
    CHECK(offers(completions(LINES("import library as lib", "fig, ax = lib.make()", "ax."), 2, 3, opts), "set_title"));

    // Method chains on an extension class: the interpreter reports the
    // class under its implementation module (pkg._ext.HyperDual), and a
    // local assigned from a chained call must still resolve.
    PythonExternalReturnType chain = hyper_type;

    const Lines hyper = LINES("from pkg import ext as dm",                                           // 0
                              "def f(x0, x1):",                                                      // 1
                              "    a = dm.HyperDual(1.0, 0.0, 0.0, 0.0).subtract(x0)",               // 2
                              "    b = a.subtract(x0)",                                              // 3
                              "    return a.multiply(a).add(b.multiply(b).multiply_scalar(100.0))"); // 4
    CHECK(sv_eq_cstr(qualified(hyper, 2, 45, chain), "pkg._ext.HyperDual.subtract"));
    CHECK(sv_eq_cstr(qualified(hyper, 3, 11, chain), "pkg._ext.HyperDual.subtract"));
    CHECK(sv_eq_cstr(qualified(hyper, 4, 15, chain), "pkg._ext.HyperDual.multiply"));
    CHECK(sv_eq_cstr(qualified(hyper, 4, 26, chain), "pkg._ext.HyperDual.add"));
    CHECK(sv_eq_cstr(qualified(hyper, 4, 32, chain), "pkg._ext.HyperDual.multiply"));
    CHECK(sv_eq_cstr(qualified(hyper, 4, 47, chain), "pkg._ext.HyperDual.multiply_scalar"));

    // Unannotated parameters take the type every call in the file agrees on.
    chain = dual_type;

    const Lines params = LINES("from pkg import ext as dm",                   // 0
                               "def f(x0, x1):",                              // 1
                               "    b = x1.subtract(x0.multiply(x0))",        // 2
                               "    return b.multiply(b)",                    // 3
                               "hx = dm.HyperDual(1.0, 1.0, 0.0, 0.0)",       // 4
                               "f(hx, x1=dm.HyperDual(2.0, 0.0, 1.0, 0.0))"); // 5
    CHECK(sv_eq_cstr(qualified(params, 2, 12, chain), "pkg._ext.HyperDual.subtract"));
    CHECK(sv_eq_cstr(qualified(params, 2, 24, chain), "pkg._ext.HyperDual.multiply"));
    CHECK(sv_eq_cstr(qualified(params, 3, 14, chain), "pkg._ext.HyperDual.multiply"));

    CHECK(sv_eq_cstr(param_type("f(dm.Dual(1.0))"), "pkg._ext.Dual.add"));
    CHECK(param_type("f(dm.Dual(1.0)); f(dm.HyperDual(1.0))").len == 0); // calls disagree
    CHECK(param_type("f(dm.Dual(1.0)); f(unknown)").len == 0);           // one call unresolved
    CHECK(param_type("f(*[dm.Dual(1.0)])").len == 0);                    // unpacked argument
    CHECK(param_type("pass").len == 0);                                  // never called
    CHECK(qualified(LINES("from pkg import ext as dm", "def f(x0: int):", "    x0.add(x0)", "f(dm.Dual(1.0))"), 2, 8,
                    chain)
              .len == 0); // the annotation wins
    CHECK(qualified(LINES("from pkg import ext as dm", "class C:", "    def m(self, x0):", "        x0.add(x0)",
                          "C().m(dm.Dual(1.0))"),
                    3, 12, chain)
              .len == 0);
    CHECK(qualified(LINES("from pkg import ext as dm", "def f(x0):", "    f(x0)", "    x0.add(x0)", "f(dm.Dual(1.0))"),
                    3, 8, chain)
              .len == 0); // recursion: no answer, no hang

    // A call to a function this file defines takes the type its returns agree on.
    const Lines returns = LINES("from pkg import ext as dm",                                             // 0
                                "def rosen(x0, x1):",                                                    // 1
                                "    a = dm.HyperDual(1.0).subtract(x0)",                                // 2
                                "    return a.multiply(a)",                                              // 3
                                "def vec(x, y):",                                                        // 4
                                "    return [x.multiply(x), x.multiply(y)]",                             // 5
                                "h = rosen(dm.HyperDual(1.0), dm.HyperDual(2.0)).eps1eps2()",            // 6
                                "for row, out in enumerate(vec(dm.HyperDual(1.0), dm.HyperDual(2.0))):", // 7
                                "    out.eps1eps2()",                                                    // 8
                                "for p, q in zip(vec(dm.HyperDual(1.0), dm.HyperDual(2.0)), [1, 2]):",   // 9
                                "    p.eps1eps2()",                                                      // 10
                                "for e in vec(dm.HyperDual(1.0), dm.HyperDual(2.0)):",                   // 11
                                "    e.eps1eps2()");                                                     // 12
    CHECK(sv_eq_cstr(qualified(returns, 6, 50, chain), "pkg._ext.HyperDual.eps1eps2"));
    CHECK(sv_eq_cstr(qualified(returns, 8, 8, chain), "pkg._ext.HyperDual.eps1eps2"));
    CHECK(sv_eq_cstr(qualified(returns, 10, 6, chain), "pkg._ext.HyperDual.eps1eps2"));
    CHECK(sv_eq_cstr(qualified(returns, 12, 6, chain), "pkg._ext.HyperDual.eps1eps2"));

    CHECK(sv_eq_cstr(returned(LINES("    return dm.Dual(1.0)")), "pkg._ext.Dual.add"));
    CHECK(sv_eq_cstr(
        returned(LINES("    if c:", "        return dm.Dual(1.0)", "    else:", "        return dm.Dual(2.0)")),
        "pkg._ext.Dual.add"));
    CHECK(returned(LINES("    if c:", "        return dm.Dual(1.0)")).len == 0);               // can fall off the end
    CHECK(returned(LINES("    if c:", "        return", "    return dm.Dual(1.0)")).len == 0); // bare return
    CHECK(returned(LINES("    if c:", "        return dm.HyperDual(1.0)", "    return dm.Dual(1.0)")).len == 0);
    CHECK(returned(LINES("    yield dm.Dual(1.0)", "    return dm.Dual(1.0)")).len == 0); // generator
    CHECK(returned(LINES("    return g(c)")).len == 0);                                   // recursion
    CHECK(qualified(LINES("from pkg import ext as dm", "def g() -> int:", "    return dm.Dual(1.0)", "g().add(1)"), 3,
                    5, chain)
              .len == 0); // the annotation wins
    CHECK(qualified(LINES("from pkg import ext as dm", "for e in [dm.Dual(1.0), dm.HyperDual(1.0)]:", "    e.add(1)"),
                    2, 6, chain)
              .len == 0); // mixed elements
}

// --- Symbols and folding ----------------------------------------------

static void TestSymbols(void) {
    const Lines doc = LINES("CONSTANT = 1",             // 0
                            "variable = 2",             // 1
                            "",                         // 2
                            "",                         // 3
                            "class Outer:",             // 4
                            "    field: int = 0",       // 5
                            "",                         // 6
                            "    def method(self, x):", // 7
                            "        local = x",        // 8
                            "        return local",     // 9
                            "",                         // 10
                            "    class Inner:",         // 11
                            "        pass",             // 12
                            "",                         // 13
                            "",                         // 14
                            "async def worker():",      // 15
                            "    return 1",             // 16
    );
    const PythonSymbols syms = symbols(doc);
    CHECK(has_symbol(syms, "CONSTANT"));
    CHECK(has_symbol(syms, "Outer"));
    CHECK(has_symbol(syms, "method"));
    CHECK(has_symbol(syms, "Inner"));
    CHECK(has_symbol(syms, "worker"));
    CHECK(!has_symbol(syms, "local")); // a function's locals are not the outline

    const PythonSymbol constant = find_symbol(syms, "CONSTANT");
    CHECK(constant.kind == 14); // SymbolKind.Constant
    CHECK(find_symbol(syms, "variable").kind == 13);
    const PythonSymbol outer = find_symbol(syms, "Outer");
    CHECK(outer.kind == 5);
    CHECK(outer.parent == -1);
    CHECK(outer.line_start == 4);
    CHECK(outer.line_end == 12); // the class ends with its last statement, not on the next one
    const PythonSymbol method = find_symbol(syms, "method");
    CHECK(method.kind == 6); // SymbolKind.Method
    CHECK(sv_eq_cstr(str_view(&method.detail), "(self, x)"));
    CHECK(method.parent >= 0);
    CHECK(sv_eq_cstr(syms.items[(size_t)method.parent].name, "Outer"));
    CHECK(method.sel_line == 7);
    CHECK(method.sel_col_start == 8);
    CHECK(sv_starts_with(symbol_detail(find_symbol(syms, "worker")), SV_LIT("async")));
    // A definition guarded by `if TYPE_CHECKING:` is still a definition.
    CHECK(has_symbol(symbols(LINES("if True:", "    def guarded():", "        pass")), "guarded"));
}

static void TestFolding(void) {
    const Lines doc = LINES("import os",        // 0
                            "import sys",       // 1
                            "",                 // 2
                            "# a comment",      // 3
                            "# continued",      // 4
                            "def f(x):",        // 5
                            "    if x:",        // 6
                            "        return 1", // 7
                            "    else:",        // 8
                            "        return 2", // 9
                            "",                 // 10
                            "text = '''",       // 11
                            "multi",            // 12
                            "line'''",          // 13
    );
    const PythonFolds folds = folds_for(doc);
    bool imports = false, comment = false, function = false, branch = false, string_fold = false;
    for (size_t j = 0; j < folds.len; j++) {
        const PythonFold f = folds.items[j];
        if (!strcmp(f.kind, "imports") && f.start_line == 0 && f.end_line == 1) imports = true;
        if (!strcmp(f.kind, "comment") && f.start_line == 3 && f.end_line == 4) comment = true;
        if (f.start_line == 5 && f.end_line == 9) function = true;
        if (f.start_line == 6 && f.end_line == 7) branch = true;
        if (f.start_line == 11 && f.end_line == 13) string_fold = true;
    }
    CHECK(imports);
    CHECK(comment);
    CHECK(function);
    CHECK(branch);
    CHECK(string_fold);
    for (size_t j = 0; j < folds.len; j++) {
        const PythonFold f = folds.items[j];
        CHECK(f.end_line > f.start_line); // a one-line fold is not a fold
    }
    // A single comment line is not a run.
    PythonFolds single = folds_for(LINES("# alone", "x = 1"));
    for (size_t j = 0; j < single.len; j++) {
        const PythonFold f = single.items[j];
        CHECK(strcmp(f.kind, "comment"));
    }
}

// --- Definition, references, signature help ---------------------------

static void TestDefinition(void) {
    const Lines doc = LINES("def helper():",             // 0
                            "    return 1",              // 1
                            "",                          // 2
                            "",                          // 3
                            "class Thing:",              // 4
                            "    def method(self):",     // 5
                            "        self.value = 1",    // 6
                            "",                          // 7
                            "    def use(self):",        // 8
                            "        return self.value", // 9
                            "",                          // 10
                            "",                          // 11
                            "def main(arg):",            // 12
                            "    result = helper()",     // 13
                            "    return result, arg",    // 14
    );
    const PythonDefinition fn = definition(doc, 13, 15);
    CHECK(fn.found);
    CHECK(fn.path.len == 0); // this document
    CHECK(fn.pos.line == 0);
    CHECK(fn.pos.col == 4);

    const PythonDefinition local = definition(doc, 14, 12);
    CHECK(local.found);
    CHECK(local.pos.line == 13);

    const PythonDefinition param = definition(doc, 14, 21);
    CHECK(param.found);
    CHECK(param.pos.line == 12);

    // An attribute resolves through `self` to where the class sets it.
    const PythonDefinition attr = definition(doc, 9, 21);
    CHECK(attr.found);
    CHECK(attr.pos.line == 6);

    CHECK(!definition(doc, 2, 0).found);
    CHECK(!definition(LINES("import mystery", "mystery.thing()"), 1, 10).found);
}

static void TestReferences(void) {
    const Lines doc = LINES("value = 1",        // 0
                            "",                 // 1
                            "",                 // 2
                            "def f():",         // 3
                            "    value = 2",    // 4
                            "    return value", // 5
                            "",                 // 6
                            "",                 // 7
                            "print(value)",     // 8
    );
    // The local `value` and the module-level one are different bindings,
    // and a rename of one must not touch the other.
    const PythonReferences local = references(doc, 5, 11);
    CHECK(local.name.len);
    CHECK(sv_eq_cstr(local.name, "value"));
    CHECK(local.refs.len == 2);
    CHECK(local.refs.items[0].line == 4);
    CHECK(local.refs.items[0].is_write);
    CHECK(local.refs.items[1].line == 5);
    CHECK(!local.refs.items[1].is_write);
    CHECK(local.rename_blocked_reason.len == 0);

    const PythonReferences global_refs = references(doc, 8, 6);
    CHECK(global_refs.refs.len == 2);
    CHECK(global_refs.refs.items[0].line == 0);
    CHECK(global_refs.refs.items[1].line == 8);

    // A builtin has no binding in this file, so renaming it is refused.
    const PythonReferences builtin = references(LINES("print(len([1]))"), 0, 7);
    CHECK(builtin.name.len);
    CHECK(builtin.rename_blocked_reason.len != 0);
    CHECK(!references(LINES("x = 1"), 0, 4).name.len);
}

static void TestSignatureHelp(void) {
    const Lines doc = LINES("def connect(host, port=8080, timeout=None):", // 0
                            "    \"\"\"Open a connection.\"\"\"",          // 1
                            "    return host, port, timeout",              // 2
                            "",                                            // 3
                            "",                                            // 4
                            "class Client:",                               // 5
                            "    def __init__(self, url, retries=3):",     // 6
                            "        self.url = url",                      // 7
                            "",                                            // 8
                            "    def send(self, payload):",                // 9
                            "        return payload",                      // 10
                            "",                                            // 11
                            "",                                            // 12
                            "conn = connect('localhost', 80)",             // 13
                            "client = Client('http://x')",                 // 14
    );
    const PythonSignature first = signature(doc, 13, 16);
    CHECK(first.label.len);
    CHECK(sv_eq_cstr(str_view(&first.label), "connect(host, port=8080, timeout=None)"));
    CHECK(first.params.len == 3);
    CHECK(first.active_param == 0);
    CHECK(strstr(str_cstr(&first.documentation), "Open a connection."));

    const PythonSignature second = signature(doc, 13, 29);
    CHECK(second.label.len);
    CHECK(second.active_param == 1);

    // A keyword argument jumps the highlight to that parameter.
    const Lines keyworded = LINES("def f(a, b=1, c=2):", "    return a, b, c", "f(1, c=)");
    const PythonSignature kw = signature(keyworded, 2, 7);
    CHECK(kw.label.len);
    CHECK(kw.active_param == 2);

    // A class call shows its __init__ without the `self` the caller does
    // not pass.
    const PythonSignature ctor = signature(doc, 14, 25);
    CHECK(ctor.label.len);
    CHECK(ctor.params.len == 2);
    CHECK(sv_eq_cstr(str_view(&ctor.params.items[0]), "url"));

    // A method through an instance, a builtin, and a module function.
    const Lines method_call = LINES("class C:", "    def m(self, x):", "        return x", "c = C()", "c.m(1)");
    const PythonSignature method = signature(method_call, 4, 4);
    CHECK(method.label.len);
    CHECK(method.params.len == 1);
    const PythonSignature builtin = signature(LINES("x = sorted([1])"), 0, 12);
    CHECK(builtin.label.len);
    CHECK(sv_starts_with(str_view(&builtin.label), SV_LIT("sorted(")));
    const PythonSignature module_fn = signature(LINES("import os", "p = os.path.join('a', 'b')"), 1, 18);
    CHECK(module_fn.label.len);

    // Not in a call at all.
    CHECK(!signature(doc, 2, 4).label.len);
    CHECK(!signature(LINES("x = [1, 2]"), 0, 8).label.len);
}

// --- Vocabulary -------------------------------------------------------

static void TestVocabulary(void) {
    CHECK(python_lsp_keyword_vocab().len != 0);
    CHECK(python_lsp_builtin_vocab().len != 0);
    CHECK(python_lsp_exception_vocab().len != 0);
    CHECK(python_lsp_dunder_vocab().len != 0);
    CHECK(python_lsp_module_vocab().len != 0);
    CHECK(python_lsp_is_builtin(SV_LIT("len")));
    CHECK(python_lsp_is_builtin(SV_LIT("ValueError")));
    CHECK(!python_lsp_is_builtin(SV_LIT("numpy")));
    CHECK(!python_lsp_is_builtin(SV_LIT("self"))); // a convention, not a builtin
    CHECK(python_lsp_module_members(SV_LIT("os")).len != 0);
    CHECK(python_lsp_module_members(SV_LIT("os.path")).len != 0);
    CHECK(python_lsp_module_members(SV_LIT("not_a_module")).len == 0);
    CHECK(python_lsp_type_members(SV_LIT("str")).len != 0);
    CHECK(python_lsp_type_members(SV_LIT("MyClass")).len == 0);
    // Every table is binary-searched, so every table must be sorted, and
    // every entry must have its three strings.
    const PythonLspVocab tables[] = {
        python_lsp_keyword_vocab(),
        python_lsp_builtin_vocab(),
        python_lsp_exception_vocab(),
        python_lsp_dunder_vocab(),
        python_lsp_module_vocab(),
        python_lsp_module_members(SV_LIT("os")),
        python_lsp_type_members(SV_LIT("str")),
    };
    for (size_t n = 0; n < sizeof(tables) / sizeof(*tables); n++) {
        PythonLspVocab table = tables[n];
        CHECK(table.len != 0);
        for (size_t i = 0; i < table.len; i++) {
            CHECK(table.items[i].name != NULL && table.items[i].name[0] != '\0');
            CHECK(table.items[i].detail != NULL);
            CHECK(table.items[i].doc != NULL);
            if (i > 0) CHECK(strcmp(table.items[i - 1].name, table.items[i].name) < 0);
        }
    }
}

// --- A whole realistic file -------------------------------------------

static void TestRealisticFileIsQuiet(void) {
    // The point of this one is the absence of output: ordinary,
    // idiomatic Python must produce no diagnostics at all. Every false
    // positive this suite ever caught was caught here first.
    const Lines doc = LINES(
        "\"\"\"A small module.\"\"\"", "from __future__ import annotations", "", "import json", "import os",
        "from dataclasses import dataclass, field", "from typing import Any", "",
        "DEFAULT_PATH = os.path.join('.', 'config.json')", "", "", "@dataclass",
        "class Config:", "    \"\"\"Loaded settings.\"\"\"", "", "    name: str",
        "    tags: list[str] = field(default_factory=list)", "    extra: dict[str, Any] | None = None", "",
        "    def label(self) -> str:", "        \"\"\"Return a display label.\"\"\"",
        "        suffix = ', '.join(self.tags)", "        return f'{self.name} ({suffix})' if suffix else self.name",
        "", "", "def load(path: str = DEFAULT_PATH) -> Config:", "    \"\"\"Read a config file.\"\"\"",
        "    try:", "        with open(path, encoding='utf-8') as handle:", "            raw = json.load(handle)",
        "    except OSError:", "        return Config(name='default')",
        "    tags = [str(tag) for tag in raw.get('tags', [])]",
        "    return Config(name=raw['name'], tags=tags, extra=raw.get('extra'))", "", "",
        "def summarize(configs: list[Config]) -> dict[str, int]:", "    \"\"\"Count tags across configs.\"\"\"",
        "    counts: dict[str, int] = {}", "    for config in configs:", "        for tag in config.tags:",
        "            counts[tag] = counts.get(tag, 0) + 1", "    return counts", "", "",
        "if __name__ == '__main__':", "    print(summarize([load()]))", );
    const PythonTreeDiagnostics diags = lint(doc);
    for (size_t j = 0; j < diags.len; j++) {
        const PythonTreeDiagnostic d = diags.items[j];
        fprintf(stderr, "unexpected diagnostic %d:%d %s: %s\n", d.line + 1, d.col_start, d.code, str_cstr(&d.message));
    }
    CHECK(diags.len == 0);
    // ... and the features still have something to say about it.
    CHECK(has_symbol(symbols(doc), "Config"));
    CHECK(has_symbol(symbols(doc), "summarize"));
    CHECK(folds_for(doc).len != 0);
    for (size_t i = 0; i < doc.len; i++) {
        if (!strstr(doc.items[i], "print(summarize(")) continue;
        const PythonHover call = hover(doc, (int)i, 12);
        CHECK(call.text.len);
        CHECK(strstr(str_cstr(&call.text), "Count tags across configs."));
    }
}

// ---------------------------------------------------------------------------
// Semantic tokens: what a name *is*, which is the half a grammar cannot see
// ---------------------------------------------------------------------------

// Position of the `nth` (0-based) occurrence of `needle` in `lines`, as the
// (line, byte column) a semantic token would carry.
static PythonPosition Locate(Lines lines, const char *needle, int nth) {
    for (size_t i = 0; i < lines.len; i++) {
        const char *start = lines.items[i];
        for (const char *p = strstr(start, needle); p; p = strstr(p + 1, needle))
            if (!nth--) return (PythonPosition){(int)i, (int)(p - start)};
    }
    fprintf(stderr, "Missing token %s\n", needle);
    abort();
}
static const PythonSemanticToken *TokenAt(PythonSemanticTokens tokens, PythonPosition at) {
    for (size_t i = 0; i < tokens.len; i++) {
        const PythonSemanticToken *t = &tokens.items[i];
        if (t->line == at.line && t->col_start == at.col) return t;
    }
    return NULL;
}
static bool HasModifier(PythonSemanticToken t, unsigned mask) {
    return (t.modifiers & mask) != 0;
}

static void TestSemanticTokens(void) {
    const Lines lines =
        LINES("import os", "from os import path", "from json import dumps", "", "LIMIT = 10", "",
              "def scale(factor, offset=0):", "    total = factor * 2", "    return total + offset + LIMIT", "",
              "class Widget:", "    def area(self, size):", "        self.size = size",
              "        return len(path.sep) + size", );
    const PythonSemanticTokens tokens = semantic(lines);

    // The whole point: a parameter is a parameter wherever it appears, not
    // only in the signature that binds it. The declaration carries the
    // modifier that says which occurrence it is.
    const PythonSemanticToken *decl = TokenAt(tokens, Locate(lines, "factor", 0));
    CHECK(decl != NULL);
    CHECK(decl->type == PY_SEM_PARAMETER);
    CHECK(HasModifier(*decl, PY_SEM_DECLARATION));
    const PythonSemanticToken *use = TokenAt(tokens, Locate(lines, "factor", 1));
    CHECK(use != NULL);
    CHECK(use->type == PY_SEM_PARAMETER);
    CHECK(!HasModifier(*use, PY_SEM_DECLARATION));
    // ...including a parameter whose signature gave it a default, and one
    // read on a line that never mentions the def.
    const PythonSemanticToken *offset_use = TokenAt(tokens, Locate(lines, "offset", 1));
    CHECK(offset_use != NULL);
    CHECK(offset_use->type == PY_SEM_PARAMETER);

    // A local is a variable, a def is a function, a def in a class body is a
    // method, and a class is a class.
    CHECK(TokenAt(tokens, Locate(lines, "total", 0))->type == PY_SEM_VARIABLE);
    CHECK(TokenAt(tokens, Locate(lines, "scale", 0))->type == PY_SEM_FUNCTION);
    CHECK(TokenAt(tokens, Locate(lines, "Widget", 0))->type == PY_SEM_CLASS);
    CHECK(TokenAt(tokens, Locate(lines, "area", 0))->type == PY_SEM_METHOD);
    CHECK(TokenAt(tokens, Locate(lines, "LIMIT", 0))->type == PY_SEM_VARIABLE);
    CHECK(TokenAt(tokens, Locate(lines, "LIMIT", 1))->type == PY_SEM_VARIABLE);

    // self is a parameter the reader never thinks of as an argument, and
    // says so with the modifier a client uses to keep colouring it as the
    // builtin it reads as.
    const PythonSemanticToken *self = TokenAt(tokens, Locate(lines, "self", 0));
    CHECK(self != NULL);
    CHECK(self->type == PY_SEM_PARAMETER);
    CHECK(HasModifier(*self, PY_SEM_IMPLICIT));
    // A real parameter beside it carries no such modifier.
    const PythonSemanticToken *size = TokenAt(tokens, Locate(lines, "size)", 0));
    CHECK(size != NULL);
    CHECK(size->type == PY_SEM_PARAMETER);
    CHECK(!HasModifier(*size, PY_SEM_IMPLICIT));

    // An imported module is a namespace, at its import and at every use --
    // `from os import path` included, since this server's own module table
    // knows os.path is one.
    CHECK(TokenAt(tokens, Locate(lines, "os", 0))->type == PY_SEM_NAMESPACE);
    CHECK(TokenAt(tokens, Locate(lines, "path", 0))->type == PY_SEM_NAMESPACE);
    CHECK(TokenAt(tokens, Locate(lines, "path", 1))->type == PY_SEM_NAMESPACE);
    // A name imported *from* a module is a name whose kind this server
    // cannot know, and it says variable rather than guessing class or
    // function.
    CHECK(TokenAt(tokens, Locate(lines, "dumps", 0))->type == PY_SEM_VARIABLE);

    // What must get no token at all, so the client's grammar-based colours
    // keep showing: a builtin, an attribute, and a keyword.
    CHECK(TokenAt(tokens, Locate(lines, "len", 0)) == NULL);
    CHECK(TokenAt(tokens, Locate(lines, "size = size", 0)) == NULL); // the `self.size` attribute
    CHECK(TokenAt(tokens, Locate(lines, "return", 0)) == NULL);
    CHECK(TokenAt(tokens, Locate(lines, "import", 0)) == NULL);

    // Ascending order and one token per position: the encoding on the wire
    // is a chain of deltas, so an out-of-order or duplicated position is
    // not a cosmetic problem there but a corrupt stream.
    for (size_t i = 1; i < tokens.len; i++) {
        const bool ordered = tokens.items[i - 1].line < tokens.items[i].line ||
                             (tokens.items[i - 1].line == tokens.items[i].line &&
                              tokens.items[i - 1].col_start < tokens.items[i].col_start);
        CHECK(ordered);
    }
    for (size_t i = 0; i < tokens.len; i++)
        CHECK(tokens.items[i].col_end > tokens.items[i].col_start);

    // An aliased import binds the `as` name, so that is where its token
    // goes -- not a short token over the front of the module name, which
    // used to paint `import numpy as np` as Orange "nu" + plain "mpy".
    const Lines aliased = LINES("import numpy as np", "from os import path as p", "np.zeros(p.sep)", );
    const PythonSemanticTokens alias_tokens = semantic(aliased);
    CHECK(TokenAt(alias_tokens, Locate(aliased, "numpy", 0)) == NULL);
    const PythonSemanticToken *np = TokenAt(alias_tokens, Locate(aliased, "np", 0));
    CHECK(np != NULL && np->type == PY_SEM_NAMESPACE && np->col_end == np->col_start + 2);
    CHECK(TokenAt(alias_tokens, Locate(aliased, "path", 0)) == NULL);
    const PythonSemanticToken *p = TokenAt(alias_tokens, ((PythonPosition){1, 23})); // the `p` of `as p`
    CHECK(p != NULL && p->type == PY_SEM_NAMESPACE && p->col_end == 24);

    // A name in a string annotation resolves for "is this import used", but
    // its columns are inside a string literal, so it gets no token: half a
    // recoloured string reads as a bug.
    const Lines annotated = LINES("class Node:", "    pass", "", "def visit(n: \"Node\") -> None:", "    return n", );
    const PythonSemanticTokens ann = semantic(annotated);
    CHECK(TokenAt(ann, Locate(annotated, "Node\"", 0)) == NULL);
    CHECK(TokenAt(ann, Locate(annotated, "n: ", 0))->type == PY_SEM_PARAMETER);

    // An augmented assignment both binds and reads its name; the position
    // gets one token, keeping the declaration modifier the binding gave it.
    const Lines aug = LINES("def f(n):", "    n += 1", "    return n");
    const PythonSemanticTokens aug_tokens = semantic(aug);
    const PythonSemanticToken *aug_use = TokenAt(aug_tokens, Locate(aug, "n +=", 0));
    CHECK(aug_use != NULL);
    CHECK(aug_use->type == PY_SEM_PARAMETER);

    // A lambda's parameter is a parameter, and a comprehension's loop
    // variable is a variable -- both have their own scope, and both resolve.
    const Lines small = LINES("key = lambda item: item.x", "squares = [v * v for v in range(3)]");
    const PythonSemanticTokens small_tokens = semantic(small);
    CHECK(TokenAt(small_tokens, Locate(small, "item:", 0))->type == PY_SEM_PARAMETER);
    CHECK(TokenAt(small_tokens, Locate(small, "item.", 0))->type == PY_SEM_PARAMETER);
    CHECK(TokenAt(small_tokens, Locate(small, "v *", 0))->type == PY_SEM_VARIABLE);

    // Empty and broken documents answer without crashing, which is the only
    // promise worth making about them.
    CHECK(semantic(LINES()).len == 0);
    CHECK(semantic(LINES("")).len == 0);
    semantic(LINES("def (:", "  x =", "class"));
}

int main(void) {
    TestTokenizer();
    clear_cases();
    TestParserCoverage();
    clear_cases();
    TestSyntaxDiagnostics();
    clear_cases();
    TestUndefinedName();
    clear_cases();
    TestUnusedBindings();
    clear_cases();
    TestRedefinition();
    clear_cases();
    TestIdiomDiagnostics();
    clear_cases();
    TestStructuralDiagnostics();
    clear_cases();
    TestDiagnosticPositions();
    clear_cases();
    TestEmptyAndOddDocuments();
    clear_cases();
    TestCompletion();
    clear_cases();
    TestHover();
    clear_cases();
    TestQualifiedName();
    clear_cases();
    TestFactoryResults();
    clear_cases();
    TestSymbols();
    clear_cases();
    TestFolding();
    clear_cases();
    TestDefinition();
    clear_cases();
    TestReferences();
    clear_cases();
    TestSignatureHelp();
    clear_cases();
    TestSemanticTokens();
    clear_cases();
    TestVocabulary();
    clear_cases();
    TestRealisticFileIsQuiet();
    clear_cases();
    printf("mep-python-lsp-test: all checks passed\n");
    str_free(&last_query);
    return 0;
}