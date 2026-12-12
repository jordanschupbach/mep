#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // popen/pclose under -std=c17; must precede every system header
#endif

#include "tex/tex_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
// The CRT spells the POSIX pipe functions with an underscore.
#define popen _popen
#define pclose _pclose
#endif

#include "base/fs.h"

// --- Helpers -------------------------------------------------------------------------

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }

// `s` with every `from` replaced by `to`, the search going on after each replacement.
static Str replace_all(StrView s, const char *from, StrView to) {
    const StrView f = sv_from_cstr(from);
    Str out = STR_INIT;
    size_t i = 0;
    for (;;) {
        const size_t at = sv_find(s, f, i);
        if (at == SV_NPOS) break;
        str_append(&out, sv_sub(s, i, at - i));
        str_append(&out, to);
        i = at + f.len;
    }
    str_append(&out, sv_tail(s, i));
    return out;
}

static void shell_quote(Str *out, StrView s) {
    str_push(out, '\'');
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '\'') str_append_cstr(out, "'\\''");
        else str_push(out, s.ptr[i]);
    }
    str_push(out, '\'');
}

static bool starts_with(StrView s, const char *p) { return sv_starts_with(s, sv_from_cstr(p)); }

static bool is_sep(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

// std::filesystem's stem: the file name without its last extension ("." and ".." as they are).
static StrView path_stem(StrView p) {
    size_t b = p.len;
    while (b > 0 && !is_sep(p.ptr[b - 1])) b--;
    const StrView name = sv_tail(p, b);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return name;
    return sv_sub(name, 0, dot);
}

// std::filesystem's `a / b` for a relative `b`: one separator between, none after an empty `a`.
static Str path_slash(StrView a, StrView b) {
    Str out = str_from(a);
    if (a.len > 0 && !is_sep(a.ptr[a.len - 1])) str_push(&out, '/');
    str_append(&out, b);
    return out;
}

// --- The table ----------------------------------------------------------------------------

static const char *const kSystemNames[] = {"tectonic", "pdflatex", "xelatex", "lualatex", "latexmk"};

size_t tex_system_command_count(void) { return sizeof kSystemNames / sizeof kSystemNames[0]; }

const char *tex_system_command_name(size_t i) { return i < tex_system_command_count() ? kSystemNames[i] : NULL; }

void tex_engine_command_free(TexEngineCommand *c) {
    strlist_free(&c->argv);
    str_free(&c->exe);
    c->reruns = false;
    c->leaves_files = false;
}

static void push_cat(StrList *l, const char *a, StrView b) {
    Str s = str_from_cstr(a);
    str_append(&s, b);
    strlist_push(l, str_view(&s));
    str_free(&s);
}

TexEngineCommand tex_compile_command(StrView engine, StrView system_command, StrView builtin_tool, StrView tex,
                                     StrView outdir, bool keep_logs) {
    TexEngineCommand c;
    memset(&c, 0, sizeof c);
    if (sv_eq_cstr(engine, "builtin")) {
        strlist_push(&c.argv, builtin_tool);
        strlist_push_cstr(&c.argv, "compile");
        strlist_push(&c.argv, tex);
        strlist_push_cstr(&c.argv, "--outdir");
        strlist_push(&c.argv, outdir);
        c.exe = str_from(builtin_tool);
        c.reruns = true;
        c.leaves_files = true;
        return c;
    }
    const StrView cmd = system_command.len == 0 ? SV_LIT("tectonic") : system_command;
    if (sv_eq_cstr(cmd, "tectonic")) {
        const char *a[] = {"tectonic", "-X", "compile"};
        for (size_t i = 0; i < 3; i++) strlist_push_cstr(&c.argv, a[i]);
        strlist_push(&c.argv, tex);
        strlist_push_cstr(&c.argv, "--outfmt");
        strlist_push_cstr(&c.argv, "pdf");
        strlist_push_cstr(&c.argv, "--outdir");
        strlist_push(&c.argv, outdir);
        if (keep_logs) strlist_push_cstr(&c.argv, "--keep-logs");
        c.reruns = true;
    } else if (sv_eq_cstr(cmd, "latexmk")) {
        const char *a[] = {"latexmk", "-pdf", "-interaction=nonstopmode", "-halt-on-error", "-file-line-error"};
        for (size_t i = 0; i < 5; i++) strlist_push_cstr(&c.argv, a[i]);
        push_cat(&c.argv, "-outdir=", outdir);
        strlist_push(&c.argv, tex);
        c.reruns = true;
        c.leaves_files = true;
    } else if (sv_eq_cstr(cmd, "pdflatex") || sv_eq_cstr(cmd, "xelatex") || sv_eq_cstr(cmd, "lualatex")) {
        strlist_push(&c.argv, cmd);
        strlist_push_cstr(&c.argv, "-interaction=nonstopmode");
        strlist_push_cstr(&c.argv, "-halt-on-error");
        strlist_push_cstr(&c.argv, "-file-line-error");
        push_cat(&c.argv, "-output-directory=", outdir);
        strlist_push(&c.argv, tex);
        c.leaves_files = true;
    } else {
        // An argv typed as one string. Unknown to the table, so assumed to
        // rerun itself (a wrapper like latexmk is the usual reason to type
        // one) and to leave its files.
        bool has_file = false;
        size_t i = 0;
        while (i < cmd.len) {
            while (i < cmd.len && is_space(cmd.ptr[i])) i++;
            if (i >= cmd.len) break;
            const size_t b = i;
            while (i < cmd.len && !is_space(cmd.ptr[i])) i++;
            const StrView w = sv_sub(cmd, b, i - b);
            if (sv_find(w, SV_LIT("%f"), 0) != SV_NPOS) has_file = true;
            Str r1 = replace_all(w, "%f", tex);
            Str r2 = replace_all(str_view(&r1), "%o", outdir);
            strlist_push(&c.argv, str_view(&r2));
            str_free(&r1);
            str_free(&r2);
        }
        if (c.argv.len == 0) {
            tex_engine_command_free(&c);
            return tex_compile_command(engine, SV_LIT("tectonic"), builtin_tool, tex, outdir, keep_logs);
        }
        if (!has_file) strlist_push(&c.argv, tex);
        c.reruns = true;
        c.leaves_files = true;
    }
    c.exe = str_from(str_view(&c.argv.items[0]));
    return c;
}

bool tex_log_wants_rerun(StrView log_text) {
    return sv_find(log_text, SV_LIT("Rerun to get"), 0) != SV_NPOS ||
           sv_find(log_text, SV_LIT("Label(s) may have changed"), 0) != SV_NPOS;
}

Str tex_error_line(const StrView *lines, size_t n) {
    for (size_t k = 0; k < n; k++) {
        const StrView l = lines[k];
        if (!starts_with(l, "error: ")) continue;
        StrView m = sv_tail(l, 7);
        if (starts_with(m, "something bad happened") || starts_with(m, "the XeTeX engine")) continue;
        while (m.len > 0 && (m.ptr[0] == '!' || m.ptr[0] == ' ')) m = sv_tail(m, 1);
        return str_from(m);
    }
    for (size_t k = 0; k < n; k++)
        if (starts_with(lines[k], "! ")) return str_from(sv_tail(lines[k], 2));
    for (size_t k = 0; k < n; k++) {
        // `file:12: message`, as -file-line-error writes it.
        const StrView l = lines[k];
        const size_t c1 = sv_find_char(l, ':', 0);
        if (c1 == SV_NPOS || c1 == 0) continue;
        size_t d = c1 + 1;
        while (d < l.len && l.ptr[d] >= '0' && l.ptr[d] <= '9') d++;
        if (d > c1 + 1 && d + 2 <= l.len && l.ptr[d] == ':' && l.ptr[d + 1] == ' ') return str_from(sv_tail(l, d + 2));
    }
    for (size_t k = n; k-- > 0;) {
        const StrView l = lines[k];
        bool blank = true;
        for (size_t i = 0; i < l.len; i++) {
            if (l.ptr[i] != ' ' && l.ptr[i] != '\t') blank = false;
        }
        if (blank) continue;
        if (starts_with(l, "warning:") || starts_with(l, "note:")) continue;
        return str_from(l);
    }
    Str empty = STR_INIT;
    return empty;
}

bool tex_compile_with(StrView engine, StrView system_command, StrView builtin_tool, StrView tex, StrView outdir,
                      StrView cwd, Str *err) {
    TexEngineCommand c = tex_compile_command(engine, system_command, builtin_tool, tex, outdir, false);
    Str base = path_slash(outdir, path_stem(tex));
    Str pdf = str_from(str_view(&base));
    str_append_cstr(&pdf, ".pdf");
    Str log = str_from(str_view(&base));
    str_append_cstr(&log, ".log");
    fs_remove(str_cstr(&pdf));
    Str line = str_from_cstr("cd ");
    shell_quote(&line, cwd);
    str_append_cstr(&line, " &&");
    for (size_t i = 0; i < c.argv.len; i++) {
        str_push(&line, ' ');
        shell_quote(&line, str_view(&c.argv.items[i]));
    }
    str_append_cstr(&line, " 2>&1");
    const int passes = c.reruns ? 1 : 3;
    StrList out = STRLIST_INIT;
    int rc = -1;
    bool started = true;
    for (int pass = 1; pass <= passes; pass++) {
        strlist_free(&out);
        FILE *p = popen(str_cstr(&line), "r");
        if (!p) {
            if (err) {
                str_set(err, SV_LIT("could not start "));
                str_append(err, str_view(&c.exe));
            }
            started = false;
            break;
        }
        char buf[4096];
        Str cur = STR_INIT;
        while (fgets(buf, sizeof buf, p)) {
            str_append_cstr(&cur, buf);
            if (cur.len > 0 && cur.ptr[cur.len - 1] == '\n') {
                str_truncate(&cur, cur.len - 1);
                strlist_push(&out, str_view(&cur));
                str_clear(&cur);
            }
        }
        if (cur.len > 0) strlist_push(&out, str_view(&cur));
        str_free(&cur);
        rc = pclose(p);
        if (rc != 0 || pass == passes) break;
        Str text = STR_INIT;
        fs_read_file(str_cstr(&log), &text);
        const bool again = tex_log_wants_rerun(str_view(&text));
        str_free(&text);
        if (!again) break;
    }
    bool ok = false;
    if (started) {
        if (c.leaves_files) {
            const char *exts[] = {".aux", ".log", ".out", ".toc", ".nav", ".snm", ".fls", ".fdb_latexmk", ".xdv"};
            for (size_t k = 0; k < sizeof exts / sizeof exts[0]; k++) {
                Str f = str_from(str_view(&base));
                str_append_cstr(&f, exts[k]);
                fs_remove(str_cstr(&f));
                str_free(&f);
            }
        }
        ok = rc == 0 && fs_exists(str_cstr(&pdf));
        if (!ok && err) {
            StrView *views = (StrView *)calloc(out.len > 0 ? out.len : 1, sizeof *views);
            for (size_t k = 0; k < out.len; k++) views[k] = str_view(&out.items[k]);
            Str e = tex_error_line(views, out.len);
            free(views);
            str_free(err);
            *err = e;
            if (err->len == 0) {
                str_set(err, str_view(&c.exe));
                str_append_cstr(err, " failed (is it on PATH?)");
            }
        }
    }
    strlist_free(&out);
    str_free(&line);
    str_free(&base);
    str_free(&pdf);
    str_free(&log);
    tex_engine_command_free(&c);
    return ok;
}
