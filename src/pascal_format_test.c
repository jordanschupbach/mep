// mep's Pascal formatter, driven directly.
//
// `mep-pascal-format-test` runs the checks below;
// `mep-pascal-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "pascal_format.h"
#include "pascal_lexer.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static void read_path(const char *path, Str *source) {
    if (strcmp(path, "-") != 0) {
        (void)fs_read_file(path, source);
        return;
    }
    char buffer[4096];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) != 0) {
        str_append_n(source, buffer, count);
    }
}

static int format_files(int argc, char **argv) {
    PascalFormatOptions options = {.width = 100, .indent = 2};
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const char *path = argv[i];
        if (strcmp(path, "--indent") == 0 && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        Str source = STR_INIT;
        read_path(path, &source);
        PascalFormatResult result;
        pascal_format(str_view(&source), &options, &result);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        pascal_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

static StrView take_line(StrView *text) {
    const char *newline = memchr(text->ptr, '\n', text->len);
    if (!newline) {
        const StrView line = *text;
        text->len = 0;
        return line;
    }
    const size_t len = (size_t)(newline - text->ptr);
    const StrView line = {text->ptr, len};
    text->ptr = newline + 1;
    text->len -= len + 1;
    return line;
}

static int check_files(int argc, char **argv) {
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        Str source = STR_INIT;
        read_path(argv[i], &source);
        PascalFormatResult result;
        const int64_t start = time_monotonic_ns();
        pascal_format(str_view(&source), NULL, &result);
        const double ms = (double)(time_monotonic_ns() - start) / 1e6;
        if (result.ok) {
            PascalFormatResult again;
            pascal_format(str_view(&result.text), NULL, &again);
            const bool fixed = again.ok && sv_eq(str_view(&again.text), str_view(&result.text));
            if (!fixed) status = 1;
            StrView original = str_view(&source);
            StrView formatted = str_view(&result.text);
            size_t changed = 0, first = 0;
            for (size_t line = 1; original.len && formatted.len; ++line) {
                if (!sv_eq(take_line(&original), take_line(&formatted))) {
                    if (!first) first = line;
                    ++changed;
                }
            }
            printf("%s: %zu lines changed", argv[i], changed);
            if (first) printf(" (first at %zu)", first);
            printf("%s, %.1f ms\n", fixed ? "" : ", NOT A FIXED POINT", ms);
            pascal_format_result_free(&again);
        } else {
            printf("%s: refused (line %d: %s)\n", argv[i], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        pascal_format_result_free(&result);
        str_free(&source);
    }
    return status;
}

struct Case {
    const char *name;
    const char *in;
    const char *out;
};

// Input -> expected output. Every expected output must also be a fixed point.
static const struct Case cases[] = {
    {"program, routine and blocks",
     "program p;\nuses\nSysUtils, Math;\nvar\nX: Integer;\nfunction F(A: Integer): Integer;\nvar\nI: Integer;\n"
     "begin\nfor I := 1 to A do\nbegin\nX := X + I;\nend;\nResult := X;\nend;\nbegin\nWriteLn(F(3));\nend.\n",
     "program p;\nuses\n  SysUtils, Math;\nvar\n  X: Integer;\nfunction F(A: Integer): Integer;\nvar\n  I: Integer;\n"
     "begin\n  for I := 1 to A do\n  begin\n    X := X + I;\n  end;\n  Result := X;\nend;\nbegin\n  WriteLn(F(3));\nend.\n"},
    {"keywords in any case",
     "PROGRAM p;\nBEGIN\nIF x THEN\nBEGIN\ny;\nEND\nELSE\nz;\nEND.\n",
     "PROGRAM p;\nBEGIN\n  IF x THEN\n  BEGIN\n    y;\n  END\n  ELSE\n    z;\nEND.\n"},
    {"unit with classes and visibility",
     "unit u;\n{$mode objfpc}{$H+}\ninterface\nuses SysUtils;\ntype\n/// <summary>A thing.</summary>\n"
     "TThing = class(TObject)\nprivate\nFX: Integer;\npublic\n/// <summary>Makes one.</summary>\n"
     "constructor Create(AX: Integer);\nproperty X: Integer read FX;\nend;\nTRec = record\nA, B: Double;\nend;\n"
     "TFwd = class;\nTMeta = class of TThing;\nEOops = class(Exception);\nprocedure Hello;\nimplementation\n"
     "constructor TThing.Create(AX: Integer);\nbegin\ninherited Create;\nFX := AX;\nend;\n"
     "procedure Hello;\nbegin\nend;\nend.\n",
     "unit u;\n{$mode objfpc}{$H+}\ninterface\nuses SysUtils;\ntype\n  /// <summary>A thing.</summary>\n"
     "  TThing = class(TObject)\n  private\n    FX: Integer;\n  public\n    /// <summary>Makes one.</summary>\n"
     "    constructor Create(AX: Integer);\n    property X: Integer read FX;\n  end;\n  TRec = record\n    A, B: Double;\n"
     "  end;\n  TFwd = class;\n  TMeta = class of TThing;\n  EOops = class(Exception);\nprocedure Hello;\n"
     "implementation\nconstructor TThing.Create(AX: Integer);\nbegin\n  inherited Create;\n  FX := AX;\nend;\n"
     "procedure Hello;\nbegin\nend;\nend.\n"},
    {"if, else if and dangling else",
     "begin\nif a then\nx := 1\nelse if b then\nx := 2\nelse\nx := 3;\nif a then\nif b then\ny\nelse\nz;\n"
     "if a then begin\nq;\nend else begin\nr;\nend;\nend.\n",
     "begin\n  if a then\n    x := 1\n  else if b then\n    x := 2\n  else\n    x := 3;\n  if a then\n    if b then\n"
     "      y\n    else\n      z;\n  if a then begin\n    q;\n  end else begin\n    r;\n  end;\nend.\n"},
    {"case, try, repeat, while, with",
     "begin\ncase I of\n1: WriteLn('one');\n2:\nWriteLn('two');\n3: begin\nWriteLn('three');\nend;\n4:\n begin\nA;\nend;\n5: ;\n6:\nbegin\nend;\nelse\n"
     "WriteLn('other');\nWriteLn('!');\nend;\ntry\nFoo;\nexcept\non E: Exception do\nWriteLn(E.Message);\n"
     "end;\ntry\nBar;\nfinally\nBaz;\nend;\nrepeat\nInc(J);\nuntil J > 3;\nwhile J > 0 do\nDec(J);\n"
     "with G do\nX := 1;\nend.\n",
     "begin\n  case I of\n    1: WriteLn('one');\n    2:\n      WriteLn('two');\n    3: begin\n      WriteLn('three');\n"
     "    end;\n    4:\n      begin\n        A;\n      end;\n    5: ;\n    6:\n    begin\n    end;\n  else\n    WriteLn('other');\n    WriteLn('!');\n  end;\n  try\n    Foo;\n  except\n"
     "    on E: Exception do\n      WriteLn(E.Message);\n  end;\n  try\n    Bar;\n  finally\n    Baz;\n  end;\n"
     "  repeat\n    Inc(J);\n  until J > 3;\n  while J > 0 do\n    Dec(J);\n  with G do\n    X := 1;\nend.\n"},
    {"spacing",
     "begin\nX:=1;\nY :=2;\nFoo(a,b , c) ;\nZ+=1;\nend.\n",
     "begin\n  X := 1;\n  Y := 2;\n  Foo(a, b, c);\n  Z += 1;\nend.\n"},
    {"uses lists one unit a line",
     "program p;\nuses\n  A,\n  B,\n  C;\nbegin\nend.\n",
     "program p;\nuses\n  A,\n  B,\n  C;\nbegin\nend.\n"},
    {"continued statements and brackets",
     "begin\nX := A +\nB;\nFoo(\nA,\nB);\nWriteLn('a', B,\n        'c');\nif A and\nB then\nC;\nend.\n",
     "begin\n  X := A +\n    B;\n  Foo(\n    A,\n    B);\n  WriteLn('a', B,\n          'c');\n  if A and\n    B then\n"
     "    C;\nend.\n"},
    {"aligned arguments move with their line",
     "begin\n    WriteLn('a', B,\n            'c');\nend.\n",
     "begin\n  WriteLn('a', B,\n          'c');\nend.\n"},
    {"enums and nested routines",
     "type\nTKind = (\n/// <summary>A.</summary>\nA,\nB);\nprocedure Outer;\nprocedure Inner;\nbegin\nend;\nvar\n"
     "X: Integer;\nbegin\nInner;\nend;\nbegin\nend.\n",
     "type\n  TKind = (\n    /// <summary>A.</summary>\n    A,\n    B);\nprocedure Outer;\n  procedure Inner;\n  begin\n"
     "  end;\nvar\n  X: Integer;\nbegin\n  Inner;\nend;\nbegin\nend.\n"},
    {"external routines in the implementation",
     "unit u;\ninterface\nprocedure A;\nimplementation\nfunction dm_a(X: Integer): Integer; cdecl; external 'lib' name 'a';\n"
     "procedure B; forward;\nprocedure A;\nbegin\nB;\nend;\nprocedure B;\nbegin\nend;\ninitialization\nA;\n"
     "finalization\nB;\nend.\n",
     "unit u;\ninterface\nprocedure A;\nimplementation\nfunction dm_a(X: Integer): Integer; cdecl; external 'lib' name 'a';\n"
     "procedure B; forward;\nprocedure A;\nbegin\n  B;\nend;\nprocedure B;\nbegin\nend;\ninitialization\n  A;\n"
     "finalization\n  B;\nend.\n"},
    {"comments and directives are kept",
     "begin\n{$IFDEF X}\n   A;\n{$ELSE}\nB;\n{$ENDIF}\n  (* a\n     block *)\nC; // trailing   \n{ one }\nend.\n",
     "begin\n{$IFDEF X}\n  A;\n{$ELSE}\n  B;\n{$ENDIF}\n  (* a\n     block *)\n  C; // trailing\n  { one }\nend.\n"},
    {"block comments move with their first line",
     "begin\n      { a\n        b }\nend.\n",
     "begin\n  { a\n    b }\nend.\n"},
    {"directive branches with their own blocks",
     "{$IFDEF A}\nprocedure F(X: Integer);\n{$ELSE}\nprocedure F(X: Int64);\n{$ENDIF}\nbegin\nG;\nend;\nbegin\nend.\n",
     "{$IFDEF A}\nprocedure F(X: Integer);\n{$ELSE}\nprocedure F(X: Int64);\n{$ENDIF}\nbegin\n  G;\nend;\nbegin\nend.\n"},
    {"variant records and procedural types",
     "type\nTV = record\ncase Kind: Byte of\n0: (I: Integer);\n1: (D: Double);\nend;\nTCb = function(A: Double): Double is nested;\n"
     "TM = procedure of object;\nvar\nP: procedure(A: Integer);\nbegin\nend.\n",
     "type\n  TV = record\n    case Kind: Byte of\n    0: (I: Integer);\n    1: (D: Double);\n  end;\n"
     "  TCb = function(A: Double): Double is nested;\n  TM = procedure of object;\nvar\n  P: procedure(A: Integer);\n"
     "begin\nend.\n"},
    {"asm blocks are not touched",
     "procedure F; assembler;\nasm\n   mov eax,1\n      ret\nend;\nbegin\nend.\n",
     "procedure F; assembler;\nasm\n   mov eax,1\n      ret\nend;\nbegin\nend.\n"},
    {"strings with quotes and char codes",
     "begin\nS:='it''s'#13#10'x';\nend.\n",
     "begin\n  S := 'it''s'#13#10'x';\nend.\n"},
    {"trailing whitespace, tabs and final newline",
     "begin\n\tA;   \n\n\nend.\n\n\n",
     "begin\n  A;\n\n\nend.\n"},
    {"class methods and helpers",
     "type\nTH = class helper for TObject\nclass function Make: TObject; static;\nend;\nTI = interface(IUnknown)\n"
     "['{00000000-0000-0000-0000-000000000000}']\nfunction Get: Integer;\nend;\nimplementation\n"
     "class function TH.Make: TObject;\nbegin\nResult := nil;\nend;\nend.\n",
     "type\n  TH = class helper for TObject\n    class function Make: TObject; static;\n  end;\n  TI = interface(IUnknown)\n"
     "    ['{00000000-0000-0000-0000-000000000000}']\n    function Get: Integer;\n  end;\nimplementation\n"
     "class function TH.Make: TObject;\nbegin\n  Result := nil;\nend;\nend.\n"},
    {"strict visibility and fields named like directives",
     "type\nT = class\nstrict private\nMessage: String;\nName: String;\npublic\nIndex: Integer;\nend;\nbegin\nend.\n",
     "type\n  T = class\n  strict private\n    Message: String;\n    Name: String;\n  public\n    Index: Integer;\n  end;\n"
     "begin\nend.\n"},
};

static void test_cases(void) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct Case *c = &cases[i];
        PascalFormatResult result, again;
        pascal_format(sv_from_cstr(c->in), NULL, &result);
        const bool expected = sv_eq_cstr(str_view(&result.text), c->out);
        if (!result.ok || !expected) {
            fprintf(stderr, "case \"%s\":\n--- want ---\n%s--- got (%s, line %d) ---\n%s\n",
                    c->name, c->out, result.ok ? "ok" : str_cstr(&result.error), result.error_line,
                    str_cstr(&result.text));
        }
        CHECK(result.ok);
        CHECK(expected);
        pascal_format(str_view(&result.text), NULL, &again);
        const bool fixed = again.ok && sv_eq(str_view(&again.text), str_view(&result.text));
        if (!fixed) fprintf(stderr, "case \"%s\" is not a fixed point\n", c->name);
        CHECK(fixed);
        pascal_format_result_free(&again);
        pascal_format_result_free(&result);
    }
}

static void test_refusals(void) {
    const struct {
        const char *source;
        int line;
    } bad[] = {
        {"begin\n  S := 'open;\nend.\n", 2},
        {"begin\n  { never closed\nend.\n", 2},
        {"begin\n  A;\nend;\nend;\n", 4},
        {"begin\n  if A then\n  begin\n    B;\n", 3},
        {"begin\n  until X;\nend.\n", 2},
        {"begin\n  Foo(A;\nend.\n", 2},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        PascalFormatResult result;
        pascal_format(sv_from_cstr(bad[i].source), NULL, &result);
        if (result.ok || result.error_line != bad[i].line) {
            fprintf(stderr, "expected a refusal at line %d for:\n%s--- got %s (line %d)\n",
                    bad[i].line, bad[i].source, result.ok ? "ok" : str_cstr(&result.error),
                    result.error_line);
        }
        CHECK(!result.ok);
        CHECK(result.error_line == bad[i].line);
        CHECK(sv_eq_cstr(str_view(&result.text), bad[i].source));
        pascal_format_result_free(&result);
    }
}

static void test_indent_option(void) {
    const PascalFormatOptions options = {.width = 100, .indent = 4};
    PascalFormatResult result;
    pascal_format(sv_from_cstr("begin\nif A then\nB;\nend.\n"), &options, &result);
    CHECK(result.ok);
    CHECK(sv_eq_cstr(str_view(&result.text), "begin\n    if A then\n        B;\nend.\n"));
    pascal_format_result_free(&result);
}

static void test_lexer(void) {
    PascalLexResult result;
    pascal_lex(sv_from_cstr("X:=$FF+%101+&17+1.5e3; {c} (*d*) {$H+} // e\n#10'a''b'&begin"), &result);
    const PascalTokenKind expected[] = {
        PASCAL_IDENTIFIER, PASCAL_OPERATOR, PASCAL_NUMBER,
        PASCAL_OPERATOR, PASCAL_NUMBER, PASCAL_OPERATOR, PASCAL_NUMBER,
        PASCAL_OPERATOR, PASCAL_NUMBER, PASCAL_PUNCT, PASCAL_COMMENT,
        PASCAL_COMMENT, PASCAL_DIRECTIVE, PASCAL_COMMENT, PASCAL_NEWLINE,
        PASCAL_CHAR, PASCAL_STRING, PASCAL_IDENTIFIER
    };
    bool matches = result.tokens.len == sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; matches && i < result.tokens.len; ++i) {
        matches = result.tokens.items[i].kind == expected[i];
    }
    CHECK(matches);
    CHECK(pascal_is_reserved(sv_from_cstr("BEGIN")));
    CHECK(pascal_is_reserved(sv_from_cstr("Class")));
    CHECK(!pascal_is_reserved(sv_from_cstr("message")));
    CHECK(!pascal_is_reserved(sv_from_cstr("WriteLn")));
    pascal_lex_free(&result);
}

// A large generated unit formats quickly and is a fixed point.
static void test_large(void) {
    Str source = STR_INIT;
    str_append_cstr(&source, "unit big;\ninterface\ntype\n");
    for (int i = 0; i < 4000; ++i) {
        str_appendf(&source, "  /// <summary>Class %d.</summary>\n  T%d = class(TObject)\n  public\n"
                    "    function Select(const A: array of String): T%d; overload;\n  end;\n", i, i, i);
    }
    str_append_cstr(&source, "implementation\n");
    for (int i = 0; i < 4000; ++i) {
        str_appendf(&source, "function T%d.Select(const A: array of String): T%d;\nbegin\n"
                    "  if Length(A) = 0 then\n    Exit(nil);\n  Result := nil;\nend;\n", i, i);
    }
    str_append_cstr(&source, "end.\n");
    PascalFormatResult result;
    const int64_t start = time_monotonic_ns();
    pascal_format(str_view(&source), NULL, &result);
    const double ms = (double)(time_monotonic_ns() - start) / 1e6;
    CHECK(result.ok);
    CHECK(sv_eq(str_view(&result.text), str_view(&source)));
    printf("large unit (%zu bytes): %.1f ms\n", source.len, ms);
    CHECK(ms < 2000);
    pascal_format_result_free(&result);
    str_free(&source);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    if (argc > 1 && strcmp(argv[1], "--check") == 0) return check_files(argc, argv);
    test_lexer();
    test_cases();
    test_refusals();
    test_indent_option();
    test_large();
    printf("mep-pascal-format-test: %d checks passed\n", checks);
    return 0;
}
