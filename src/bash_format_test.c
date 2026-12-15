// Coverage for bash_format.h: mep's own Bash formatter. Each case is
// an input/expected-output pair, checked once for the layout and once fed
// back through Format() to prove the result is a fixed point.
//
// `mep-bash-format-test --format [--tabs|--spaces N] [--case-indent] FILE...`
// prints each file formatted instead (or the reason it was left alone, on
// stderr), which is how the formatter is compared with shfmt on a corpus.

#include "bash_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static int checks;

static BashFormatResult Fmt(StrView source, const BashFormatOptions *options) {
    BashFormatResult result = bash_format_script(source, options);
    if (!result.ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%s\n", result.error_line, str_cstr(&result.error), source.ptr);
        abort();
    }
    return result;
}

static void SameOptions(const char *src, const char *want, const BashFormatOptions *options) {
    ++checks;
    BashFormatResult got = Fmt(sv_from_cstr(src), options);
    if (!sv_eq_cstr(str_view(&got.text), want)) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s", src, want, str_cstr(&got.text));
        abort();
    }
    BashFormatResult again = Fmt(str_view(&got.text), options);
    if (!sv_eq(str_view(&again.text), str_view(&got.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s", str_cstr(&got.text), str_cstr(&again.text));
        abort();
    }
    bash_format_result_free(&again);
    bash_format_result_free(&got);
}

static void Same(const char *src, const char *want) { SameOptions(src, want, NULL); }
static void Unchanged(const char *src) { Same(src, src); }

static void Refused(const char *src, int line) {
    ++checks;
    BashFormatResult result = bash_format_script(sv_from_cstr(src), NULL);
    CHECK(!result.ok);
    CHECK(sv_eq_cstr(str_view(&result.text), src));
    CHECK(result.error_line == line);
    bash_format_result_free(&result);
}

static int FormatFiles(int argc, char **argv) {
    BashFormatOptions options = {.case_indent = -1};
    Str indent = STR_INIT;
    int status = 0;
    for (int k = 2; k < argc; ++k) {
        if (strcmp(argv[k], "--tabs") == 0) {
            options.indent = SV_LIT("\t");
            continue;
        }
        if (strcmp(argv[k], "--spaces") == 0 && k + 1 < argc) {
            const int count = atoi(argv[++k]);
            str_clear(&indent);
            for (int i = 0; i < count; ++i) str_push(&indent, ' ');
            options.indent = str_view(&indent);
            continue;
        }
        if (strcmp(argv[k], "--case-indent") == 0) {
            options.case_indent = 1;
            continue;
        }
        if (strcmp(argv[k], "--unchecked") == 0) {
            options.unchecked = true;
            continue;
        }
        if (strcmp(argv[k], "--no-case-indent") == 0) {
            options.case_indent = 0;
            continue;
        }
        Str input = STR_INIT;
        FILE *file = fopen(argv[k], "rb");
        if (file) {
            char chunk[4096];
            size_t count;
            while ((count = fread(chunk, 1, sizeof(chunk), file)) != 0) str_append_n(&input, chunk, count);
            fclose(file);
        }
        BashFormatResult result = bash_format_script(str_view(&input), &options);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", argv[k], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        bash_format_result_free(&result);
        str_free(&input);
    }
    str_free(&indent);
    return status;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);

    const BashFormatOptions tabs = {.indent = SV_LIT("\t"), .case_indent = -1};

    // --- blocks ----------------------------------------------------------------
    Same("if [ \"$x\" = 1 ]\nthen\n  echo yes;\nelif [[  $y == 2  ]];then echo two\nelse\n    echo no # trailing\nfi\n",
         "if [ \"$x\" = 1 ]; then\n  echo yes\nelif [[ $y == 2 ]]; then\n  echo two\nelse\n  echo no # trailing\nfi\n");
    Same("if true; then echo a; else echo b; fi\n", "if true; then echo a; else echo b; fi\n");
    SameOptions("for f in a b c\ndo\necho $f>out.txt 2>&1\ndone\n", "for f in a b c; do\n\techo $f >out.txt 2>&1\ndone\n", &tabs);
    Unchanged("while read -r line; do echo \"$line\"; done <file\n");
    Same("x=1;y=2\n", "x=1\ny=2\n");
    SameOptions("{ a; b; } >f\n", "{\n\ta\n\tb\n} >f\n", &tabs);
    SameOptions("(cd x &&\n  make)\n", "(cd x &&\n\tmake)\n", &tabs);
    SameOptions("f() { echo one\n  echo two; }\n", "f() {\n\techo one\n\techo two\n}\n", &tabs);

    // --- functions ---------------------------------------------------------------
    Same("bar () { echo bar; }\n", "bar() { echo bar; }\n");
    Same("baz()\n{\n  true\n}\n", "baz() {\n  true\n}\n");
    Unchanged("function foo {\n  :\n}\n");
    Unchanged("function f() {\n  :\n}\n");

    // --- case ----------------------------------------------------------------
    Same("case $x in\n  a|b ) echo ab;;\n  c)\n    echo c\n    ;;\n  *) ;;\nesac\n",
         "case $x in\n  a | b) echo ab ;;\n  c)\n    echo c\n    ;;\n  *) ;;\nesac\n");
    Same("case $x in\n(a) x;;\nb) y\nesac\n", "case $x in\na) x ;;\nb) y ;;\nesac\n");
    Same("case $x in\n * )\nesac\n", "case $x in\n *) ;;\nesac\n");  // the file indents items by one space
    Unchanged("case $x in\n1)\n  ;;\nesac\n");
    SameOptions("case $x in\n*) pkgs+=(\n  a\n  ) ;;\nesac\n", "case $x in\n*) pkgs+=(\n\ta\n) ;;\nesac\n", &tabs);
    Same("case \"$e\" in '#'*) continue;; esac\n", "case \"$e\" in '#'*) continue ;; esac\n");
    SameOptions("case $x in\n--a|\\\n--b) :;;\nesac\n", "case $x in\n--a | \\\n\t--b) : ;;\nesac\n", &tabs);
    Same("@name@ () { :; }\n", "@name@ () { :; }\n");
    Unchanged("case x in\n(esac) echo esac ;;\nesac\n");

    // --- lists and continuations -----------------------------------------------
    SameOptions("cmd1 &&\ncmd2 ||\n  cmd3\n", "cmd1 &&\n\tcmd2 ||\n\tcmd3\n", &tabs);
    SameOptions("cmd \\\n  && other\n", "cmd &&\n\tother\n", &tabs);
    SameOptions("cmd4 \\\n  --flag \\\n    arg\n", "cmd4 \\\n\t--flag \\\n\targ\n", &tabs);
    Same("a | b|c\n", "a | b | c\n");
    SameOptions("foo &&   # why\n  bar\n", "foo && # why\n\tbar\n", &tabs);
    SameOptions("foo &&\n  bar \\\n  baz\n", "foo &&\n\tbar \\\n\t\tbaz\n", &tabs);
    SameOptions("for i in \\\n  a \\\n  b; do\n  x\ndone\n", "for i in \\\n\ta \\\n\tb; do\n\tx\ndone\n", &tabs);
    Same("if test -n x # why\nthen\n  :\nfi\n", "if test -n x; then # why\n  :\nfi\n");
    SameOptions("[[ a \\\n  || b ]]\n", "[[ a ||\n\tb ]]\n", &tabs);
    Unchanged("! &\ntime\n");

    // --- words -----------------------------------------------------------------
    Same("local a=$( echo hi )\n", "local a=$(echo hi)\n");
    Same("echo `date`   # c2\n", "echo $(date) # c2\n");
    Same("x=`printf '%s\\\\n' \\$HOME`\n", "x=$(printf '%s\\n' $HOME)\n");  // the command the escapes stand for
    Unchanged("x=`echo \\`date\\``\n");  // nested: kept
    Unchanged("x=\"`echo \\\"q\\\"`\"\n");                // \" in quoted backquotes: kept
    Unchanged("echo \\\"$`echo x`\n");                       // $` would become $$(
    Same("v=$( (sub) )\n", "v=$( (sub))\n");
    SameOptions("v=$(\n  echo nested\n  echo more\n)\n", "v=$(\n\techo nested\n\techo more\n)\n", &tabs);
    Same("cmd 2> /dev/null 1>&2 &> f <<< \"str\"\n", "cmd 2>/dev/null 1>&2 &>f <<<\"str\"\n");
    Unchanged("echo >&2 \"msg\"\n");                          // after the name: stays
    SameOptions("cmd a >o \\\n  b\n", "cmd a \\\n\tb >o\n", &tabs);    // later: after the last word
    Same("cat <<EOF >out x\nbody\nEOF\n", "cat x <<EOF >out\nbody\nEOF\n");  // order among themselves kept
    SameOptions("( x ) \\\n  >>f\n", "(x) \\\n\t>>f\n", &tabs);
    Unchanged("diff <(a) <(b) > >(tee x) < <(c)\n");
    SameOptions("arr=( one two\n  three )\n", "arr=(one two\n\tthree)\n", &tabs);
    SameOptions("arr=(\n  a # first\n  b\n)\n", "arr=(\n\ta # first\n\tb\n)\n", &tabs);
    Unchanged("m[a-b]=1\n");

    // --- arithmetic ------------------------------------------------------------
    Same("echo $(( 2*(3+4) )) $((-x)) $(( a<<2 )) $((x=y?1:0)) $(( ${#a[@]} - 1 ))\n",
         "echo $((2 * (3 + 4))) $((-x)) $((a << 2)) $((x = y ? 1 : 0)) $((${#a[@]} - 1))\n");
    Same("(( i += 2 ))\n((i++))\n", "((i += 2))\n((i++))\n");
    Same("for ((i=0;i<3;i++)); do echo $i; done\n", "for ((i = 0; i < 3; i++)); do echo $i; done\n");
    Same("for ((;;)); do :; done\n", "for (( ; ; )); do :; done\n");
    Same("echo $(( - -x )) $(( a - -b ))\n", "echo $((- -x)) $((a - -b))\n");

    // --- [[ ]] -----------------------------------------------------------------
    Same("[[ ( a ) && ! -f b ]]\n", "[[ (a) && ! -f b ]]\n");
    SameOptions("if [[ a ]] &&\n   [[ b ]]; then\n  :\nfi\n", "if [[ a ]] &&\n\t[[ b ]]; then\n\t:\nfi\n", &tabs);

    // --- comments and blank lines ------------------------------------------------
    Same("a=1   # one\nbb=22 # two\nccc=3      # three\n", "a=1   # one\nbb=22 # two\nccc=3 # three\n");
    Same("x=1 # c\nlong_name=2\nyy=3 # d\n", "x=1 # c\nlong_name=2\nyy=3 # d\n");
    Same("#!/bin/bash\n# header\n\n\nx=1\n", "#!/bin/bash\n# header\n\nx=1\n");
    Same("if true; then\n\n  echo a\n\n\n  echo b\n\nfi\n", "if true; then\n\n  echo a\n\n  echo b\n\nfi\n");
    Same("if x; then # c\n  :\nelse # d\n  :\nfi\n", "if x; then # c\n  :\nelse # d\n  :\nfi\n");
    Same("case $1 in\n    -h|--help)  # help\n        usage ;;\n    # comment between\n    *) die ;;\nesac\n",
         "case $1 in\n    -h | --help) # help\n        usage\n        ;;\n    # comment between\n    *) die ;;\nesac\n");

    // --- here-documents ----------------------------------------------------------
    Unchanged("cat <<EOF\n  keep   this\nEOF\n");
    Same("cat <<EOF | other\nbody\nEOF\n", "cat <<EOF | other\nbody\nEOF\n");
    SameOptions("if x; then\ncat << 'EOF'\n  $raw\nEOF\nfi\n", "if x; then\n\tcat <<'EOF'\n  $raw\nEOF\nfi\n", &tabs);
    SameOptions("f() {\n\tcat <<-EOF\n\tbody\n\t\tmore\n\tEOF\n}\n", "f() {\n\tcat <<-EOF\n\t\tbody\n\t\t\tmore\n\tEOF\n}\n", &tabs);
    Unchanged("f() {\n  cat <<-EOF\n\tbody\n\tEOF\n}\n");  // spaces: a <<- body is left as it is

    // --- left alone ----------------------------------------------------------------
    Refused("if x; then\n", 1);
    Refused("cat <<EOF\nno end\n", 1);

    printf("mep-bash-format-test: %d checks passed\n", checks);
    return 0;
}
