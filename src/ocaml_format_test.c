// mep's OCaml formatter, driven directly.
//
// `mep-ocaml-format-test` runs the checks below (layout cases, token safety,
// refusals, idempotence; and, when an OCaml toolchain's stdlib sources are found
// through `ocamlfind ocamlc -where` / `ocamlc -where` or MEP_OCAML_STDLIB, every
// stdlib .ml/.mli formatted, checked unchanged in tokens and a fixed point).
// `mep-ocaml-format-test --format [-w N] [--indent N] [--no-break] FILE...` prints
// each file formatted ('-' reads stdin), for tools/format_compare.py.
#include "base/fs.h"
#include "ocaml_format_core.h"
#include "ocaml_format_spacing.h"

#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failed;

static void check(bool ok, const char *expr, int line) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
}
#define CHECK(c) check((c), #c, __LINE__)

static void read_stream(FILE *stream, Str *out) {
    char buffer[4096];
    size_t count;
    while ((count = fread(buffer, 1, sizeof buffer, stream)) != 0)
        str_append_n(out, buffer, count);
}

static int format_files(int argc, char **argv) {
    int width = OCAML_FORMAT_DEFAULT_WIDTH;
    int indent = OCAML_FORMAT_DEFAULT_INDENT;
    bool break_lines = true;
    int status = 0;
    for (int k = 2; k < argc; ++k) {
        const char *arg = argv[k];
        if ((!strcmp(arg, "-w") || !strcmp(arg, "--width")) && k + 1 < argc) {
            width = atoi(argv[++k]);
            continue;
        }
        if (!strcmp(arg, "--indent") && k + 1 < argc) {
            indent = atoi(argv[++k]);
            continue;
        }
        if (!strcmp(arg, "--no-break")) {
            break_lines = false;
            continue;
        }
        Str source = STR_INIT;
        if (!strcmp(arg, "-")) read_stream(stdin, &source);
        else fs_read_file(arg, &source);
        OcamlFormatResult result = ocaml_format(str_view(&source), width, indent, break_lines);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        ocaml_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static OcamlFormatResult format_default(const char *source) {
    return ocaml_format(sv_from_cstr(source), OCAML_FORMAT_DEFAULT_WIDTH, OCAML_FORMAT_DEFAULT_INDENT, true);
}

typedef struct Case {
    const char *name;
    const char *in;
    const char *out;
} Case;

// Layout cases: each `out` is laid out the way ocamlformat (profile=default, margin 80)
// lays out the same code broken the same way, and is itself unchanged by the formatter.
static const Case cases[] = {
    {"let body", "let f x =\nx + 1\n", "let f x =\n  x + 1\n"},
    {"let in", "let f x =\nlet y = x in\nlet z = y in\nz\n",
     "let f x =\n  let y = x in\n  let z = y in\n  z\n"},
    {"match arms", "let f x =\nmatch x with\n| A -> 1\n| B ->\nlet y = 2 in\ny+1\n",
     "let f x =\n  match x with\n  | A -> 1\n  | B ->\n      let y = 2 in\n      y + 1\n"},
    {"function", "let g = function\n| None -> 0\n| Some x -> x\n", "let g = function\n  | None -> 0\n  | Some x -> x\n"},
    {"if then else", "let h x =\nif x then\nfoo ()\nelse\nbar ()\n",
     "let h x =\n  if x then\n    foo ()\n  else\n    bar ()\n"},
    {"else if", "let h x =\nif a then 1\nelse if b then 2\nelse 3\n", "let h x =\n  if a then 1\n  else if b then 2\n  else 3\n"},
    {"struct", "module M = struct\nlet a = 1\ntype t = int\nend\n", "module M = struct\n  let a = 1\n  type t = int\nend\n"},
    {"sig", "module type S = sig\nval f : int -> int\nval g : int\nend\n",
     "module type S = sig\n  val f : int -> int\n  val g : int\nend\n"},
    {"begin end", "let () =\nif c then begin\nfoo ();\nbar ()\nend\n", "let () =\n  if c then begin\n    foo ();\n    bar ()\n  end\n"},
    {"begin match", "let () =\nbegin match x with\n| A -> ()\n| B -> ()\nend\n",
     "let () =\n  begin match x with\n  | A -> ()\n  | B -> ()\n  end\n"},
    {"for loop", "let () =\nfor i = 0 to 3 do\nprint_int i\ndone\n", "let () =\n  for i = 0 to 3 do\n    print_int i\n  done\n"},
    {"while loop", "let () =\nwhile !r do\ndecr r\ndone\n", "let () =\n  while !r do\n    decr r\n  done\n"},
    {"try with", "let f () =\ntry\nfoo ()\nwith\n| Not_found -> 0\n| Exit -> 1\n",
     "let f () =\n  try\n    foo ()\n  with\n  | Not_found -> 0\n  | Exit -> 1\n"},
    {"try single arm", "let f () =\ntry foo ()\nwith Not_found ->\nlet x = 1 in\nx\n",
     "let f () =\n  try foo ()\n  with Not_found ->\n    let x = 1 in\n    x\n"},
    {"fun body", "let z =\nList.iter (fun x ->\nprint_int x)\nl\n", "let z =\n  List.iter (fun x ->\n    print_int x)\n    l\n"},
    {"pipeline", "let () =\nfoo\n|> bar\n|> baz\n", "let () =\n  foo\n  |> bar\n  |> baz\n"},
    {"sequence after let in else", "let f a =\nif a then 0\nelse\nlet i = ref 0 in\nincr i;\n!i\n",
     "let f a =\n  if a then 0\n  else\n    let i = ref 0 in\n    incr i;\n    !i\n"},
    {"variant type", "type t =\n| A\n| B of int\n", "type t =\n  | A\n  | B of int\n"},
    {"record type", "type t = {\nx : int;\ny : float;\n}\n", "type t = {\n  x : int;\n  y : float;\n}\n"},
    {"gadt", "type _ t =\n| C :\nint\n-> int t\n", "type _ t =\n  | C :\n      int\n      -> int t\n"},
    {"assignment", "let () =\nr :=\n!r + 1;\nx.f <-\n2\n", "let () =\n  r :=\n    !r + 1;\n  x.f <-\n    2\n"},
    {"item attribute", "external f : int -> int = \"f\"\n  [@@noalloc]\n", "external f : int -> int = \"f\"\n[@@noalloc]\n"},
    {"nested match in parens", "let f x =\n(match x with\n| A -> 1\n| B -> 2)\n",
     "let f x =\n  (match x with\n   | A -> 1\n   | B -> 2)\n"},
    {"paren function", "let f =\nString.map\n(function\n| 'a' -> 'b'\n| c -> c)\ns\n",
     "let f =\n  String.map\n    (function\n      | 'a' -> 'b'\n      | c -> c)\n    s\n"},
    {"application continuation", "let x =\nf a\nb\n", "let x =\n  f a\n    b\n"},
    {"let head continuation", "let f aaaa bbbb\ncccc =\n1\n", "let f aaaa bbbb\n    cccc =\n  1\n"},
    {"class object", "class c = object\nval mutable n = 0\nmethod incr = n <- n + 1\nend\n",
     "class c = object\n  val mutable n = 0\n  method incr = n <- n + 1\nend\n"},
    {"blank lines collapse", "let a = 1\n\n\n\nlet b = 2\n", "let a = 1\n\nlet b = 2\n"},
    {"trailing blanks", "let a = 1   \nlet b = 2\t\n", "let a = 1\nlet b = 2\n"},
    {"comment before arm", "let f = function\n(* first *)\n| A -> 1\n| B -> 2\n",
     "let f = function\n  (* first *)\n  | A -> 1\n  | B -> 2\n"},
    {"comment before end", "module M = struct\nlet x = 1\n(* last *)\nend\n", "module M = struct\n  let x = 1\n  (* last *)\nend\n"},
    {"doc comment of a constructor", "type t =\n| A of int\n(** an A *)\n| B\n", "type t =\n  | A of int\n      (** an A *)\n  | B\n"},
    {"multi-line comment moves", "let f x =\n(* one\n   two *)\nx\n", "let f x =\n  (* one\n     two *)\n  x\n"},
    // Spacing.
    {"operators", "let x = a+b*c-d\n", "let x = a + b * c - d\n"},
    {"float operators", "let x = a+.b*.c\n", "let x = a +. b *. c\n"},
    {"comma and semicolon", "let l = [1;2;3] and t = (a,b)\n", "let l = [ 1; 2; 3 ] and t = (a, b)\n"},
    {"record padding", "let r = {x = 1; y = 2}\n", "let r = { x = 1; y = 2 }\n"},
    {"array padding", "let a = [|1;2|]\n", "let a = [| 1; 2 |]\n"},
    {"cons and append", "let l = x::xs@ys\n", "let l = x :: xs @ ys\n"},
    {"arrow", "let f = fun x->x\n", "let f = fun x -> x\n"},
    {"labels untouched", "let _ = f ~x:1 ?y:None ~z\n", "let _ = f ~x:1 ?y:None ~z\n"},
    {"labelled arrow type", "val f : x:int -> ?y:int -> int\n", "val f : x:int -> ?y:int -> int\n"},
    {"unary minus", "let x = f (-1) - -2\n", "let x = f (-1) - -2\n"},
    {"operator section", "let s = List.fold_left ( + ) 0\nlet p = ( * )\n", "let s = List.fold_left ( + ) 0\nlet p = ( * )\n"},
    {"deref and not-equal", "let b = !r != 0\n", "let b = !r != 0\n"},
    {"type annotation", "let f (x:int) : int = x\n", "let f (x:int) : int = x\n"},
    {"spaced annotation", "let f (x :int) = x\n", "let f (x : int) = x\n"},
    {"bigarray access untouched", "let v = a.{i} + b.(j) + s.[k]\n", "let v = a.{i} + b.(j) + s.[k]\n"},
    {"attribute brackets", "let x = 1 [@@inline]\nlet y = [%ext foo]\n", "let x = 1 [@@inline]\nlet y = [%ext foo]\n"},
    {"binding operators", "let* x = m in\nlet+ y = n in\nx+y\n", "let* x = m in\nlet+ y = n in\nx + y\n"},
    {"polymorphic variants", "type t = [`A|`B of int]\n", "type t = [ `A | `B of int ]\n"},
    {"chars and type vars", "let c = '\\'' and d = 'a' and e : 'a list = []\n",
     "let c = '\\'' and d = 'a' and e : 'a list = []\n"},
    {"empty", "", ""},
};

static void test_cases(void) {
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const Case c = cases[i];
        OcamlFormatResult r = format_default(c.in);
        const bool ok = r.ok && sv_eq_cstr(str_view(&r.text), c.out);
        if (!ok) {
            fprintf(stderr, "case `%s`:\n--- want\n%s--- got (%s)\n%s---\n", c.name, c.out,
                         r.ok ? "ok" : str_cstr(&r.error), str_cstr(&r.text));
        }
        CHECK(ok);
        // The expected output is a fixed point.
        OcamlFormatResult again = format_default(c.out);
        if (!(again.ok && sv_eq_cstr(str_view(&again.text), c.out)))
            fprintf(stderr, "case `%s` is not a fixed point:\n%s", c.name, str_cstr(&again.text));
        CHECK(again.ok && sv_eq_cstr(str_view(&again.text), c.out));
        ocaml_format_result_free(&again);
        ocaml_format_result_free(&r);
    }
}

static void test_breaking(void) {
    // A long binding breaks after `=`.
    const char * long_let =
        "let some_long_name = some_function_with_a_long_name argument_number_one argument_number_two\n";
    OcamlFormatResult r = format_default(long_let);
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), "let some_long_name =\n  some_function_with_a_long_name argument_number_one argument_number_two\n"));
    // A long pipeline breaks before each `|>`.
    ocaml_format_result_free(&r);
    r = format_default("let () =\n  xs |> List.map (fun x -> x + 1) |> List.filter (fun x -> x > 0) |> List.iter print_int\n");
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), "let () =\n  xs\n  |> List.map (fun x -> x + 1)\n  |> List.filter (fun x -> x > 0)\n  |> List.iter print_int\n"));
    // A long arm breaks after `->`.
    ocaml_format_result_free(&r);
    r = format_default("let f = function\n  | Some_constructor x -> some_function_with_a_long_name x argument_number_two arg3\n  | None -> 0\n");
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), "let f = function\n  | Some_constructor x ->\n      some_function_with_a_long_name x argument_number_two arg3\n  | None -> 0\n"));
    // A long if breaks before `else`.
    ocaml_format_result_free(&r);
    r = format_default("let f x =\n  if some_condition x && another_condition x then first_result x else second_result x\n");
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), "let f x =\n  if some_condition x && another_condition x then first_result x\n  else second_result x\n"));
    // Lines are never joined, and a short line is never broken.
    ocaml_format_result_free(&r);
    r = format_default("let x =\n  1\n");
    CHECK(r.ok && sv_eq_cstr(str_view(&r.text), "let x =\n  1\n"));
    // Range formatting keeps the line structure.
    ocaml_format_result_free(&r);
    r = ocaml_format(sv_from_cstr(long_let), OCAML_FORMAT_DEFAULT_WIDTH, OCAML_FORMAT_DEFAULT_INDENT, false);
    CHECK(r.ok && sv_eq_cstr(str_view(&r.text), long_let));
    // Width is honoured.
    ocaml_format_result_free(&r);
    r = ocaml_format(SV_LIT("let value = compute first second third\n"), 30, OCAML_FORMAT_DEFAULT_INDENT, true);
    CHECK(r.ok && sv_eq_cstr(str_view(&r.text), "let value =\n  compute first second third\n"));
    ocaml_format_result_free(&r);
}

static void test_safety(void) {
    // Strings and comments keep their insides; a multi-line string's lines are never re-indented.
    const char * s = "let s = \"a\n    b\"\nlet t = {|x\n  y|}\n(* a \"*)\" b *)\nlet u = 1\n";
    OcamlFormatResult r = format_default(s);
    CHECK(r.ok);
    CHECK(sv_eq_cstr(str_view(&r.text), s));
    // Unbalanced code is refused, with the input returned unchanged.
    ocaml_format_result_free(&r);
    r = format_default("let f x = (x + 1\n");
    CHECK(!r.ok && sv_eq_cstr(str_view(&r.text), "let f x = (x + 1\n") && r.error.len != 0);
    ocaml_format_result_free(&r);
    r = format_default("let f x = x + 1)\n");
    CHECK(!r.ok && r.error_line == 1);
    ocaml_format_result_free(&r);
    r = format_default("module M = struct\nlet x = 1\n");
    CHECK(!r.ok);
    ocaml_format_result_free(&r);
    r = format_default("let x = 1\nend\n");
    CHECK(!r.ok && r.error_line == 2);
    ocaml_format_result_free(&r);
    r = format_default("let s = \"unterminated\n");
    CHECK(!r.ok && strstr(str_cstr(&r.error), "unterminated string") != NULL);
    ocaml_format_result_free(&r);
    r = format_default("(* unterminated\n");
    CHECK(!r.ok && strstr(str_cstr(&r.error), "unterminated comment") != NULL);
    // Toplevel directives stay where they are.
    ocaml_format_result_free(&r);
    r = format_default("#use \"topfind\";;\n#require \"str\";;\nlet x = 1\n");
    CHECK(r.ok && sv_eq_cstr(str_view(&r.text), "#use \"topfind\";;\n#require \"str\";;\nlet x = 1\n"));
    ocaml_format_result_free(&r);
    // The token comparison itself.
    CHECK(ocaml_same_tokens(SV_LIT("let x=1"), SV_LIT("let  x = 1"), NULL));
    CHECK(!ocaml_same_tokens(SV_LIT("let x = a+.b"), SV_LIT("let x = a + . b"), NULL));
    CHECK(!ocaml_same_tokens(SV_LIT("let x = 1"), SV_LIT("let x = 2"), NULL));
    CHECK(ocaml_same_tokens(SV_LIT("(* a\n   b *)"), SV_LIT("(* a\n       b *)"), NULL));
    CHECK(!ocaml_same_tokens(SV_LIT("(* a b *)"), SV_LIT("(* a  b *)"), NULL));
    // The lexer agrees with OCaml's on operator boundaries (a space must never split one).
    OcamlLex lex = ocaml_lex(SV_LIT("a+.b |>f >>= g ~x: ?y:z '\\'' 'a"));
    CHECK(!lex.error);
    CHECK(lex.tokens.len == 12);
    CHECK(lex.tokens.len > 1 && sv_eq_cstr(lex.tokens.items[1].text, "+."));
    CHECK(lex.tokens.len > 3 && sv_eq_cstr(lex.tokens.items[3].text, "|>"));
    CHECK(lex.tokens.len > 5 && sv_eq_cstr(lex.tokens.items[5].text, ">>="));
    CHECK(lex.tokens.len > 7 && sv_eq_cstr(lex.tokens.items[7].text, "~x:") && lex.tokens.items[7].kind == OCAML_TOKEN_LABEL);
    CHECK(lex.tokens.len > 10 && sv_eq_cstr(lex.tokens.items[10].text, "'\\''") && lex.tokens.items[10].kind == OCAML_TOKEN_CHAR);
    CHECK(lex.tokens.len > 11 && lex.tokens.items[11].kind == OCAML_TOKEN_TYVAR);
    ocaml_lex_free(&lex);
}

static void run_capture(const char *command, Str *out) {
#if defined(_WIN32)
    (void)command;
    (void)out;
#else
    FILE *stream = popen(command, "r");
    if (stream) {
        read_stream(stream, out);
        pclose(stream);
    }
    const char *text = str_cstr(out);
    size_t length = out->len;
    while (length && (text[length - 1] == '\n' || text[length - 1] == '\r')) --length;
    str_truncate(out, length);
#endif
}

// Every .ml/.mli of an installed stdlib: same tokens and a fixed point.
static void test_stdlib(void) {
    Str dir = str_from_cstr(getenv("MEP_OCAML_STDLIB"));
    if (!dir.len) run_capture("ocamlfind ocamlc -where 2>/dev/null", &dir);
    if (!dir.len) run_capture("ocamlc -where 2>/dev/null", &dir);
    if (!dir.len || !fs_is_dir(str_cstr(&dir))) {
        printf("ocaml_format_test: no OCaml stdlib sources found (ocamlc -where); skipping the stdlib corpus\n");
        str_free(&dir);
        return;
    }
    int files = 0, refused = 0;
    StrList names = STRLIST_INIT;
    fs_list_dir(str_cstr(&dir), &names);
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        const StrView ext = path_extension(name);
        if (!sv_eq_cstr(ext, "ml") && !sv_eq_cstr(ext, "mli")) continue;
        Str path = path_join(str_view(&dir), name);
        Str src = STR_INIT;
        fs_read_file(str_cstr(&path), &src);
        str_free(&path);
        OcamlFormatResult r = ocaml_format(str_view(&src), OCAML_FORMAT_DEFAULT_WIDTH,
                                           OCAML_FORMAT_DEFAULT_INDENT, true);
        ++files;
        if (!r.ok) {
            ++refused;
            fprintf(stderr, "stdlib %s refused: %s\n", str_cstr(&names.items[i]), str_cstr(&r.error));
        } else {
            const StrView text = str_view(&r.text);
            CHECK(ocaml_same_tokens(str_view(&src), text, NULL));
            OcamlFormatResult again = ocaml_format(text, OCAML_FORMAT_DEFAULT_WIDTH,
                                                   OCAML_FORMAT_DEFAULT_INDENT, true);
            const bool fixed = again.ok && sv_eq(str_view(&again.text), text);
            if (!fixed)
                fprintf(stderr, "stdlib %s: not a fixed point\n", str_cstr(&names.items[i]));
            CHECK(fixed);
            ocaml_format_result_free(&again);
        }
        ocaml_format_result_free(&r);
        str_free(&src);
    }
    CHECK(refused == 0);
    printf("ocaml_format_test: stdlib corpus %s: %d files, %d refused\n", str_cstr(&dir), files, refused);
    strlist_free(&names);
    str_free(&dir);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_cases();
    test_breaking();
    test_safety();
    test_stdlib();
    if (g_failed) {
        printf("ocaml_format_test: %d of %d checks FAILED\n", g_failed, g_checks);
        return 1;
    }
    printf("ocaml_format_test: %d checks passed\n", g_checks);
    return 0;
}
