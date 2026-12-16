// Windowless test for bash_parse.c and bash_lsp*.c -- the parser and
// analysis halves of mep's own Bash language server (`mep-bash-lsp`,
// src/bash_lsp_server.c). Drives the pure functions directly: no
// process, no JSON-RPC client, no bash. CHECK(), never assert(): the
// Release build strips assert().
//
// Conventions (lisp_lsp_test.c's):
//   - Diagnostics are asserted by code, never by message wording.
//   - Every lint is asserted absent on the idiomatic forms it must stay
//     quiet about, as deliberately as it is asserted present.
//   - The parser is asserted through the shape of what it read, and its
//     syntax errors against what `bash -n` says about the same text.
#include <stdio.h>
#include <stdlib.h>
#include "bash_lsp.h"

static int g_checks;
static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)
#define SCRIPT "#!/bin/bash\n"

// Keep query results alive until all assertions in a test have run.
static Arena scratch;
static ARRAY(BashIndex *) documents;
static BashIndex *document(const char *source) {
    BashIndex *ix = arena_alloc(&scratch, sizeof(*ix));
    *ix = bash_build_index(sv_from_cstr(source));
    arena_push(&scratch, &documents, ix);
    return ix;
}
static void reset(void) {
    for (size_t i = 0; i < documents.len; i++)
        bash_index_free(documents.items[i]);
    arena_free(&scratch);
    documents.items = NULL;
    documents.cap = documents.len = 0;
}

static int Count(const char *source, const char *code) {
    BashDiagnostics d = bash_lsp_diagnostics(document(source));
    int count = 0;
    for (size_t i = 0; i < d.len; i++)
        if (sv_eq_cstr(d.items[i].code, code)) count++;
    return count;
}
static bool Has(const char *source, const char *code) {
    return Count(source, code) > 0;
}
static StrView FirstError(const char *text) {
    const BashParseResult *r = &document(text)->parse;
    for (size_t i = 0; i < r->errors.len; i++) {
        const BashParseError *e = &r->errors.items[i];
        if (e->warning) continue;
        Str msg = str_printf("%d: ", e->range.line + 1);
        str_append(&msg, e->message);
        return indexed_take(&scratch, &msg);
    }
    return SV_LIT("");
}
static const BashCommand *first_command(const BashParseResult *r) {
    if (!r->program.items.len || !r->program.items.items[0].pipelines.len ||
        !r->program.items.items[0].pipelines.items[0].commands.len)
        abort();
    return &r->program.items.items[0].pipelines.items[0].commands.items[0];
}
static bool HasLabel(BashCompletions items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (sv_eq_cstr(items.items[i].label, label)) return true;
    return false;
}
static StrView formatted(const char *source, const char *unit) {
    BashIndex *ix = document(source);
    BashEdits edits = bash_lsp_format(ix, sv_from_cstr(unit));
    Str out = {0};
    size_t k = 0;
    for (size_t i = 0; i < edits.len; i++) {
        const BashLspTextEdit *e = &edits.items[i];
        for (; k < (size_t)e->range.line; k++) {
            str_append(&out, ix->lines.items[k]);
            str_push(&out, '\n');
        }
        str_append(&out, e->new_text);
        k = (size_t)e->range.end_line;
    }
    for (; k < ix->lines.len; k++) {
        str_append(&out, ix->lines.items[k]);
        str_push(&out, '\n');
    }
    if (out.len) str_truncate(&out, out.len - 1);
    return indexed_take(&scratch, &out);
}

static StrView diagnostic_text(BashLspDiagnostic *d) {
    Str s = bash_lsp_format_diagnostic(SV_LIT("a.sh"), d);
    return indexed_take(&scratch, &s);
}
// --- Parser -----------------------------------------------------------------

static void TestParseShapes(void) {
    {
        const BashParseResult r = document("FOO=1 BAR=(a b) cmd -x \"$y\" 'z' >out 2>&1")->parse;
        CHECK(!r.has_syntax_error);
        const BashCommand c = (*first_command(&r));
        CHECK(c.kind == BASH_CMD_SIMPLE);
        CHECK(c.assignments.len == 2);
        CHECK(c.assignments.items[1].is_array && c.assignments.items[1].elements.len == 2);
        CHECK(c.words.len == 4);
        CHECK(c.redirects.len == 2);
        CHECK(sv_eq_cstr(c.redirects.items[1].fd, "2") && sv_eq_cstr(c.redirects.items[1].op, ">&"));
    }
    {
        const BashParseResult r = document("if a; then b; elif c; then d; else e; fi")->parse;
        const BashCommand c = (*first_command(&r));
        CHECK(c.kind == BASH_CMD_IF);
        CHECK(c.bodies.len == 5 && c.has_else);
    }
    {
        const BashParseResult r = document("f() { local x=$1; echo \"${x:-none}\"; }")->parse;
        const BashCommand c = (*first_command(&r));
        CHECK(c.kind == BASH_CMD_FUNCTION && sv_eq_cstr(c.name, "f"));
        CHECK(c.sub.len == 1 && c.sub.items[0].kind == BASH_CMD_GROUP);
    }
    {
        const BashParseResult r = document("case $x in\n  a|b) one ;;\n  @(c|d)) two ;&\n  *) ;;\nesac")->parse;
        const BashCommand c = (*first_command(&r));
        CHECK(c.kind == BASH_CMD_CASE);
        CHECK(c.case_items.len == 3);
        CHECK(c.case_items.items[0].patterns.len == 2);
        CHECK(sv_eq_cstr(c.case_items.items[1].terminator, ";&"));
        CHECK(c.case_items.items[1].patterns.items[0].parts.items[0].kind == BASH_PART_EXT_GLOB);
    }
    {
        // Here-documents: the body starts after the line, expansions in an
        // unquoted body are read, a quoted one is literal.
        const BashParseResult r = document("cat <<EOF; echo after\nhi $name\nEOF\ncat <<'X'\n$lit\nX")->parse;
        CHECK(!r.has_syntax_error);
        CHECK(r.program.items.len == 3);
        const BashRedirect h = (*first_command(&r)).redirects.items[0];
        CHECK(h.heredoc && sv_eq_cstr(h.delimiter, "EOF") && !h.heredoc_quoted);
        int params = 0;
        for (size_t i = 0; i < h.body_parts.len; i++) {
            const BashWordPart p = h.body_parts.items[i];
            if (p.kind == BASH_PART_PARAM && sv_eq_cstr(p.name, "name")) params++;
        }
        CHECK(params == 1);
        const BashRedirect q = r.program.items.items[2].pipelines.items[0].commands.items[0].redirects.items[0];
        CHECK(q.heredoc_quoted && (!q.body_parts.len));
    }
    {
        // ${...} operators, nested expansions, arithmetic names.
        const BashParseResult r = document("echo ${a:-${b}} ${#c} ${!d} ${e//x/y} $((f + g[i]++)) ${h@Q}")->parse;
        const BashCommand c = (*first_command(&r));
        CHECK(sv_eq_cstr(c.words.items[1].parts.items[0].op, ":-") &&
              sv_eq_cstr(c.words.items[1].parts.items[0].args.items[0].parts.items[0].name, "b"));
        CHECK(c.words.items[2].parts.items[0].length);
        CHECK(c.words.items[3].parts.items[0].indirect);
        CHECK(sv_eq_cstr(c.words.items[4].parts.items[0].op, "//") && c.words.items[4].parts.items[0].args.len == 2);
        const BashArith a = c.words.items[5].parts.items[0].arith;
        CHECK(a.refs.len == 3 && sv_eq_cstr(a.refs.items[0].name, "f") && sv_eq_cstr(a.refs.items[1].name, "g") &&
              a.refs.items[1].assigned);
        CHECK(sv_eq_cstr(c.words.items[6].parts.items[0].op, "@"));
    }
    {
        // Line continuations disappear, inside words too.
        const BashParseResult r = document("echo a \\\n  b\nec\\\nho c")->parse;
        CHECK(!r.has_syntax_error);
        CHECK((*first_command(&r)).words.len == 3);
        CHECK(r.program.items.len == 2);
    }
    {
        // `((` is arithmetic only when it closes with `))`.
        CHECK((*first_command(&document("((x = 1))")->parse)).kind == BASH_CMD_ARITH);
        CHECK((*first_command(&document("((echo a); echo b)")->parse)).kind == BASH_CMD_SUBSHELL);
        CHECK((*first_command(&document("[[ -f $x && $y =~ ^a(b|c)$ ]]")->parse)).kind == BASH_CMD_COND);
    }
    {
        // Pipelines bind tighter than && and ||.
        const BashParseResult r = document("a | b | c && d\ne && f")->parse;
        CHECK(r.program.items.len == 2);
        CHECK(r.program.items.items[0].pipelines.len == 2);
        CHECK(r.program.items.items[0].pipelines.items[0].commands.len == 3);
    }
    {
        // bash 5.3's ${ cmd; } and $(...) holding a case statement.
        CHECK(!document("x=${ echo hi; }-y")->parse.has_syntax_error);
        CHECK(!document("x=$(case $a in b) echo;; esac)")->parse.has_syntax_error);
        CHECK(!document("a=( one # comment\n two )")->parse.has_syntax_error);
        CHECK(!document("for i do echo $i; done")->parse.has_syntax_error);
        CHECK(!document("exec {fd}>&-; exec 3<>file")->parse.has_syntax_error);
        CHECK(!document("! time { a; }")->parse.has_syntax_error);
        CHECK(!document("eval a=( $x )")->parse.has_syntax_error);
        CHECK(!document("echo \"${v/x/$'\\''}\"")->parse.has_syntax_error);
    }
}

static void TestParseErrors(void) {
    // bash -n's wording, on bash -n's line.
    CHECK(sv_eq_cstr(FirstError("if true; then\n  echo\n"),
                     "3: syntax error: unexpected end of file from `if' command on line 1"));
    CHECK(sv_eq_cstr(FirstError("echo hi\nfi"), "2: syntax error near unexpected token `fi'"));
    CHECK(sv_eq_cstr(FirstError("echo 'open"), "1: unexpected EOF while looking for matching `''"));
    CHECK(sv_eq_cstr(FirstError("echo \"$(ls)"), "1: unexpected EOF while looking for matching `\"'"));
    CHECK(sv_eq_cstr(FirstError("a=1 ("), "1: syntax error near unexpected token `('"));
    CHECK(sv_eq_cstr(FirstError("printf x a=(1)"), "1: syntax error near unexpected token `('"));
    CHECK(sv_eq_cstr(FirstError("case x in\n  a) echo\nesac x"), "3: syntax error near unexpected token `x'"));
    CHECK(sv_find(FirstError("[[ a b ]]"), SV_LIT("conditional binary operator expected"), 0) != SV_NPOS);
    CHECK(sv_eq_cstr(FirstError("echo >"), "1: syntax error near unexpected token `newline'"));
    CHECK(sv_eq_cstr(FirstError("{ echo }"), "1: syntax error: unexpected end of file from `{' command on line 1"));
    // Not errors: bash reads these.
    CHECK((!FirstError("for 1 in a; do :; done").len)); // an error only when it runs
    CHECK((!FirstError("echo ${$x}").len));             // a bad substitution, at run time
    CHECK((!FirstError("echo `if`").len));              // backquotes are read when run
    // A here-document left open is a warning, as in bash.
    const BashParseResult r = document("cat <<EOF\nnever closed")->parse;
    CHECK(!r.has_syntax_error);
    CHECK(r.errors.len == 1 && r.errors.items[0].warning && sv_eq_cstr(r.errors.items[0].code, "unterminated-heredoc"));
    // After an error the rest is still read, for the outline.
    const BashParseResult r2 = document("fi\nf() { :; }")->parse;
    CHECK(r2.has_syntax_error);
    CHECK(r2.program.items.len == 1 && (*first_command(&r2)).kind == BASH_CMD_FUNCTION);
}

// --- Diagnostics --------------------------------------------------------------

static void TestDiagnostics(void) {
    CHECK(Has("if true; then", "unexpected-eof"));
    CHECK(Has("echo\nfi", "syntax-error"));
    // After a syntax error only the error is reported.
    CHECK(bash_lsp_diagnostics(document(SCRIPT "echo $x\nfi")).len == 1);

    CHECK(Has(SCRIPT "local x=1", "local-outside-function"));
    CHECK(!Has("local x=1", "local-outside-function")); // no #!: may be sourced from a function
    CHECK(!Has("f() { local x=1; echo \"$x\"; }", "local-outside-function"));

    CHECK(Has("for 1 in a; do :; done", "invalid-identifier"));
    CHECK(Has("read -r 1x", "invalid-identifier"));
    CHECK(Has("f() { local 2=x; }", "invalid-identifier"));
    CHECK(!Has("read -r -d '' -a arr", "invalid-identifier"));
    CHECK(!Has("declare -f my-func", "invalid-identifier"));

    CHECK(Has("x = 1", "assignment-spaces"));
    CHECK(Has("x =1", "assignment-spaces"));
    CHECK(!Has("x=1", "assignment-spaces"));
    CHECK(!Has("[ \"$a\" = 1 ]", "assignment-spaces"));
    CHECK(!Has("test x = y", "assignment-spaces"));

    CHECK(Has("[[ $x =~ \"^a+$\" ]]", "quoted-regex"));
    CHECK(!Has("re='^a+$'; [[ $x =~ $re ]]", "quoted-regex"));
    CHECK(!Has("[[ $x =~ ^\"a b\"+$ ]]", "quoted-regex")); // a quoted piece of a regex is fine

    CHECK(Has("cp $src /tmp", "unquoted-expansion"));
    CHECK(Has("rm $(cat list)", "unquoted-expansion"));
    CHECK(!Has("cp \"$src\" /tmp", "unquoted-expansion"));
    CHECK(!Has("x=$y", "unquoted-expansion")); // assignments do not split
    CHECK(!Has("local x=$y", "unquoted-expansion"));
    CHECK(!Has("[[ $a == $b ]]", "unquoted-expansion")); // nor does [[ ]]
    CHECK(!Has("case $x in $y) ;; esac", "unquoted-expansion"));
    CHECK(!Has("echo $# $? $$", "unquoted-expansion"));              // numbers
    CHECK(!Has("cmd ${opt:+--flag}", "unquoted-expansion"));         // meant to vanish
    CHECK(!Has("for f in $list; do :; done", "unquoted-expansion")); // splitting is the point
    CHECK(!Has("cat <<< $x", "unquoted-expansion"));

    CHECK(Has("cmd $@", "unquoted-at"));
    CHECK(Has("for a in ${arr[@]}; do :; done", "unquoted-at"));
    CHECK(!Has("cmd \"$@\"", "unquoted-at"));
    CHECK(!Has("n=${#arr[@]}", "unquoted-at"));

    CHECK(Has("cd /tmp\nrm -rf x", "cd-unchecked"));
    CHECK(!Has("cd /tmp || exit 1", "cd-unchecked"));
    CHECK(!Has("cd /tmp && make", "cd-unchecked"));
    CHECK(!Has("if cd /tmp; then :; fi", "cd-unchecked"));
    CHECK(!Has("set -e\ncd /tmp", "cd-unchecked"));
    CHECK(!Has("#!/bin/bash -e\ncd /tmp", "cd-unchecked"));

    CHECK(Has("read line", "read-without-r"));
    CHECK(!Has("read -r line", "read-without-r"));
    CHECK(!Has("IFS= read -rd '' x", "read-without-r"));

    CHECK(Has("a=(1 2)\necho $a", "array-as-string"));
    CHECK(!Has("a=(1 2)\necho \"${a[@]}\" ${#a[@]} ${a[0]}", "array-as-string"));
    CHECK(!Has("a=(1 2)\na=x\necho $a", "array-as-string")); // also a scalar

    CHECK(Has("x=`date`", "backticks"));
    CHECK(!Has("x=$(date)", "backticks"));

    CHECK(Has("#!/bin/sh\n[[ -f x ]]", "bashism"));
    CHECK(Has("#!/usr/bin/env sh\na=(1 2)", "bashism"));
    CHECK(Has("#!/bin/sh\necho ${x//a/b}", "bashism"));
    CHECK(!Has("#!/bin/bash\n[[ -f x ]]", "bashism"));
    CHECK(!Has("#!/bin/sh\n[ -f x ] && echo ${x%%.*}", "bashism"));

    CHECK(Has("exit 0\necho never", "unreachable"));
    CHECK(Has("f() { return 1; echo never; }", "unreachable"));
    CHECK(!Has("[ -f x ] || exit 0\necho reached", "unreachable"));
    CHECK(!Has("if x; then exit; fi\necho reached", "unreachable"));

    CHECK(Has("f() { :; }\nf() { :; }", "duplicate-function"));
    CHECK(!Has("if x; then f() { :; }; else f() { echo; }; fi", "duplicate-function"));

    CHECK(Has("exit 256", "exit-code-range"));
    CHECK(Has("f() { return -1; }", "exit-code-range"));
    CHECK(!Has("exit 255", "exit-code-range"));
    CHECK(!Has("exit $code", "exit-code-range"));

    CHECK(Has("f() { local x=$(cmd); echo \"$x\"; }", "masked-return"));
    CHECK(Has("export y=\"$(cmd)\"", "masked-return"));
    CHECK(!Has("f() { local x; x=$(cmd); echo \"$x\"; }", "masked-return"));

    CHECK(Has("[ -f x && -r x ]", "test-missing-bracket"));
    CHECK(!Has("[ -f x ] && [ -r x ]", "test-missing-bracket"));

    CHECK(Has("cp \"~/x\" .", "literal-tilde"));
    CHECK(!Has("cp ~/\"x y\" .", "literal-tilde"));

    CHECK(Has("for f in $(ls *.txt); do :; done", "for-in-ls"));
    CHECK(!Has("for f in *.txt; do :; done", "for-in-ls"));

    CHECK(Has("cat <<EOF\nnever closed", "unterminated-heredoc"));
}

static void TestNameChecks(void) {
    // unused-variable: a function's local...
    CHECK(Has("f() { local tmp=1; echo hi; }", "unused-variable"));
    CHECK(!Has("f() { local tmp=1; echo \"$tmp\"; }", "unused-variable"));
    CHECK(!Has("f() { local _ignored=1; }", "unused-variable"));
    // `local a b` with no value shields the caller's globals from a callee
    // that assigns them: not unused.
    CHECK(!Has("f() { local cur prev; init_vars; }", "unused-variable"));
    // ...seen by a function it calls (dynamic scoping): not unused.
    CHECK(!Has("g() { echo \"$depth\"; }\nf() { local depth=1; g; }", "unused-variable"));
    // ...and a script's own lower-case globals.
    CHECK(Has(SCRIPT "count=0\necho hi", "unused-variable"));
    CHECK(!Has(SCRIPT "count=0\necho $count", "unused-variable"));
    CHECK(!Has(SCRIPT "LANG=C\necho hi", "unused-variable")); // ALL_CAPS: the environment's
    CHECK(!Has(SCRIPT "export opt=1", "unused-variable"));
    CHECK(!Has("count=0\necho hi", "unused-variable"));              // no #!: a library
    CHECK(!Has(SCRIPT "count=0\neval \"$cmd\"", "unused-variable")); // eval can read anything
    CHECK(!Has(SCRIPT "x=0\n((x++))", "unused-variable"));
    // `read -r a b rest`: rest takes the rest of the line, unused on purpose; b is not.
    CHECK(Count(SCRIPT "while read -r a b rest; do echo \"$a\"; done", "unused-variable") == 1);
    CHECK(!Has(SCRIPT "unset OLDVAR", "unused-variable"));

    // undefined-variable: lower-case, never assigned, in a self-contained script.
    CHECK(Has(SCRIPT "name=x\necho \"$nmae\"", "undefined-variable"));
    CHECK(!Has(SCRIPT "echo \"$HOME $USER $1 $@\"", "undefined-variable"));
    CHECK(!Has(SCRIPT "echo \"${opt:-default}\"", "undefined-variable"));
    CHECK(!Has(SCRIPT "[[ -v maybe ]]", "undefined-variable"));
    CHECK(!Has(SCRIPT "source ./lib.sh\necho \"$from_lib\"", "undefined-variable"));
    CHECK(!Has(SCRIPT "f() { echo \"$v\"; }\ng() { local v=1; f; }", "undefined-variable"));
    // Past five unknown names the script is getting them from elsewhere.
    CHECK(!Has(SCRIPT "echo $a1 $a2 $a3 $a4 $a5 $a6", "undefined-variable"));
}

// --- Completion, hover, signature ------------------------------------------

static void TestCompletion(void) {
    const char *src =
        "count=1\ngreet() {\n  local name=$1\n  echo \"$na\"\n}\n$co\nre\nread -\n[[ -f x ]]\nset -o pi\n";
    BashIndex *lines = document(src);
    // After `$`: the file's variables, the function's locals first.
    BashCompletions items = bash_lsp_completions(lines, 3, 11, NULL);
    CHECK(items.len && sv_eq_cstr(items.items[0].label, "name"));
    CHECK(items.items[0].replace_start == 9 && items.items[0].replace_end == 11);
    items = bash_lsp_completions(lines, 5, 3, NULL);
    CHECK(HasLabel(items, "count"));
    CHECK(!HasLabel(items, "name")); // another function's local
    items = bash_lsp_completions(document("echo $CO"), 0, 8, NULL);
    CHECK(HasLabel(items, "COLUMNS") && HasLabel(items, "COMP_WORDS") && !HasLabel(items, "count"));
    // A command: builtins, keywords, the file's functions.
    items = bash_lsp_completions(lines, 6, 2, NULL);
    CHECK(HasLabel(items, "read") && HasLabel(items, "readonly") && HasLabel(items, "return"));
    items = bash_lsp_completions(document("gr"), 0, 2, NULL);
    CHECK(!HasLabel(items, "greet"));
    items = bash_lsp_completions(document("greet() { :; }\ngr"), 1, 2, NULL);
    CHECK(HasLabel(items, "greet"));
    // A builtin's options.
    items = bash_lsp_completions(lines, 7, 6, NULL);
    CHECK(HasLabel(items, "-r") && HasLabel(items, "-a") && HasLabel(items, "-e"));
    // Test operators in [[ ]].
    items = bash_lsp_completions(document("[[ -"), 0, 4, NULL);
    CHECK(HasLabel(items, "-f") && HasLabel(items, "-eq"));
    // set -o names.
    items = bash_lsp_completions(lines, 9, 9, NULL);
    CHECK(HasLabel(items, "pipefail") && !HasLabel(items, "errexit"));
    // ${...}: names, not $? and friends.
    items = bash_lsp_completions(document("x=1\necho ${"), 1, 7, NULL);
    CHECK(HasLabel(items, "x") && !HasLabel(items, "?"));
}

static void TestHover(void) {
    const char *src =
        "# Says hello.\n# Takes a name.\ngreet() {\n  local name=$1\n  echo \"hi ${name:-you}\"\n}\ngreet bob\n"
        "read -r line\n[[ -f x ]]\necho $?\nset -o pipefail\n";
    BashIndex *lines = document(src);
    BashLspHoverInfo h = bash_lsp_hover(lines, 6, 1); // greet bob
    CHECK(h.found && sv_find(h.text, SV_LIT("function greet name"), 0) != SV_NPOS);
    CHECK(sv_find(h.text, SV_LIT("Says hello.\nTakes a name."), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 4, 15); // name in ${name:-you}
    CHECK(h.found && sv_find(h.text, SV_LIT("local variable name"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 4, 19); // :- in ${name:-you}
    CHECK(h.found && sv_find(h.text, SV_LIT("${name:-word}"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 7, 1); // read
    CHECK(h.found && sv_find(h.text, SV_LIT("read [-Eers]"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 7, 6); // -r
    CHECK(h.found && sv_find(h.text, SV_LIT("read -r"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 8, 3); // -f
    CHECK(h.found && sv_find(h.text, SV_LIT("regular file"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 9, 6); // $?
    CHECK(h.found && sv_find(h.text, SV_LIT("exit status"), 0) != SV_NPOS);
    h = bash_lsp_hover(lines, 10, 9); // pipefail
    CHECK(h.found && sv_find(h.text, SV_LIT("set -o pipefail"), 0) != SV_NPOS);
    h = bash_lsp_hover(document("for x in a; do :; done"), 0, 1);
    CHECK(h.found && sv_find(h.text, SV_LIT("for name"), 0) != SV_NPOS);
    h = bash_lsp_hover(document("echo $HOME"), 0, 7);
    CHECK(h.found && sv_find(h.text, SV_LIT("home directory"), 0) != SV_NPOS);
}

static void TestSignatureHelp(void) {
    BashIndex *lines =
        document("greet() {\n  local name=$1 greeting=\"${2:-hello}\"\n  echo \"$@\"\n}\ngreet bob \nread -r ");
    BashLspSignature s = bash_lsp_signature_help(lines, 4, 10);
    CHECK(s.found && sv_eq_cstr(s.label, "greet name [greeting] [args...]"));
    CHECK(s.active_param == 1);
    s = bash_lsp_signature_help(lines, 5, 8);
    CHECK(s.found && sv_find(s.label, SV_LIT("read [-Eers]"), 0) == 0);
    CHECK(s.active_param >= 0 && sv_eq_cstr(s.params.items[s.active_param], "[name ...]"));
    CHECK(!bash_lsp_signature_help(document("nosuchcommand x"), 0, 15).found);
}

// --- Outline, folding, navigation, rename -------------------------------------

static void TestSymbols(void) {
    const BashSymbols syms =
        bash_lsp_symbols(document("readonly VERSION=1.2\ncount=0\nouter() {\n  inner() { :; }\n  local x=1\n}\n"));
    CHECK(syms.len == 4);
    CHECK(sv_eq_cstr(syms.items[0].name, "VERSION") && syms.items[0].kind == BASH_SYMBOL_CONSTANT);
    CHECK(sv_eq_cstr(syms.items[1].name, "count") && syms.items[1].kind == BASH_SYMBOL_VARIABLE);
    CHECK(sv_eq_cstr(syms.items[2].name, "outer") && syms.items[2].kind == BASH_SYMBOL_FUNCTION &&
          syms.items[2].parent == -1);
    CHECK(sv_eq_cstr(syms.items[3].name, "inner") && syms.items[3].parent == 2);
}

static void TestFolds(void) {
    const BashFolds folds =
        bash_lsp_folds(document("# a\n# b\nf() {\n  if x; then\n    y\n  fi\n}\ncat <<EOF\nbody\nEOF\n"));
    bool comment = false, fn = false, block = false, heredoc = false;
    for (size_t i = 0; i < folds.len; i++) {
        const BashLspFold f = folds.items[i];
        comment = comment || (f.start_line == 0 && f.end_line == 1 && sv_eq_cstr(f.kind, "comment"));
        fn = fn || (f.start_line == 2 && f.end_line == 6);
        block = block || (f.start_line == 3 && f.end_line == 5);
        heredoc = heredoc || (f.start_line == 7 && f.end_line == 9); // through the delimiter line
    }
    CHECK(comment && fn && block && heredoc);
}

static void TestNavigation(void) {
    const char *src = "x=1\nf() {\n  local x=2\n  echo \"$x\"\n}\necho $x\ng() { f; }\n";
    BashIndex *lines = document(src);
    // The local x in f, and the global x, are different variables.
    BashLspLocation d = bash_lsp_definition(lines, 3, 9);
    CHECK(d.found && d.range.line == 2);
    d = bash_lsp_definition(lines, 5, 6);
    CHECK(d.found && d.range.line == 0);
    BashReferences refs = bash_lsp_references(lines, 5, 6);
    CHECK(refs.len == 2 && refs.items[0].range.line == 0 && refs.items[0].is_definition &&
          refs.items[1].range.line == 5);
    refs = bash_lsp_references(lines, 2, 8);
    CHECK(refs.len == 2 && refs.items[1].range.line == 3);
    // Functions: definition and calls.
    d = bash_lsp_definition(lines, 6, 6);
    CHECK(d.found && d.range.line == 1);
    refs = bash_lsp_references(lines, 1, 0);
    CHECK(refs.len == 2);

    // Rename: the local only touches f's x.
    Str err = {0};
    BashEdits edits = bash_lsp_rename(lines, 2, 8, SV_LIT("y"), &err);
    CHECK((!err.len) && edits.len == 2);
    edits = bash_lsp_rename(lines, 1, 0, SV_LIT("do_f"), &err);
    CHECK((!err.len) && edits.len == 2);
    edits = bash_lsp_rename(lines, 0, 0, SV_LIT("2bad"), &err);
    CHECK((!edits.len) && err.len);
    str_free(&err);
    // Not the file's own: refused.
    CHECK(!bash_lsp_prepare_rename(document("echo $HOME"), 0, 7).found);
    CHECK(!bash_lsp_prepare_rename(document("echo $never_set"), 0, 7).found);
    CHECK(bash_lsp_prepare_rename(lines, 0, 0).found);
    // Read by `read`, `for`, arithmetic, ${x:=}: all the same variable.
    refs = bash_lsp_references(document("read -r n\nfor i in 1; do :; done\n((n += i))\necho ${n:=0}"), 0, 8);
    CHECK(refs.len == 3);
}

// --- Formatting -------------------------------------------------------------------

static void TestFormat(void) {
    // mep's Bash formatter (bash_format_test.c has the layout in detail):
    // the client's unit for a file with no indentation of its own...
    CHECK(sv_eq_cstr(formatted("if a\nthen\nb\nfi", "    "), "if a; then\n    b\nfi"));
    CHECK(sv_eq_cstr(formatted("if a; then\nb\nfi", ""), "if a; then\n\tb\nfi"));
    // ...and the file's own when it has some.
    CHECK(sv_eq_cstr(formatted("f() {\n  a\n      b\n}", "    "), "f() {\n  a\n  b\n}"));
    CHECK(sv_eq_cstr(formatted("f() {\n\ta\n        b\n}", "    "), "f() {\n\ta\n\tb\n}"));
    CHECK(sv_eq_cstr(formatted("x=1;y=2\nfor i in 1; do\nfor j in 2; do\necho\ndone\ndone", "    "),
                     "x=1\ny=2\nfor i in 1; do\n    for j in 2; do\n        echo\n    done\ndone"));
    CHECK(sv_eq_cstr(formatted("cmd --a \\\n--b |\nsort", "    "), "cmd --a \\\n    --b |\n    sort"));
    // Here-document bodies and multi-line strings are not touched.
    CHECK(sv_eq_cstr(formatted("f() {\ncat <<EOF\n  keep\nEOF\necho \"a\n  b\"\n}", "    "),
                     "f() {\n    cat <<EOF\n  keep\nEOF\n    echo \"a\n  b\"\n}"));
    // One edit, covering only the lines that changed.
    const BashEdits e = bash_lsp_format(document("a\nif x\nthen\n:\nfi\nb"), SV_LIT("  "));
    CHECK(e.len == 1);
    CHECK(e.items[0].range.line == 1 && e.items[0].range.end_line == 4);
    CHECK(sv_eq_cstr(e.items[0].new_text, "if x; then\n  :\n"));
    // A syntax error: nothing is changed.
    CHECK((!bash_lsp_format(document("if a; then\nb"), SV_LIT("")).len));
    // Already formatted: no edits.
    CHECK((!bash_lsp_format(document("f() {\n    echo\n}"), SV_LIT("")).len));
}

static void TestLintFormat(void) {
    BashLspDiagnostic d = {0};
    d.range.line = 2;
    d.range.col = 4;
    d.severity = BASH_WARNING;
    d.code = SV_LIT("x");
    d.message = SV_LIT("m");
    CHECK(sv_eq_cstr(diagnostic_text(&d), "a.sh:3:5: warning: m [x]"));
    CHECK(bash_lsp_diagnostic_fails(&d));
    d.severity = BASH_INFORMATION;
    CHECK(!bash_lsp_diagnostic_fails(&d));
}

int main(void) {
    TestParseShapes();
    reset();
    TestParseErrors();
    reset();
    TestDiagnostics();
    reset();
    TestNameChecks();
    reset();
    TestCompletion();
    reset();
    TestHover();
    reset();
    TestSignatureHelp();
    reset();
    TestSymbols();
    reset();
    TestFolds();
    reset();
    TestNavigation();
    reset();
    TestFormat();
    reset();
    TestLintFormat();
    reset();
    printf("bash lsp tests passed (%d checks)\n", g_checks);
    return 0;
}
