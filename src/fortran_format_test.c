// mep's Fortran formatter, driven directly.
//
// `mep-fortran-format-test` runs the checks below;
// `mep-fortran-format-test --format [-w N] [--indent N] [--fixed] FILE...` prints
// each file formatted ('-' reads stdin), for tools/format_compare.py. A file
// ending in .f/.for/.F/.FOR/.ftn is treated as fixed form (and refused).
#include "fortran_format.h"
#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;

static void check(bool ok, const char *expression, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    FortranFormatOptions options = {132, 3, false};
    bool fixed = false;
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        const StrView arg = sv_from_cstr(argv[i]);
        if ((sv_eq(arg, SV_LIT("-w")) || sv_eq(arg, SV_LIT("--width"))) && i + 1 < argc) {
            options.width = atoi(argv[++i]);
            continue;
        }
        if (sv_eq(arg, SV_LIT("--indent")) && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        if (sv_eq(arg, SV_LIT("--fixed"))) {
            fixed = true;
            continue;
        }
        Str input = STR_INIT;
        if (sv_eq(arg, SV_LIT("-"))) {
            char bytes[4096];
            size_t count;
            while ((count = fread(bytes, 1, sizeof(bytes), stdin)) != 0) str_append_n(&input, bytes, count);
        } else {
            fs_read_file(argv[i], &input);
        }
        options.fixed_form = fixed || sv_ends_with(arg, SV_LIT(".f")) || sv_ends_with(arg, SV_LIT(".for")) ||
            sv_ends_with(arg, SV_LIT(".F")) || sv_ends_with(arg, SV_LIT(".FOR")) ||
            sv_ends_with(arg, SV_LIT(".ftn")) || sv_ends_with(arg, SV_LIT(".FTN"));
        FortranFormatResult result = fortran_format(str_view(&input), &options);
        if (result.ok) {
            if (result.text.len) fwrite(result.text.ptr, 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", argv[i], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        fortran_format_result_free(&result);
        str_free(&input);
    }
    return status;
}

// Input and fprettify 0.3.7's output for it (default settings), byte for byte.
typedef struct Case {
    const char *in, *want;
} Case;
static const Case kCases[] = {
        {"program p\nimplicit none\ninteger::i\ndo i=1,10\nif(i.eq.5)then\nprint*,i\nelse if (i>7) then\nx=a+b*c-d/e\nendif\nenddo\nend program p\n",
         "program p\n   implicit none\n   integer::i\n   do i = 1, 10\n   if (i .eq. 5) then\n      print *, i\n   else if (i > 7) then\n      x = a + b*c - d/e\n   end if\n   end do\nend program p\n"},
        {"module m\ncontains\nsubroutine s(a,b)\nreal,intent(in)::a\nreal::b\nb=a**2\nend subroutine s\nend module m\n",
         "module m\ncontains\n   subroutine s(a, b)\n      real, intent(in)::a\n      real::b\n      b = a**2\n   end subroutine s\nend module m\n"},
        {"x = (/ 1, 2 /) + z\nif(a.eq.b)x=a* b\nprint*,\"hi\"\ncall foo ( a = 1 , b )\nx = a .and. .not. b\n",
         "x = (/1, 2/) + z\nif (a .eq. b) x = a*b\nprint *, \"hi\"\ncall foo(a=1, b)\nx = a .and. .not. b\n"},
        {"integer(4) :: x\nreal(8)::y\ncharacter(len=*), parameter :: s = 'a  b'\n",
         "integer(4) :: x\nreal(8)::y\ncharacter(len=*), parameter :: s = 'a  b'\n"},
        {"call f(a, b, &\n c, d)\nx = g(1, &\n& 2)\ny = 1 + &\n    2\n",
         "call f(a, b, &\n       c, d)\nx = g(1, &\n& 2)\ny = 1 + &\n    2\n"},
        {"select case (k)\ncase (1)\nx = 1\ncase default\nx = 2\nend select\n",
         "select case (k)\ncase (1)\n   x = 1\ncase default\n   x = 2\nend select\n"},
        {"outer: do i = 1, n\ninner:do j=1,n\ncycle outer\nend do inner\nend do outer\n",
         "outer: do i = 1, n\ninner: do j = 1, n\n   cycle outer\nend do inner\nend do outer\n"},
        {"  100 continue\n10 format(a)\n      goto 100\n",
         "100 continue\n10  format(a)\n    goto 100\n"},
        {"x=1; y=2 ; z=3\n",
         "x = 1; y = 2; z = 3\n"},
        {"! comment\n   ! indented comment\nx = 1 ! trailing\n\n\n\ny = 2\n",
         "! comment\n! indented comment\nx = 1 ! trailing\n\ny = 2\n"},
        {"#ifdef FOO\n   x = 1\n#endif\n",
         "#ifdef FOO\n   x = 1\n#endif\n"},
        {"!$ use omp_lib\n!$omp parallel\nx=1\n!$omp end parallel\n",
         "!$ use omp_lib\n!$omp parallel\nx = 1\n!$omp end parallel\n"},
        {"!&<\nx   =   1\n!&>\ny   =   2\nz  =  3 !&\n",
         "!&<\nx   =   1\n!&>\ny = 2\nz  =  3 !&\n"},
        {"where (a > 0)\nb = 1\nelsewhere\nb = 2\nend where\nwhere (a > 0) b = 0\n",
         "where (a > 0)\n   b = 1\nelsewhere\n   b = 2\nend where\nwhere (a > 0) b = 0\n"},
        {"associate (x => y%z)\nblock\nx = 1\nend block\nend associate\n",
         "associate (x => y%z)\n   block\n      x = 1\n   end block\nend associate\n"},
        {"type, extends(base) :: t\ninteger :: i\ncontains\nprocedure :: p\nend type t\n",
         "type, extends(base) :: t\n   integer :: i\ncontains\n   procedure :: p\nend type t\n"},
        {"use iso_c_binding, only : c_int, &\n c_double\n",
         "use iso_c_binding, only: c_int, &\n                         c_double\n"},
        {"interface operator(+)\nmodule procedure add\nend interface\n",
         "interface operator(+)\n   module procedure add\nend interface\n"},
        {"x = 1.0e-5 + 2.d+3 - y\nz = -x + (-1)\n",
         "x = 1.0e-5 + 2.d+3 - y\nz = -x + (-1)\n"},
        {"a = merge(b, c, d) * e / f\n",
         "a = merge(b, c, d)*e/f\n"},
        {"write(*,*) 'a', b\nread (unit, *) c\nallocate(x(10))\nopen(10, file='f')\n",
         "write (*, *) 'a', b\nread (unit, *) c\nallocate (x(10))\nopen (10, file='f')\n"},
        {"namelist /nml/ a, b\ndata x /1.0/\n",
         "namelist /nml/ a, b\ndata x/1.0/\n"},
        {"y = 'it''s' // \"say \"\"hi\"\"\"\n",
         "y = 'it''s'//\"say \"\"hi\"\"\"\n"},
        {"x = 'abc&\n&def'\n",
         "x = 'abc&\n&def'\n"},
        {"real function f(x) result(y)\ny = x\nend function\n",
         "real function f(x) result(y)\n   y = x\nend function\n"},
        {"enum, bind(c)\nenumerator :: red = 1\nend enum\n",
         "enum, bind(c)\n   enumerator :: red = 1\nend enum\n"},
        {"\tx = 1\n",
         "        x = 1\n"},
        {"do while (x < 10)\nx = x + 1\nend do\n",
         "do while (x < 10)\n   x = x + 1\nend do\n"},
        {"forall (i = 1:n) a(i) = 0\nforall (i = 1:n)\na(i) = 1\nend forall\n",
         "forall (i=1:n) a(i) = 0\nforall (i=1:n)\n   a(i) = 1\nend forall\n"},
        {"x = 1\r\ny = 2\r\n",
         "x = 1\ny = 2\n"},
        {"  x = 1\n  y = 2\n",
         "  x = 1\n  y = 2\n"},
        {"if (x) then\n!! doc comment\nx = 2\nend if\n",
         "if (x) then\n!! doc comment\n   x = 2\nend if\n"},
        {"x = aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa + 1\n",
         "x = aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa + 1\n"},
        {"x = 1 + &   ! comment\n    2\n",
         "x = 1 + &   ! comment\n    2\n"},
        {"submodule (m) sm\ncontains\nmodule procedure p\nend procedure\nend submodule sm\n",
         "submodule(m) sm\ncontains\n   module procedure p\n   end procedure\nend submodule sm\n"},
        {"do 10 i = 1, n\nx = i\n10 continue\n",
         "do 10 i = 1, n\n   x = i\n10 continue\n"},
        {"p => q\nx%y = z % w\n",
         "p => q\nx%y = z%w\n"},
        {"",
         ""},
};

static void test_cases(void) {
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        const Case *test = &kCases[i];
        FortranFormatResult result = fortran_format(sv_from_cstr(test->in), NULL);
        const bool matched = sv_eq_cstr(str_view(&result.text), test->want);
        if (!result.ok || !matched) {
            fprintf(stderr, "input:\n%s\ngot (%s):\n%s\nwant:\n%s\n",
                    test->in, str_cstr(&result.error), str_cstr(&result.text), test->want);
        }
        CHECK(result.ok && matched);
        FortranFormatResult again = fortran_format(str_view(&result.text), NULL);
        const bool idempotent = sv_eq(str_view(&again.text), str_view(&result.text));
        if (!idempotent) fprintf(stderr, "not idempotent:\n%s\n---\n%s\n", str_cstr(&result.text), str_cstr(&again.text));
        CHECK(again.ok && idempotent);
        fortran_format_result_free(&again);
        fortran_format_result_free(&result);
    }
}

static void test_refusals(void) {
    const FortranFormatOptions fixed = {132, 3, true};
    const StrView f77 = SV_LIT("      program x\nc comment\n      end\n");
    FortranFormatResult result = fortran_format(f77, &fixed);
    CHECK(!result.ok && sv_eq(str_view(&result.text), f77) && result.error.len);
    fortran_format_result_free(&result);
    const StrView refused[] = {
        SV_LIT("x = 1 ! \xff\n"),
        SV_LIT("!&>\nx=1\n"),
        SV_LIT("write(str,'(a)') 'Print &&&&&\n   &&&&&\n   &&&&&'\nend\n"),
        SV_LIT("program p\nz = 'abc&\n! c\n"),
        SV_LIT("r4 = 8e + 48e\n"),
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
        result = fortran_format(refused[i], NULL);
        CHECK(!result.ok && sv_eq(str_view(&result.text), refused[i]) && (i != 2 || result.error_line == 1));
        fortran_format_result_free(&result);
    }
    result = fortran_format(SV_LIT(""), NULL);
    CHECK(result.ok && !result.text.len);
    fortran_format_result_free(&result);
}

static void check_unchanged_if_refused(StrView text, bool must_refuse) {
    FortranFormatResult result = fortran_format(text, NULL);
    CHECK((result.ok && !must_refuse) || (!result.ok && sv_eq(str_view(&result.text), text)));
    fortran_format_result_free(&result);
}

static void test_hostile(void) {
    Str text = str_from(SV_LIT("x = "));
    for (int i = 0; i < 20000; ++i) str_push(&text, '(');
    str_push(&text, '1');
    for (int i = 0; i < 20000; ++i) str_push(&text, ')');
    str_push(&text, '\n');
    check_unchanged_if_refused(str_view(&text), false);
    str_set(&text, SV_LIT("x = f("));
    for (int i = 0; i < 20000; ++i) str_append(&text, SV_LIT("a, ("));
    str_push(&text, '\n');
    check_unchanged_if_refused(str_view(&text), false);
    str_clear(&text);
    for (int i = 0; i < 3000; ++i) str_append(&text, SV_LIT("do i = 1, n\n"));
    for (int i = 0; i < 3000; ++i) str_append(&text, SV_LIT("end do\n"));
    FortranFormatResult nested = fortran_format(str_view(&text), NULL);
    CHECK(nested.ok);
    fortran_format_result_free(&nested);
    str_set(&text, SV_LIT("x = "));
    for (size_t i = 0; i < (3u << 20); ++i) str_push(&text, 'a');
    str_push(&text, '\n');
    check_unchanged_if_refused(str_view(&text), true);
    str_set(&text, SV_LIT("x = 1"));
    for (int i = 0; i < 30000; ++i) str_append(&text, SV_LIT(" + &\n a"));
    str_push(&text, '\n');
    check_unchanged_if_refused(str_view(&text), true);
    str_clear(&text);
    for (int i = 0; i < 100000; ++i) str_push(&text, '\'');
    check_unchanged_if_refused(str_view(&text), false);
    str_free(&text);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    test_cases();
    test_refusals();
    test_hostile();
    printf("fortran_format_test: %d checks passed\n", checks);
    return 0;
}
