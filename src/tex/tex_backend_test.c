// Windowless test for tex/tex_backend.c -- the TeX switch's command
// table, shared by the editor (mep.tex_command) and mep-mepml. Nothing here
// runs a TeX: it pins how each engine is spelled, which output line is
// reported as the error, and when a log asks for another pass.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "tex/tex_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static TexEngineCommand command(const char *engine, const char *system_command, const char *builtin_tool,
                                const char *tex, const char *outdir, bool keep_logs) {
    return tex_compile_command(sv_from_cstr(engine), sv_from_cstr(system_command), sv_from_cstr(builtin_tool),
                               sv_from_cstr(tex), sv_from_cstr(outdir), keep_logs);
}

// Whether `argv` is exactly the `n` strings `want`.
static bool argv_is(const StrList *argv, const char *const *want, size_t n) {
    if (argv->len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (!sv_eq_cstr(str_view(&argv->items[i]), want[i])) return false;
    return true;
}

static bool last_arg_is(const TexEngineCommand *c, const char *want) {
    return c->argv.len != 0 && sv_eq_cstr(str_view(&c->argv.items[c->argv.len - 1]), want);
}

static bool exe_is(const TexEngineCommand *c, const char *want) { return sv_eq_cstr(str_view(&c->exe), want); }

// The exe a one-off command would run (the command is freed).
static bool command_exe_is(const char *engine, const char *system_command, const char *builtin_tool, const char *tex,
                           const char *outdir, const char *want) {
    TexEngineCommand c = command(engine, system_command, builtin_tool, tex, outdir, false);
    const bool ok = exe_is(&c, want);
    tex_engine_command_free(&c);
    return ok;
}

static bool error_line_is(const char *const *lines, size_t n, const char *want) {
    StrView views[8];
    for (size_t i = 0; i < n; i++) views[i] = sv_from_cstr(lines[i]);
    Str s = tex_error_line(views, n);
    const bool ok = sv_eq_cstr(str_view(&s), want);
    str_free(&s);
    return ok;
}

static bool wants_rerun(const char *log) { return tex_log_wants_rerun(sv_from_cstr(log)); }

int main(void) {
    // --- The command table --------------------------------------------
    {
        TexEngineCommand t = command("system", "tectonic", "/bin/mep-tex", "/d/a.tex", "/o", false);
        static const char *const want[] = {"tectonic", "-X", "compile", "/d/a.tex", "--outfmt", "pdf", "--outdir", "/o"};
        CHECK(argv_is(&t.argv, want, COUNT(want)));
        CHECK(exe_is(&t, "tectonic"));
        CHECK(t.reruns);
        CHECK(!t.leaves_files);
        // A preview reads its box height from the log, which tectonic only
        // keeps when asked.
        TexEngineCommand k = command("system", "tectonic", "", "/d/a.tex", "/o", true);
        CHECK(last_arg_is(&k, "--keep-logs"));
        // Unset means tectonic, as the setting's default does.
        CHECK(command_exe_is("system", "", "", "/d/a.tex", "/o", "tectonic"));
        tex_engine_command_free(&t);
        tex_engine_command_free(&k);
    }
    {
        TexEngineCommand p = command("system", "pdflatex", "", "/d/a.tex", "/o", false);
        static const char *const want[] = {"pdflatex", "-interaction=nonstopmode", "-halt-on-error", "-file-line-error",
                                           "-output-directory=/o", "/d/a.tex"};
        CHECK(argv_is(&p.argv, want, COUNT(want)));
        // A bare engine needs passes from the caller, and leaves its files.
        CHECK(!p.reruns);
        CHECK(p.leaves_files);
        CHECK(command_exe_is("system", "lualatex", "", "a.tex", "o", "lualatex"));
        TexEngineCommand m = command("system", "latexmk", "", "a.tex", "o", false);
        CHECK(m.reruns);
        CHECK(last_arg_is(&m, "a.tex"));
        tex_engine_command_free(&p);
        tex_engine_command_free(&m);
    }
    {
        // A typed command line: %f and %o substituted, the file appended
        // when it has no %f.
        TexEngineCommand c = command("system", "latexmk -xelatex -outdir=%o %f", "", "/d/a.tex", "/o", false);
        static const char *const want_c[] = {"latexmk", "-xelatex", "-outdir=/o", "/d/a.tex"};
        CHECK(argv_is(&c.argv, want_c, COUNT(want_c)));
        CHECK(exe_is(&c, "latexmk"));
        TexEngineCommand d = command("system", "xelatex -shell-escape", "", "/d/a.tex", "/o", false);
        static const char *const want_d[] = {"xelatex", "-shell-escape", "/d/a.tex"};
        CHECK(argv_is(&d.argv, want_d, COUNT(want_d)));
        // Only spaces: falls back to the default rather than running nothing.
        CHECK(command_exe_is("system", "   ", "", "a.tex", "o", "tectonic"));
        tex_engine_command_free(&c);
        tex_engine_command_free(&d);
    }
    {
        TexEngineCommand b = command("builtin", "pdflatex", "/bin/mep-tex", "/d/a.tex", "/o", false);
        static const char *const want[] = {"/bin/mep-tex", "compile", "/d/a.tex", "--outdir", "/o"};
        CHECK(argv_is(&b.argv, want, COUNT(want)));
        CHECK(exe_is(&b, "/bin/mep-tex"));
        tex_engine_command_free(&b);
    }
    {
        CHECK(tex_system_command_count() == 5);
        CHECK(strcmp(tex_system_command_name(0), "tectonic") == 0);
    }

    // --- The error line -------------------------------------------------
    {
        // tectonic: the first real `error:`, never its generic wrappers or
        // the warning it prints first on every run.
        static const char *const l1[] = {"warning: accessing absolute path `/dev/null`",
                                         "error: the XeTeX engine had an error",
                                         "error: a.tex:3: Undefined control sequence"};
        CHECK(error_line_is(l1, COUNT(l1), "a.tex:3: Undefined control sequence"));
        static const char *const l2[] = {"error: ! Missing $ inserted."};
        CHECK(error_line_is(l2, COUNT(l2), "Missing $ inserted."));
        // pdflatex: TeX's own `! ...`, else the -file-line-error form; the
        // banner on its first line is never the answer.
        static const char *const l3[] = {"This is pdfTeX, Version 3.141592653", "! Undefined control sequence.",
                                         "l.3 \\foo"};
        CHECK(error_line_is(l3, COUNT(l3), "Undefined control sequence."));
        static const char *const l4[] = {"This is pdfTeX", "./a.tex:12: LaTeX Error: File `x.sty' not found."};
        CHECK(error_line_is(l4, COUNT(l4), "LaTeX Error: File `x.sty' not found."));
        // Nothing recognisable: the last non-blank line.
        static const char *const l5[] = {"mep-tex: error: cannot typeset", ""};
        CHECK(error_line_is(l5, COUNT(l5), "mep-tex: error: cannot typeset"));
        CHECK(error_line_is(NULL, 0, ""));
    }

    // --- Reruns -----------------------------------------------------------
    {
        CHECK(wants_rerun("LaTeX Warning: Label(s) may have changed. Rerun to get cross-references right."));
        CHECK(wants_rerun("Package rerunfilecheck Warning: File `a.out' has changed. Rerun to get outlines right"));
        CHECK(!wants_rerun("Output written on a.pdf (1 page)."));
    }

    printf("tex_backend tests passed\n");
    return 0;
}
