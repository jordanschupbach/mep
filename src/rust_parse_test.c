// rust_parse_test.cpp -- tests for mep's Rust lexer + parser, plus the
// command-line modes tools/rust_parse_check.py drives:
//
//   mep-rust-parse-test                      # unit tests
//   mep-rust-parse-test --check FILE...      # FILE:LINE:COL: message per rejected file
//   mep-rust-parse-test --edition 2018 --check FILE...
//   mep-rust-parse-test --dump FILE          # S-expression tree with spans
//   mep-rust-parse-test --time FILE...       # parse everything, print the time
//
// Ported from rustc_parse/rustc_lexer (rust-lang/rust 1.97.1, MIT OR
// Apache-2.0).

#include "rust_parse.h"
#include "rust_format_core.h"
#include "base/fs.h"
#include "base/thread.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures,g_checks;
#define CHECK(cond) do { ++g_checks; if (!(cond)){ ++g_failures;fprintf(stderr,"%s:%d: CHECK failed: %s\n",__FILE__,__LINE__,#cond); }} while(0)
static ParseResult *parse(const char *src){return rust_parse_file(sv_from_cstr(src),(ParseOptions)INIT_ParseOptions);}
static bool check_source(const char *src,Edition edition,const char *want){
 ParseOptions opts=INIT_ParseOptions;opts.edition=edition;
 ParseResult *r=rust_parse_file(sv_from_cstr(src),opts);Str got={0};
 if(r->diagnostics.len){
 Diagnostic e=r->diagnostics.items[0];str_appendf(&got,"%u:%u: ",e.line,e.col);str_append(&got,e.message);
 }
 bool ok=want?sv_eq_cstr(str_view(&got),want):got.len!=0;
 if(!ok)fprintf(stderr,"got %s, expected %s in %.200s\n",got.len?got.ptr:"acceptance",want?want:"a diagnostic",src);
 str_free(&got);rust_parse_free(r);return ok;
}
static bool accepts(const char *src){return check_source(src,RUST_EDITION_E2021,"");}
static bool error_is(const char *src,const char *want){return check_source(src,RUST_EDITION_E2021,want);}
static void test_lexer(void) {
    LexOptions o=INIT_LexOptions;Arena arena={0};
    {
        LexResult r=rust_lex(&arena,SV_LIT("fn main() { let x = r#\"a\"# ; }"),o);
        CHECK((!r.errors.len));
        CHECK(r.tokens.len == 12);  // fn main ( ) { let x = lit ; } + Eof
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("a >>= b"),o);
        CHECK(r.tokens.len == 4);
        CHECK(r.tokens.items[1].kind == RUST_TOK_ShrEq);
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("/* a /* nested */ b */ x // c\n/// doc\ny"),o);
        CHECK(r.comments.len == 3);
        CHECK(r.tokens.items[0].kind == RUST_TOK_Ident);
        CHECK(r.tokens.items[1].kind == RUST_TOK_DocComment);
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("'a 'b' '\\n' b'x' br\"y\" c\"z\" 1.0e10f64 0x_ff_u8 1.foo x.0.1"),o);
        CHECK((!r.errors.len));
        CHECK(r.tokens.items[0].kind == RUST_TOK_Lifetime);
        CHECK(r.tokens.items[1].kind == RUST_TOK_Literal && r.tokens.items[1].lit == RUST_LIT_Char);
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("\"unterminated"),o);
        CHECK(r.fatal);
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("r#abc r#crate"),o);
        CHECK(!(!r.errors.len));
    }
    {
        LexResult r=rust_lex(&arena,SV_LIT("é_ident ü"),o);
        CHECK((!r.errors.len));
        CHECK(r.tokens.items[0].kind == RUST_TOK_Ident);
    }
    {
        // Unbalanced delimiters are repaired so the parser still gets a tree.
        LexResult r=rust_lex(&arena,SV_LIT("fn f() { ("),o);
        CHECK(r.fatal);
        CHECK(r.tokens.items[r.tokens.len-1].kind == RUST_TOK_Eof);
    }
arena_free(&arena);
}

static void test_accepts(void) {
    const char* ok[] = {
        "",
        "#!/usr/bin/env rust\nfn main() {}",
        "#![allow(dead_code)]\n//! crate doc\nuse std::{io::{self, Write as _}, *};\n",
        "pub(crate) struct S<'a, T: ?Sized + 'a, const N: usize = 3> where T: Clone { pub x: &'a T, y: [u8; N] }",
        "struct T(pub u8, i32); struct U; union X { a: u8 }",
        "enum E { A, B(u8), C { x: i32 } = 3, }",
        "trait Tr: Sized { type A: Copy = u8; const C: u8; fn f(&self) -> u8 { 0 } fn g(self: Box<Self>); }",
        "impl<T> Tr for Vec<T> where T: Tr {} impl !Send for S {} unsafe impl Sync for S {}",
        "extern \"C\" { fn printf(f: *const u8, ...) -> i32; static X: u8; type Opaque; }",
        "mod m { pub mod n; } extern crate core as c;",
        "macro_rules! m { ($x:expr) => { $x }; } m!(1); m! { a b c }",
        "const _: () = (); static mut Z: u32 = 0;",
        "type F = for<'a> fn(&'a u8) -> &'a u8; type G = dyn Fn(u8) -> u8 + Send; type H = impl Iterator<Item = u8>;",
        "fn f() { let x: Vec<u8> = Vec::<u8>::new(); let (a, mut b) = (1, 2); }",
        "fn f() { if let Some(x) = y { } else if z { } else { } }",
        "fn f() { match x { 0 | 1 => {}, 2..=5 if a => (), ref mut y @ Some(_) => y, _ => unreachable!() } }",
        "fn f() { loop { break 'a; } 'a: while x { continue 'a; } for i in 0..10 { } }",
        "fn f() { let c = |x: u8| -> u8 { x + 1 }; let d = move || x; let e = async move { 1 }; }",
        "fn f() { a.b().c::<u8>()?.d[0].0 .1; x as u8 as u16; -!*&&mut y; }",
        "fn f() { S { x, y: 1, ..Default::default() }; [0; 3]; [1, 2, 3]; (1,); () }",
        "async fn f() { x.await; }",
        "fn f() -> impl Fn() { || () }",
        "fn f<T>(x: T) where for<'a> &'a T: Into<u8> {}",
        "fn f() { let x = 1u8 << 2 >> 1; a < b && c > d; }",
        "fn f() { unsafe { *p = 1 }; const { 1 }; }",
        "pub fn f(#[attr] x: u8) {}",
        "fn f() { #[cfg(x)] let a = 1; }",
        "fn f() { x = if a { 1 } else { 2 }; }",
        "impl S { pub const fn new() -> Self { Self {} } }",
        "fn f() { let _ = r#\"raw\"#; let _ = b\"bytes\"; let _ = 'c'; let _ = 1e10; let _ = 0b1010; }",
        "fn f() { let Some(x) = y else { return }; }",
        "fn f() { m!{} m![]; m!() ; }",
        "fn f() { x.0.0; }",
    };
    for(size_t i=0;i<sizeof(ok)/sizeof(*ok);++i)CHECK(accepts(ok[i]));
    // Edition-dependent keywords.
    CHECK(check_source("fn async() {} fn dyn() {} fn try() {}",RUST_EDITION_E2015,""));
    CHECK(check_source("fn gen() {}",RUST_EDITION_E2021,""));
    CHECK(check_source("fn f() { if let Some(x) = y && x > 0 { } }",RUST_EDITION_E2024,""));
    CHECK(check_source("fn gen() {}", RUST_EDITION_E2024,NULL));
    CHECK(check_source("fn async() {}", RUST_EDITION_E2018,NULL));
}

static void test_errors(void) {
    CHECK(error_is("fn f() {\n", "1:10: this file contains an unclosed delimiter"));
    CHECK(error_is("fn f() { let x = 1 }", "1:20: expected one of `.`, `;`, `?`, `else`, or an operator, found `}`"));
    CHECK(error_is("fn f() { if let Some(x) = y && x > 0 {} }", "1:13: let chains are only allowed in Rust 2024 or later"));
    CHECK(error_is("fn f() { m!{} m![] m!() ; }", "1:20: expected one of `.`, `;`, `?`, `}`, or an operator, found `m`"));
    CHECK(error_is("fn f() { 1 + }", "1:14: expected expression, found `}`"));
    CHECK(error_is("struct S { x: u8 y: u8 }", "1:17: expected `,`, or `}`, found `y`"));
    CHECK(error_is("fn f() { box 1; }", "1:10: `box_syntax` has been removed"));
    CHECK(check_source("fn 1() {}",RUST_EDITION_E2021,NULL));
    CHECK(check_source("fn f() { ) }",RUST_EDITION_E2021,NULL));
    CHECK(check_source("let x = 1;",RUST_EDITION_E2021,NULL));
}

static void test_depth_and_budget(void){
 const char *prefix[]={"fn f() { let x = ","type T = ","fn f() {","type T = "};
 const char *middle[]={"1","u8","","u8"};
 const char *suffix[]={"; }",";","}",";"};
 const size_t counts[]={20000,5000,5000,100};
 for(size_t i=0;i<4;i++){
 Str deep=str_from_cstr(prefix[i]);
 for(size_t j=0;j<counts[i];j++)str_push(&deep,"([{["[i]);
 str_append_cstr(&deep,middle[i]);
 for(size_t j=0;j<counts[i];j++)str_push(&deep,")]}]"[i]);
 str_append_cstr(&deep,suffix[i]);
 ParseResult *r=parse(deep.ptr);
 CHECK((r->diagnostics.len!=0)==(i!=3));
 if(i==0)CHECK(r->diagnostics.len && sv_find(r->diagnostics.items[0].message,SV_LIT("nesting"),0)!=SV_NPOS);
 rust_parse_free(r);str_free(&deep);
 }
 ParseOptions o=INIT_ParseOptions;o.work_budget=3;
 ParseResult *r=rust_parse_file(SV_LIT("fn main() { let a = 42; }"),o);
 CHECK(r->diagnostics.len && sv_eq_cstr(r->diagnostics.items[0].message,"parser work budget exceeded"));
 rust_parse_free(r);
}

static void test_spans(void) {
    const char *src = "#[inline]\npub fn f(x: u8) -> u8 { x + 1 }\n";
    ParseResult *r = parse(src);
    CHECK(!r->diagnostics.len);
    CHECK(r->crate->items.len == 1);
    if (r->crate->items.len == 1) {
        const Item* it = r->crate->items.items[0];
        CHECK(it->kind == RUST_AST_ITEM_Fn);
        CHECK(sv_eq_cstr(parse_result_text(r,it->span),"pub fn f(x: u8) -> u8 { x + 1 }"));
        CHECK(it->attrs.len == 1);
        CHECK(sv_eq_cstr(sv_sub(parse_result_text(r,item_span_with_attributes(it)),0,9),"#[inline]"));
        CHECK(sv_eq_cstr(it->ident.name,"f"));
        CHECK(it->body != NULL);
        if (it->body && it->body->stmts.len == 1) {
            const Stmt* s = it->body->stmts.items[0];
            CHECK(s->kind == RUST_AST_STMT_Expr);
            CHECK(sv_eq_cstr(parse_result_text(r,s->expr->span),"x + 1"));
            CHECK(s->expr->kind == RUST_AST_EXPR_Binary);
        }
    }
    {
        ParseResult *r2 = parse("fn f() { let x = 1; }");
        CHECK(!r2->diagnostics.len);
        const Item* it = r2->crate->items.items[0];
        CHECK(it->body && it->body->stmts.len == 1);
        if (it->body && it->body->stmts.len == 1) CHECK(sv_eq_cstr(parse_result_text(r2,it->body->stmts.items[0]->span),"let x = 1;"));
rust_parse_free(r2);
    }
rust_parse_free(r);
}

static void test_fragments(void) {
    // Re-parse a macro's argument tokens the way rustfmt does.
    ParseResult *r = parse("fn f() { println!(\"{}\", a + b, c.d()); }");
    CHECK(!r->diagnostics.len);
    const Item* it = r->crate->items.items[0];
    if (it->body && it->body->stmts.len == 1 && it->body->stmts.items[0]->kind == RUST_AST_STMT_MacCall) {
        const MacCall* m = it->body->stmts.items[0]->mac->mac;
        Fragment f = rust_parse_fragment(r, m->args.tok_lo, m->args.tok_hi, FragmentKind_ExprList,false);
        CHECK(f.ok);
        CHECK(f.exprs.len == 3);
        if (f.exprs.len == 3) CHECK(sv_eq_cstr(parse_result_text(r,f.exprs.items[1]->span),"a + b"));
    } else {
        CHECK(false);
    }
    {
        Fragment f;
        ParseResult *r2 = rust_parse_string_fragment(SV_LIT("Vec<HashMap<u8, &'static str>>"), FragmentKind_Ty, &f,(ParseOptions)INIT_ParseOptions);
        CHECK(f.ok);
        CHECK(f.ty != NULL);
rust_parse_free(r2);
    }
    {
        Fragment f;
        ParseResult *r2 = rust_parse_string_fragment(SV_LIT("fn a() {} struct B;"), FragmentKind_Items, &f,(ParseOptions)INIT_ParseOptions);
        CHECK(f.ok);
        CHECK(f.items.len == 2);
rust_parse_free(r2);
    }
    {
        Fragment f;
        ParseResult *r2 = rust_parse_string_fragment(SV_LIT("1 +"), FragmentKind_Expr, &f,(ParseOptions)INIT_ParseOptions);
        CHECK(!f.ok);
rust_parse_free(r2);
    }
rust_parse_free(r);
}

static void test_dump(void) {
    ParseResult *r = parse("fn f() -> u8 { 1 }");
    Str dump=rust_dump_crate(r);
 CHECK(strstr(dump.ptr,"(Fn @0..18")!=NULL);
 CHECK(strstr(dump.ptr,"(Lit @15..16 1)")!=NULL);
 str_free(&dump);rust_parse_free(r);
}
static int run_tests(void) {
    test_lexer();
    test_accepts();
    test_errors();
    test_depth_and_budget();
    test_spans();
    test_fragments();
    test_dump();
    if (g_failures) {
        fprintf(stderr, "%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("rust parse tests: %d checks passed\n", g_checks);
    return 0;
}


static bool test_read_file(const char *path, bool binary, Str *text) {
    (void)binary;
    return fs_read_file(path, text);
}

static Edition edition_from_year(int year) {
    if (year == 2015) return RUST_EDITION_E2015;
    if (year == 2018) return RUST_EDITION_E2018;
    if (year == 2024) return RUST_EDITION_E2024;
    return RUST_EDITION_E2021;
}

static void print_diagnostics(const char *path, const ParseResult *r) {
    for (size_t i = 0; i < r->diagnostics.len; ++i) {
        const Diagnostic *d = &r->diagnostics.items[i];
        printf("%s:%u:%u: %.*s%s\n", path, d->line, d->col, (int)d->message.len, d->message.ptr,
               d->after_fatal ? " (after fatal)" : "");
    }
}

static void exercise_macros(const char *path, ParseResult *r) {
    static const FragmentKind kinds[] = {FragmentKind_ExprList, FragmentKind_Items, FragmentKind_Stmts,
                                         FragmentKind_Ty, FragmentKind_Pat};
    int n = 0, ok = 0;
    for (uint32_t i = 1; i + 1 < r->tokens.len; ++i) {
        if (r->tokens.items[i - 1].kind != RUST_TOK_Bang) continue;
        Tok k = r->tokens.items[i].kind;
        if (k != RUST_TOK_OpenParen && k != RUST_TOK_OpenBracket && k != RUST_TOK_OpenBrace) continue;
        uint32_t close = r->partner.items[i];
        if (close == UINT32_MAX || close <= i) continue;
        for (size_t j = 0; j < sizeof kinds / sizeof kinds[0]; ++j) {
            Fragment f = rust_parse_fragment(r, i + 1, close, kinds[j], false);
            ++n;
            if (f.ok) ++ok;
        }
    }
    printf("%s: %d/%d fragments parsed\n", path, ok, n);
}

int main(int argc, char **argv) {
    const char *forced_edition = NULL;
    const char *mode = NULL;
    int nfiles = 0;
    char **files = (char **)calloc((size_t)argc + 1, sizeof *files);
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--edition") == 0 && i + 1 < argc) {
            forced_edition = argv[++i];
        } else if (strcmp(a, "--check") == 0 || strcmp(a, "--dump") == 0 || strcmp(a, "--time") == 0 ||
                   strcmp(a, "--all") == 0 || strcmp(a, "--macros") == 0) {
            mode = a;
        } else {
            files[nfiles++] = argv[i];
        }
    }
    if (!mode) {
        free(files);
        return run_tests();
    }

    int64_t t0 = time_monotonic_ns();
    int rejected = 0;
    for (int fi = 0; fi < nfiles; ++fi) {
        const char *path = files[fi];
        Str text = {0};
        if (!fs_read_file(path, &text)) {
            printf("%s:0:0: cannot read file\n", path);
            ++rejected;
            continue;
        }
        ParseOptions o = INIT_ParseOptions;
        if (forced_edition) {
            o.edition = edition_from_year(atoi(forced_edition));
        } else {
            StrView head = sv_sub(str_view(&text), 0, text.len < 4000 ? text.len : 4000);
            o.edition = edition_from_year(rust_format_detect_edition(sv_from_cstr(path), head, test_read_file));
        }
        ParseResult *r = rust_parse_file(str_view(&text), o);
        str_free(&text);
        if (strcmp(mode, "--dump") == 0) {
            Str dump = rust_dump_crate(r);
            fwrite(dump.ptr, 1, dump.len, stdout);
            str_free(&dump);
            print_diagnostics(path, r);
        } else if (strcmp(mode, "--check") == 0) {
            if (r->diagnostics.len) {
                const Diagnostic *d = &r->diagnostics.items[0];
                printf("%s:%u:%u: %.*s\n", path, d->line, d->col, (int)d->message.len, d->message.ptr);
                ++rejected;
            }
        } else if (strcmp(mode, "--macros") == 0) {
            exercise_macros(path, r);
        } else if (strcmp(mode, "--all") == 0) {
            print_diagnostics(path, r);
        }
        rust_parse_free(r);
        fflush(stdout);
    }
    if (strcmp(mode, "--time") == 0) {
        double s = (double)(time_monotonic_ns() - t0) / 1e9;
        printf("%d files in %.3f s\n", nfiles, s);
    }
    int status = strcmp(mode, "--check") == 0 && rejected ? 1 : 0;
    free(files);
    return status;
}
