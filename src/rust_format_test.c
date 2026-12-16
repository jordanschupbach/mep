// mep's Rust formatter, driven directly.
//
// `mep-rust-format-test` runs the checks below;
// `mep-rust-format-test --format [-w N] [--indent N] [--edition E|auto] [--no-check] FILE...`
// prints each file formatted ('-' reads stdin), for tools/format_compare.py.
// `--edition auto` (the default for files) takes the edition from the file's
// compiletest header or its crate's Cargo.toml, like tools/ts_grammar_diff/rust_check.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rust_format.h"

static int g_checks = 0;

static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

/// The whole stream (empty when it cannot be read, as an unopened ifstream gave).
static Str read_stream(FILE *f) {
    Str s = STR_INIT;
    if (!f) return s;
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) str_append_n(&s, chunk, n);
    return s;
}

static int format_files(int argc, char **argv) {
    RustFormatOptions opts = RUST_FORMAT_OPTIONS_DEFAULT;
    bool auto_edition = true;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if ((strcmp(arg, "-w") == 0 || strcmp(arg, "--width") == 0) && k + 1 < argc) {
            opts.width = atoi(argv[++k]);
            continue;
        }
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            opts.indent = atoi(argv[++k]);
            continue;
        }
        if (strcmp(arg, "--edition") == 0 && k + 1 < argc) {
            const char *e = argv[++k];
            auto_edition = strcmp(e, "auto") == 0;
            if (!auto_edition) opts.edition = atoi(e);
            continue;
        }
        if (strcmp(arg, "--no-check") == 0) {
            opts.no_check = true;
            continue;
        }
        Str text;
        if (strcmp(arg, "-") == 0) {
            text = read_stream(stdin);
        } else {
            FILE *in = fopen(arg, "rb");
            text = read_stream(in);
            if (in) fclose(in);
        }
        RustFormatOptions o = opts;
        if (auto_edition && strcmp(arg, "-") != 0) o.edition = rust_format_edition_for(sv_from_cstr(arg), str_view(&text));
        RustFormatResult r = rust_format(str_view(&text), &o);
        str_free(&text);
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %.*s\n", arg, r.error_line, (int)r.error.len, r.error.ptr ? r.error.ptr : "");
            status = 1;
            rust_format_result_free(&r);
            continue;
        }
        if (r.text.len) fwrite(r.text.ptr, 1, r.text.len, stdout);
        rust_format_result_free(&r);
    }
    return status;
}

static bool text_is(const Str *s, const char *want) { return sv_eq(str_view(s), sv_from_cstr(want)); }

// Formats `in` (edition 2021 unless given) and checks the result, and that
// formatting it again changes nothing.
static void expect_edition(const char *in, const char *want, int edition) {
    RustFormatOptions o = RUST_FORMAT_OPTIONS_DEFAULT;
    o.edition = edition;
    RustFormatResult r = rust_format(sv_from_cstr(in), &o);
    if (!r.ok || !text_is(&r.text, want)) {
        fprintf(stderr, "--- input\n%s--- want\n%s--- got (%.*s)\n%.*s\n", in, want,
                r.ok ? 2 : (int)r.error.len, r.ok ? "ok" : (r.error.ptr ? r.error.ptr : ""), (int)r.text.len,
                r.text.ptr ? r.text.ptr : "");
    }
    CHECK(r.ok);
    CHECK(text_is(&r.text, want));
    RustFormatResult again = rust_format(str_view(&r.text), &o);
    CHECK(again.ok && sv_eq(str_view(&again.text), str_view(&r.text)));
    rust_format_result_free(&again);
    rust_format_result_free(&r);
}

static void expect(const char *in, const char *want) { expect_edition(in, want, 2021); }

static void refuses(const char *in) {
    RustFormatResult r = rust_format(sv_from_cstr(in), NULL);
    CHECK(!r.ok);
    CHECK(text_is(&r.text, in));
    rust_format_result_free(&r);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);

    // Files and whitespace.
    expect("", "\n");
    expect("\n\n\n", "\n");
    expect("// only comment\n\n\n", "// only comment\n");
    expect("\xEF\xBB\xBF" "fn a(){}\r\nfn b(){}\r\n", "fn a() {}\nfn b() {}\n");
    expect("fn main(){let x=1;\n// hi\n}\n", "fn main() {\n    let x = 1;\n    // hi\n}\n");

    // The token changes rustfmt makes (and the self-check must allow).
    expect("#[derive(Debug)]\n#[derive(Clone,)]\nstruct A;\n", "#[derive(Debug, Clone)]\nstruct A;\n");
    expect("extern { fn f(); }\n", "extern \"C\" {\n    fn f();\n}\n");
    expect("fn main() {\n    let c = | | { 1 };\n    let d = |x| { x + 1 };\n}\n",
           "fn main() {\n    let c = || 1;\n    let d = |x| x + 1;\n}\n");
    expect("fn main() {\n    match x { 1 => { a() } 2 => b(), 3 => { c(); } _ => {}, }\n}\n",
           "fn main() {\n    match x {\n        1 => a(),\n        2 => b(),\n        3 => {\n            c();\n"
           "        }\n        _ => {}\n    }\n}\n");
    expect("fn main() {\n    loop {};\n    ;\n    f(a,);\n    let z = (a,);\n    return 3\n}\n",
           "fn main() {\n    loop {}\n    f(a);\n    let z = (a,);\n    return 3;\n}\n");
    expect("use b::{c, a};\nuse a;\n", "use a;\nuse b::{a, c};\n");
    expect("fn h<T,>() where T: Clone, {}\n", "fn h<T>()\nwhere\n    T: Clone,\n{\n}\n");
    expect("mod m { pub(in crate) fn x() {} }\n", "mod m {\n    pub(crate) fn x() {}\n}\n");
    expect("macro_rules! m { () => {}; (x) => {} }\n", "macro_rules! m {\n    () => {};\n    (x) => {};\n}\n");
    expect("fn main() { let y = ((1 + 2)); }\n", "fn main() {\n    let y = (1 + 2);\n}\n");

    // Expressions, items, style editions.
    expect("fn f(a:i32,b:i32)->i32{a+b}\n", "fn f(a: i32, b: i32) -> i32 {\n    a + b\n}\n");
    expect("struct P{x:i32,y:i32}\n", "struct P {\n    x: i32,\n    y: i32,\n}\n");
    expect("enum E{A,B(i32),C{x:u8}}\n", "enum E {\n    A,\n    B(i32),\n    C { x: u8 },\n}\n");
    expect("impl<T> Tr for S<T> where T: Copy { fn f(&self) {} }\n",
           "impl<T> Tr for S<T>\nwhere\n    T: Copy,\n{\n    fn f(&self) {}\n}\n");
    expect("fn main() { let v = vec![1,2,3]; println!(\"{}\", v.len()); }\n",
           "fn main() {\n    let v = vec![1, 2, 3];\n    println!(\"{}\", v.len());\n}\n");
    expect("fn main() { if a { b } else { c } }\n",
           "fn main() {\n    if a {\n        b\n    } else {\n        c\n    }\n}\n");
    expect_edition("fn main() { x.0.1; }\n", "fn main() {\n    x.0 .1;\n}\n", 2021);
    expect_edition("fn main() { x.0.1; }\n", "fn main() {\n    x.0.1;\n}\n", 2024);
    expect("fn main() {\n    let x = foo.bar().baz().qux().quux().corge().grault().garply().waldo().fred().plugh();\n}\n",
           "fn main() {\n    let x = foo\n        .bar()\n        .baz()\n        .qux()\n        .quux()\n        .corge()\n"
           "        .grault()\n        .garply()\n        .waldo()\n        .fred()\n        .plugh();\n}\n");
    expect("#[rustfmt::skip]\nfn  f ( ) { }\nfn  g ( ) { }\n", "#[rustfmt::skip]\nfn  f ( ) { }\nfn g() {}\n");

    // Refusals leave the text alone.
    refuses("fn main( {\n");
    refuses("fn f() { let = ; }\n");

    // Deep nesting must not crash.
    {
        Str deep = STR_INIT;
        str_append_cstr(&deep, "fn main() { let x = ");
        for (int i = 0; i < 5000; i++) str_push(&deep, '(');
        str_append_cstr(&deep, "1");
        for (int i = 0; i < 5000; i++) str_push(&deep, ')');
        str_append_cstr(&deep, "; }\n");
        RustFormatResult r = rust_format(str_view(&deep), NULL);
        CHECK(!r.ok || r.text.len != 0);
        rust_format_result_free(&r);
        str_free(&deep);
    }

    // Idempotence: formatting formatted text changes nothing.
    RustFormatResult once = rust_format(SV_LIT("fn main(){}\n"), NULL);
    RustFormatResult twice = rust_format(str_view(&once.text), NULL);
    CHECK(sv_eq(str_view(&twice.text), str_view(&once.text)));
    rust_format_result_free(&twice);
    rust_format_result_free(&once);
    printf("rust_format_test: %d checks passed\n", g_checks);
    return 0;
}
