// mep's Visual Basic formatter tests and file formatting driver.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "vb_format.h"

static int checks;

static void check(bool ok, const char *expression, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    VbFormatOptions options = {100, 4};
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            options.indent = atoi(argv[++k]);
            continue;
        }
        Str source = STR_INIT;
        if (strcmp(arg, "-") == 0) {
            char buffer[4096];
            size_t bytes;
            while ((bytes = fread(buffer, 1, sizeof(buffer), stdin)) != 0)
                str_append_n(&source, buffer, bytes);
        } else {
            fs_read_file(arg, &source);
        }
        VbFormatResult result = vb_format_source(str_view(&source), &options);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", arg, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        vb_format_result_free(&result);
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
static const struct Case kCases[] = {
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

static void test_cases(void) {
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
        const struct Case *fixture = &kCases[i];
        VbFormatResult result = vb_format_source(sv_from_cstr(fixture->in), NULL);
        bool matches = sv_eq_cstr(str_view(&result.text), fixture->out);
        if (!result.ok || !matches)
            fprintf(stderr, "case '%s':\n--- expected\n%s\n--- got (%s)\n%s\n",
                    fixture->name, fixture->out, str_cstr(&result.error), str_cstr(&result.text));
        CHECK(result.ok);
        CHECK(matches);
        VbFormatResult again = vb_format_source(str_view(&result.text), NULL);
        CHECK(again.ok && sv_eq(str_view(&again.text), str_view(&result.text)));
        vb_format_result_free(&again);
        vb_format_result_free(&result);
    }
}

static void test_options(void) {
    VbFormatOptions options = {100, 2};
    VbFormatResult result = vb_format_source(SV_LIT("Module M\nSub S()\nx()\nEnd Sub\nEnd Module\n"), &options);
    CHECK(sv_eq_cstr(str_view(&result.text), "Module M\n  Sub S()\n    x()\n  End Sub\nEnd Module\n"));
    vb_format_result_free(&result);
    options.indent = 0;
    result = vb_format_source(SV_LIT("Sub S()\nx()\nEnd Sub\n"), &options);
    CHECK(sv_eq_cstr(str_view(&result.text), "Sub S()\n    x()\nEnd Sub\n"));
    vb_format_result_free(&result);
}

static void test_refusals(void) {
    StrView source = SV_LIT("x = 1\nDim doc = <root><a/></root>\n");
    VbFormatResult result = vb_format_source(source, NULL);
    CHECK(!result.ok);
    CHECK(result.error_line == 2);
    CHECK(sv_eq(str_view(&result.text), source));
    vb_format_result_free(&result);
}

static void test_lexer(void) {
    VbLexTokens tokens = {0};
    vb_lex(SV_LIT("Dim x As Integer = &H1F ' c\nREM r\ny = \"a\"\"b\" _\n + 1\n#If X\n"), &tokens);
    int counts[VB_LEX_NEWLINE + 1] = {0};
    for (size_t i = 0; i < tokens.len; i++) counts[tokens.items[i].kind]++;
    CHECK(counts[VB_LEX_KEYWORD] == 3);
    CHECK(counts[VB_LEX_COMMENT] == 2);
    CHECK(counts[VB_LEX_STRING] == 1);
    CHECK(counts[VB_LEX_NUMBER] == 2);
    CHECK(counts[VB_LEX_CONTINUATION] == 1);
    CHECK(counts[VB_LEX_DIRECTIVE] == 1);
    const char *endif = vb_lex_reserved(SV_LIT("endif"));
    CHECK(endif && strcmp(endif, "EndIf") == 0);
    CHECK(vb_lex_reserved(SV_LIT("Key")) == NULL);
    CHECK(vb_lex_keyword(SV_LIT("key")) != NULL);
    array_free(&tokens);
}

static void test_fixtures(void) {
#ifdef MEP_SOURCE_DIR
    const char *files[] = { MEP_SOURCE_DIR "/test/fixtures/vb/Kitchen.vb",
                           MEP_SOURCE_DIR "/test/fixtures/vb/datamunge/Datamunge.vb",
                           MEP_SOURCE_DIR "/test/fixtures/vb/app/Program.vb" };
    Str source = STR_INIT;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        CHECK(fs_read_file(files[i], &source) && source.len != 0);
        VbFormatResult result = vb_format_source(str_view(&source), NULL);
        if (!result.ok) fprintf(stderr, "%s:%d: %s\n", files[i], result.error_line, str_cstr(&result.error));
        CHECK(result.ok);
        CHECK(sv_eq(str_view(&result.text), str_view(&source)));
        vb_format_result_free(&result);
    }
    if (!fs_read_file(files[1], &source)) abort();
    const char *keywords[] = {"Public ", "End ", "Function ", "Return ", "Dim ", "As ", "If ", "Then", "For ", "Next"};
    Str messy = STR_INIT;
    StrView rest = str_view(&source), field;
    while (rest.len && sv_split_next(&rest, '\n', &field)) {
        while (field.len && field.ptr[0] == ' ') field = sv_tail(field, 1);
        size_t start = messy.len;
        str_append(&messy, field);
        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
            StrView keyword = sv_from_cstr(keywords[i]);
            StrView line = sv_tail(str_view(&messy), start);
            size_t comment = sv_find_char(line, '\'', 0);
            for (size_t at = sv_find(line, keyword, 0); at < comment; at = sv_find(line, keyword, at + 1)) {
                for (size_t j = 0; j < keyword.len; j++)
                    messy.ptr[start + at + j] = (char)tolower((unsigned char)messy.ptr[start + at + j]);
            }
        }
        str_push(&messy, '\n');
    }
    VbFormatResult result = vb_format_source(str_view(&messy), NULL);
    CHECK(result.ok);
    StrView expected = str_view(&source), actual = str_view(&result.text), want, got;
    for (int n = 1; sv_split_next(&expected, '\n', &want) && sv_split_next(&actual, '\n', &got); n++) {
        if (sv_eq(want, got)) continue;
        fprintf(stderr, "messy fixture differs at line %d:\n  want %.*s\n  got  %.*s\n",
                n, (int)want.len, want.ptr, (int)got.len, got.ptr);
        break;
    }
    CHECK(sv_eq(str_view(&result.text), str_view(&source)));
    vb_format_result_free(&result);
    str_free(&messy);
    str_free(&source);
#endif
}

static void test_large(void) {
    Str source = str_from_cstr("Namespace N\n");
    for (int i = 0; i < 4000; i++)
        str_appendf(&source, "''' <summary>Class %d.</summary>\nPublic Class C%d\n"
                    "Public Function F(x As Integer) As Integer\nIf x > 0 Then\nReturn x * 2\nElse\nReturn -x\nEnd If\n"
                    "End Function\nEnd Class\n", i, i);
    str_append_cstr(&source, "End Namespace\n");
    VbFormatResult result = vb_format_source(str_view(&source), NULL);
    CHECK(result.ok);
    VbFormatResult again = vb_format_source(str_view(&result.text), NULL);
    CHECK(sv_eq(str_view(&again.text), str_view(&result.text)));
    vb_format_result_free(&again);
    vb_format_result_free(&result);
    str_free(&source);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_cases();
    test_options();
    test_refusals();
    test_lexer();
    test_fixtures();
    test_large();
    printf("vb_format_test: %d checks passed\n", checks);
    return 0;
}
