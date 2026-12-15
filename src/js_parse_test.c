// mep-js-parse-test: unit tests for the jsparse acorn port, and the
// acorn-shaped JSON dumper tools/js_parse_check.py compares with acorn.
//
//   mep-js-parse-test                       run the unit tests
//   mep-js-parse-test --json [--module|--script|--auto] [--jsx] [--keep-going] FILE
//       print {"ast":...,"comments":[...]} or {"error",...} for FILE
//       (--auto, the default: module, falling back to script); with
//       --keep-going, the recovered tree plus "errors":[...] even on error;
//       with --tokens, the token stream as [[label, start, end], ...]
//   mep-js-parse-test --json-list LIST OUTDIR
//       the same for every "MODE JSX PATH" line of LIST (MODE is module,
//       script or auto; JSX 0/1, or ts/tsx/dts for TypeScript), writing
//       OUTDIR/<line number>.json
//   mep-js-parse-test --json --ts|--tsx|--dts|--mts|--cts FILE
//       the TypeScript dialect (typescript-estree's TS nodes)
//   mep-js-parse-test --errors-list LIST
//       for every "LANG PATH" line (LANG js/jsx/ts/tsx/dts) one line:
//       "ok" or "error UPOS LINE:COL MESSAGE" (the first error)
//   mep-js-parse-test --shape --ts|--tsx|--dts|--mts|--cts FILE
//       every node in source order, "TYPE START END" (UTF-16 offsets), one
//       per line, then "error UPOS MESSAGE" lines (the tree comparison with
//       typescript-estree, tools/js_parse_ts_check.py --trees)
//   mep-js-parse-test --shape-list LIST OUTDIR
//       the same for every "LANG PATH" line of LIST, into OUTDIR/<n>.txt

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/fs.h"
#include "base/str.h"
#include "js_parse.h"

static int g_failures = 0;
static int g_checks = 0;

static void Check(bool ok, const char *expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        fprintf(stderr, "js_parse_test.c:%d: CHECK failed: %s\n", line, expr);
    }
}
#define CHECK(c) Check((c), #c, __LINE__)

static bool streq(const char *a, const char *b) { return strcmp(a, b) == 0; }

// lang: "js", "jsx", "ts", "tsx" or "dts" (the --json-list JSX column:
// 0 and 1 are js and jsx).
static void Run(JsParseResult *out, StrView src, const char *mode, const char *lang) {
    JsParseOptions o;
    js_parse_options_init(&o);
    o.jsx = streq(lang, "jsx") || streq(lang, "1") || streq(lang, "tsx");
    if (streq(lang, "ts") || streq(lang, "tsx") || streq(lang, "dts") || streq(lang, "mts") || streq(lang, "cts")) {
        o.typescript = true;
        o.dts = streq(lang, "dts");
        o.mts = streq(lang, "mts");
        o.source_type = JS_SOURCE_MODULE;
        js_parse(out, src, &o);
        return;
    }
    if (streq(mode, "module")) {
        o.source_type = JS_SOURCE_MODULE;
        js_parse(out, src, &o);
        return;
    }
    if (streq(mode, "script")) {
        o.source_type = JS_SOURCE_SCRIPT;
        js_parse(out, src, &o);
        return;
    }
    js_parse_auto(out, src, &o);
}

static void ShapeWalk(Str *out, const JsNode *n) {
    str_append_cstr(out, js_node_type_name(n->type));
    str_appendf(out, " %u %u\n", (unsigned)n->ustart, (unsigned)n->uend);
    JsNodePtrArray kids = ARRAY_INIT;
    js_collect_children(n, &kids);
    for (size_t i = 0; i < kids.len; i++) ShapeWalk(out, kids.items[i]);
    array_free(&kids);
}

// Every node, "TYPE START END" (UTF-16), in source order; then the errors.
static void Shape(Str *out, const JsParseResult *r) {
    if (r->program) ShapeWalk(out, r->program);
    for (size_t i = 0; i < r->errors.len; i++) {
        const JsError *e = &r->errors.items[i];
        str_appendf(out, "error %u ", (unsigned)e->upos);
        str_append(out, str_view(&e->message));
        str_push(out, '\n');
    }
}

static void P(JsParseResult *out, const char *src, bool module, bool jsx) {
    JsParseOptions o;
    js_parse_options_init(&o);
    o.jsx = jsx;
    o.source_type = module ? JS_SOURCE_MODULE : JS_SOURCE_SCRIPT;
    js_parse(out, sv_from_cstr(src), &o);
}

// FirstError: appended to `out` (nothing when there is no error).
static void FirstError(Str *out, const JsParseResult *r) {
    if (r->errors.len) js_error_full(out, &r->errors.items[0]);
}

static bool FirstErrorIs(const JsParseResult *r, const char *want) {
    Str s = STR_INIT;
    FirstError(&s, r);
    bool eq = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return eq;
}

// FirstError(P(src, module, jsx)) == want
static bool PErr(const char *src, bool module, bool jsx, const char *want) {
    JsParseResult r;
    P(&r, src, module, jsx);
    bool eq = FirstErrorIs(&r, want);
    js_parse_result_free(&r);
    return eq;
}

// P(src, module, jsx).has_error
static bool PHasError(const char *src, bool module, bool jsx) {
    JsParseResult r;
    P(&r, src, module, jsx);
    bool e = r.has_error;
    js_parse_result_free(&r);
    return e;
}

// ToJson(r) contains needle
static bool JsonHas(const JsParseResult *r, const char *needle) {
    Str j = STR_INIT;
    js_parse_to_json(&j, r, true);
    bool found = sv_find(str_view(&j), sv_from_cstr(needle), 0) != SV_NPOS;
    str_free(&j);
    return found;
}

static int CountType(const JsNode *n, int t) {
    if (!n) return 0;
    int c = n->type == t ? 1 : 0;
    JsNodePtrArray kids = ARRAY_INIT;
    js_collect_children(n, &kids);
    for (size_t i = 0; i < kids.len; i++) c += CountType(kids.items[i], t);
    array_free(&kids);
    return c;
}

static void TestBasics(void) {
    JsParseResult r;
    P(&r, "let x = 1 + 2 * 3;\nfoo(x);", false, false);
    CHECK(!r.has_error);
    CHECK(r.program && r.program->type == JSN_Program);
    CHECK(jn_body_list(r.program).count == 2);
    JsNode *decl = jn_body_list(r.program).items[0];
    CHECK(decl->type == JSN_VariableDeclaration && sv_eq_cstr(decl->kind, "let"));
    JsNode *init = jn_init(jn_declarations(decl).items[0]);
    CHECK(init->type == JSN_BinaryExpression && sv_eq_cstr(init->op, "+"));
    CHECK(sv_eq_cstr(jn_right(init)->op, "*"));
    CHECK(jn_body_list(r.program).items[1]->loc_start.line == 2);
    CHECK(JsonHas(&r, "\"sourceType\":\"script\""));
    js_parse_result_free(&r);
}

static void TestPositions(void) {
    // "é" is 2 bytes / 1 UTF-16 unit; "😀" is 4 bytes / 2 units.
    JsParseResult r;
    P(&r, "'é😀'; x", false, false);
    CHECK(!r.has_error);
    JsNode *x = jn_expression(jn_body_list(r.program).items[1]);
    CHECK(x->type == JSN_Identifier);
    CHECK(x->ustart == 7);
    CHECK(x->start == 10);
    CHECK(x->loc_start.column == 7);
    CHECK(js_parse_byte_offset(&r, 7) == 10);
    CHECK(js_parse_u16_offset(&r, 10) == 7);
    JsNode *lit = jn_expression(jn_body_list(r.program).items[0]);
    CHECK(sv_eq_cstr(lit->str2, "é😀"));
    CHECK(sv_eq_cstr(lit->str, "'é😀'"));
    js_parse_result_free(&r);
}

static void TestErrors(void) {
    JsParseResult r;
    P(&r, "var a = ;", false, false);
    CHECK(r.has_error);
    CHECK(FirstErrorIs(&r, "Unexpected token (1:8)"));
    CHECK(r.errors.items[0].upos == 8);
    CHECK(r.first_error_offset == 8);
    js_parse_result_free(&r);

    CHECK(PErr("let let = 1", false, false, "let is disallowed as a lexically bound name (1:4)"));
    CHECK(PErr("'use strict'; with (a) {}", false, false, "'with' in strict mode (1:14)"));
    CHECK(PErr("/a(/", false, false, "Invalid regular expression: /a(/: Unterminated group (1:1)"));
    CHECK(PErr("x = 08n", false, false, "Identifier directly after number (1:6)"));
    CHECK(PErr("a ?? b || c", false, false,
               "Logical expressions and coalesce expressions cannot be mixed. Wrap either by parentheses (1:7)"));
    CHECK(PErr("export default 1", false, false,
               "'import' and 'export' may appear only with 'sourceType: module' (1:0)"));
    CHECK(!PHasError("export default 1", true, false));
    CHECK(PErr("`a${b`", false, false, "Unterminated template literal (1:6)"));
}

static void TestRecovery(void) {
    JsParseResult r;
    P(&r, "let a = 1;\nlet b = ;\nfunction f() { return 3 }\nlet c = 2;", false, false);
    CHECK(r.has_error);
    CHECK(FirstErrorIs(&r, "Unexpected token (2:8)"));
    CHECK(CountType(r.program, JSN_FunctionDeclaration) == 1);
    CHECK(CountType(r.program, JSN_VariableDeclaration) == 2);
    js_parse_result_free(&r);

    JsParseResult r2;
    P(&r2, "function g() {\n  if (x {\n  }\n  return 1;\n}\nconst z = 5;", false, false);
    CHECK(r2.has_error);
    bool sawZ = false;
    for (uint32_t i = 0; i < jn_body_list(r2.program).count; i++) {
        const JsNode *s = jn_body_list(r2.program).items[i];
        if (s->type == JSN_VariableDeclaration && sv_eq_cstr(jn_id(jn_declarations(s).items[0])->str, "z"))
            sawZ = true;
    }
    CHECK(sawZ);
    js_parse_result_free(&r2);

    JsParseResult r3;
    P(&r3, "class A {\n  m() { ) }\n  n() {}\n}\n", false, false);
    CHECK(r3.has_error);
    CHECK(CountType(r3.program, JSN_MethodDefinition) >= 1);
    js_parse_result_free(&r3);

    // First token broken.
    JsParseResult r4;
    P(&r4, "'abc\nfoo();", false, false);
    CHECK(r4.has_error);
    CHECK(FirstErrorIs(&r4, "Unterminated string constant (1:0)"));
    CHECK(CountType(r4.program, JSN_CallExpression) == 1);
    js_parse_result_free(&r4);

    // Pathological nesting is an error, not a crash.
    char *deep = malloc(100001);
    memset(deep, '(', 100000);
    deep[100000] = '\0';
    CHECK(PHasError(deep, false, false));
    memset(deep, '{', 50000);
    deep[50000] = '\0';
    CHECK(PHasError(deep, false, false));
    memset(deep, '[', 50000);
    deep[50000] = '\0';
    CHECK(PHasError(deep, false, false));
    free(deep);

    JsParseOptions o;
    js_parse_options_init(&o);
    o.recover = false;
    JsParseResult r6;
    js_parse(&r6, SV_LIT("a b c; d"), &o);
    CHECK(r6.has_error && r6.errors.len == 1 && r6.program == NULL);
    js_parse_result_free(&r6);
}

static void TestJsx(void) {
    JsParseResult r;
    P(&r, "const e = <div className=\"a\" {...p}>hi &amp; {x}<br/></div>;", false, true);
    CHECK(!r.has_error);
    CHECK(CountType(r.program, JSN_JSXElement) == 2);
    CHECK(CountType(r.program, JSN_JSXSpreadAttribute) == 1);
    CHECK(CountType(r.program, JSN_JSXText) == 1);
    CHECK(JsonHas(&r, "\"value\":\"hi & \""));
    js_parse_result_free(&r);
    CHECK(PErr("<a></b>", false, true, "Expected corresponding JSX closing tag for <a> (1:3)"));
    CHECK(PErr("<a>}</a>", false, true, "Unexpected token `}`. Did you mean `&rbrace;` or `{\"}\"}`? (1:3)"));
    CHECK(PHasError("<a/>", false, false));
    CHECK(!PHasError("<>x</>", false, true));
}

static void TestCommentsAndTokens(void) {
    JsParseOptions o;
    js_parse_options_init(&o);
    o.tokens = true;
    JsParseResult r;
    js_parse(&r, SV_LIT("/* a */ x // b\n#!"), &o);
    CHECK(r.comments.len == 2);
    CHECK(r.comments.items[0].block && sv_eq_cstr(r.comments.items[0].value, " a "));
    CHECK(!r.comments.items[1].block && sv_eq_cstr(r.comments.items[1].value, " b"));
    CHECK(r.has_error);  // '#!' only at the very start
    js_parse_result_free(&r);

    JsParseResult h;
    js_parse(&h, SV_LIT("#!/usr/bin/env node\nx"), NULL);
    CHECK(!h.has_error);
    CHECK(h.comments.len == 1 && sv_eq_cstr(h.comments.items[0].value, "/usr/bin/env node"));
    js_parse_result_free(&h);

    JsParseResult t;
    js_parse(&t, SV_LIT("a = b"), &o);
    CHECK(t.tokens.len == 4);  // a, =, b, eof
    CHECK(strcmp(t.tokens.items[1].type, "=") == 0);
    js_parse_result_free(&t);
}

static void TestModernSyntax(void) {
    static const char *const ok[] = {
        "class A { #x = 1; static { this.y = 2 } get #z() { return this.#x } has(o) { return #x in o } }",
        "a?.b?.[c]?.(d)",
        "x ?\?= y; x ||= z; x &&= w",
        "const {a, b: [c = 1, ...d], ...e} = f",
        "async function* g() { for await (const x of y) yield* x }",
        "label: for (;;) { continue label }",
        "/(?<year>\\d{4})-\\k<year>/u; /[\\p{L}--[a-z]]/v",
        "1_000_000n + 0x1Fn + 0o7 + 0b1 + .5e-3",
        "tag`a${b}c\\unicode`",
        "import(\"x\", { with: { type: \"json\" } })",
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        const char *src = ok[i];
        JsParseResult r;
        js_parse(&r, sv_from_cstr(src), NULL);
        if (r.has_error) {
            Str e = STR_INIT;
            FirstError(&e, &r);
            fprintf(stderr, "  unexpected error for %s: %s\n", src, str_cstr(&e));
            str_free(&e);
        }
        CHECK(!r.has_error);
        js_parse_result_free(&r);
    }
    JsParseOptions m;
    js_parse_options_init(&m);
    m.source_type = JS_SOURCE_MODULE;
    JsParseResult a;
    js_parse(&a, SV_LIT("import x, {y as z} from 'm' with {type: 'json'}; export * as ns from 'n'; await 1;"), &m);
    CHECK(!a.has_error);
    js_parse_result_free(&a);
    JsParseResult b;
    js_parse(&b, SV_LIT("export {q}"), &m);
    CHECK(FirstErrorIs(&b, "Export 'q' is not defined (1:8)"));
    js_parse_result_free(&b);
}

static void TestJsonShape(void) {
    JsParseResult r;
    P(&r, "({a, b: 1n, c: /x/g})", false, false);
    CHECK(JsonHas(&r, "\"bigint\":\"1\""));
    CHECK(JsonHas(&r, "\"regex\":{\"pattern\":\"x\",\"flags\":\"g\"}"));
    CHECK(JsonHas(&r, "\"shorthand\":true"));
    js_parse_result_free(&r);
    JsParseResult e;
    P(&e, "a b", false, false);
    Str j = STR_INIT;
    js_parse_to_json(&j, &e, true);
    CHECK(sv_eq_cstr(str_view(&j), "{\"error\":\"Unexpected token (1:2)\",\"pos\":2,\"line\":1,\"column\":2}"));
    str_free(&j);
    js_parse_result_free(&e);
}

static void T(JsParseResult *out, const char *src, const char *lang) { Run(out, sv_from_cstr(src), "", lang); }

// The first node of type t in source order, or NULL.
static const JsNode *Find(const JsNode *n, int t) {
    if (!n) return NULL;
    if (n->type == t) return n;
    const JsNode *found = NULL;
    JsNodePtrArray kids = ARRAY_INIT;
    js_collect_children(n, &kids);
    for (size_t i = 0; i < kids.len; i++)
        if (!found) found = Find(kids.items[i], t);
    array_free(&kids);
    return found;
}

// Find(T(src, lang).program, t) != NULL
static bool TFind(const char *src, const char *lang, int t) {
    JsParseResult r;
    T(&r, src, lang);
    bool found = Find(r.program, t) != NULL;
    js_parse_result_free(&r);
    return found;
}

// CountType(T(src, lang).program, t)
static int TCount(const char *src, const char *lang, int t) {
    JsParseResult r;
    T(&r, src, lang);
    int c = CountType(r.program, t);
    js_parse_result_free(&r);
    return c;
}

// T(src, lang).has_error
static bool THasError(const char *src, const char *lang) {
    JsParseResult r;
    T(&r, src, lang);
    bool e = r.has_error;
    js_parse_result_free(&r);
    return e;
}

// FirstError(T(src, lang)) == want
static bool TErr(const char *src, const char *lang, const char *want) {
    JsParseResult r;
    T(&r, src, lang);
    bool eq = FirstErrorIs(&r, want);
    js_parse_result_free(&r);
    return eq;
}

// ToJson(T(src, lang)) contains needle
static bool TJsonHas(const char *src, const char *lang, const char *needle) {
    JsParseResult r;
    T(&r, src, lang);
    bool found = JsonHas(&r, needle);
    js_parse_result_free(&r);
    return found;
}

static void TestTypeScript(void) {
    static const char *const ok[] = {
        "let x: number = 1; const y!: string; function f<T extends object = {}>(a?: T, ...r: T[]): asserts a is T {}",
        "interface I<T> extends A, B<T> { a?: T; readonly [k: string]: unknown; (x: number): void; new (): I<T>; m?<U>(): U }",
        "type M<T> = { readonly [K in keyof T as `get${Capitalize<K & string>}`]-?: () => T[K] }",
        "type C<T> = T extends (infer U extends string)[] ? U : T extends `${infer H}${string}` ? H : never",
        "enum E { A = 1, B = A << 1, 'c' } const enum F { X } declare enum G {}",
        "namespace A.B { export const x = 1 } declare module 'm' { export = x } declare global { var g: number }",
        "abstract class C<T> extends D<T> implements I, J { private constructor(public readonly x: number, protected y?: string) { super() }"
        " abstract m(): void; static #p = 1; declare d: number; override accessor a = 1; get g(): number { return 1 } }",
        "x as const; y satisfies T; z!.w!; <T>v; f<string>(1); new G<number>(); const g = f<string>;",
        "import type { A } from 'a'; import { type B, C } from 'b'; import D = require('d'); import E = N.M; export type { A };"
        " export = D; export as namespace NS; export import F = N;",
        "@dec class K { @dec() m(@inject() p: number) {} @a.b<c>() prop; }",
        "function o(a: string): void; function o(a: number): void; function o(a: any) {}",
        "const a = async <T,>(x: T): Promise<T> => x; const b = (x: number): x is 1 => true; let c = (a, b) => a;",
        "a < b > c; f(a < b, c > d); x = y ? (z): w => 1 : v;",
        "let t: [a: string, b?: number, ...c: boolean[]]; let u: typeof import('x'); let v: abstract new () => void;",
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        const char *src = ok[i];
        JsParseResult r;
        T(&r, src, "ts");
        if (r.has_error) {
            Str e = STR_INIT;
            FirstError(&e, &r);
            fprintf(stderr, "  unexpected TS error for %s: %s\n", src, str_cstr(&e));
            str_free(&e);
        }
        CHECK(!r.has_error);
        CHECK(r.typescript);
        js_parse_result_free(&r);
    }

    // node shapes (typescript-estree's)
    JsParseResult r;
    T(&r, "let x: Array<number> = [];", "ts");
    const JsNode *id = Find(r.program, JSN_Identifier);
    CHECK(id && sv_eq_cstr(id->str, "x") && jn_typeAnnotation(id) &&
          jn_typeAnnotation(id)->type == JSN_TSTypeAnnotation);
    CHECK(id->uend == 20);  // the annotation is part of the binding's range
    const JsNode *ref = Find(r.program, JSN_TSTypeReference);
    CHECK(ref && jn_typeArguments(ref) && jn_params(jn_typeArguments(ref)).count == 1);
    CHECK(JsonHas(&r, "\"typeAnnotation\":{\"type\":\"TSTypeAnnotation\""));
    js_parse_result_free(&r);
    {
        JsParseResult js;
        P(&js, "let x = 1", false, false);
        CHECK(!JsonHas(&js, "typeAnnotation"));  // JS JSON is unchanged
        js_parse_result_free(&js);
    }

    JsParseResult cls;
    T(&cls, "class A { constructor(private x: number) {} }", "ts");
    const JsNode *pp = Find(cls.program, JSN_TSParameterProperty);
    CHECK(pp && sv_eq_cstr(pp->accessibility, "private") && sv_eq_cstr(jn_parameter(pp)->str, "x"));
    js_parse_result_free(&cls);
    JsParseResult ex;
    T(&ex, "export interface I {} export declare const c: number;", "ts");
    CHECK(CountType(ex.program, JSN_ExportNamedDeclaration) == 2);
    CHECK(jn_has_ts(jn_body_list(ex.program).items[0], JS_TS_TYPE_ONLY));
    CHECK(jn_has_ts(Find(ex.program, JSN_VariableDeclaration), JS_TS_DECLARE));
    js_parse_result_free(&ex);
    CHECK(TCount("function f(): void; function f() {}", "ts", JSN_TSDeclareFunction) == 1);
    CHECK(TFind("x!", "ts", JSN_TSNonNullExpression));
    CHECK(TFind("<T>x", "ts", JSN_TSTypeAssertion));
    CHECK(TFind("f<T>", "ts", JSN_TSInstantiationExpression));
    CHECK(TFind("(a: T) => a", "ts", JSN_ArrowFunctionExpression));

    // TSX: `<T>` is a tag, `<T,>` a generic arrow; JSX type arguments
    CHECK(TFind("<T>x</T>", "tsx", JSN_JSXElement));
    CHECK(TFind("<T,>(x: T) => x", "tsx", JSN_ArrowFunctionExpression));
    CHECK(!THasError("<C<string> a='1' />; <D<T>></D>", "tsx"));
    CHECK(THasError("<T>x", "tsx"));
    // TSX: as / satisfies / ! inside expression containers and attributes
    static const char *const tsx[] = {"a = <div>{x as any}</div>;", "a = <div>{x satisfies T}</div>;",
                                      "a = <div>{x!}</div>;", "a = <div a={x as T}>{x as T}<b/>{y!}</div>;"};
    for (size_t i = 0; i < sizeof tsx / sizeof tsx[0]; i++) {
        const char *src = tsx[i];
        JsParseResult rx;
        T(&rx, src, "tsx");
        if (rx.has_error) {
            Str e = STR_INIT;
            FirstError(&e, &rx);
            fprintf(stderr, "  unexpected TSX error for %s: %s\n", src, str_cstr(&e));
            str_free(&e);
        }
        CHECK(!rx.has_error);
        js_parse_result_free(&rx);
    }
    CHECK(TCount("a = <div>{x as any}{y satisfies T}</div>", "tsx", JSN_JSXExpressionContainer) == 2);
    // `(f<T>).x` is fine, `f<T>.x` is tsc's error
    CHECK(!THasError("(Array<string>).name", "ts"));
    CHECK(TErr("Array<string>.name", "ts",
               "An instantiation expression cannot be followed by a property access (1:5)"));
    // JSDoc types stay JSDoc types (tsc's parser accepts them)
    JsParseResult jd;
    T(&jd,
      "let a: ?string, b: string?, c: !T, d: T!, e: *, f: Array<?>, g: [x?, ...y?], "
      "h: function(this: A, string=, ...number): void;",
      "ts");
    CHECK(!jd.has_error);
    CHECK(CountType(jd.program, JSN_TSJSDocNullableType) == 3);  // ?string, string?, the rest's y?
    CHECK(CountType(jd.program, JSN_TSJSDocNonNullableType) == 2);
    CHECK(CountType(jd.program, JSN_TSJSDocAllType) == 1);
    CHECK(CountType(jd.program, JSN_TSJSDocUnknownType) == 1);
    CHECK(CountType(jd.program, JSN_TSOptionalType) == 1);  // the tuple's x?
    CHECK(CountType(jd.program, JSN_TSJSDocFunctionType) == 1);
    CHECK(CountType(jd.program, JSN_TSJSDocOptionalType) == 1);
    js_parse_result_free(&jd);
    JsParseResult pr;
    T(&pr, "let b: string?", "ts");
    const JsNode *post = Find(pr.program, JSN_TSJSDocNullableType);
    CHECK(post && jn_has_ts(post, JS_TS_POSTFIX) &&
          jn_typeAnnotation(jn_typeAnnotation(post))->type == JSN_TSStringKeyword);
    js_parse_result_free(&pr);
    CHECK(TJsonHas("let b: !T", "ts", "\"postfix\":false"));
    // top-level await: a call in a script-like .ts/.cts, an await in a module or .mts
    CHECK(TFind("await(1);", "ts", JSN_CallExpression));
    CHECK(TFind("await(1);", "cts", JSN_CallExpression));
    CHECK(TFind("await(1);", "mts", JSN_AwaitExpression));
    CHECK(TFind("await(1); export {};", "ts", JSN_AwaitExpression));
    CHECK(TFind("function f() { await(1); }", "mts", JSN_CallExpression));
    // .d.ts and declare
    CHECK(!THasError("declare function f(): void; export declare class C { m(): void; }", "dts"));

    // errors: tsc's positions, acorn's style
    CHECK(TErr("let x: = 1", "ts", "Unexpected token (1:7)"));
    CHECK(TErr("interface { }", "ts", "Unexpected token (1:10)"));
    CHECK(TErr("enum E { A = }", "ts", "Unexpected token (1:13)"));
    CHECK(TErr("var x = 01", "ts", "Octal literals are not allowed (1:8)"));
    CHECK(TErr("a?.#b", "ts", "An optional chain cannot contain private identifiers (1:3)"));
    // tsc leaves these to its checker: no parse error
    CHECK(!THasError("'use strict'; with (a) {} var let = 1; delete x; return; yield = 1; arguments = 2", "ts"));
    CHECK(!THasError("var; for (var of of) {} const x; class A { constructor() { super() } }", "ts"));
    // JS options never see TypeScript syntax
    CHECK(PHasError("let x: number", false, false));

    // recovery keeps going past a broken member
    JsParseResult rec;
    T(&rec, "class A { m(: number) {} n() {} }\ninterface I { a: }\nlet ok = 1", "ts");
    CHECK(rec.has_error);
    CHECK(CountType(rec.program, JSN_VariableDeclaration) == 1);
    js_parse_result_free(&rec);
}

static int RunUnitTests(void) {
    TestBasics();
    TestPositions();
    TestErrors();
    TestRecovery();
    TestJsx();
    TestCommentsAndTokens();
    TestModernSyntax();
    TestJsonShape();
    TestTypeScript();
    if (g_failures) {
        fprintf(stderr, "%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("js_parse_test: all %d checks passed\n", g_checks);
    return 0;
}

// The lines of a list file, as std::getline reads them (no empty last line
// after a final '\n'). False if the file cannot be read.
static bool ReadLines(const char *path, StrList *lines) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return false;
    }
    StrView rest = str_view(&text);
    while (rest.len) {
        size_t nl = sv_find_char(rest, '\n', 0);
        if (nl == SV_NPOS) {
            strlist_push(lines, rest);
            break;
        }
        strlist_push(lines, sv_sub(rest, 0, nl));
        rest = sv_tail(rest, nl + 1);
    }
    str_free(&text);
    return true;
}

// `ls >> word`: skips leading whitespace, then takes a run of non-space.
static StrView NextWord(StrView *rest) {
    size_t i = 0;
    while (i < rest->len && isspace((unsigned char)rest->ptr[i])) i++;
    size_t b = i;
    while (i < rest->len && !isspace((unsigned char)rest->ptr[i])) i++;
    StrView w = sv_sub(*rest, b, i - b);
    *rest = sv_tail(*rest, i);
    return w;
}

// `std::getline(ls >> std::ws, path)`: the rest after leading whitespace.
static StrView Rest(StrView rest) {
    size_t i = 0;
    while (i < rest.len && isspace((unsigned char)rest.ptr[i])) i++;
    return sv_tail(rest, i);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--json") == 0) {
        const char *mode = "auto";
        bool jsx = false, keepGoing = false, tokens = false;
        const char *lang = "";
        const char *file = NULL;
        for (int i = 2; i < argc; ++i) {
            if (!strcmp(argv[i], "--module"))
                mode = "module";
            else if (!strcmp(argv[i], "--script"))
                mode = "script";
            else if (!strcmp(argv[i], "--auto"))
                mode = "auto";
            else if (!strcmp(argv[i], "--jsx"))
                jsx = true;
            else if (!strcmp(argv[i], "--ts"))
                lang = "ts";
            else if (!strcmp(argv[i], "--tsx"))
                lang = "tsx";
            else if (!strcmp(argv[i], "--dts"))
                lang = "dts";
            else if (!strcmp(argv[i], "--mts"))
                lang = "mts";
            else if (!strcmp(argv[i], "--cts"))
                lang = "cts";
            else if (!strcmp(argv[i], "--keep-going"))
                keepGoing = true;
            else if (!strcmp(argv[i], "--tokens"))
                tokens = true;
            else
                file = argv[i];
        }
        Str src = STR_INIT;
        if (!file || !fs_read_file(file, &src)) {
            str_free(&src);
            fprintf(stderr, "usage: %s --json [--module|--script|--auto] [--jsx] FILE\n", argv[0]);
            return 2;
        }
        if (tokens) {
            // acorn's onToken stream: [[label, start, end], ...] (UTF-16)
            JsParseOptions o;
            js_parse_options_init(&o);
            o.jsx = jsx || streq(lang, "tsx");
            o.typescript = streq(lang, "ts") || streq(lang, "tsx") || streq(lang, "dts");
            o.dts = streq(lang, "dts");
            o.tokens = true;
            o.source_type = streq(mode, "script") ? JS_SOURCE_SCRIPT : JS_SOURCE_MODULE;
            JsParseResult t;
            js_parse(&t, str_view(&src), &o);
            if (streq(mode, "auto") && t.has_error) {
                o.source_type = JS_SOURCE_SCRIPT;
                JsParseResult t2;
                js_parse(&t2, str_view(&src), &o);
                if (!t2.has_error) {
                    js_parse_result_free(&t);
                    t = t2;
                } else {
                    js_parse_result_free(&t2);
                }
            }
            Str o2 = STR_INIT;
            str_push(&o2, '[');
            for (size_t i = 0; i < t.tokens.len; ++i) {
                const JsToken *k = &t.tokens.items[i];
                if (i) str_push(&o2, ',');
                str_append_cstr(&o2, "[\"");
                for (const char *c = k->type; *c; c++) {
                    if (*c == '"' || *c == '\\') str_push(&o2, '\\');
                    str_push(&o2, *c);
                }
                str_appendf(&o2, "\",%u,%u]", (unsigned)k->ustart, (unsigned)k->uend);
            }
            str_append_cstr(&o2, "]\n");
            fwrite(o2.ptr, 1, o2.len, stdout);
            int rc = t.has_error ? 1 : 0;
            str_free(&o2);
            js_parse_result_free(&t);
            str_free(&src);
            return rc;
        }
        if (!*lang) lang = jsx ? "jsx" : "js";
        JsParseResult r;
        Run(&r, str_view(&src), mode, lang);
        Str j = STR_INIT;
        if (keepGoing) {
            // the recovered tree, then every error recorded. (The C++
            // version cleared a copy's has_error, which its JSON writer never
            // looked at, and wrote each error through an empty result; this
            // keeps that output.)
            js_parse_to_json(&j, &r, true);
            str_truncate(&j, j.len - 1);
            str_append_cstr(&j, ",\"errors\":[");
            for (size_t i = 0; i < r.errors.len; ++i) {
                if (i) str_push(&j, ',');
                JsParseResult e;
                js_parse_result_init(&e);
                js_parse_to_json(&j, &e, true);
                js_parse_result_free(&e);
            }
            str_append_cstr(&j, "]}");
        } else {
            js_parse_to_json(&j, &r, true);
        }
        fwrite(j.ptr, 1, j.len, stdout);
        fputc('\n', stdout);
        str_free(&j);
        js_parse_result_free(&r);
        str_free(&src);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--json-list") == 0) {
        StrList lines = STRLIST_INIT;
        ReadLines(argv[2], &lines);
        for (size_t n = 1; n <= lines.len; ++n) {
            StrView rest = str_view(&lines.items[n - 1]);
            Str mode = str_from(NextWord(&rest));
            Str jsx = str_from(NextWord(&rest));
            Str path = str_from(Rest(rest));
            Str src = STR_INIT;
            Str j = STR_INIT;
            if (path.len == 0 || !fs_read_file(str_cstr(&path), &src)) {
                str_append_cstr(&j, "{\"io_error\":true}");
            } else {
                JsParseResult r;
                Run(&r, str_view(&src), str_cstr(&mode), str_cstr(&jsx));
                js_parse_to_json(&j, &r, true);
                js_parse_result_free(&r);
            }
            str_push(&j, '\n');
            Str out = str_printf("%s/%zu.json", argv[3], n);
            fs_write_file(str_cstr(&out), str_view(&j));
            str_free(&out);
            str_free(&j);
            str_free(&src);
            str_free(&path);
            str_free(&jsx);
            str_free(&mode);
        }
        strlist_free(&lines);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--errors-list") == 0) {
        StrList lines = STRLIST_INIT;
        ReadLines(argv[2], &lines);
        for (size_t n = 0; n < lines.len; ++n) {
            StrView rest = str_view(&lines.items[n]);
            Str lang = str_from(NextWord(&rest));
            Str path = str_from(Rest(rest));
            Str src = STR_INIT;
            if (path.len == 0 || !fs_read_file(str_cstr(&path), &src)) {
                printf("io_error\n");
            } else {
                JsParseResult r;
                Run(&r, str_view(&src), "auto", str_cstr(&lang));
                if (!r.has_error || r.errors.len == 0) {
                    printf("ok\n");
                } else {
                    const JsError *e = &r.errors.items[0];
                    printf("error %u %u:%u %s\n", (unsigned)e->upos, (unsigned)e->loc.line, (unsigned)e->loc.column,
                           str_cstr(&e->message));
                }
                fflush(stdout);
                js_parse_result_free(&r);
            }
            str_free(&src);
            str_free(&path);
            str_free(&lang);
        }
        strlist_free(&lines);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--shape") == 0) {
        Str src = STR_INIT;
        if (!fs_read_file(argv[3], &src)) {
            str_free(&src);
            return 2;
        }
        JsParseResult r;
        Run(&r, str_view(&src), "auto", argv[2] + 2);
        Str out = STR_INIT;
        Shape(&out, &r);
        fwrite(out.ptr, 1, out.len, stdout);
        int rc = r.has_error ? 1 : 0;
        str_free(&out);
        js_parse_result_free(&r);
        str_free(&src);
        return rc;
    }
    if (argc == 4 && strcmp(argv[1], "--shape-list") == 0) {
        StrList lines = STRLIST_INIT;
        ReadLines(argv[2], &lines);
        for (size_t n = 1; n <= lines.len; ++n) {
            StrView rest = str_view(&lines.items[n - 1]);
            Str lang = str_from(NextWord(&rest));
            Str path = str_from(Rest(rest));
            Str src = STR_INIT, out = STR_INIT;
            if (path.len != 0 && fs_read_file(str_cstr(&path), &src)) {
                JsParseResult r;
                Run(&r, str_view(&src), "auto", str_cstr(&lang));
                Shape(&out, &r);
                js_parse_result_free(&r);
            }
            Str name = str_printf("%s/%zu.txt", argv[3], n);
            fs_write_file(str_cstr(&name), str_view(&out));
            str_free(&name);
            str_free(&out);
            str_free(&src);
            str_free(&path);
            str_free(&lang);
        }
        strlist_free(&lines);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--bench") == 0) {
        Str src = STR_INIT;
        if (!fs_read_file(argv[2], &src)) {
            str_free(&src);
            return 2;
        }
        struct timespec t0, t1;
        timespec_get(&t0, TIME_UTC);
        JsParseResult r;
        js_parse_auto(&r, str_view(&src), NULL);
        timespec_get(&t1, TIME_UTC);
        double ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        Str e = STR_INIT;
        if (r.has_error) FirstError(&e, &r);
        printf("%s: %.2f ms, %s\n", argv[2], ms, r.has_error ? str_cstr(&e) : "ok");
        str_free(&e);
        js_parse_result_free(&r);
        str_free(&src);
        return 0;
    }
    return RunUnitTests();
}
