// Windowless test for js_lsp*.c -- the analysis half of mep's own
// JavaScript language server (`mep-js-lsp`). Drives the pure functions
// directly: no process, no JSON-RPC client. CHECK(), never assert(): the
// Release build strips assert().
//
// The parser's agreement with acorn is js_parse_test's and
// tools/js_parse_check.py's business; the lints' agreement with ESLint is
// measured over the corpus (help/js-lsp.org). The cases here pin each
// feature's behaviour.
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/fs.h"
#include "base/str.h"
#include "js_lsp.h"
#include "js_lsp_dts.h"

#if defined(_WIN32)
#include <process.h>
#include <sys/utime.h>
#define getpid _getpid
static int setenv(const char *k, const char *v, int overwrite) {
    (void)overwrite;
    return _putenv_s(k, v);
}
static int unsetenv(const char *k) { return _putenv_s(k, ""); }
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static int g_checks = 0;
static int g_failed = 0;

static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    g_failed++;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
}
#define CHECK(c) Check((c), #c, __LINE__)

// The lines of `text` (views into it), split at '\n'; a trailing '\n' gives
// a last empty line.
typedef ARRAY(StrView) Lines;

static void L(Lines *out, StrView text) {
    out->len = 0;
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') {
            array_push(out, sv_sub(text, start, i - start));
            start = i + 1;
        }
    }
    array_push(out, sv_tail(text, start));
}

static JsLspDoc *AD(const char *src, JsLspDialectKind d) {
    Lines lines = ARRAY_INIT;
    L(&lines, sv_from_cstr(src));
    JsLspDoc *doc = js_lsp_analyze(lines.items, lines.len, d, SV_LIT(""));
    array_free(&lines);
    return doc;
}

static JsLspDoc *A(const char *src) { return AD(src, JS_LSP_AUTO); }

// Replaces `*ds` with the diagnostics of `src`.
static void Diags(JsLspDiagArray *ds, const char *src, JsLspDialectKind d) {
    js_lsp_diags_free(ds);
    JsLspDoc *doc = AD(src, d);
    js_lsp_diagnostics(doc, ds);
    js_lsp_doc_free(doc);
}

static int Count(const JsLspDiagArray *ds, const char *code) {
    int n = 0;
    for (size_t i = 0; i < ds->len; i++) {
        if (sv_eq_cstr(str_view(&ds->items[i].code), code)) n++;
    }
    return n;
}

// Count(Diags(src, d), code)
static int DCount(const char *src, JsLspDialectKind d, const char *code) {
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, src, d);
    int n = Count(&ds, code);
    js_lsp_diags_free(&ds);
    return n;
}

// Diags(src, d).empty()
static bool DEmpty(const char *src, JsLspDialectKind d) {
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, src, d);
    bool empty = ds.len == 0;
    js_lsp_diags_free(&ds);
    return empty;
}

static const JsLspDiag *Find(const JsLspDiagArray *ds, const char *code) {
    for (size_t i = 0; i < ds->len; i++) {
        if (sv_eq_cstr(str_view(&ds->items[i].code), code)) return &ds->items[i];
    }
    return NULL;
}

static bool Eq(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }

static bool HasLabel(const JsLspItemArray *items, const char *label) {
    for (size_t i = 0; i < items->len; i++) {
        if (Eq(&items->items[i].label, label)) return true;
    }
    return false;
}

static int IndexOf(const JsLspItemArray *items, const char *label) {
    for (size_t i = 0; i < items->len; i++) {
        if (Eq(&items->items[i].label, label)) return (int)i;
    }
    return -1;
}

static bool Contains(const Str *hay, const char *needle) {
    return sv_find(str_view(hay), sv_from_cstr(needle), 0) != SV_NPOS;
}

// Replaces `*h` with the hover at (line, col).
static void Hover(JsLspHoverResult *h, const JsLspDoc *doc, int line, int col) {
    js_lsp_hover_free(h);
    js_lsp_hover_init(h);
    js_lsp_hover(doc, line, col, h);
}

// JsLspHover(doc, line, col).found
static bool HoverFound(const JsLspDoc *doc, int line, int col) {
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    js_lsp_hover(doc, line, col, &h);
    bool found = h.found;
    js_lsp_hover_free(&h);
    return found;
}

// Replaces `*items` with the completions at (line, col).
static void Completions(JsLspItemArray *items, const JsLspDoc *doc, int line, int col) {
    js_lsp_items_free(items);
    js_lsp_completions(doc, line, col, items);
}

// Replaces `*s` with the signature help at (line, col).
static void SignatureAt(JsLspSigHelp *s, const JsLspDoc *doc, int line, int col) {
    js_lsp_sig_free(s);
    js_lsp_sig_init(s);
    js_lsp_signature_at(doc, line, col, s);
}

// JsLspSignatureAt(doc, line, col).found
static bool SignatureFound(const JsLspDoc *doc, int line, int col) {
    JsLspSigHelp s;
    js_lsp_sig_init(&s);
    js_lsp_signature_at(doc, line, col, &s);
    bool found = s.found;
    js_lsp_sig_free(&s);
    return found;
}

static void Definition(JsLspRangeArray *out, const JsLspDoc *doc, int line, int col) {
    array_free(out);
    js_lsp_definition(doc, line, col, out);
}

static void References(JsLspRefArray *out, const JsLspDoc *doc, int line, int col) {
    array_free(out);
    js_lsp_references(doc, line, col, out);
}

// The old JsLspRename: replaces `*edits`; sets `*err` only when the rename
// cannot be done.
static void Rename(JsLspEditArray *edits, const JsLspDoc *doc, int line, int col, const char *new_name, Str *err) {
    js_lsp_edits_free(edits);
    Str e = STR_INIT;
    if (!js_lsp_rename(doc, line, col, sv_from_cstr(new_name), edits, &e)) str_set(err, str_view(&e));
    str_free(&e);
}

static void Symbols(JsLspSymArray *out, const JsLspDoc *doc) {
    js_lsp_syms_free(out);
    js_lsp_symbols(doc, out);
}

static const JsLspSym *SymFind(const JsLspSymArray *syms, const char *name) {
    for (size_t i = 0; i < syms->len; i++) {
        if (Eq(&syms->items[i].name, name)) return &syms->items[i];
    }
    return NULL;
}

static void TestDialects(void) {
    CHECK(js_lsp_dialect_for_path(SV_LIT("a/b.mjs")) == JS_LSP_MODULE);
    CHECK(js_lsp_dialect_for_path(SV_LIT("file:///x/y.CJS")) == JS_LSP_SCRIPT);
    CHECK(js_lsp_dialect_for_path(SV_LIT("App.jsx")) == JS_LSP_JSX);
    CHECK(js_lsp_dialect_for_path(SV_LIT("a.ts")) == JS_LSP_TS);
    CHECK(js_lsp_dialect_for_path(SV_LIT("a.tsx")) == JS_LSP_TSX);
    CHECK(js_lsp_dialect_for_path(SV_LIT("a.mts")) == JS_LSP_TS && js_lsp_dialect_for_path(SV_LIT("a.cts")) == JS_LSP_TS);
    CHECK(js_lsp_dialect_for_path(SV_LIT("lib/index.d.ts")) == JS_LSP_DTS);
    CHECK(js_lsp_dialect_for_path(SV_LIT("a.d.mts")) == JS_LSP_DTS &&
          js_lsp_dialect_for_path(SV_LIT("styles.d.css.ts")) == JS_LSP_DTS);
    CHECK(js_lsp_dialect_for_path(SV_LIT("dir.d/a.ts")) == JS_LSP_TS);
    CHECK(js_lsp_dialect_for_path(SV_LIT("a.js")) == JS_LSP_AUTO);
}

static void TestSyntax(void) {
    // acorn's message, at acorn's position; only the first error.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "let a = 1;\nlet b = = 2;\nlet c = = 3;\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "syntax-error") == 1);
    const JsLspDiag *e = Find(&ds, "syntax-error");
    CHECK(e && Eq(&e->message, "Unexpected token") && e->range.line == 1 && e->range.col == 8);
    CHECK(e->severity == JS_LSP_SEV_ERROR);
    // No unused-* on a repaired tree.
    CHECK(Count(&ds, "no-unused-vars") == 0);
    // Module first, then script: `with` is fine in a script, `import` in a module.
    CHECK(DCount("with (o) { x; }\n", JS_LSP_AUTO, "syntax-error") == 0);
    CHECK(DCount("import x from 'y';\nx();\n", JS_LSP_AUTO, "syntax-error") == 0);
    // ... but .mjs is always a module and .cjs always a script.
    CHECK(DCount("with (o) { x; }\n", JS_LSP_MODULE, "syntax-error") == 1);
    CHECK(DCount("import x from 'y';\nx();\n", JS_LSP_SCRIPT, "syntax-error") == 1);
    // JSX parses in a .js file too.
    CHECK(DCount("const App = () => <div className=\"a\">hi</div>;\nexport default App;\n", JS_LSP_AUTO,
                 "syntax-error") == 0);
    JsLspDiagArray unterminated = ARRAY_INIT;
    Diags(&unterminated, "const s = 'abc\n", JS_LSP_AUTO);
    CHECK(Find(&unterminated, "syntax-error") &&
          Eq(&Find(&unterminated, "syntax-error")->message, "Unterminated string constant"));
    js_lsp_diags_free(&unterminated);
    // A hashbang line is fine.
    CHECK(DEmpty("#!/usr/bin/env node\nconsole.log(1);\n", JS_LSP_AUTO));
    js_lsp_diags_free(&ds);
}

// ---- TypeScript ----

#define kTs JS_LSP_TS

static bool HasUnused(const JsLspDiagArray *ds, const char *name) {
    Str want = STR_INIT;
    str_appendf(&want, "'%s'", name);
    bool found = false;
    for (size_t i = 0; i < ds->len && !found; i++) {
        const JsLspDiag *d = &ds->items[i];
        if (Eq(&d->code, "no-unused-vars") && sv_starts_with(str_view(&d->message), str_view(&want))) found = true;
    }
    str_free(&want);
    return found;
}

static void TestTsSyntax(void) {
    // Types parse; tsc's parser's errors are reported, in acorn's words.
    CHECK(DEmpty("export let x: number = 1;\nexport function f<T>(a: T): T { return a; }\n", kTs));
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "export let x: = 1;\n", kTs);
    CHECK(Count(&ds, "syntax-error") == 1);
    js_lsp_diags_free(&ds);
    // `<T>x` is an assertion in .ts and a tag in .tsx.
    CHECK(DCount("export const a = <any>window;\n", kTs, "syntax-error") == 0);
    CHECK(DCount("export const a = <div>hi</div>;\n", JS_LSP_TSX, "syntax-error") == 0);
    CHECK(DCount("export const a = <div>hi</div>;\n", kTs, "syntax-error") == 1);
    // tsc leaves duplicate declarations to its checker; so does the parse.
    CHECK(DCount("export function f(a: string): void;\nexport function f(a: any) { return a; }\n", kTs,
                 "syntax-error") == 0);
}

static void TestTsUnused(void) {
    // A type imported only to annotate is used; an import nothing names is not.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "import type { A } from 'a';\nimport { B, C } from 'b';\nexport let v: A = 1 as unknown as B;\n", kTs);
    CHECK(!HasUnused(&ds, "A") && !HasUnused(&ds, "B") && HasUnused(&ds, "C"));
    // Types and values are separate namespaces: an interface does not satisfy a value use...
    Diags(&ds, "interface Box { w: number }\nconst Box2 = 1;\nexport const b: Box = { w: Box2 };\n", kTs);
    CHECK(!HasUnused(&ds, "Box") && !HasUnused(&ds, "Box2"));
    // ...and one name can be both (declaration merging): one variable, used either way.
    Diags(&ds, "const Val = 1;\ntype Val = number;\nexport let u: Val;\n", kTs);
    CHECK(!HasUnused(&ds, "Val") && Count(&ds, "no-redeclare") == 0);
    // Unused interfaces, type aliases, enums, namespaces; a self-reference is not a use.
    Diags(&ds,
          "interface Node2 { next: Node2 }\ntype Rec = { r: Rec };\nenum E { X, Y = X + 1 }\nnamespace N { export const z = 1; }\nexport {};\n",
          kTs);
    CHECK(HasUnused(&ds, "Node2") && HasUnused(&ds, "Rec") && HasUnused(&ds, "E") && HasUnused(&ds, "N"));
    CHECK(!HasUnused(&ds, "X") && !HasUnused(&ds, "Y") && !HasUnused(&ds, "z"));  // members, exported
    CHECK(Eq(&Find(&ds, "no-unused-vars")->message, "'Node2' is defined but never used."));
    // Type parameters: a hint, like parameters.
    Diags(&ds, "export function g<T, U>(x: T): T { return x; }\n", kTs);
    CHECK(HasUnused(&ds, "U") && !HasUnused(&ds, "T"));
    for (size_t i = 0; i < ds.len; i++) {
        const JsLspDiag *d = &ds.items[i];
        if (sv_starts_with(str_view(&d->message), SV_LIT("'U'"))) CHECK(d->severity == JS_LSP_SEV_HINT);
    }
    // `infer`, mapped types, conditional types.
    Diags(&ds,
          "export type El<T> = T extends Array<infer E> ? E : never;\n"
          "export type Bad<T> = T extends Array<infer F> ? T : never;\n"
          "export type M<T> = { [K in keyof T]: string };\n",
          kTs);
    CHECK(!HasUnused(&ds, "E") && HasUnused(&ds, "F") && !HasUnused(&ds, "K"));
    // Signatures declare no variables: function types, overloads, interface methods.
    Diags(&ds,
          "export type Fn = (unusedParam: number) => void;\n"
          "export interface I { m(p: string): void; n<V>(): void }\n"
          "export function over(a: string): void;\n"
          "export function over(a: any): void { console.log(a); }\n",
          kTs);
    CHECK(!HasUnused(&ds, "unusedParam") && !HasUnused(&ds, "p") && !HasUnused(&ds, "a") && HasUnused(&ds, "V"));
    CHECK(Count(&ds, "no-redeclare") == 0);
    // An overloaded function's implementation may ignore a parameter some overload has.
    Diags(&ds, "function h(): void;\nfunction h(x: number): void;\nfunction h(x?: number) {}\nh();\n", kTs);
    CHECK(!HasUnused(&ds, "x") && !HasUnused(&ds, "h"));
    // Parameter properties are members; `this` is not a parameter.
    Diags(&ds,
          "export class K {\n  constructor(private readonly pp: number, public qq = 2) {}\n"
          "  m(this: K, z: number) { return z; }\n}\n",
          kTs);
    CHECK(!HasUnused(&ds, "pp") && !HasUnused(&ds, "qq") && !HasUnused(&ds, "this"));
    // `declare`, ambient modules, `declare global` and .d.ts files: nothing reported.
    Diags(&ds,
          "declare const amb: number;\ndeclare function ambf(x: number): void;\n"
          "declare namespace DN { const inner: number; }\ndeclare module 'm' { const mx: number; }\n"
          "declare global { interface Window { q: number } }\nexport {};\n",
          kTs);
    CHECK(Count(&ds, "no-unused-vars") == 0);
    CHECK(DCount("interface Unused<T> {}\ntype U2 = string;\nimport { x } from 'y';\n", JS_LSP_DTS,
                 "no-unused-vars") == 0);
    // `import x = require()`, `import y = A.B`, `export import`.
    Diags(&ds,
          "import * as NS from 'ns';\nimport eq = require('eq');\nimport eq2 = NS.Thing;\nexport import eq3 = NS.Other;\n",
          kTs);
    CHECK(HasUnused(&ds, "eq") && HasUnused(&ds, "eq2") && !HasUnused(&ds, "eq3") && !HasUnused(&ds, "NS"));
    // `typeof x` in a type: a value used only as a type.
    Diags(&ds, "const x9 = { a: 1 };\nexport type X9 = typeof x9;\n", kTs);
    const JsLspDiag *only = Find(&ds, "no-unused-vars");
    CHECK(only && Eq(&only->message, "'x9' is assigned a value but only used as a type."));
    // Qualified names, heritage, decorators, type arguments, `satisfies`, enum member scope.
    Diags(&ds,
          "import * as Q from 'q';\nimport { Base, Iface, dec, Arg, Sat } from 'r';\n"
          "export interface J extends Iface {}\n"
          "@dec export class Kk extends Base<Arg> implements Q.Thing { @dec f = 1; }\n"
          "export const s = {} satisfies Sat;\n",
          kTs);
    CHECK(Count(&ds, "no-unused-vars") == 0);
    // `export default Iface` and `export { type T }` name types.
    Diags(&ds, "interface Dflt {}\nexport default Dflt;\ntype T1 = 1;\nexport { type T1 };\n", kTs);
    CHECK(Count(&ds, "no-unused-vars") == 0);
    // A local value merging with an imported type takes the import's place.
    Diags(&ds,
          "import { Src } from 'm';\nlet Src: () => Src;\nexport function mk() { return Src || (Src = () => 1 as any); }\n",
          kTs);
    CHECK(Count(&ds, "no-import-assign") == 0);
    js_lsp_diags_free(&ds);
}

static void TestTsLints(void) {
    // no-undef is off: tsc checks names (with the project's lib and @types).
    CHECK(DCount("export const a = documnt.title;\n", kTs, "no-undef") == 0);
    CHECK(DCount("export const a = documnt.title;\n", JS_LSP_AUTO, "no-undef") == 1);
    // no-dupe-class-members allows overloads and `declare` fields, not real duplicates.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "export class D {\n  m(): void;\n  m(y?: number) { return y; }\n  n() {}\n  n() {}\n}\n", kTs);
    CHECK(Count(&ds, "no-dupe-class-members") == 1);
    // no-redeclare allows declaration merging, not `var x; var x;`.
    Diags(&ds,
          "export interface M { a: 1 }\nexport interface M { b: 2 }\nexport class M {}\nexport namespace M {}\n"
          "export function f() {}\nexport namespace f { export const k = 1; }\nvar r = 1; var r = 2;\nexport { r };\n",
          kTs);
    CHECK(Count(&ds, "no-redeclare") == 1);
    // Declarations that emit nothing are fine after a return.
    Diags(&ds, "export function q() {\n  return 1;\n  interface X {}\n  type Y = 1;\n  const enum Z { A }\n}\n", kTs);
    CHECK(Count(&ds, "no-unreachable") == 0);
    CHECK(DCount("export function q() {\n  return 1;\n  enum Z { A }\n}\n", kTs, "no-unreachable") == 1);
    // A type and a value of one name in nested scopes are not shadowing.
    Diags(&ds, "type T = number;\nexport function f2(x: T) { if (x) { const T = 1; return T; } }\n", kTs);
    CHECK(Count(&ds, "no-shadow") == 0);
    // The other rules still apply.
    CHECK(DCount("export const k = 1;\nexport function z() { k = 2; }\n", kTs, "no-const-assign") == 1);
    CHECK(DCount("export const o = { a: 1, a: 2 };\n", kTs, "no-dupe-keys") == 1);
    js_lsp_diags_free(&ds);
}

static const char *const kTsFeaturesSrc =
    "/** A point. */\n"                                         // 0
    "export interface Point { x: number; /** why */ y?: number }\n"  // 1
    "export type Pair<T> = [T, T];\n"                           // 2
    "export enum Color { Red = 1, Green }\n"                    // 3
    "export function dist(a: Point, b: Point = a): number { return a.x - b.x; }\n"  // 4
    "export const p: Point = { x: 1 };\n"                       // 5
    "export class Svc { constructor(private readonly url: string) {} get() { return this.url; } }\n"  // 6
    "export let s: string = '';\n"                              // 7
    "export let q: Promise<number>;\n";                         // 8

// The completions at the end of `line`, appended to the source as line 9.
static void TsWithLine(JsLspItemArray *items, const char *line) {
    Str text = str_from_cstr(kTsFeaturesSrc);
    str_append_cstr(&text, line);
    JsLspDoc *d = AD(str_cstr(&text), kTs);
    Completions(items, d, 9, (int)strlen(line));
    js_lsp_doc_free(d);
    str_free(&text);
}

static void TestTsFeatures(void) {
    JsLspDoc *doc = AD(kTsFeaturesSrc, kTs);
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    Hover(&h, doc, 1, 18);  // Point
    CHECK(h.found && Contains(&h.text, "```ts") && Contains(&h.text, "interface Point") && Contains(&h.text, "A point."));
    Hover(&h, doc, 4, 27);  // Point in `a: Point`: a type reference
    CHECK(h.found && Contains(&h.text, "interface Point"));
    Hover(&h, doc, 2, 13);  // Pair
    CHECK(h.found && Contains(&h.text, "type Pair<T> = [T, T]"));
    Hover(&h, doc, 2, 18);  // T
    CHECK(h.found && Contains(&h.text, "(type parameter) T"));
    Hover(&h, doc, 3, 21);  // Red
    CHECK(h.found && Contains(&h.text, "(enum member) Color.Red = 1"));
    Hover(&h, doc, 4, 16);  // dist
    CHECK(h.found && Contains(&h.text, "function dist(a: Point, b: Point = a): number"));
    Hover(&h, doc, 4, 31);  // b
    CHECK(h.found && Contains(&h.text, "(parameter) b: Point = a"));
    Hover(&h, doc, 5, 13);  // p
    CHECK(h.found && Contains(&h.text, "const p: Point"));
    Hover(&h, doc, 6, 49);  // url (parameter property)
    CHECK(h.found && Contains(&h.text, "(property) private readonly url: string"));
    Hover(&h, doc, 1, 48);  // y member signature, with its doc
    CHECK(h.found && Contains(&h.text, "y?: number") && Contains(&h.text, "why"));
    Hover(&h, doc, 8, 15);  // Promise: the TypeScript lib's documentation
    CHECK(h.found && Contains(&h.text, "Promise"));
    js_lsp_hover_free(&h);
    // Definition and references follow the type namespace.
    JsLspRangeArray defs = ARRAY_INIT;
    Definition(&defs, doc, 4, 27);
    CHECK(defs.len == 1 && defs.items[0].line == 1 && defs.items[0].col == 17);
    array_free(&defs);
    JsLspRefArray refs = ARRAY_INIT;
    References(&refs, doc, 1, 18);
    CHECK(refs.len == 4);  // the declaration + 3 type references
    array_free(&refs);
    // Completion: `x: |` offers types, not values; elsewhere values, not types.
    JsLspItemArray items = ARRAY_INIT;
    TsWithLine(&items, "let z: ");
    CHECK(HasLabel(&items, "Point") && HasLabel(&items, "Pair") && HasLabel(&items, "Color") && HasLabel(&items, "string") &&
          HasLabel(&items, "Promise") && !HasLabel(&items, "dist") && !HasLabel(&items, "p"));
    TsWithLine(&items, "let z2 = 1 as P");
    CHECK(HasLabel(&items, "Point") && HasLabel(&items, "Pair") && !HasLabel(&items, "p"));
    TsWithLine(&items, "di");
    CHECK(HasLabel(&items, "dist") && !HasLabel(&items, "Point"));
    // `x: T` members: the interface's, and the lib's for a lib type.
    TsWithLine(&items, "p.");
    CHECK(HasLabel(&items, "x") && HasLabel(&items, "y"));
    TsWithLine(&items, "s.");
    CHECK(HasLabel(&items, "toUpperCase"));
    TsWithLine(&items, "q.");  // q: Promise<number>, half-typed (the statement does not parse)
    CHECK(HasLabel(&items, "then") && HasLabel(&items, "catch"));
    js_lsp_items_free(&items);
    // Outline: interfaces with members, enums with members, parameter properties as fields.
    JsLspSymArray syms = ARRAY_INIT;
    Symbols(&syms, doc);
    CHECK(SymFind(&syms, "Point") && SymFind(&syms, "Point")->kind == JS_LSP_SYM_INTERFACE);
    CHECK(SymFind(&syms, "y") && SymFind(&syms, "y")->kind == JS_LSP_SYM_PROPERTY);
    CHECK(SymFind(&syms, "Color") && SymFind(&syms, "Color")->kind == JS_LSP_SYM_ENUM);
    CHECK(SymFind(&syms, "Green") && SymFind(&syms, "Green")->kind == JS_LSP_SYM_ENUM_MEMBER);
    CHECK(SymFind(&syms, "url") && SymFind(&syms, "url")->kind == JS_LSP_SYM_FIELD);
    CHECK(SymFind(&syms, "dist") && Eq(&SymFind(&syms, "dist")->detail, "(a: Point, b: Point = a): number"));
    // Overloads are listed once.
    JsLspDoc *doc2 =
        AD("export function o(a: string): void;\nexport function o(a: number): void;\nexport function o(a: any) {}\n", kTs);
    int n = 0;
    Symbols(&syms, doc2);
    for (size_t i = 0; i < syms.len; i++) n += Eq(&syms.items[i].name, "o");
    CHECK(n == 1);
    js_lsp_syms_free(&syms);
    js_lsp_doc_free(doc2);
    // Rename a type renames its type references.
    Str err = STR_INIT;
    JsLspEditArray edits = ARRAY_INIT;
    Rename(&edits, doc, 1, 18, "Pt", &err);
    CHECK(err.len == 0 && edits.len == 4);
    js_lsp_edits_free(&edits);
    str_free(&err);
    js_lsp_doc_free(doc);
}

static void TestUnused(void) {
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "import fs from 'fs';\nimport { a, b } from 'm';\nexport const c = a;\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-unused-vars") == 2);
    CHECK(Eq(&Find(&ds, "no-unused-vars")->message, "'fs' is defined but never used."));
    CHECK(Find(&ds, "no-unused-vars")->unnecessary);
    // assigned but never read
    Diags(&ds, "export function f() {\n  let x = 1;\n  x = 2;\n}\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-unused-vars") == 1);
    // ESLint reports the last assignment (so eslint-disable-next-line above it works).
    CHECK(Eq(&Find(&ds, "no-unused-vars")->message, "'x' is assigned a value but never used.") &&
          Find(&ds, "no-unused-vars")->range.line == 2);
    // `x++;` and `x += 1;` alone do not use x.
    CHECK(DCount("export function f() {\n  let n = 0;\n  n++;\n  n += 2;\n}\n", JS_LSP_AUTO, "no-unused-vars") == 1);
    CHECK(DCount("export function f() {\n  let n = 0;\n  n = n + 1;\n}\n", JS_LSP_AUTO, "no-unused-vars") == 1);
    CHECK(DCount("export function f() {\n  let n = 0;\n  return n++;\n}\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    // A function only calling itself is unused.
    CHECK(DCount("export {};\nfunction f(n) { return n ? f(n - 1) : 0; }\n", JS_LSP_AUTO, "no-unused-vars") == 1);
    // Exports, `_` names, rest siblings and /* exported */ count as used.
    CHECK(DCount("export function f() {}\nexport const g = 1;\nconst h = 2;\nexport { h };\n", JS_LSP_AUTO,
                 "no-unused-vars") == 0);
    CHECK(DCount("export function f() { const _ignored = 1; }\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    CHECK(DCount("export function f(o) { const { a, ...rest } = o; return rest; }\n", JS_LSP_AUTO,
                 "no-unused-vars") == 0);
    // A browser script's top-level names are globals; a node script's are not.
    CHECK(DCount("function onLoad() {}\nvar config = 1;\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    CHECK(DCount("const fs = require('fs');\nfunction helper() {}\n", JS_LSP_AUTO, "no-unused-vars") == 2);
    CHECK(DCount("/* exported onLoad */\nconst fs = require('fs');\nfunction onLoad() {}\nfs.x();\n", JS_LSP_AUTO,
                 "no-unused-vars") == 0);
    // JSX uses components, and classic-runtime JSX uses React.
    CHECK(DCount("import React from 'react';\nimport Foo from './Foo';\nexport const App = () => <Foo />;\n",
                 JS_LSP_AUTO, "no-unused-vars") == 0);
    CHECK(DCount("import Foo from './Foo';\nimport * as UI from './ui';\nexport const App = () => <UI.Box><Foo/></UI.Box>;\n",
                 JS_LSP_AUTO, "no-unused-vars") == 0);
    // A lowercase JSX tag is an element, not a variable.
    CHECK(DCount("import div from './d';\nexport const App = () => <div />;\n", JS_LSP_AUTO, "no-unused-vars") == 1);
    js_lsp_diags_free(&ds);
}

static void TestUnusedParams(void) {
    // After-used, and only for functions with their own signature: a hint.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "export {};\nfunction f(a, b, c) { return b; }\nf(1, 2, 3);\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-unused-vars") == 1);
    const JsLspDiag *d = Find(&ds, "no-unused-vars");
    CHECK(d->severity == JS_LSP_SEV_HINT && Eq(&d->message, "'c' is defined but never used."));
    // A callback implements someone else's interface.
    CHECK(DCount("export const xs = [1].map((v, i) => 1);\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    CHECK(DCount("export {};\nfunction handler(e) {}\ndocument.addEventListener('click', handler);\n", JS_LSP_AUTO,
                 "no-unused-vars") == 0);
    // A method too.
    CHECK(DCount("export class A { m(x) { return 1; } }\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    // A destructured name has no position to keep.
    CHECK(DCount("export {};\nconst f = ({ a, b }, c) => b + c;\nf();\n", JS_LSP_AUTO, "no-unused-vars") == 1);
    // Catch parameters: hint.
    Diags(&ds, "export function f() { try { g(); } catch (err) { return 1; } }\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-unused-vars") == 1 && Find(&ds, "no-unused-vars")->severity == JS_LSP_SEV_HINT);
    // A setter's parameter is required.
    CHECK(DCount("export const o = { set x(v) {} };\n", JS_LSP_AUTO, "no-unused-vars") == 0);
    js_lsp_diags_free(&ds);
}

static void TestUndef(void) {
    // Only near misses of names this server knows are reported.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "documnet.body.appendChild(x);\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-undef") == 1);
    CHECK(Eq(&Find(&ds, "no-undef")->message, "'documnet' is not defined. Did you mean 'document'?"));
    CHECK(DCount("myLibraryGlobal.init();\n", JS_LSP_AUTO, "no-undef") == 0);
    // A local in scope.
    Diags(&ds, "export function f() { const counter = 1; return countr + 1; }\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-undef") == 1 && Contains(&Find(&ds, "no-undef")->message, "'counter'"));
    // typeof never throws; /* global */ declares.
    CHECK(DCount("if (typeof documnet !== 'undefined') {}\n", JS_LSP_AUTO, "no-undef") == 0);
    CHECK(DCount("/* global documnet */\ndocumnet.x();\n", JS_LSP_AUTO, "no-undef") == 0);
    // A name used again and again is a global the file expects, not a typo.
    CHECK(DCount("consol.log(1);\nconsol.log(2);\nconsol.log(3);\n", JS_LSP_AUTO, "no-undef") == 0);
    // Host globals: node, test runners.
    CHECK(DCount("describe('x', () => { it('y', () => { expect(require('fs')).toBeTruthy(); }); });\n", JS_LSP_AUTO,
                 "no-undef") == 0);
    // In a module, assigning an undeclared name throws.
    Diags(&ds, "import x from 'x';\ntotal = x;\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-undef") == 1);
    // ... in a sloppy script it creates a global.
    CHECK(DCount("total = 1;\nconsole.log(total);\n", JS_LSP_AUTO, "no-undef") == 0);
    // with/eval: nothing can be known.
    CHECK(DCount("with (o) { documnet.x; }\n", JS_LSP_AUTO, "no-undef") == 0);
    js_lsp_diags_free(&ds);
}

static void TestAssignments(void) {
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "const x = 1;\nx = 2;\nexport { x };\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-const-assign") == 1 && Find(&ds, "no-const-assign")->severity == JS_LSP_SEV_ERROR);
    CHECK(Eq(&Find(&ds, "no-const-assign")->message, "'x' is constant."));
    CHECK(DCount("for (const k in o) { k; }\nfor (const v of a) { v; }\n", JS_LSP_AUTO, "no-const-assign") == 0);
    CHECK(DCount("import a from 'a';\na = 1;\n", JS_LSP_AUTO, "no-import-assign") == 1);
    CHECK(DCount("function f() {}\nf = 1;\n", JS_LSP_AUTO, "no-func-assign") == 1);
    CHECK(DCount("class C {}\nC = 1;\n", JS_LSP_AUTO, "no-class-assign") == 1);
    Diags(&ds, "let y = 1;\ny = y;\nconsole.log(y);\nconst o = {};\no.a.b = o.a.b;\n[y, o] = [y, o];\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-self-assign") == 4);
    CHECK(DCount("let y = 1;\ny = -y;\ny = y + 1;\nconsole.log(y);\n", JS_LSP_AUTO, "no-self-assign") == 0);
    // var redeclared
    CHECK(DCount("var a = 1;\nvar a = 2;\n", JS_LSP_AUTO, "no-redeclare") == 1);
    js_lsp_diags_free(&ds);
}

static void TestStructure(void) {
    CHECK(DCount("const o = { a: 1, b: 2, a: 3, 'b': 4, 1: 0, '1': 0 };\n", JS_LSP_AUTO, "no-dupe-keys") == 3);
    CHECK(DCount("const o = { get a() { return 1; }, set a(v) {} };\n", JS_LSP_AUTO, "no-dupe-keys") == 0);
    CHECK(DCount("const o = { get a() { return 1; }, a: 2 };\n", JS_LSP_AUTO, "no-dupe-keys") == 1);
    CHECK(DCount("class A { m() {} m() {} static m() {} get g() { return 1; } set g(v) {} }\n", JS_LSP_AUTO,
                 "no-dupe-class-members") == 1);
    CHECK(DCount("switch (x) { case 1: break; case 'a': break; case 1: break; case f(): break; case f(): break; }\n",
                 JS_LSP_AUTO, "no-duplicate-case") == 2);  // same text, as ESLint compares them
    // unreachable
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "function f() {\n  return 1;\n  g();\n  h();\n}\n", JS_LSP_AUTO);
    CHECK(Count(&ds, "no-unreachable") == 1);
    const JsLspDiag *u = Find(&ds, "no-unreachable");
    CHECK(u->range.line == 2 && u->range.end_line == 3 && u->unnecessary);
    CHECK(DCount("function f() {\n  return g();\n  function g() {}\n  var x;\n}\n", JS_LSP_AUTO, "no-unreachable") == 0);
    CHECK(DCount("function f(a) {\n  if (a) return 1; else throw a;\n  g();\n}\n", JS_LSP_AUTO, "no-unreachable") == 1);
    CHECK(DCount("function f(a) {\n  if (a) return 1;\n  g();\n}\n", JS_LSP_AUTO, "no-unreachable") == 0);
    CHECK(DCount("for (;;) { if (a) { break; } else { continue; } x(); }\n", JS_LSP_AUTO, "no-unreachable") == 1);
    CHECK(DCount("function f(a) { switch (a) { case 1: return; f(); case 2: g(); } }\n", JS_LSP_AUTO,
                 "no-unreachable") == 1);
    CHECK(DCount("function f() { try { return 1; } finally { g(); } h(); }\n", JS_LSP_AUTO, "no-unreachable") == 1);
    CHECK(DCount("function f() { try { return 1; } catch (e) { g(e); } h(); }\n", JS_LSP_AUTO, "no-unreachable") == 0);
    // NaN, self-compare, typeof, negation
    CHECK(DCount("if (x == NaN || x === Number.NaN) {}\n", JS_LSP_AUTO, "use-isnan") == 2);
    CHECK(DCount("switch (NaN) { case NaN: break; }\n", JS_LSP_AUTO, "use-isnan") == 2);
    CHECK(DCount("if (x === x) {}\nif (a.b < a.b) {}\n", JS_LSP_AUTO, "no-self-compare") == 2);
    CHECK(DCount("if (x !== x) {}\n", JS_LSP_AUTO, "no-self-compare") == 0);  // the NaN test
    CHECK(DCount("if (typeof x === 'strng' || typeof y == 'object' || 'fucntion' !== typeof z) {}\n", JS_LSP_AUTO,
                 "valid-typeof") == 2);
    CHECK(DCount("if (!key in obj) {}\nif (!(key in obj)) {}\nif ((!a) in b) {}\n", JS_LSP_AUTO,
                 "no-unsafe-negation") == 1);
    // empty blocks: info; a comment counts as content; function bodies are fine.
    Diags(&ds, "if (a) {}\nif (b) { /* nothing */ }\nfunction f() {}\ntry { g(); } catch (e) {}\nswitch (a) {}\n",
          JS_LSP_AUTO);
    CHECK(Count(&ds, "no-empty") == 3 && Find(&ds, "no-empty")->severity == JS_LSP_SEV_INFORMATION);
    // duplicate params in sloppy code (strict code is a syntax error)
    CHECK(DCount("function f(a, a) { return a; }\nf();\n", JS_LSP_AUTO, "no-dupe-args") == 1);
    // shadowing inside one function: info
    Diags(&ds,
          "export function f(a) {\n  const x = 1;\n  if (a) {\n    const x = 2;\n    return x;\n  }\n  return x;\n}\n",
          JS_LSP_AUTO);
    CHECK(Count(&ds, "no-shadow") == 1 && Find(&ds, "no-shadow")->severity == JS_LSP_SEV_INFORMATION);
    CHECK(DCount("export const x = 1;\nexport function f() { const x = 2; return x; }\n", JS_LSP_AUTO, "no-shadow") == 0);
    js_lsp_diags_free(&ds);
}

static void TestDirectives(void) {
    const char *bad = "if (x == NaN) {}\n";
    CHECK(DCount(bad, JS_LSP_AUTO, "use-isnan") == 1);
    CHECK(DCount("if (x == NaN) {} // eslint-disable-line\n", JS_LSP_AUTO, "use-isnan") == 0);
    CHECK(DCount("if (x == NaN) {} // eslint-disable-line use-isnan\n", JS_LSP_AUTO, "use-isnan") == 0);
    CHECK(DCount("if (x == NaN) {} // eslint-disable-line no-undef\n", JS_LSP_AUTO, "use-isnan") == 1);
    CHECK(DCount("// eslint-disable-next-line use-isnan, no-empty -- legacy\nif (x == NaN) {}\n", JS_LSP_AUTO,
                 "use-isnan") == 0);
    CHECK(DCount("/* eslint-disable */\nif (x == NaN) {}\n/* eslint-enable */\nif (y == NaN) {}\n", JS_LSP_AUTO,
                 "use-isnan") == 1);
    CHECK(DCount("/* eslint-disable no-empty */\nif (x == NaN) {}\n", JS_LSP_AUTO, "use-isnan") == 1);
    // A plugin-qualified name still names our rule.
    CHECK(DCount("export {};\nconst a = 1; // eslint-disable-line @typescript-eslint/no-unused-vars\n", JS_LSP_AUTO,
                 "no-unused-vars") == 0);
}

static void TestHover(void) {
    const char *src =
        "/**\n"
        " * Adds two numbers.\n"
        " * @param {number} a - the first\n"
        " * @returns {number} the sum\n"
        " */\n"
        "function add(a, b = 2) { return a + b; }\n"
        "const total = add(1);\n"
        "const xs = [1, 2].map(n => n * 2);\n"
        "const el = document.getElementById('x');\n"
        "Math.max(total, 1);\n"
        "el.focus();\n"
        "const cfg = { port: 80, /** the host */ host: 'h' };\n"
        "cfg.port;\n";
    JsLspDoc *doc = A(src);
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    Hover(&h, doc, 5, 10);  // add
    CHECK(h.found && Contains(&h.text, "function add(a, b = 2)") && Contains(&h.text, "Adds two numbers."));
    CHECK(Contains(&h.text, "*@param* `a` `number` — the first"));
    Hover(&h, doc, 6, 15);  // add( in total = add(1)
    CHECK(h.found && Contains(&h.text, "function add"));
    Hover(&h, doc, 5, 16);  // b
    CHECK(h.found && Contains(&h.text, "(parameter) b = 2"));
    Hover(&h, doc, 5, 13);  // a
    CHECK(h.found && Contains(&h.text, "(parameter) a") && Contains(&h.text, "the first"));
    Hover(&h, doc, 7, 18);  // map
    CHECK(h.found && Contains(&h.text, "Array.prototype.map") && Contains(&h.text, "callbackfn"));
    Hover(&h, doc, 9, 6);  // max
    CHECK(h.found && Contains(&h.text, "Math.max") && Contains(&h.text, "*ECMAScript*"));
    Hover(&h, doc, 8, 22);  // getElementById
    CHECK(h.found && Contains(&h.text, "getElementById(elementId: string)"));
    Hover(&h, doc, 8, 7);  // el: its type comes from the DOM's signature
    CHECK(h.found && Contains(&h.text, "*Type:* `HTMLElement`"));
    Hover(&h, doc, 10, 4);  // el.focus: HTMLElement's member
    CHECK(h.found && Contains(&h.text, "focus"));
    Hover(&h, doc, 12, 5);  // cfg.port: the file's own member
    CHECK(h.found && Contains(&h.text, "port: 80"));
    Hover(&h, doc, 11, 41);  // host key with its JSDoc
    CHECK(h.found && Contains(&h.text, "the host"));
    Hover(&h, doc, 9, 1);  // Math
    CHECK(h.found && Contains(&h.text, "class Math"));
    CHECK(!HoverFound(doc, 0, 1));  // in a comment
    js_lsp_hover_free(&h);
    js_lsp_doc_free(doc);
}

static const char *const kCompletionSrc =
    "import { readFile } from 'fs';\n"
    "const config = { port: 80, host: 'x', start() {} };\n"
    "class Box { constructor() { this.width = 1; } area() { return 0; } }\n"
    "function run(alpha, beta) {\n"
    "  const local = 1;\n"
    "  \n"
    "}\n";

// After a dot, each on a half-typed line (the usual state when completion is asked for).
static void Member(JsLspItemArray *items, const char *line) {
    Str text = str_from_cstr(kCompletionSrc);
    const size_t at = sv_find(str_view(&text), SV_LIT("  \n}"), 0);
    str_insert(&text, at + 2, sv_from_cstr(line));
    JsLspDoc *d = A(str_cstr(&text));
    Completions(items, d, 5, 2 + (int)strlen(line));
    js_lsp_doc_free(d);
    str_free(&text);
}

// JsLspCompletions(*A(src), line, col), into `items`.
static void CompleteIn(JsLspItemArray *items, const char *src, int line, int col) {
    JsLspDoc *d = A(src);
    Completions(items, d, line, col);
    js_lsp_doc_free(d);
}

static void TestCompletion(void) {
    JsLspDoc *doc = A(kCompletionSrc);
    JsLspItemArray items = ARRAY_INIT;
    Completions(&items, doc, 5, 2);
    CHECK(HasLabel(&items, "local") && HasLabel(&items, "alpha") && HasLabel(&items, "run") && HasLabel(&items, "config") &&
          HasLabel(&items, "readFile") && HasLabel(&items, "Box") && HasLabel(&items, "arguments"));
    CHECK(HasLabel(&items, "function") && HasLabel(&items, "return"));
    CHECK(IndexOf(&items, "local") < IndexOf(&items, "config"));  // innermost first
    js_lsp_doc_free(doc);
    Member(&items, "config.");
    CHECK(HasLabel(&items, "port") && HasLabel(&items, "host") && HasLabel(&items, "start") && !HasLabel(&items, "local"));
    Member(&items, "Math.");
    CHECK(HasLabel(&items, "max") && HasLabel(&items, "PI") && HasLabel(&items, "floor"));
    Member(&items, "'abc'.");
    CHECK(HasLabel(&items, "toUpperCase") && HasLabel(&items, "padStart"));
    Member(&items, "[1, 2].");
    CHECK(HasLabel(&items, "push") && HasLabel(&items, "map") && HasLabel(&items, "length"));
    Member(&items, "document.");
    CHECK(HasLabel(&items, "getElementById") && HasLabel(&items, "body"));
    Member(&items, "document.body.");
    CHECK(HasLabel(&items, "appendChild") && HasLabel(&items, "focus"));
    Member(&items, "new Box().");
    CHECK(HasLabel(&items, "area"));
    Member(&items, "const b = new Box(); b.");
    CHECK(HasLabel(&items, "area") && HasLabel(&items, "width"));
    CompleteIn(&items, "class Box { constructor() { this.width = 1; } area() { return this. } }\n", 0, 67);
    CHECK(HasLabel(&items, "width") && HasLabel(&items, "area"));
    // A prefix narrows, and the replace range covers it.
    CompleteIn(&items, "const counter = 1;\ncou", 1, 3);
    CHECK(HasLabel(&items, "counter") && !HasLabel(&items, "return"));
    CHECK(items.len != 0 && items.items[0].replace_start == 0 && items.items[0].replace_end == 3);
    CompleteIn(&items, "parseF", 0, 6);
    CHECK(HasLabel(&items, "parseFloat"));
    // Nothing in strings and comments.
    CompleteIn(&items, "const s = 'ab';\n// co\n", 0, 12);
    CHECK(items.len == 0);
    CompleteIn(&items, "const s = 'ab';\n// co\n", 1, 5);
    CHECK(items.len == 0);
    js_lsp_items_free(&items);
}

static void TestSignatures(void) {
    const char *src =
        "/** Joins things. */\n"
        "function join(sep, ...parts) { return parts.join(sep); }\n"
        "join(',', a, b, c);\n"
        "parseInt('12', 10);\n"
        "Math.max(1, 2);\n"
        "[1].map(x => x, this);\n"
        "new AbortController();\n"
        "new Point(1, );\n"
        "class Point { constructor(x, y) {} }\n";
    JsLspDoc *doc = A(src);
    JsLspSigHelp sh;
    js_lsp_sig_init(&sh);
    SignatureAt(&sh, doc, 2, 5);
    CHECK(sh.found && Eq(&sh.label, "join(sep, ...parts)") && sh.params.len == 2 && sh.active_param == 0);
    CHECK(Contains(&sh.documentation, "Joins things."));
    SignatureAt(&sh, doc, 2, 15);
    CHECK(sh.found && sh.active_param == 1);  // the rest parameter absorbs the rest
    SignatureAt(&sh, doc, 3, 15);
    CHECK(sh.found && Contains(&sh.label, "parseInt(string: string, radix") && sh.params.len == 2 && sh.active_param == 1);
    SignatureAt(&sh, doc, 4, 9);
    CHECK(sh.found && Contains(&sh.label, "max(...values: number[])"));
    SignatureAt(&sh, doc, 5, 16);
    CHECK(sh.found && Contains(&sh.label, "map") && sh.active_param == 1);
    SignatureAt(&sh, doc, 7, 13);
    CHECK(sh.found && Eq(&sh.label, "Point(x, y)") && sh.active_param == 1);
    CHECK(!SignatureFound(doc, 1, 3));
    js_lsp_sig_free(&sh);
    js_lsp_doc_free(doc);
}

static void TestNavigation(void) {
    const char *src =
        "let count = 0;\n"
        "function bump(step) {\n"
        "  count += step;\n"
        "  return count;\n"
        "}\n"
        "{ let count = 5; count++; }\n"
        "outer: for (;;) { break outer; }\n"
        "const o = { go() {} };\n"
        "o.go();\n";
    JsLspDoc *doc = A(src);
    JsLspRangeArray defs = ARRAY_INIT;
    Definition(&defs, doc, 3, 10);
    CHECK(defs.len == 1 && defs.items[0].line == 0 && defs.items[0].col == 4);
    Definition(&defs, doc, 5, 18);  // the inner count
    CHECK(defs.len == 1 && defs.items[0].line == 5 && defs.items[0].col == 6);
    Definition(&defs, doc, 6, 26);  // break outer
    CHECK(defs.len == 1 && defs.items[0].line == 6 && defs.items[0].col == 0);
    Definition(&defs, doc, 8, 3);  // o.go
    CHECK(defs.len == 1 && defs.items[0].line == 7 && defs.items[0].col == 12);
    array_free(&defs);
    JsLspRefArray refs = ARRAY_INIT;
    References(&refs, doc, 0, 5);
    CHECK(refs.len == 3);  // declaration + 2 uses; the inner block's count is another variable
    CHECK(refs.items[0].is_definition && refs.items[1].is_write && !refs.items[2].is_write);
    References(&refs, doc, 6, 1);
    CHECK(refs.len == 2);
    array_free(&refs);
    js_lsp_doc_free(doc);
}

static void TestRename(void) {
    const char *src =
        "const a = 1;\n"
        "function f(x) {\n"
        "  const y = 2;\n"
        "  return a + x + y;\n"
        "}\n"
        "const o = { a };\n"
        "const { a: q } = o;\n"
        "export { a };\n";
    JsLspDoc *doc = A(src);
    Str err = STR_INIT;
    JsLspRenameResult t;
    js_lsp_rename_result_init(&t);
    js_lsp_prepare_rename(doc, 0, 6, &t);
    CHECK(t.found && Eq(&t.placeholder, "a"));
    js_lsp_rename_result_free(&t);
    JsLspEditArray edits = ARRAY_INIT;
    Rename(&edits, doc, 0, 6, "alpha", &err);
    CHECK(err.len == 0 && edits.len == 4);
    CHECK(Eq(&edits.items[2].new_text, "a: alpha"));     // shorthand property keeps its key
    CHECK(Eq(&edits.items[3].new_text, "alpha as a"));   // the export keeps its name
    // Captures are refused both ways.
    Rename(&edits, doc, 0, 6, "y", &err);  // a's use inside f would find f's y
    CHECK(Contains(&err, "captured"));
    str_clear(&err);
    Rename(&edits, doc, 2, 9, "a", &err);  // y -> a would hide the outer a used in f
    CHECK(Contains(&err, "hide"));
    str_clear(&err);
    Rename(&edits, doc, 1, 11, "f", &err);  // the parameter x -> f is fine (f is outer and unused inside)
    CHECK(err.len == 0);
    Rename(&edits, doc, 0, 6, "o", &err);
    CHECK(Contains(&err, "already declared"));
    str_clear(&err);
    Rename(&edits, doc, 0, 6, "class", &err);
    CHECK(Contains(&err, "not a valid"));
    str_clear(&err);
    // Imports keep the imported name; shorthand patterns their key.
    js_lsp_doc_free(doc);
    doc = A("import { readFile } from 'fs';\nconst { port } = cfg;\nreadFile(port);\n");
    Rename(&edits, doc, 2, 1, "rf", &err);
    CHECK(err.len == 0 && edits.len == 2 && Eq(&edits.items[0].new_text, "readFile as rf") &&
          Eq(&edits.items[1].new_text, "rf"));
    Rename(&edits, doc, 1, 9, "p", &err);
    CHECK(err.len == 0 && edits.len == 2 && Eq(&edits.items[0].new_text, "port: p"));
    // Labels.
    js_lsp_doc_free(doc);
    doc = A("loop: for (;;) { continue loop; }\n");
    Rename(&edits, doc, 0, 27, "again", &err);
    CHECK(err.len == 0 && edits.len == 2);
    js_lsp_doc_free(doc);
    // Globals and members are not renamed.
    doc = A("console.log(1);\n");
    js_lsp_rename_result_init(&t);
    js_lsp_prepare_rename(doc, 0, 2, &t);
    CHECK(!t.found);
    js_lsp_rename_result_free(&t);
    js_lsp_doc_free(doc);
    js_lsp_edits_free(&edits);
    str_free(&err);
}

static void TestSymbols(void) {
    const char *src =
        "import x from 'x';\n"
        "export function main(argv) {\n"
        "  function inner() {}\n"
        "  const helper = () => 1;\n"
        "  const local = 3;\n"
        "}\n"
        "export default class Shape extends Base {\n"
        "  static count = 0;\n"
        "  constructor() { super(); }\n"
        "  area() { return 0; }\n"
        "  get name() { return 'x'; }\n"
        "}\n"
        "const api = { get() {}, url: 'x' };\n"
        "module.exports.run = function () {};\n"
        "describe('suite', () => { it('works', () => {}); });\n";
    JsLspDoc *doc = A(src);
    JsLspSymArray syms = ARRAY_INIT;
    Symbols(&syms, doc);
    js_lsp_doc_free(doc);
    CHECK(SymFind(&syms, "main") && SymFind(&syms, "main")->kind == JS_LSP_SYM_FUNCTION &&
          Eq(&SymFind(&syms, "main")->detail, "(argv)"));
    CHECK(SymFind(&syms, "inner") && SymFind(&syms, "inner")->parent >= 0 &&
          Eq(&syms.items[(size_t)SymFind(&syms, "inner")->parent].name, "main"));
    CHECK(SymFind(&syms, "helper") && !SymFind(&syms, "local"));
    CHECK(SymFind(&syms, "Shape") && SymFind(&syms, "Shape")->kind == JS_LSP_SYM_CLASS &&
          Eq(&SymFind(&syms, "Shape")->detail, "extends Base"));
    CHECK(SymFind(&syms, "static count") && SymFind(&syms, "static count")->kind == JS_LSP_SYM_FIELD);
    CHECK(SymFind(&syms, "constructor") && SymFind(&syms, "constructor")->kind == JS_LSP_SYM_CONSTRUCTOR);
    CHECK(SymFind(&syms, "area") && SymFind(&syms, "name") && SymFind(&syms, "name")->kind == JS_LSP_SYM_PROPERTY);
    CHECK(SymFind(&syms, "api") && SymFind(&syms, "get") && SymFind(&syms, "url"));
    CHECK(SymFind(&syms, "module.exports.run"));
    CHECK(SymFind(&syms, "suite") && SymFind(&syms, "works") && SymFind(&syms, "works")->parent >= 0);
    js_lsp_syms_free(&syms);
}

static void TestFolds(void) {
    const char *src =
        "import a from 'a';\n"
        "import b from 'b';\n"
        "/*\n"
        " * header\n"
        " */\n"
        "function f() {\n"
        "  const o = {\n"
        "    x: 1,\n"
        "  };\n"
        "}\n"
        "// one\n"
        "// two\n";
    JsLspDoc *doc = A(src);
    JsLspFoldRangeArray folds = ARRAY_INIT;
    js_lsp_folds(doc, &folds);
    js_lsp_doc_free(doc);
    bool imports = false, comment = false, fn = false, obj = false, run = false;
    for (size_t i = 0; i < folds.len; i++) {
        const JsLspFoldRange *f = &folds.items[i];
        if (strcmp(f->kind, "imports") == 0 && f->start_line == 0 && f->end_line == 1) imports = true;
        if (strcmp(f->kind, "comment") == 0 && f->start_line == 2 && f->end_line == 4) comment = true;
        if (f->kind[0] == '\0' && f->start_line == 5 && f->end_line == 8) fn = true;
        if (f->kind[0] == '\0' && f->start_line == 6 && f->end_line == 7) obj = true;
        if (strcmp(f->kind, "comment") == 0 && f->start_line == 10 && f->end_line == 11) run = true;
    }
    array_free(&folds);
    CHECK(imports && comment && fn && obj && run);
}

static void TestPositions(void) {
    // Columns are bytes: a two-byte character before the error moves it by two.
    JsLspDiagArray ds = ARRAY_INIT;
    Diags(&ds, "const é = 1; const = 2;\n", JS_LSP_AUTO);
    const JsLspDiag *e = Find(&ds, "syntax-error");
    CHECK(e && e->range.col == 20);
    js_lsp_diags_free(&ds);
    JsLspDoc *doc = A("const naïve = 1;\nnaïve;\n");
    CHECK(HoverFound(doc, 1, 3));
    JsLspRefArray refs = ARRAY_INIT;
    References(&refs, doc, 1, 2);
    CHECK(refs.len == 2 && refs.items[0].range.end_col == 12);
    array_free(&refs);
    js_lsp_doc_free(doc);
}

static void TestFormatDiagnostic(void) {
    JsLspDiag d;
    memset(&d, 0, sizeof d);
    d.range.line = 2;
    d.range.col = 4;
    d.severity = JS_LSP_SEV_WARNING;
    d.code = str_from_cstr("no-unused-vars");
    d.message = str_from_cstr("'x' is defined but never used.");
    Str s = STR_INIT;
    js_lsp_format_diagnostic(&s, SV_LIT("a.js"), &d);
    CHECK(Eq(&s, "a.js:3:5: warning: 'x' is defined but never used. [no-unused-vars]"));
    str_free(&s);
    CHECK(js_lsp_diagnostic_fails(&d));
    d.severity = JS_LSP_SEV_HINT;
    CHECK(!js_lsp_diagnostic_fails(&d));
    str_free(&d.code);
    str_free(&d.message);
}

static void TestRobustness(void) {
    // Half-typed code still answers.
    JsLspDoc *doc = A("function f(a) {\n  const s = 'x';\n  s.\n}\n");
    JsLspItemArray items = ARRAY_INIT;
    Completions(&items, doc, 2, 4);
    CHECK(HasLabel(&items, "toUpperCase"));
    js_lsp_items_free(&items);
    js_lsp_doc_free(doc);
    doc = A("");
    JsLspDiagArray ds = ARRAY_INIT;
    js_lsp_diagnostics(doc, &ds);
    JsLspSymArray syms = ARRAY_INIT;
    js_lsp_symbols(doc, &syms);
    CHECK(ds.len == 0 && syms.len == 0);
    js_lsp_syms_free(&syms);
    js_lsp_diags_free(&ds);
    CHECK(!HoverFound(doc, 0, 0));
    js_lsp_doc_free(doc);
    // Deep nesting does not overflow.
    char *deep = malloc(3001);
    memset(deep, '[', 3000);
    deep[3000] = '\0';
    CHECK(!DEmpty(deep, JS_LSP_AUTO));
    free(deep);
}


// ---- declaration files (js_lsp_dts.h) ----------------------------------------------------------------------------

// What Rosetta generates for a native addon: the only documentation of a `.node` module.
static const char *const kDts =
    "// Generated by Rosetta: TypeScript declarations for the `features` native Node.js module.\n"
    "\n"
    "/** A mutable cell for C++ reference parameters: a native function that takes a non-const reference updates `cell.value`. */\n"
    "export declare class Ref<T = any> {\n"
    "    value: T;\n"
    "}\n"
    "/**\n"
    " * Creates a Ref cell.\n"
    " * @param value The initial value.\n"
    " */\n"
    "export declare function ref<T>(value: T): Ref<T>;\n"
    "\n"
    "/** Shape kinds. */\n"
    "export declare enum Kind {\n"
    "    circle = 0,\n"
    "    square = 1,\n"
    "    custom = 7,\n"
    "}\n"
    "\n"
    "/**\n"
    " * Abstract shape; Python subclasses may implement area().\n"
    " *\n"
    " * Abstract: create objects of a derived class, or implement it in JavaScript with `class Mine extends Shape {...}`.\n"
    " */\n"
    "export declare abstract class Shape {\n"
    "    protected constructor();\n"
    "    /** Area of the shape. */\n"
    "    area(): number;\n"
    "    /** C++ `features::Shape::name` */\n"
    "    name(): string;\n"
    "    twice_area(): number;\n"
    "    static readonly sides_unknown: number;\n"
    "    /** Releases the native object now instead of at garbage collection. */\n"
    "    close(): void;\n"
    "}\n"
    "\n"
    "/** A circle with area 3r² (a crude π). */\n"
    "export declare class Circle extends Shape {\n"
    "    /**\n"
    "     * @param radius distance from the centre; must not be negative\n"
    "     * @throws {Error} `std::invalid_argument`: when `radius` < 0\n"
    "     */\n"
    "    constructor(radius: number);\n"
    "    radius(): number;\n"
    "    static unit(): Circle;\n"
    "}\n"
    "\n"
    "export declare class Vec2 {\n"
    "    constructor();\n"
    "    constructor(x: number, y: number);\n"
    "    /** Horizontal component. */\n"
    "    x: number;\n"
    "    /** Vertical component. */\n"
    "    y: number;\n"
    "    set_x(value: number): Vec2;\n"
    "}\n"
    "\n"
    "/**\n"
    " * Adds three integers, Socha & Dorigo style.\n"
    " *\n"
    " * Uses `int` arithmetic and **no** overflow checks.\n"
    " *\n"
    " * ```cpp\n"
    " * int total = add(1);  // 111\n"
    " * ```\n"
    " * @param a first term\n"
    " * @param b second term (default: `10`)\n"
    " * @param c third term (default: `100`)\n"
    " * @returns the sum\n"
    " * @see pick, sum\n"
    " */\n"
    "export declare function add(a: number, b?: number, c?: number): number;\n"
    "/** Overloads choose by argument types. */\n"
    "export declare function pick(arg0: number): string;\n"
    "export declare function pick(arg0: string): string;\n"
    "export declare function make_shape(kind: Kind | keyof typeof Kind, size: number): Shape;\n"
    "export declare function apply(f: (a1: number) => number, x: number): number;\n"
    "export declare function min_max(values: number[]): [number, number];\n"
    "export declare function count_words(words: string[]): Record<string, number>;\n"
    "export declare const golden: number;\n"
    "export { Circle as features__legacy__Circle };\n";

// Creates `p`'s directory and writes `text` to it.
static void WriteFile(const Str *p, StrView text) {
    StrView dir = path_dirname(str_view(p));
    Str d = str_from(dir);
    fs_mkdir_p(str_cstr(&d));
    str_free(&d);
    fs_write_file(str_cstr(p), text);
}

// root / rel
static Str Join(const Str *root, const char *rel) { return path_join(str_view(root), sv_from_cstr(rel)); }

// WriteFile(root / rel, text)
static void WriteAt(const Str *root, const char *rel, const char *text) {
    Str p = Join(root, rel);
    WriteFile(&p, sv_from_cstr(text));
    str_free(&p);
}

static JsLspDoc *AP(const char *src, const char *path) {
    Lines lines = ARRAY_INIT;
    L(&lines, sv_from_cstr(src));
    JsLspDoc *doc = js_lsp_analyze(lines.items, lines.len, js_lsp_dialect_for_path(sv_from_cstr(path)),
                                   sv_from_cstr(path));
    array_free(&lines);
    return doc;
}

// Hover on the `nth` occurrence of `word` on `line` (its first byte), into
// `*h` (replaced; not found when the word is not there).
static void HoverOnN(JsLspHoverResult *h, const JsLspDoc *doc, const char *src, int line, const char *word, int nth) {
    js_lsp_hover_free(h);
    js_lsp_hover_init(h);
    Lines lines = ARRAY_INIT;
    L(&lines, sv_from_cstr(src));
    size_t at = SV_NPOS, from = 0;
    for (int k = 0; k <= nth; k++) {
        at = sv_find(lines.items[(size_t)line], sv_from_cstr(word), from);
        if (at == SV_NPOS) {
            array_free(&lines);
            return;
        }
        from = at + 1;
    }
    array_free(&lines);
    js_lsp_hover(doc, line, (int)at + 1, h);
}

static void HoverOn(JsLspHoverResult *h, const JsLspDoc *doc, const char *src, int line, const char *word) {
    HoverOnN(h, doc, src, line, word, 0);
}

// Contains(HoverOn(doc, src, line, word, nth).text, needle)
static bool HoverHas(const JsLspDoc *doc, const char *src, int line, const char *word, int nth, const char *needle) {
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    HoverOnN(&h, doc, src, line, word, nth);
    bool has = Contains(&h.text, needle);
    js_lsp_hover_free(&h);
    return has;
}

// HoverOn(doc, src, line, word).found
static bool HoverOnFound(const JsLspDoc *doc, const char *src, int line, const char *word) {
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    HoverOnN(&h, doc, src, line, word, 0);
    bool found = h.found;
    js_lsp_hover_free(&h);
    return found;
}

static const JsLspItem *Item(const JsLspItemArray *items, const char *label) {
    for (size_t i = 0; i < items->len; i++) {
        if (Eq(&items->items[i].label, label)) return &items->items[i];
    }
    return NULL;
}

static bool SvEq(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }

static void TestDtsParse(void) {
    JsDtsModule *m = js_dts_parse(sv_from_cstr(kDts), SV_LIT("/x/features/index.d.ts"));
    const JsDtsScope *r = &m->root;
    CHECK(r->explicit_exports);
    const JsDtsDecl *pick = js_dts_scope_export(r, SV_LIT("pick"));
    CHECK(pick && pick->kind == JS_DTS_FUNCTION && pick->sigs.len == 2);
    CHECK(pick && SvEq(&pick->sigs.items[1].params, "(arg0: string)") && SvEq(&pick->sigs.items[1].ret, "string"));
    CHECK(pick && SvEq(&pick->doc, "Overloads choose by argument types.") && pick->sigs.items[1].doc.len == 0);
    const JsDtsDecl *add = js_dts_scope_export(r, SV_LIT("add"));
    CHECK(add && add->sigs.len == 1 && SvEq(&add->sigs.items[0].params, "(a: number, b?: number, c?: number)"));
    CHECK(add && Contains(&add->doc, "Socha & Dorigo") && Contains(&add->doc, "*@param* `a` — first term"));
    const JsDtsDecl *ref = js_dts_scope_export(r, SV_LIT("ref"));
    CHECK(ref && SvEq(&ref->sigs.items[0].type_params, "<T>") && SvEq(&ref->sigs.items[0].ret, "Ref<T>"));
    const JsDtsDecl *circle = js_dts_scope_export(r, SV_LIT("Circle"));
    CHECK(circle && circle->kind == JS_DTS_CLASS && circle->bases.len == 1 && SvEq(&circle->bases.items[0], "Shape"));
    CHECK(circle && circle->sigs.len == 1 && Contains(&circle->sigs.items[0].doc, "distance from the centre"));
    CHECK(js_dts_scope_export(r, SV_LIT("features__legacy__Circle")) == circle);
    const JsDtsDecl *shape = js_dts_scope_export(r, SV_LIT("Shape"));
    CHECK(shape && shape->abstract_ && shape->sigs.len == 1);
    CHECK(js_dts_member(m, circle, SV_LIT("twice_area"), false, NULL) != NULL);     // inherited
    CHECK(js_dts_member(m, circle, SV_LIT("sides_unknown"), true, NULL) != NULL);   // an inherited static
    CHECK(js_dts_member(m, circle, SV_LIT("unit"), false, NULL) == NULL &&
          js_dts_member(m, circle, SV_LIT("unit"), true, NULL) != NULL);
    const JsDtsDecl *vec = js_dts_scope_export(r, SV_LIT("Vec2"));
    CHECK(vec && vec->sigs.len == 2 && SvEq(&vec->sigs.items[1].params, "(x: number, y: number)"));
    const JsDtsDecl *kind = js_dts_scope_export(r, SV_LIT("Kind"));
    CHECK(kind && kind->kind == JS_DTS_ENUM && kind->members.len == 3 && SvEq(&kind->members.items[2].type, "7"));
    const JsDtsDecl *golden = js_dts_scope_export(r, SV_LIT("golden"));
    CHECK(golden && golden->kind == JS_DTS_VARIABLE && SvEq(&golden->var_kind, "const") && SvEq(&golden->type, "number"));
    CHECK(js_dts_class_of_type(m, r, SV_LIT("Shape | null")) == shape &&
          js_dts_class_of_type(m, r, SV_LIT("Ref<number>")) == js_dts_scope_export(r, SV_LIT("Ref")));
    CHECK(js_dts_class_of_type(m, r, SV_LIT("Shape[]")) == NULL && js_dts_class_of_type(m, r, SV_LIT("number")) == NULL);
    // `export =` of a namespace, and a declaration file with no exports at all.
    JsDtsModule *eq = js_dts_parse(
        SV_LIT("declare namespace legacy {\n  /** Old. */\n  function old(): number;\n}\nexport = legacy;\n"),
        SV_LIT("l.d.ts"));
    CHECK(js_dts_scope_export_equals(&eq->root) && js_dts_scope_export_equals(&eq->root)->ns &&
          js_dts_scope_export(js_dts_scope_export_equals(&eq->root)->ns, SV_LIT("old")));
    JsDtsModule *global = js_dts_parse(SV_LIT("declare function g(): void;\n"), SV_LIT("g.d.ts"));
    CHECK(!global->root.explicit_exports && js_dts_scope_export(&global->root, SV_LIT("g")));
    js_dts_module_release(global);
    js_dts_module_release(eq);
    js_dts_module_release(m);
}

// $TMPDIR (else /tmp) / <name><pid>
static Str TempRoot(const char *name) {
    const char *tmp_env = getenv("TMPDIR");
    Str leaf = STR_INIT;
    str_appendf(&leaf, "%s%d", name, (int)getpid());
    Str root = path_join(sv_from_cstr(tmp_env && *tmp_env ? tmp_env : "/tmp"), str_view(&leaf));
    str_free(&leaf);
    return root;
}

// Moves `path`'s modification time `seconds` into the future.
static void TouchFuture(const char *path, int seconds) {
#if defined(_WIN32)
    struct _utimbuf t;
    t.actime = time(NULL) + seconds;
    t.modtime = t.actime;
    _utime(path, &t);
#else
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct timespec times[2];
    times[0].tv_sec = 0;
    times[0].tv_nsec = UTIME_OMIT;
    times[1] = now;
    times[1].tv_sec += seconds;
    utimensat(AT_FDCWD, path, times, 0);
#endif
}

static void PrintUnexpected(const JsLspDiagArray *ds) {
    for (size_t i = 0; i < ds->len; i++)
        printf("unexpected diagnostic: %s [%s]\n", str_cstr(&ds->items[i].message), str_cstr(&ds->items[i].code));
}

// JsLspCompletions(*AP(src, path), line, col), into `items`.
static void CompleteAt(JsLspItemArray *items, const char *src, const char *path, int line, int col) {
    JsLspDoc *d = AP(src, path);
    Completions(items, d, line, col);
    js_lsp_doc_free(d);
}

// JsLspSignatureAt(*AP(src, path), line, col), into `sh`.
static void SignatureIn(JsLspSigHelp *sh, const char *src, const char *path, int line, int col) {
    JsLspDoc *d = AP(src, path);
    SignatureAt(sh, d, line, col);
    js_lsp_doc_free(d);
}

// a + b, as a new Str (the C++ version's std::string concatenation)
static Str Cat(const char *a, const char *b) {
    Str s = str_from_cstr(a);
    str_append_cstr(&s, b);
    return s;
}

static void TestDtsModules(void) {
    Str root = TempRoot("mep-js-lsp-test-");
    fs_remove_all(str_cstr(&root));
    // A package of a native addon: index.js loads the .node file, index.d.ts documents it.
    WriteAt(&root, "features/package.json", "{\"name\": \"datamunge\", \"main\": \"index.js\", \"types\": \"index.d.ts\"}\n");
    WriteAt(&root, "features/index.d.ts", kDts);
    WriteAt(&root, "features/index.js", "module.exports = require('./build/Release/features.node');\n");
    Str demo_s = Join(&root, "features/examples/js/demo.js");
    const char *demo = str_cstr(&demo_s);

    const char *src =
        "const dm = require(\"../../index.js\");\n"                                         // 0
        "const c = new dm.Circle(2);\n"                                                    // 1
        "const s = dm.make_shape(dm.Kind.circle, 1);\n"                                    // 2
        "const v = new dm.Vec2(1, 2);\n"                                                   // 3
        "const w = v.set_x(1).set_x(2);\n"                                                 // 4
        "console.log(dm.add(1, 2), c.area(), c.twice_area(), s.name(), dm.golden, w.x);\n" // 5
        "console.log(dm.Circle.unit().radius(), dm.Kind.custom, dm.pick(1));\n"            // 6
        "const { Circle, add: plus } = require(\"datamunge\");\n"                          // 7
        "console.log(new Circle(1).radius(), plus(1));\n";                                 // 8
    JsLspDoc *doc = AP(src, demo);

    // Hover: the declarations, with their JSDoc.
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    HoverOn(&h, doc, src, 5, "add");
    printf("--- hover dm.add ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(&h.text, "function add(a: number, b?: number, c?: number): number"));
    CHECK(Contains(&h.text, "Socha & Dorigo") && Contains(&h.text, "*@param* `b` — second term (default: `10`)"));
    CHECK(Contains(&h.text, "```cpp\nint total = add(1);  // 111\n```") && Contains(&h.text, "*@returns* the sum"));
    CHECK(Contains(&h.text, "features/index.d.ts"));
    HoverOn(&h, doc, src, 1, "Circle");
    printf("--- hover new dm.Circle ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(&h.text, "class Circle extends Shape") && Contains(&h.text, "new Circle(radius: number)"));
    CHECK(Contains(&h.text, "A circle with area 3r²") && Contains(&h.text, "distance from the centre"));
    CHECK(Contains(&h.text, "*@throws* `Error`"));
    HoverOn(&h, doc, src, 5, "area");
    printf("--- hover c.area ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(&h.text, "(method) Shape.area(): number") && Contains(&h.text, "Area of the shape."));
    HoverOn(&h, doc, src, 5, "twice_area");  // inherited from Shape
    CHECK(h.found && Contains(&h.text, "(method) Shape.twice_area(): number"));
    HoverOn(&h, doc, src, 5, "name");  // a call's declared return type: make_shape -> Shape
    CHECK(h.found && Contains(&h.text, "Shape.name(): string") && Contains(&h.text, "features::Shape::name"));
    HoverOn(&h, doc, src, 5, "golden");
    CHECK(h.found && Contains(&h.text, "const golden: number"));
    HoverOn(&h, doc, src, 5, ".x)");  // w.x: a chain of methods returning Vec2
    CHECK(h.found && Contains(&h.text, "(property) Vec2.x: number") && Contains(&h.text, "Horizontal component."));
    HoverOnN(&h, doc, src, 4, "set_x", 1);
    CHECK(h.found && Contains(&h.text, "(method) Vec2.set_x(value: number): Vec2"));
    HoverOn(&h, doc, src, 6, "unit");  // static
    CHECK(h.found && Contains(&h.text, "(method) static Circle.unit(): Circle"));
    HoverOn(&h, doc, src, 6, "radius");
    CHECK(h.found && Contains(&h.text, "(method) Circle.radius(): number"));
    HoverOn(&h, doc, src, 6, "custom");  // an enum member
    CHECK(h.found && Contains(&h.text, "(enum member) Kind.custom = 7") && Contains(&h.text, "Shape kinds."));
    HoverOn(&h, doc, src, 2, "Kind");
    CHECK(h.found && Contains(&h.text, "enum Kind {") && Contains(&h.text, "square = 1,"));
    HoverOn(&h, doc, src, 6, "pick");
    CHECK(h.found && Contains(&h.text, "function pick(arg0: number): string\nfunction pick(arg0: string): string"));
    HoverOn(&h, doc, src, 1, "c =");  // the variable: its declared type
    CHECK(h.found && Contains(&h.text, "const c = new dm.Circle(2)") && Contains(&h.text, "*Type:* `Circle`"));
    HoverOn(&h, doc, src, 2, "s =");
    CHECK(h.found && Contains(&h.text, "*Type:* `Shape`"));
    HoverOn(&h, doc, src, 0, "dm");
    CHECK(h.found && Contains(&h.text, "const dm = require(\"../../index.js\")") && Contains(&h.text, "**Exports:**"));
    CHECK(Contains(&h.text, "`add`") && Contains(&h.text, "`features__legacy__Circle`"));
    // Destructured from the package by its own name (examples inside the package).
    HoverOn(&h, doc, src, 7, "Circle");
    CHECK(h.found && Contains(&h.text, "class Circle extends Shape"));
    HoverOn(&h, doc, src, 7, "add");  // the key of `add: plus`
    CHECK(h.found && Contains(&h.text, "function add("));
    HoverOn(&h, doc, src, 8, "plus");
    CHECK(h.found && Contains(&h.text, "function add(a: number"));
    HoverOn(&h, doc, src, 8, "radius");  // new Circle(1).radius()
    CHECK(h.found && Contains(&h.text, "Circle.radius(): number"));

    // None of it is an undefined name, an unused variable or anything else.
    {
        JsLspDiagArray ds = ARRAY_INIT;
        js_lsp_diagnostics(doc, &ds);
        PrintUnexpected(&ds);
        CHECK(ds.len == 0);
        js_lsp_diags_free(&ds);
    }

    // Completion.
    const char *head = "const dm = require(\"../../index.js\");\nconst c = new dm.Circle(2);\n";
    JsLspItemArray items = ARRAY_INIT;
    Str t = Cat(head, "dm.");
    CompleteAt(&items, str_cstr(&t), demo, 2, 3);
    CHECK(HasLabel(&items, "add") && HasLabel(&items, "Circle") && HasLabel(&items, "Kind") && HasLabel(&items, "golden") &&
          HasLabel(&items, "ref"));
    CHECK(HasLabel(&items, "features__legacy__Circle") && HasLabel(&items, "make_shape") && HasLabel(&items, "Vec2"));
    {
        const JsLspItem *it = Item(&items, "add");
        if (it)
            CHECK(it->kind == JS_LSP_KIND_FUNCTION && Eq(&it->detail, "add(a: number, b?: number, c?: number): number") &&
                  Contains(&it->documentation, "Socha"));
    }
    {
        const JsLspItem *it = Item(&items, "Circle");
        if (it) CHECK(it->kind == JS_LSP_KIND_CLASS);
    }
    {
        const JsLspItem *it = Item(&items, "Kind");
        if (it) CHECK(it->kind == JS_LSP_KIND_ENUM);
    }
    str_free(&t);
    t = Cat(head, "c.");
    CompleteAt(&items, str_cstr(&t), demo, 2, 2);
    CHECK(HasLabel(&items, "radius") && HasLabel(&items, "area") && HasLabel(&items, "twice_area") &&
          HasLabel(&items, "name") && HasLabel(&items, "close"));
    CHECK(!HasLabel(&items, "unit") && !HasLabel(&items, "sides_unknown"));
    {
        const JsLspItem *it = Item(&items, "area");
        if (it)
            CHECK(it->kind == JS_LSP_KIND_METHOD && Eq(&it->detail, "area(): number") &&
                  Eq(&it->documentation, "Area of the shape."));
    }
    str_free(&t);
    t = Cat(head, "c.tw");
    CompleteAt(&items, str_cstr(&t), demo, 2, 4);
    CHECK(HasLabel(&items, "twice_area") && !HasLabel(&items, "area"));
    str_free(&t);
    t = Cat(head, "dm.Circle.");
    CompleteAt(&items, str_cstr(&t), demo, 2, 10);
    CHECK(HasLabel(&items, "unit") && HasLabel(&items, "sides_unknown") && !HasLabel(&items, "area"));
    str_free(&t);
    t = Cat(head, "dm.Kind.");
    CompleteAt(&items, str_cstr(&t), demo, 2, 8);
    CHECK(HasLabel(&items, "circle") && HasLabel(&items, "square") && HasLabel(&items, "custom"));
    {
        const JsLspItem *it = Item(&items, "custom");
        if (it) CHECK(it->kind == JS_LSP_KIND_ENUM_MEMBER && Eq(&it->detail, "7"));
    }
    str_free(&t);
    t = Cat(head, "const v = new dm.Vec2();\nv.set_x(1).");
    CompleteAt(&items, str_cstr(&t), demo, 3, 11);
    CHECK(HasLabel(&items, "x") && HasLabel(&items, "y") && HasLabel(&items, "set_x"));
    str_free(&t);
    t = Cat(head, "dm.make_shape(0, 1).");  // a call's declared return type, on a half-typed line
    CompleteAt(&items, str_cstr(&t), demo, 2, 20);
    CHECK(HasLabel(&items, "area") && HasLabel(&items, "close") && !HasLabel(&items, "radius"));
    str_free(&t);
    t = Cat(head, "c.area();\nconsole.log(c.)");  // a receiver that parses
    CompleteAt(&items, str_cstr(&t), demo, 3, 14);
    CHECK(HasLabel(&items, "radius") && HasLabel(&items, "twice_area"));
    str_free(&t);

    // Signature help.
    JsLspSigHelp sh;
    js_lsp_sig_init(&sh);
    t = Cat(head, "dm.add(1, ");
    SignatureIn(&sh, str_cstr(&t), demo, 2, 10);
    CHECK(sh.found && Eq(&sh.label, "add(a: number, b?: number, c?: number): number") && sh.active_param == 1);
    CHECK(sh.params.len == 3 && Eq(&sh.params.items[1], "b?: number") && Contains(&sh.documentation, "Socha"));
    CHECK(sh.overloads.len == 0);
    str_free(&t);
    t = Cat(head, "dm.pick(");  // overloads: every one, the docs from the one that has them
    SignatureIn(&sh, str_cstr(&t), demo, 2, 8);
    CHECK(sh.found && sh.overloads.len == 2 && sh.active_signature == 0);
    CHECK(sh.overloads.len == 2 && Eq(&sh.overloads.items[0].label, "pick(arg0: number): string") &&
          Eq(&sh.overloads.items[1].label, "pick(arg0: string): string"));
    CHECK(sh.overloads.len == 2 && Eq(&sh.overloads.items[1].documentation, "Overloads choose by argument types."));
    str_free(&t);
    t = Cat(head, "new dm.Vec2(1, ");  // the overload that takes a second argument
    SignatureIn(&sh, str_cstr(&t), demo, 2, 15);
    CHECK(sh.found && sh.overloads.len == 2 && sh.active_signature == 1 && Eq(&sh.label, "Vec2(x: number, y: number)"));
    CHECK(sh.active_param == 1);
    str_free(&t);
    t = Cat(head, "new dm.Circle(");
    SignatureIn(&sh, str_cstr(&t), demo, 2, 14);
    CHECK(sh.found && Eq(&sh.label, "Circle(radius: number)") && Contains(&sh.documentation, "A circle with area") &&
          Contains(&sh.documentation, "distance from the centre"));
    str_free(&t);
    t = Cat(head, "c.area(");
    SignatureIn(&sh, str_cstr(&t), demo, 2, 7);
    CHECK(sh.found && Eq(&sh.label, "area(): number") && Eq(&sh.documentation, "Area of the shape."));
    str_free(&t);
    SignatureIn(&sh, "const { add: plus } = require(\"datamunge\");\nplus(1, 2, ", demo, 1, 11);
    CHECK(sh.found && Eq(&sh.label, "add(a: number, b?: number, c?: number): number") && sh.active_param == 2);

    // ES modules: a namespace import, a default import of a module with no default export (the
    // whole module, as node gives a CommonJS one), named imports, renamed.
    const char *esm =
        "import * as ns from \"datamunge\";\n"                          // 0
        "import dflt from \"datamunge\";\n"                             // 1
        "import { Circle, add as plus, Kind } from \"datamunge\";\n"    // 2
        "ns.add(1); dflt.add(2); plus(3); new Circle(1).area(); Kind.square;\n";  // 3
    Str esm_path = Join(&root, "features/examples/esm.mjs");
    JsLspDoc *edoc = AP(esm, str_cstr(&esm_path));
    CHECK(HoverHas(edoc, esm, 3, "add", 0, "function add(a: number"));
    CHECK(HoverHas(edoc, esm, 3, "add", 1, "function add(a: number"));
    CHECK(HoverHas(edoc, esm, 3, "plus", 0, "function add(a: number"));
    CHECK(HoverHas(edoc, esm, 3, "area", 0, "(method) Shape.area(): number"));
    CHECK(HoverHas(edoc, esm, 3, "square", 0, "(enum member) Kind.square = 1"));
    CHECK(HoverHas(edoc, esm, 2, "Circle", 0, "class Circle extends Shape"));
    CHECK(HoverHas(edoc, esm, 0, "ns", 0, "**Exports:**"));
    {
        JsLspDiagArray ds = ARRAY_INIT;
        js_lsp_diagnostics(edoc, &ds);
        CHECK(ds.len == 0);
        js_lsp_diags_free(&ds);
    }
    js_lsp_doc_free(edoc);
    t = Cat(esm, "dflt.");
    CompleteAt(&items, str_cstr(&t), str_cstr(&esm_path), 4, 5);
    CHECK(HasLabel(&items, "add") && HasLabel(&items, "Circle"));
    str_free(&t);
    str_free(&esm_path);

    // node_modules: a package's `types`, a subpath, a scoped package, @types, `export =`.
    WriteAt(&root, "app/node_modules/datamunge/package.json", "{\"name\": \"datamunge\", \"types\": \"lib/dm.d.ts\"}\n");
    WriteAt(&root, "app/node_modules/datamunge/lib/dm.d.ts",
            "/** Only in node_modules. */\nexport declare function only_here(): number;\n");
    WriteAt(&root, "app/node_modules/datamunge/extra.d.ts", "export declare function extra(): string;\n");
    WriteAt(&root, "app/node_modules/@scope/pkg/index.d.ts", "export declare function scoped(): void;\n");
    WriteAt(&root, "app/node_modules/@types/legacy/index.d.ts",
            "declare namespace legacy {\n  /** Old. */\n  function old(): number;\n}\nexport = legacy;\n");
    WriteAt(&root, "app/node_modules/@types/scope__typed/index.d.ts", "export declare const typed: string;\n");
    // Relative: x.d.ts beside x.js, extensionless, a directory's package.json `typings`, index.d.ts, .d.mts.
    WriteAt(&root, "app/lib.d.ts", "export declare function from_lib(): void;\n");
    WriteAt(&root, "app/libdir/package.json", "{\"typings\": \"types/main.d.ts\"}\n");
    WriteAt(&root, "app/libdir/types/main.d.ts", "export declare function from_dir(): void;\n");
    WriteAt(&root, "app/plain/index.d.ts", "export declare function from_index(): void;\n");
    WriteAt(&root, "app/esm.d.mts", "export default class Thing {\n  /** It. */\n  it(): number;\n}\n");
    Str app_s = Join(&root, "app/src/main.js");
    const char *app = str_cstr(&app_s);
    const char *nm =
        "const a = require(\"datamunge\");\n"        // 0
        "const b = require(\"datamunge/extra\");\n"  // 1
        "const c = require(\"@scope/pkg\");\n"       // 2
        "const d = require(\"legacy\");\n"           // 3
        "const e = require(\"@scope/typed\");\n"     // 4
        "const f = require(\"../lib.js\");\n"        // 5
        "const g = require(\"../lib\");\n"           // 6
        "const h = require(\"../libdir\");\n"        // 7
        "const i = require(\"../plain\");\n"         // 8
        "a.only_here(); b.extra(); c.scoped(); d.old(); e.typed; f.from_lib(); g.from_lib(); h.from_dir(); i.from_index();\n";
    JsLspDoc *ndoc = AP(nm, app);
    static const char *const words[] = {"only_here", "extra", "scoped", "old", "typed", "from_lib", "from_dir", "from_index"};
    for (size_t k = 0; k < sizeof words / sizeof words[0]; k++) {
        const char *w = words[k];
        const bool ok = HoverOnFound(ndoc, nm, 9, w);
        if (!ok) printf("no declaration for %s\n", w);
        CHECK(ok);
    }
    CHECK(HoverHas(ndoc, nm, 9, "only_here", 0, "Only in node_modules."));
    CHECK(HoverHas(ndoc, nm, 9, "from_lib", 1, "function from_lib(): void"));
    CHECK(HoverHas(ndoc, nm, 9, "old", 0, "Old."));
    js_lsp_doc_free(ndoc);
    const char *mjs = "import Thing from \"../esm.mjs\";\nnew Thing().it();\n";
    {
        JsLspDoc *d = AP(mjs, app);
        CHECK(HoverHas(d, mjs, 1, "it", 0, "(method) Thing.it(): number"));
        js_lsp_doc_free(d);
    }

    // $MEP_JS_TYPES, searched first, for any document (even one with no path).
    WriteAt(&root, "types/envmod.d.ts", "export declare function from_env(): void;\n");
    WriteAt(&root, "types/envdir/index.d.ts", "export declare function from_env_dir(): void;\n");
    const char *env = "const x = require(\"envmod\");\nconst y = require(\"envdir\");\nx.from_env(); y.from_env_dir();\n";
    {
        JsLspDoc *d = AP(env, app);
        CHECK(!HoverOnFound(d, env, 2, "from_env"));
        js_lsp_doc_free(d);
    }
    {
        Str types = Join(&root, "types");
        Str val = Cat("/nonexistent:", str_cstr(&types));
        setenv("MEP_JS_TYPES", str_cstr(&val), 1);
        str_free(&val);
        str_free(&types);
    }
    {
        JsLspDoc *d = AP(env, app);
        CHECK(HoverOnFound(d, env, 2, "from_env"));
        js_lsp_doc_free(d);
    }
    {
        JsLspDoc *d = A(env);
        CHECK(HoverOnFound(d, env, 2, "from_env_dir"));
        js_lsp_doc_free(d);
    }
    unsetenv("MEP_JS_TYPES");

    // No declaration file: exactly what the server always did.
    {
        const char *none =
            "const m = require(\"nowhere\");\nconst k = require(\"./missing\");\nconst o = new m.Thing(1);\n"
            "console.log(m.add(1, 2), o.size(), k.x);\nm.";
        JsLspDoc *with_path = AP(none, app);
        JsLspDoc *without = A(none);
        Lines lines = ARRAY_INIT;
        L(&lines, sv_from_cstr(none));
        for (int line = 0; line < 4; line++) {
            for (int col = 0; col < (int)lines.items[(size_t)line].len; col++) {
                JsLspHoverResult a, b;
                js_lsp_hover_init(&a);
                js_lsp_hover_init(&b);
                js_lsp_hover(with_path, line, col, &a);
                js_lsp_hover(without, line, col, &b);
                CHECK(a.found == b.found && sv_eq(str_view(&a.text), str_view(&b.text)));
                js_lsp_hover_free(&a);
                js_lsp_hover_free(&b);
            }
        }
        array_free(&lines);
        JsLspItemArray ia = ARRAY_INIT, ib = ARRAY_INIT;
        js_lsp_completions(with_path, 4, 2, &ia);
        js_lsp_completions(without, 4, 2, &ib);
        CHECK(ia.len == ib.len);
        js_lsp_items_free(&ia);
        js_lsp_items_free(&ib);
        JsLspSigHelp sa, sb;
        js_lsp_sig_init(&sa);
        js_lsp_sig_init(&sb);
        js_lsp_signature_at(with_path, 3, 17, &sa);
        js_lsp_signature_at(without, 3, 17, &sb);
        CHECK(sa.found == sb.found && sv_eq(str_view(&sa.label), str_view(&sb.label)));
        js_lsp_sig_free(&sa);
        js_lsp_sig_free(&sb);
        JsLspDiagArray da = ARRAY_INIT, db = ARRAY_INIT;
        js_lsp_diagnostics(with_path, &da);
        js_lsp_diagnostics(without, &db);
        CHECK(da.len == db.len);
        js_lsp_diags_free(&da);
        js_lsp_diags_free(&db);
        js_lsp_doc_free(without);
        js_lsp_doc_free(with_path);
    }

    // A changed declaration file is re-read.
    {
        Str changed = str_from_cstr(kDts);
        const size_t at = sv_find(str_view(&changed), SV_LIT("Adds three integers"), 0);
        memcpy(changed.ptr + at, "Sums three integers", 19);
        Str p = Join(&root, "features/index.d.ts");
        WriteFile(&p, str_view(&changed));
        TouchFuture(str_cstr(&p), 5);
        str_free(&p);
        str_free(&changed);
        JsLspDoc *d = AP(src, demo);
        CHECK(HoverHas(d, src, 5, "add", 0, "Sums three integers"));
        js_lsp_doc_free(d);
    }
    fs_remove_all(str_cstr(&root));
    js_lsp_sig_free(&sh);
    js_lsp_items_free(&items);
    js_lsp_hover_free(&h);
    js_lsp_doc_free(doc);
    str_free(&app_s);
    str_free(&demo_s);
    str_free(&root);
}


// A copy of Rosetta's real output for its `features` test library (build/js/gen/features.d.ts):
// nullable pointer results (`Shape | null`), enum parameters (`Kind | keyof typeof Kind`),
// parenthesised function types, de-duplicated overloads, `close()` on every root class.
// (One string per line: the whole is longer than the 4095 characters ISO C promises for a literal.)
static const char *const kRosettaDts[] = {
    "// Generated by Rosetta: TypeScript declarations for the `features` native Node.js module, with the\n",
    "// C++ documentation as JSDoc (hover, completion and type checking in editors). It is never\n",
    "// loaded at run time: require() loads the compiled addon (features.node).\n",
    "\n",
    "/**\n",
    " * A mutable cell for C++ reference parameters: a native function that takes a non-const\n",
    " * reference reads `cell.value` and stores the updated value back in it.\n",
    " */\n",
    "export declare class Ref<T = any> {\n",
    "    constructor(value: T);\n",
    "    value: T;\n",
    "}\n",
    "/**\n",
    " * Creates a Ref cell for a C++ reference parameter.\n",
    " * @param value The initial value.\n",
    " */\n",
    "export declare function ref<T>(value: T): Ref<T>;\n",
    "\n",
    "/**\n",
    " * Enumerators named after Python keywords get SWIG's underscore prefix.\n",
    " *\n",
    " * Arguments of this type also accept the enumerator names as strings.\n",
    " */\n",
    "export declare enum Fill {\n",
    "    None = 0,\n",
    "    solid = 1,\n",
    "}\n",
    "\n",
    "/**\n",
    " * Shape kinds.\n",
    " *\n",
    " * Arguments of this type also accept the enumerator names as strings.\n",
    " */\n",
    "export declare enum Kind {\n",
    "    circle = 0,\n",
    "    square = 1,\n",
    "    custom = 7,\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ enumeration `features::Legacy`\n",
    " *\n",
    " * Arguments of this type also accept the enumerator names as strings.\n",
    " */\n",
    "export declare enum Legacy {\n",
    "    legacy_a = 1,\n",
    "    legacy_b = 2,\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ enumeration `features::legacy::Mode`\n",
    " *\n",
    " * Arguments of this type also accept the enumerator names as strings.\n",
    " */\n",
    "export declare enum features__legacy__Mode {\n",
    "    on = 0,\n",
    "    off = 1,\n",
    "}\n",
    "\n",
    "/**\n",
    " * Abstract shape; Python subclasses may implement area().\n",
    " *\n",
    " * Subclass it in JavaScript (`class Mine extends Shape {...}`): methods of the subclass override the C++ virtual methods.\n",
    " */\n",
    "export declare abstract class Shape {\n",
    "    constructor();\n",
    "    /**\n",
    "     * Area of the shape.\n",
    "     */\n",
    "    area(): number;\n",
    "    /**\n",
    "     * C++ `features::Shape::name`\n",
    "     */\n",
    "    name(): string;\n",
    "    /**\n",
    "     * C++ `features::Shape::kind`\n",
    "     */\n",
    "    kind(): Kind;\n",
    "    /**\n",
    "     * C++ `features::Shape::twice_area`\n",
    "     */\n",
    "    twice_area(): number;\n",
    "    /**\n",
    "     * Members attached by the binding policy.\n",
    "     * @param prefix (default: `\"#\"`)\n",
    "     */\n",
    "    label(prefix?: string): string;\n",
    "    static readonly sides_unknown: number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * A circle with area 3r² (a crude π).\n",
    " *\n",
    " * Subclass it in JavaScript (`class Mine extends Circle {...}`): methods of the subclass override the C++ virtual methods.\n",
    " */\n",
    "export declare class Circle extends Shape {\n",
    "    /**\n",
    "     * @param radius distance from the centre; must not be negative\n",
    "     * @throws {Error} `std::invalid_argument`: when `radius` < 0\n",
    "     */\n",
    "    constructor(radius: number);\n",
    "    /**\n",
    "     * Area of the shape.\n",
    "     */\n",
    "    area(): number;\n",
    "    /**\n",
    "     * C++ `features::Circle::name`\n",
    "     */\n",
    "    name(): string;\n",
    "    /**\n",
    "     * C++ `features::Circle::kind`\n",
    "     */\n",
    "    kind(): Kind;\n",
    "    /**\n",
    "     * C++ `features::Circle::radius`\n",
    "     */\n",
    "    radius(): number;\n",
    "    /**\n",
    "     * C++ `features::circle_diameter`\n",
    "     */\n",
    "    diameter(): number;\n",
    "    /**\n",
    "     * C++ `features::unit_circle`\n",
    "     */\n",
    "    static unit(): Circle;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ class `features::Square`\n",
    " */\n",
    "export declare class Square extends Shape {\n",
    "    constructor();\n",
    "    constructor(side: number);\n",
    "    side: number;\n",
    "    /**\n",
    "     * Area of the shape.\n",
    "     */\n",
    "    area(): number;\n",
    "    /**\n",
    "     * C++ `features::Square::name`\n",
    "     */\n",
    "    name(): string;\n",
    "    /**\n",
    "     * C++ `features::Square::kind`\n",
    "     */\n",
    "    kind(): Kind;\n",
    "}\n",
    "\n",
    "/**\n",
    " * Takes ownership of a shape (Python subclasses stay alive with it).\n",
    " */\n",
    "export declare class Canvas {\n",
    "    constructor();\n",
    "    /**\n",
    "     * C++ `features::Canvas::add`\n",
    "     */\n",
    "    add(shape: Shape | null): void;\n",
    "    /**\n",
    "     * C++ `features::Canvas::share`\n",
    "     */\n",
    "    share(shape: Shape | null): void;\n",
    "    /**\n",
    "     * C++ `features::Canvas::total`\n",
    "     */\n",
    "    total(): number;\n",
    "    /**\n",
    "     * C++ `features::Canvas::size`\n",
    "     */\n",
    "    size(): number;\n",
    "    /**\n",
    "     * C++ `features::Canvas::at`\n",
    "     */\n",
    "    at(index: number): Shape;\n",
    "    /**\n",
    "     * C++ `features::Canvas::clear`\n",
    "     */\n",
    "    clear(): void;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * Value type with operators and chaining.\n",
    " */\n",
    "export declare class Vec2 {\n",
    "    constructor();\n",
    "    constructor(x: number, y: number);\n",
    "    /**\n",
    "     * Horizontal component.\n",
    "     */\n",
    "    x: number;\n",
    "    /**\n",
    "     * Vertical component.\n",
    "     */\n",
    "    y: number;\n",
    "    /**\n",
    "     * C++ `features::Vec2::set_x`\n",
    "     */\n",
    "    set_x(value: number): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::set_y`\n",
    "     */\n",
    "    set_y(value: number): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::dot`\n",
    "     */\n",
    "    inner(other: Vec2): number;\n",
    "    /**\n",
    "     * C++ `features::Vec2::clone`\n",
    "     */\n",
    "    clone(): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator+`\n",
    "     */\n",
    "    plus(other: Vec2): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator-`\n",
    "     */\n",
    "    minus(other: Vec2): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator*`\n",
    "     */\n",
    "    times(factor: number): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator-`\n",
    "     */\n",
    "    negate(): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator==`\n",
    "     */\n",
    "    equals(other: Vec2): boolean;\n",
    "    /**\n",
    "     * C++ `features::Vec2::operator[]`\n",
    "     */\n",
    "    at(index: number): number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * Holds a member object; references to it keep the holder alive.\n",
    " */\n",
    "export declare class Segment {\n",
    "    constructor();\n",
    "    start: Vec2;\n",
    "    end: Vec2;\n",
    "    /**\n",
    "     * C++ `features::Segment::first`\n",
    "     */\n",
    "    first(): Vec2;\n",
    "    /**\n",
    "     * C++ `features::Segment::length2`\n",
    "     */\n",
    "    length2(): number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * Callback interface with a default implementation.\n",
    " *\n",
    " * Subclass it in JavaScript (`class Mine extends Visitor {...}`): methods of the subclass override the C++ virtual methods.\n",
    " */\n",
    "export declare class Visitor {\n",
    "    constructor();\n",
    "    /**\n",
    "     * C++ `features::Visitor::visit`\n",
    "     */\n",
    "    visit(value: number): number;\n",
    "    /**\n",
    "     * C++ `features::Visitor::finished`\n",
    "     */\n",
    "    finished(arg0: number[]): void;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * A value type the policy lists in copy_types: references to it come back as copies.\n",
    " */\n",
    "export declare class Stamp {\n",
    "    constructor();\n",
    "    value: number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ class `features::Ledger`\n",
    " */\n",
    "export declare class Ledger {\n",
    "    constructor();\n",
    "    stamp: Stamp;\n",
    "    /**\n",
    "     * C++ `features::Ledger::latest`\n",
    "     */\n",
    "    latest(): Stamp;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * Reference member: no implicit default constructor and no copy assignment.\n",
    " *\n",
    " * No public constructor.\n",
    " */\n",
    "export declare class Target {\n",
    "    private constructor();\n",
    "    readonly point: Vec2;\n",
    "    scale: number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ class `features::Aim`\n",
    " */\n",
    "export declare class Aim {\n",
    "    constructor();\n",
    "    origin: Vec2;\n",
    "    target: Target;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ class `features::legacy::Tag`\n",
    " */\n",
    "export declare class features__legacy__Tag {\n",
    "    constructor();\n",
    "    id: number;\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ class `features::Stack<int>`\n",
    " */\n",
    "export declare class IntStack {\n",
    "    constructor();\n",
    "    /**\n",
    "     * C++ `features::Stack<int>::push`\n",
    "     */\n",
    "    push(value: number): void;\n",
    "    /**\n",
    "     * C++ `features::Stack<int>::pop`\n",
    "     */\n",
    "    pop(): number;\n",
    "    /**\n",
    "     * C++ `features::Stack<int>::size`\n",
    "     */\n",
    "    size(): number;\n",
    "    /**\n",
    "     * C++ `features::Stack<int>::items`\n",
    "     */\n",
    "    items(): number[];\n",
    "    /**\n",
    "     * Releases the native object now instead of when it is garbage collected; later calls fail.\n",
    "     */\n",
    "    close(): void;\n",
    "}\n",
    "\n",
    "/**\n",
    " * C++ `features::filled`\n",
    " */\n",
    "export declare function filled(fill: Fill | keyof typeof Fill): boolean;\n",
    "/**\n",
    " * Sum of areas through virtual dispatch (Python overrides included).\n",
    " */\n",
    "export declare function total_area(shapes: (Shape | null)[]): number;\n",
    "/**\n",
    " * C++ `features::area_of`\n",
    " */\n",
    "export declare function area_of(shape: Shape): number;\n",
    "/**\n",
    " * C++ `features::describe`\n",
    " */\n",
    "export declare function describe(shape: Shape): string;\n",
    "/**\n",
    " * Returned through the base type; Python sees the most-derived exported class.\n",
    " */\n",
    "export declare function make_shape(kind: Kind | keyof typeof Kind, size: number): Shape | null;\n",
    "/**\n",
    " * C++ `features::shared_square`\n",
    " */\n",
    "export declare function shared_square(side: number): Shape | null;\n",
    "/**\n",
    " * Overloads choose by Python argument types.\n",
    " */\n",
    "export declare function pick(arg0: number): string;\n",
    "export declare function pick(arg0: string): string;\n",
    "export declare function pick(arg0: number[]): string;\n",
    "export declare function pick(arg0: Shape): string;\n",
    "/**\n",
    " * Adds three integers, Socha & Dorigo style.\n",
    " * The brief continues on a second line.\n",
    " *\n",
    " * Uses `int` arithmetic and **no** overflow checks; the sum is `a + b + c` for\n",
    " * every call.\n",
    " * - first item\n",
    " *   continued\n",
    " * - second item\n",
    " *\n",
    " * **Example**\n",
    " *\n",
    " * ```cpp\n",
    " * int total = add(1);  // 111\n",
    " * ```\n",
    " *\n",
    " * **Note:** Defaults keep the result small.\n",
    " *\n",
    " * **Warning:** Signed overflow is undefined.\n",
    " * @param a first term\n",
    " * @param b second term (default: `10`)\n",
    " * @param c third term (default: `100`)\n",
    " * @returns the sum\n",
    " * @throws {Error} `std::out_of_range`: never, in practice\n",
    " * @see pick, sum\n",
    " */\n",
    "export declare function add(a: number, b?: number, c?: number): number;\n",
    "/**\n",
    " * Default values of every literal kind.\n",
    " *\n",
    " * Escapes {braces}, [brackets], an @ sign and\n",
    " * > 0 at a line start.\n",
    " *\n",
    " * Within [`label`, `mark`] and (`x`).\n",
    " * @param kind (default: `Kind.square`)\n",
    " * @param label (default: `\"x\"`)\n",
    " * @param loud (default: `false`)\n",
    " * @param weight (default: `0.5`)\n",
    " * @param mark (default: `\"*\"`)\n",
    " * @param lambda (default: `-2`)\n",
    " */\n",
    "export declare function defaults(kind?: Kind | keyof typeof Kind, label?: string, loud?: boolean, weight?: number, mark?: string, lambda?: number): string;\n",
    "/**\n",
    " * C++ `features::scale`\n",
    " */\n",
    "export declare function scale(values: number[] | Ref<number[]>, factor: number): void;\n",
    "/**\n",
    " * C++ `features::count_words`\n",
    " */\n",
    "export declare function count_words(words: string[]): Record<string, number>;\n",
    "/**\n",
    " * C++ `features::min_max`\n",
    " */\n",
    "export declare function min_max(values: number[]): [number, number];\n",
    "/**\n",
    " * C++ `features::find`\n",
    " */\n",
    "export declare function find(values: number[], wanted: number): number | null;\n",
    "/**\n",
    " * C++ `features::transpose`\n",
    " */\n",
    "export declare function transpose(rows: number[][]): number[][];\n",
    "/**\n",
    " * C++ `features::apply`\n",
    " */\n",
    "export declare function apply(f: ((a1: number) => number), x: number): number;\n",
    "/**\n",
    " * char maps to a one-character str.\n",
    " */\n",
    "export declare function repeat(c: string, count: number): string;\n",
    "/**\n",
    " * C++ `features::initial`\n",
    " */\n",
    "export declare function initial(text: string): string;\n",
    "/**\n",
    " * C++ `features::adder`\n",
    " */\n",
    "export declare function adder(n: number): ((a1: number) => number);\n",
    "/**\n",
    " * C++ `features::circles`\n",
    " */\n",
    "export declare function circles(count: number): Circle[];\n",
    "/**\n",
    " * Shares its name with a builtin R (and Python) function.\n",
    " */\n",
    "export declare function sum(points: Vec2[]): number;\n",
    "/**\n",
    " * C++ `features::run_visitor`\n",
    " */\n",
    "export declare function run_visitor(visitor: Visitor, values: number[]): number;\n",
    "/**\n",
    " * C++ `features::byte_sum`\n",
    " */\n",
    "export declare function byte_sum(data: number[]): number;\n",
    "/**\n",
    " * C++ `features::bytes_of`\n",
    " */\n",
    "export declare function bytes_of(text: string): number[];\n",
    "/**\n",
    " * C++ `features::clamp_to<int>`\n",
    " */\n",
    "export declare function clamp_int(value: number, high?: number): number;\n",
    "/**\n",
    " * C++ `features::clamp_to<double>`\n",
    " */\n",
    "export declare function clamp_real(value: number, high?: number): number;\n",
    "/**\n",
    " * Qualified by the policy: exported as features__legacy__version.\n",
    " */\n",
    "export declare function features__legacy__version(): number;\n",
    "\n",
    "export declare const golden: number;\n",
    "export { Circle as features__legacy__Circle };\n",
    "export { area_of as features__legacy__area_of };\n",
    "export { Kind as features__legacy__Kind };\n",
    "export { Fill as features__legacy__Fill };\n",
};

static void TestDtsRosetta(void) {
    Str root = TempRoot("mep-js-lsp-rosetta-");
    fs_remove_all(str_cstr(&root));
    // Plus a nested class the way Rosetta declares one: a static `typeof` member of the outer class.
    {
        Str text = STR_INIT;
        for (size_t i = 0; i < sizeof kRosettaDts / sizeof kRosettaDts[0]; i++) str_append_cstr(&text, kRosettaDts[i]);
        str_append_cstr(&text,
                        "export declare class Outer {\n    static readonly Inner: typeof Outer_Inner;\n    close(): void;\n}\n"
                        "/** The inner one. */\nexport declare class Outer_Inner {\n    /** Deep. */\n    deep(): number;\n}\n");
        Str p = Join(&root, "features/features.d.ts");
        WriteFile(&p, str_view(&text));
        str_free(&p);
        str_free(&text);
    }
    Str path_s = Join(&root, "features/demo.js");
    const char *path = str_cstr(&path_s);
    const char *src =
        "const dm = require(\"./features.node\");\n"                       // 0
        "const s = dm.make_shape(\"circle\", 2);\n"                        // 1
        "s.twice_area(); s.close();\n"                                    // 2
        "const sq = new dm.Square(2);\n"                                  // 3
        "sq.label(\"x\"); sq.side;\n"                                     // 4
        "const seg = new dm.Segment();\n"                                 // 5
        "seg.start.set_x(1).set_y(2).inner(seg.end);\n"                   // 6
        "const cv = new dm.Canvas();\n"                                   // 7
        "cv.at(0).twice_area(); dm.features__legacy__Kind.square;\n"      // 8
        "const inner = new dm.Outer.Inner();\n"                           // 9
        "inner.deep(); dm.adder(1)(2); dm.circles(2);\n";                 // 10
    JsLspDoc *doc = AP(src, path);
    CHECK(HoverHas(doc, src, 2, "twice_area", 0, "(method) Shape.twice_area(): number"));  // Shape | null
    CHECK(HoverHas(doc, src, 2, "close", 0, "Releases the native object now"));
    CHECK(HoverHas(doc, src, 1, "s =", 0, "*Type:* `Shape`"));
    CHECK(HoverHas(doc, src, 4, "label", 0, "(method) Shape.label(prefix?: string): string"));
    CHECK(HoverHas(doc, src, 4, "side", 0, "(property) Square.side: number"));
    CHECK(HoverHas(doc, src, 6, "inner", 0, "(method) Vec2.inner(other: Vec2): number"));
    CHECK(HoverHas(doc, src, 6, "end", 0, "(property) Segment.end: Vec2"));
    CHECK(HoverHas(doc, src, 8, "twice_area", 0, "Shape.twice_area"));
    CHECK(HoverHas(doc, src, 8, "square", 0, "(enum member) Kind.square = 1"));
    CHECK(HoverHas(doc, src, 9, "Inner", 0, "(property) static readonly Outer.Inner: typeof Outer_Inner"));
    CHECK(HoverHas(doc, src, 10, "deep", 0, "(method) Outer_Inner.deep(): number"));
    CHECK(HoverHas(doc, src, 10, "adder", 0, "function adder(n: number): ((a1: number) => number)"));
    {
        JsLspDiagArray ds = ARRAY_INIT;
        js_lsp_diagnostics(doc, &ds);
        PrintUnexpected(&ds);
        CHECK(ds.len == 0);
        js_lsp_diags_free(&ds);
    }
    js_lsp_doc_free(doc);
    {
        JsLspDoc *d = AP("const dm = require(\"./features.node\");\ndm.add(1);\n", path);
        JsLspHoverResult h;
        js_lsp_hover_init(&h);
        js_lsp_hover(d, 1, 4, &h);
        CHECK(Contains(&h.text, "- first item\n  continued") &&
              Contains(&h.text, "**Warning:** Signed overflow is undefined."));
        CHECK(Contains(&h.text, "*@throws* `Error` `std::out_of_range`: never, in practice"));
        js_lsp_hover_free(&h);
        js_lsp_doc_free(d);
    }

    const char *head = "const dm = require(\"./features.node\");\n";
    JsLspItemArray items = ARRAY_INIT;
    Str t = Cat(head, "dm.Outer.");
    CompleteAt(&items, str_cstr(&t), path, 1, 9);
    CHECK(HasLabel(&items, "Inner"));
    str_free(&t);
    t = Cat(head, "dm.make_shape(\"square\", 1).");
    CompleteAt(&items, str_cstr(&t), path, 1, 30);
    CHECK(HasLabel(&items, "area") && HasLabel(&items, "label") && HasLabel(&items, "close") && !HasLabel(&items, "side"));
    str_free(&t);
    t = Cat(head, "new dm.Square(1).");  // `new` on the half-typed line
    CompleteAt(&items, str_cstr(&t), path, 1, 17);
    CHECK(HasLabel(&items, "side") && HasLabel(&items, "area") && !HasLabel(&items, "unit"));
    str_free(&t);
    js_lsp_items_free(&items);
    JsLspSigHelp sh;
    js_lsp_sig_init(&sh);
    t = Cat(head, "dm.pick(");
    SignatureIn(&sh, str_cstr(&t), path, 1, 8);
    CHECK(sh.found && sh.overloads.len == 4 && Eq(&sh.overloads.items[3].label, "pick(arg0: Shape): string"));
    str_free(&t);
    t = Cat(head, "dm.apply(");
    SignatureIn(&sh, str_cstr(&t), path, 1, 9);
    CHECK(sh.found && Eq(&sh.label, "apply(f: ((a1: number) => number), x: number): number") && sh.params.len == 2 &&
          Eq(&sh.params.items[0], "f: ((a1: number) => number)"));
    str_free(&t);
    t = Cat(head, "new dm.Square(");
    SignatureIn(&sh, str_cstr(&t), path, 1, 14);
    CHECK(sh.found && sh.overloads.len == 2);
    str_free(&t);
    js_lsp_sig_free(&sh);
    fs_remove_all(str_cstr(&root));
    str_free(&path_s);
    str_free(&root);
}

int main(void) {
    TestDialects();
    TestSyntax();
    TestTsSyntax();
    TestTsUnused();
    TestTsLints();
    TestTsFeatures();
    TestUnused();
    TestUnusedParams();
    TestUndef();
    TestAssignments();
    TestStructure();
    TestDirectives();
    TestHover();
    TestCompletion();
    TestSignatures();
    TestNavigation();
    TestRename();
    TestSymbols();
    TestFolds();
    TestPositions();
    TestFormatDiagnostic();
    TestRobustness();
    TestDtsParse();
    TestDtsModules();
    TestDtsRosetta();
    if (g_failed) {
        fprintf(stderr, "js_lsp_test: %d of %d checks failed\n", g_failed, g_checks);
        return 1;
    }
    printf("js_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
