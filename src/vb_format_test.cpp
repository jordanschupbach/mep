// mep's Visual Basic formatter, driven directly.
//
// `mep-vb-format-test` runs the checks below;
// `mep-vb-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "vb_format.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

int FormatFiles(int argc, char **argv) {
    vbfmt::Options opts;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string arg = argv[k];
        if (arg == "--indent" && k + 1 < argc) {
            opts.indent = std::atoi(argv[++k]);
            continue;
        }
        std::stringstream ss;
        if (arg == "-") {
            ss << std::cin.rdbuf();
        } else {
            std::ifstream in(arg, std::ios::binary);
            ss << in.rdbuf();
        }
        const vbfmt::Result r = vbfmt::Format(ss.str(), opts);
        if (!r.ok) {
            std::fprintf(stderr, "%s:%d: %s\n", arg.c_str(), r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        std::fwrite(r.text.data(), 1, r.text.size(), stdout);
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
    {"empty", "", ""},
    {"no final newline kept", "x = 1", "x = 1"},
    {"trailing whitespace", "x = 1   \ny = 2\t\n", "x = 1\ny = 2\n"},
    {"blank lines kept", "a()\n\n\nb()\n", "a()\n\n\nb()\n"},
    {"crlf kept", "Module M\r\nSub S()\r\nEnd Sub\r\nEnd Module\r\n",
     "Module M\r\n    Sub S()\r\n    End Sub\r\nEnd Module\r\n"},
    {"namespace class sub",
     "Namespace N\nPublic Class C\nPublic Sub S()\nx = 1\nEnd Sub\nEnd Class\nEnd Namespace\n",
     "Namespace N\n    Public Class C\n        Public Sub S()\n            x = 1\n        End Sub\n    End Class\nEnd Namespace\n"},
    {"tabs and odd indents", "Module M\n\t  Sub S()\n\t\t\tx = 1\n  End Sub\nEnd Module\n",
     "Module M\n    Sub S()\n        x = 1\n    End Sub\nEnd Module\n"},
    {"keyword casing", "module m\nprivate sub s(byval x as integer)\nif x > 0 then\nreturn\nend if\nend sub\nend module\n",
     "Module m\n    Private Sub s(ByVal x As Integer)\n        If x > 0 Then\n            Return\n        End If\n    End Sub\nEnd Module\n"},
    {"member names keep their case", "x = r.next() + Me.end + o.Select(1)\n", "x = r.next() + Me.end + o.Select(1)\n"},
    {"option statements", "option strict on\noption infer off\noption compare text\n",
     "Option Strict On\nOption Infer Off\nOption Compare Text\n"},
    {"operators", "x=a+b*c-d/e\\f^2&\"s\"\ny=a<>b AndAlso c<=d OrElse e>=f\nz+=1:w<<=2\n",
     "x = a + b * c - d / e \\ f ^ 2 & \"s\"\ny = a <> b AndAlso c <= d OrElse e >= f\nz += 1 : w <<= 2\n"},
    {"unary minus", "x = -1\ny = a - -b\nFor i = 10 To 0 Step -2\nNext\nz = f(-x)\n",
     "x = -1\ny = a - -b\nFor i = 10 To 0 Step -2\nNext\nz = f(-x)\n"},
    {"commas and parentheses", "f( a,b ,c )\nDim m(,) As Integer\ng(1, , 2)\n",
     "f(a, b, c)\nDim m(,) As Integer\ng(1, , 2)\n"},
    {"named arguments", "f(x := 1, y:=2)\n", "f(x:=1, y:=2)\n"},
    {"calls versus keywords", "If (a) Then b()\nx = If (a, b, c)\ny = CType (o, Integer)\nz = New List (Of String) ()\n",
     "If (a) Then b()\nx = If(a, b, c)\ny = CType(o, Integer)\nz = New List(Of String)()\n"},
    {"generics", "Dim d As Dictionary( Of String,Integer)\nt = GetType(List(Of ))\nu = GetType(Dictionary(Of ,))\n",
     "Dim d As Dictionary(Of String, Integer)\nt = GetType(List(Of ))\nu = GetType(Dictionary(Of ,))\n"},
    {"attributes", "<Flags>\nEnum E\nA = 1\nEnd Enum\n< Serializable ( ) > Class C\nSub S( <Out> ByRef x As Integer)\nEnd Sub\nEnd Class\n",
     "<Flags>\nEnum E\n    A = 1\nEnd Enum\n<Serializable()> Class C\n    Sub S(<Out> ByRef x As Integer)\n    End Sub\nEnd Class\n"},
    {"assembly attribute", "<Assembly:CLSCompliant(True)>\n", "<Assembly: CLSCompliant(True)>\n"},
    {"comparison is not an attribute", "Select Case n\nCase Is < 0\nx = a<b\nEnd Select\n",
     "Select Case n\n    Case Is < 0\n        x = a < b\nEnd Select\n"},
    {"if elseif else", "If a Then\nx()\nElseIf b Then\ny()\nElse If c Then\nz()\nElse\nw()\nEnd If\n",
     "If a Then\n    x()\nElseIf b Then\n    y()\nElse If c Then\n    z()\nElse\n    w()\nEnd If\n"},
    {"single-line if", "If a Then b() Else c()\nIf a Then Return\nx = 1\n", "If a Then b() Else c()\nIf a Then Return\nx = 1\n"},
    {"block if with comment", "If a Then ' why\nb()\nEnd If\n", "If a Then ' why\n    b()\nEnd If\n"},
    {"select case", "Select Case n\nCase 1, 2\na()\nCase Else\nb()\nEnd Select\n",
     "Select Case n\n    Case 1, 2\n        a()\n    Case Else\n        b()\nEnd Select\n"},
    {"loops", "For Each x In xs\nFor i = 1 To 3\nDo While a\nWhile b\nEnd While\nLoop\nNext\nNext x\n",
     "For Each x In xs\n    For i = 1 To 3\n        Do While a\n            While b\n            End While\n        Loop\n    Next\nNext x\n"},
    {"next closing two loops", "For i = 1 To 2\nFor j = 1 To 2\nx()\nNext j, i\ny()\n",
     "For i = 1 To 2\n    For j = 1 To 2\n        x()\nNext j, i\ny()\n"},
    {"do loop until", "Do\nx()\nLoop Until done\n", "Do\n    x()\nLoop Until done\n"},
    {"try catch finally", "Try\na()\nCatch ex As Exception When ex IsNot Nothing\nb()\nFinally\nc()\nEnd Try\n",
     "Try\n    a()\nCatch ex As Exception When ex IsNot Nothing\n    b()\nFinally\n    c()\nEnd Try\n"},
    {"using with synclock", "Using r As New R()\nWith r\n.A = 1\nEnd With\nEnd Using\nSyncLock g\nx()\nEnd SyncLock\n",
     "Using r As New R()\n    With r\n        .A = 1\n    End With\nEnd Using\nSyncLock g\n    x()\nEnd SyncLock\n"},
    {"properties", "Class C\nPublic Property A As Integer\nPublic Property B As Integer\nGet\nReturn 1\nEnd Get\nSet(value As Integer)\nEnd Set\nEnd Property\nReadOnly Property D As String\nEnd Class\n",
     "Class C\n    Public Property A As Integer\n    Public Property B As Integer\n        Get\n            Return 1\n        End Get\n        Set(value As Integer)\n        End Set\n    End Property\n    ReadOnly Property D As String\nEnd Class\n"},
    {"interface members have no bodies", "Interface I\nSub A()\nFunction B() As Integer\nProperty C As String\nEnd Interface\n",
     "Interface I\n    Sub A()\n    Function B() As Integer\n    Property C As String\nEnd Interface\n"},
    {"mustoverride declare delegate", "MustInherit Class S\nPublic MustOverride Function Area() As Double\nDeclare Function F Lib \"k\" () As Integer\nDelegate Sub D()\nSub X()\nEnd Sub\nEnd Class\n",
     "MustInherit Class S\n    Public MustOverride Function Area() As Double\n    Declare Function F Lib \"k\" () As Integer\n    Delegate Sub D()\n    Sub X()\n    End Sub\nEnd Class\n"},
    {"operators and custom events", "Structure V\nPublic Shared Operator +(a As V, b As V) As V\nReturn a\nEnd Operator\nPublic Shared Operator Not (a As V) As V\nReturn a\nEnd Operator\nCustom Event E As EventHandler\nAddHandler(value As EventHandler)\nEnd AddHandler\nRemoveHandler(value As EventHandler)\nEnd RemoveHandler\nRaiseEvent(s As Object, e As EventArgs)\nEnd RaiseEvent\nEnd Event\nEnd Structure\n",
     "Structure V\n    Public Shared Operator +(a As V, b As V) As V\n        Return a\n    End Operator\n    Public Shared Operator Not(a As V) As V\n        Return a\n    End Operator\n    Custom Event E As EventHandler\n        AddHandler(value As EventHandler)\n        End AddHandler\n        RemoveHandler(value As EventHandler)\n        End RemoveHandler\n        RaiseEvent(s As Object, e As EventArgs)\n        End RaiseEvent\n    End Event\nEnd Structure\n"},
    {"implicit continuation", "x = a +\nb\ny = f(1,\n2)\nz = {\n1,\n2\n}\n",
     "x = a +\n    b\ny = f(1,\n    2)\nz = {\n    1,\n    2\n}\n"},
    {"explicit continuation", "x = 1 _\n+ 2\nIf a AndAlso _ ' why\nb Then\nc()\nEnd If\n",
     "x = 1 _\n    + 2\nIf a AndAlso _ ' why\n    b Then\n    c()\nEnd If\n"},
    {"nested brackets on one line count once", "x = f(g(\n1))\n", "x = f(g(\n    1))\n"},
    {"multi-line lambda", "AddHandler b.Click, Sub(s, e)\nx()\nEnd Sub\nDim f = Function(a As Integer) As Integer\nReturn a\nEnd Function\ny()\n",
     "AddHandler b.Click, Sub(s, e)\n    x()\nEnd Sub\nDim f = Function(a As Integer) As Integer\n    Return a\nEnd Function\ny()\n"},
    {"lambda inside arguments", "Run(Sub()\nx()\nEnd Sub, 2)\nz()\n", "Run(Sub()\n    x()\nEnd Sub, 2)\nz()\n"},
    {"single-line lambdas", "f(Function(x) x*2)\ng(Sub(m) Console.WriteLine(m))\n",
     "f(Function(x) x * 2)\ng(Sub(m) Console.WriteLine(m))\n"},
    {"linq continuation", "Dim q = From x In xs\nWhere x>1\nSelect x\nSelect Case q\nEnd Select\n",
     "Dim q = From x In xs\n    Where x > 1\n    Select x\nSelect Case q\nEnd Select\n"},
    {"collection initializer from is not a query", "Dim l = New List(Of Integer) From {1, 2}\nSelect Case l\nEnd Select\n",
     "Dim l = New List(Of Integer) From {1, 2}\nSelect Case l\nEnd Select\n"},
    {"anonymous types", "o = New With {.Name = \"n\" , Key .Id = 1}\n", "o = New With {.Name = \"n\", Key .Id = 1}\n"},
    {"comments kept", "' top\nModule M ' trailing   kept\n  ''' <summary>Doc</summary>\nSub S()  ' aligned\nREM old style\nEnd Sub\nEnd Module\n",
     "' top\nModule M ' trailing   kept\n    ''' <summary>Doc</summary>\n    Sub S()  ' aligned\n        REM old style\n    End Sub\nEnd Module\n"},
    {"strings untouched", "x = \"a  ,b ( c\" & \"q\"\"q\"\ny = $\"{a+b} , {c:F2}\"\nz = \"x\"c\n",
     "x = \"a  ,b ( c\" & \"q\"\"q\"\ny = $\"{a+b} , {c:F2}\"\nz = \"x\"c\n"},
    {"multi-line string kept verbatim", "Sub S()\nx = \"line one\n   line  two  \" & y\nEnd Sub\n",
     "Sub S()\n    x = \"line one\n   line  two  \" & y\nEnd Sub\n"},
    {"directives kept", "Module M\n#If DEBUG Then\nSub S()\nEnd Sub\n#End If\n  #Region \"R\"\nEnd Module\n",
     "Module M\n#If DEBUG Then\n    Sub S()\n    End Sub\n#End If\n  #Region \"R\"\nEnd Module\n"},
    {"literals", "x = &HFF+&B101+1.5D+2UL+#1/2/2003#\n", "x = &HFF + &B101 + 1.5D + 2UL + #1/2/2003#\n"},
    {"nullable and null-conditional", "Dim a As Integer ? = Nothing\nb = c ?. D\n", "Dim a As Integer? = Nothing\nb = c?.D\n"},
    {"async await", "async function f() as Task\nawait Task.Delay(1)\nend function\n",
     "Async Function f() As Task\n    Await Task.Delay(1)\nEnd Function\n"},
    {"contextual keywords stay names", "Dim key = 1\nx = p.Key + text.Length\n", "Dim key = 1\nx = p.Key + text.Length\n"},
    {"escaped names", "Dim [end] = [GetType]()\n", "Dim [end] = [GetType]()\n"},
    {"label", "Retry:\nGoTo Retry\n", "Retry:\nGoTo Retry\n"},
    {"tuples", "Dim t As (Integer,String) = (1,\"a\")\n", "Dim t As (Integer, String) = (1, \"a\")\n"},
    {"one-line loops after a colon", "Sub S()\nFor Each b In xs : F(b) : Next\nDo : n += 1 : Loop Until n > 3\ny = 1\nEnd Sub\n",
     "Sub S()\n    For Each b In xs : F(b) : Next\n    Do : n += 1 : Loop Until n > 3\n    y = 1\nEnd Sub\n"},
    {"block opened after a colon", "Sub S()\nx = 1 : For i = 1 To 2\nF(i)\nNext\nEnd Sub\n",
     "Sub S()\n    x = 1 : For i = 1 To 2\n        F(i)\n    Next\nEnd Sub\n"},
    {"single-line If keeps its statements", "Sub S()\nIf a Then For i = 1 To 2 : F(i) : Next\ny = 1\nEnd Sub\n",
     "Sub S()\n    If a Then For i = 1 To 2 : F(i) : Next\n    y = 1\nEnd Sub\n"},
    {"case with a statement", "Select Case x\nCase 1 : y = 2\nCase Else : y = 3\nEnd Select\n",
     "Select Case x\n    Case 1 : y = 2\n    Case Else : y = 3\nEnd Select\n"},
};

void TestCases() {
    for (const Case &c : kCases) {
        const vbfmt::Result r = vbfmt::Format(c.in);
        if (!r.ok || r.text != c.out) {
            std::fprintf(stderr, "case '%s':\n--- expected\n%s\n--- got (%s)\n%s\n", c.name, c.out, r.error.c_str(),
                         r.text.c_str());
        }
        CHECK(r.ok);
        CHECK(r.text == c.out);
        const vbfmt::Result again = vbfmt::Format(r.text);
        if (again.text != r.text) std::fprintf(stderr, "case '%s' is not a fixed point:\n%s\n", c.name, again.text.c_str());
        CHECK(again.ok && again.text == r.text);
    }
}

void TestOptions() {
    vbfmt::Options o;
    o.indent = 2;
    CHECK(vbfmt::Format("Module M\nSub S()\nx()\nEnd Sub\nEnd Module\n", o).text ==
          "Module M\n  Sub S()\n    x()\n  End Sub\nEnd Module\n");
    o.indent = 0;  // nonsense falls back to four
    CHECK(vbfmt::Format("Sub S()\nx()\nEnd Sub\n", o).text == "Sub S()\n    x()\nEnd Sub\n");
}

void TestRefusals() {
    // XML literals would be mangled: refused, with the line.
    const vbfmt::Result r = vbfmt::Format("x = 1\nDim doc = <root><a/></root>\n");
    CHECK(!r.ok);
    CHECK(r.error_line == 2);
    CHECK(r.text == "x = 1\nDim doc = <root><a/></root>\n");
}

void TestLexer() {
    const auto toks = vbfmt::Lex("Dim x As Integer = &H1F ' c\nREM r\ny = \"a\"\"b\" _\n + 1\n#If X\n");
    int keywords = 0, comments = 0, strings = 0, numbers = 0, conts = 0, directives = 0;
    for (const vbfmt::Token &t : toks) {
        if (t.kind == vbfmt::TokKind::Keyword) keywords++;
        if (t.kind == vbfmt::TokKind::Comment) comments++;
        if (t.kind == vbfmt::TokKind::String) strings++;
        if (t.kind == vbfmt::TokKind::Number) numbers++;
        if (t.kind == vbfmt::TokKind::Continuation) conts++;
        if (t.kind == vbfmt::TokKind::Directive) directives++;
    }
    CHECK(keywords == 3);  // Dim As Integer
    CHECK(comments == 2);
    CHECK(strings == 1);
    CHECK(numbers == 2);
    CHECK(conts == 1);
    CHECK(directives == 1);
    CHECK(std::strcmp(vbfmt::ReservedKeyword("endif") ? vbfmt::ReservedKeyword("endif") : "", "EndIf") == 0);
    CHECK(vbfmt::ReservedKeyword("Key") == nullptr);
    CHECK(vbfmt::AnyKeyword("key") != nullptr);
}

std::string ReadFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// The fixtures are written in the formatter's style; a messy copy of one
// (no indentation, lower-case keywords) formats back to it.
void TestFixtures() {
#ifdef MEP_SOURCE_DIR
    const char *files[] = {"/test/fixtures/vb/Kitchen.vb", "/test/fixtures/vb/datamunge/Datamunge.vb",
                           "/test/fixtures/vb/app/Program.vb"};
    for (const char *f : files) {
        const std::string src = ReadFile(std::string(MEP_SOURCE_DIR) + f);
        CHECK(!src.empty());
        const vbfmt::Result r = vbfmt::Format(src);
        if (!r.ok) std::fprintf(stderr, "%s:%d: %s\n", f, r.error_line, r.error.c_str());
        CHECK(r.ok);
        CHECK(r.text == src);
    }
    const std::string src = ReadFile(std::string(MEP_SOURCE_DIR) + "/test/fixtures/vb/datamunge/Datamunge.vb");
    std::string messy;
    std::istringstream in(src);
    for (std::string line; std::getline(in, line);) {
        const size_t first = line.find_first_not_of(' ');
        line = first == std::string::npos ? "" : line.substr(first);
        for (const char *kw : {"Public ", "End ", "Function ", "Return ", "Dim ", "As ", "If ", "Then", "For ", "Next"}) {
            std::string lower = kw;
            for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            for (size_t at = line.find(kw); at != std::string::npos && line.find('\'') > at; at = line.find(kw, at + 1)) {
                line.replace(at, lower.size(), lower);
            }
        }
        messy += line + "\n";
    }
    const vbfmt::Result r = vbfmt::Format(messy);
    CHECK(r.ok);
    if (r.text != src) {
        std::istringstream a(src), b(r.text);
        std::string la, lb;
        for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
            if (la != lb) {
                std::fprintf(stderr, "messy fixture differs at line %d:\n  want %s\n  got  %s\n", n, la.c_str(), lb.c_str());
                break;
            }
        }
    }
    CHECK(r.text == src);
#endif
}

// A large generated-looking file formats quickly and stays a fixed point.
void TestLarge() {
    std::string big = "Namespace N\n";
    for (int i = 0; i < 4000; i++) {
        big += "''' <summary>Class " + std::to_string(i) + ".</summary>\nPublic Class C" + std::to_string(i) +
               "\nPublic Function F(x As Integer) As Integer\nIf x > 0 Then\nReturn x * 2\nElse\nReturn -x\nEnd If\n"
               "End Function\nEnd Class\n";
    }
    big += "End Namespace\n";
    const vbfmt::Result r = vbfmt::Format(big);
    CHECK(r.ok);
    CHECK(vbfmt::Format(r.text).text == r.text);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);
    TestCases();
    TestOptions();
    TestRefusals();
    TestLexer();
    TestFixtures();
    TestLarge();
    std::printf("vb_format_test: %d checks passed\n", g_checks);
    return 0;
}
