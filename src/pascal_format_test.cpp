// mep's Pascal formatter, driven directly.
//
// `mep-pascal-format-test` runs the checks below;
// `mep-pascal-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "pascal_format.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

std::string ReadPath(const std::string &arg) {
    std::stringstream ss;
    if (arg == "-") {
        ss << std::cin.rdbuf();
    } else {
        std::ifstream in(arg, std::ios::binary);
        ss << in.rdbuf();
    }
    return ss.str();
}

int FormatFiles(int argc, char **argv) {
    pasfmt::Options opts;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string arg = argv[k];
        if (arg == "--indent" && k + 1 < argc) {
            opts.indent = std::atoi(argv[++k]);
            continue;
        }
        const pasfmt::Result r = pasfmt::Format(ReadPath(arg), opts);
        if (!r.ok) {
            std::fprintf(stderr, "%s:%d: %s\n", arg.c_str(), r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        std::fwrite(r.text.data(), 1, r.text.size(), stdout);
    }
    return status;
}

int CheckFiles(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string src = ReadPath(argv[k]);
        const auto t0 = std::chrono::steady_clock::now();
        const pasfmt::Result r = pasfmt::Format(src);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!r.ok) {
            std::printf("%s: refused (line %d: %s)\n", argv[k], r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        const pasfmt::Result again = pasfmt::Format(r.text);
        std::istringstream a(src), b(r.text);
        std::string la, lb;
        int changed = 0, first = 0;
        for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
            if (la != lb) {
                if (!first) first = n;
                changed++;
            }
        }
        const bool fixed = again.ok && again.text == r.text;
        if (!fixed) status = 1;
        std::printf("%s: %d lines changed%s%s, %.1f ms\n", argv[k], changed,
                    first ? (" (first at " + std::to_string(first) + ")").c_str() : "",
                    fixed ? "" : ", NOT A FIXED POINT", ms);
    }
    return status;
}

struct Case {
    const char *name;
    const char *in;
    const char *out;
};

// Input -> expected output. Every expected output must also be a fixed point.
const Case kCases[] = {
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

void TestCases() {
    for (const Case &c : kCases) {
        const pasfmt::Result r = pasfmt::Format(c.in);
        if (!r.ok || r.text != c.out) {
            std::fprintf(stderr, "case \"%s\":\n--- want ---\n%s--- got (%s, line %d) ---\n%s\n", c.name, c.out,
                         r.ok ? "ok" : r.error.c_str(), r.error_line, r.text.c_str());
        }
        CHECK(r.ok);
        CHECK(r.text == c.out);
        const pasfmt::Result again = pasfmt::Format(r.text);
        if (!again.ok || again.text != r.text) std::fprintf(stderr, "case \"%s\" is not a fixed point\n", c.name);
        CHECK(again.ok && again.text == r.text);
    }
}

void TestRefusals() {
    struct Bad {
        const char *src;
        int line;
    };
    const Bad bad[] = {
        {"begin\n  S := 'open;\nend.\n", 2},
        {"begin\n  { never closed\nend.\n", 2},
        {"begin\n  A;\nend;\nend;\n", 4},
        {"begin\n  if A then\n  begin\n    B;\n", 3},
        {"begin\n  until X;\nend.\n", 2},
        {"begin\n  Foo(A;\nend.\n", 2},
    };
    for (const Bad &b : bad) {
        const pasfmt::Result r = pasfmt::Format(b.src);
        if (r.ok || r.error_line != b.line) {
            std::fprintf(stderr, "expected a refusal at line %d for:\n%s--- got %s (line %d)\n", b.line, b.src,
                         r.ok ? "ok" : r.error.c_str(), r.error_line);
        }
        CHECK(!r.ok);
        CHECK(r.error_line == b.line);
        CHECK(r.text == b.src);
    }
}

void TestIndentOption() {
    pasfmt::Options o;
    o.indent = 4;
    const pasfmt::Result r = pasfmt::Format("begin\nif A then\nB;\nend.\n", o);
    CHECK(r.ok);
    CHECK(r.text == "begin\n    if A then\n        B;\nend.\n");
}

void TestLexer() {
    const std::vector<pasfmt::Token> t = pasfmt::Lex("X:=$FF+%101+&17+1.5e3; {c} (*d*) {$H+} // e\n#10'a''b'&begin");
    std::string kinds;
    for (const pasfmt::Token &k : t) kinds += std::to_string(static_cast<int>(k.kind)) + " ";
    CHECK(kinds == "0 4 1 4 1 4 1 4 1 5 6 6 8 6 9 3 2 0 ");
    CHECK(pasfmt::IsReserved("BEGIN"));
    CHECK(pasfmt::IsReserved("Class"));
    CHECK(!pasfmt::IsReserved("message"));
    CHECK(!pasfmt::IsReserved("WriteLn"));
}

// A large generated unit formats quickly and is a fixed point.
void TestLarge() {
    std::string src = "unit big;\ninterface\ntype\n";
    for (int k = 0; k < 4000; k++) {
        src += "  /// <summary>Class " + std::to_string(k) + ".</summary>\n  T" + std::to_string(k) +
               " = class(TObject)\n  public\n    function Select(const A: array of String): T" + std::to_string(k) +
               "; overload;\n  end;\n";
    }
    src += "implementation\n";
    for (int k = 0; k < 4000; k++) {
        src += "function T" + std::to_string(k) + ".Select(const A: array of String): T" + std::to_string(k) +
               ";\nbegin\n  if Length(A) = 0 then\n    Exit(nil);\n  Result := nil;\nend;\n";
    }
    src += "end.\n";
    const auto t0 = std::chrono::steady_clock::now();
    const pasfmt::Result r = pasfmt::Format(src);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.ok);
    CHECK(r.text == src);
    std::printf("large unit (%zu bytes): %.1f ms\n", src.size(), ms);
    CHECK(ms < 2000);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "--check") == 0) return CheckFiles(argc, argv);
    TestLexer();
    TestCases();
    TestRefusals();
    TestIndentOption();
    TestLarge();
    std::printf("mep-pascal-format-test: %d checks passed\n", g_checks);
    return 0;
}
