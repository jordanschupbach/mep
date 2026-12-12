// mep-tex -- mep's in-house TeX toolchain as a helper binary beside `mep`
// (found through mep.bundled_tool, like mep-org-lsp). It is what the
// `builtin` backends of the TeX switch run (plans/TEX_ENGINE_PLAN.md):
//
//   mep-tex pdf-to-png IN.pdf OUT.png [--dpi N] [--page N]
//       one page rasterized by mep's own PDF renderer -- the in-house
//       `pdftoppm -png -r N -singlefile` (tex_rasterizer = builtin).
//
//   mep-tex compile FILE.tex [--outdir DIR] [--format F] [--tree DIR]...
//       FILE.tex typeset to DIR/FILE.pdf by mep's own engine
//       (tex_engine = builtin): the format (pdflatex or pdftex, from the
//       document) built once and cached, then as many passes as the
//       cross-references need (tex/tex_compile.h).
//
//   mep-tex tex [--ini] [--fmt NAME] ... LINE...
//       the engine run directly on a first line of input.
//
// A separate process rather than a call inside the editor for the same
// reasons the system tools are: the job system already runs a compile or
// a rasterization off the UI thread and reports its exit, and a crash in
// a long TeX run takes down a helper, not the editor.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pdf_raster.h"
#include "tex/tex_compile.h"
#include "tex/tex_resolver.h"
#include "tex/tex_runtime.h"

static int usage(void) {
    fprintf(stderr,
            "usage: mep-tex pdf-to-png IN.pdf OUT.png [--dpi N] [--page N]\n"
            "       mep-tex compile FILE.tex [--outdir DIR] [--format pdflatex|pdftex|auto]\n"
            "                       [--packages bundle|bundle+system|system] [--dir DIR]... [--tree DIR]...\n"
            "                       [--cache-dir DIR] [--passes N] [--rebuild-format] [-v]\n"
            "       mep-tex tex [--ini] [--fmt NAME] [--fmt-dir DIR] [--tree DIR]... [--dir DIR]...\n"
            "                   [--output-dir DIR] [--std-printable] [--date EPOCH] LINE...\n"
            "  pdf-to-png   rasterize one page (1-based, default 1) at N dpi (default 150)\n"
            "  compile      typeset FILE.tex to DIR/FILE.pdf (TeX files: --tree, else mep's bundle and/or\n"
            "               the system's as --packages says; formats are cached in $XDG_CACHE_HOME/mep/tex)\n"
            "  tex          run the engine on LINE (TeX's first line of input)\n");
    return 2;
}

static bool eq(const char *a, const char *b) { return strcmp(a, b) == 0; }

static int pdf_to_png(int argc, char **args) {
    const char *pos[2] = {NULL, NULL};
    int npos = 0;
    double dpi = 150;
    int page = 1;
    for (int i = 0; i < argc; i++) {
        if (eq(args[i], "--dpi") && i + 1 < argc) {
            dpi = atof(args[++i]);
        } else if (eq(args[i], "--page") && i + 1 < argc) {
            page = atoi(args[++i]);
        } else {
            if (npos < 2) pos[npos] = args[i];
            npos++;
        }
    }
    if (npos != 2 || dpi <= 0 || page < 1) return usage();
    Str err = STR_INIT;
    if (!pdf_rasterize_to_png(pos[0], pos[1], dpi, page - 1, &err)) {
        fprintf(stderr, "mep-tex: error: %s\n", str_cstr(&err));
        str_free(&err);
        return 1;
    }
    str_free(&err);
    return 0;
}

static int compile(int argc, char **args) {
    TexCompileOptions o;
    tex_compile_options_init(&o);
    for (int i = 0; i < argc; i++) {
        const char *a = args[i];
        const bool has = i + 1 < argc;
        if ((eq(a, "--outdir") || eq(a, "--output-dir")) && has) {
            str_set(&o.outdir, sv_from_cstr(args[++i]));
        } else if (eq(a, "--format") && has) {
            ++i;
            str_set(&o.format, eq(args[i], "auto") ? SV_LIT("") : sv_from_cstr(args[i]));
        } else if (eq(a, "--tree") && has) {
            strlist_push_cstr(&o.trees, args[++i]);
        } else if (eq(a, "--packages") && has) {
            str_set(&o.packages, sv_from_cstr(args[++i]));
        } else if (eq(a, "--dir") && has) {
            strlist_push_cstr(&o.dirs, args[++i]);
        } else if (eq(a, "--cache-dir") && has) {
            str_set(&o.cache_dir, sv_from_cstr(args[++i]));
        } else if (eq(a, "--passes") && has) {
            o.max_passes = atoi(args[++i]);
        } else if (eq(a, "--rebuild-format")) {
            o.rebuild_format = true;
        } else if (eq(a, "-v") || eq(a, "--verbose")) {
            o.verbose = true;
        } else if (o.tex.len == 0 && (a[0] == '\0' || a[0] != '-')) {
            str_set(&o.tex, sv_from_cstr(a));
        } else {
            tex_compile_options_free(&o);
            return usage();
        }
    }
    if (o.tex.len == 0) {
        tex_compile_options_free(&o);
        return usage();
    }
    Str err = STR_INIT;
    const int rc = tex_compile_document(&o, &err);
    if (err.len > 0) fprintf(stderr, "mep-tex: error: %s\n", str_cstr(&err));
    str_free(&err);
    tex_compile_options_free(&o);
    return rc;
}

// `mep-tex tex ...`: the engine run directly, its first line of input
// given on the command line as TeX's own `**` prompt would take it.
static int tex(int argc, char **args) {
    TexResolver resolver;
    tex_resolver_init(&resolver);
    tex_resolver_add_dir(&resolver, SV_LIT("."));
    TexEngine *engine = tex_engine_new();
    TexEngineOptions *o = tex_engine_options(engine);
    const char *fmt = "";
    StrList words = STRLIST_INIT;
    for (int i = 0; i < argc; i++) {
        const char *a = args[i];
        const bool has = i + 1 < argc;
        if (eq(a, "--ini")) o->ini = true;
        else if (eq(a, "--fmt") && has) fmt = args[++i];
        else if (eq(a, "--fmt-dir") && has) strlist_push_cstr(&o->format_dirs, args[++i]);
        else if (eq(a, "--tree") && has) tex_resolver_add_tree(&resolver, sv_from_cstr(args[++i]));
        else if (eq(a, "--dir") && has) tex_resolver_add_dir(&resolver, sv_from_cstr(args[++i]));
        else if (eq(a, "--output-dir") && has) str_set(&o->output_dir, sv_from_cstr(args[++i]));
        else if (eq(a, "--std-printable")) o->printable_8bit = false;
        else if (eq(a, "--date") && has) o->source_date_epoch = atoll(args[++i]);
        else strlist_push_cstr(&words, a);
    }
    if (o->format_dirs.len == 0) strlist_push_cstr(&o->format_dirs, ".");
    Str line = STR_INIT;
    if (*fmt) {
        str_push(&line, '&');
        str_append_cstr(&line, fmt);
    }
    for (size_t k = 0; k < words.len; k++) {
        if (line.len > 0) str_push(&line, ' ');
        str_append(&line, str_view(&words.items[k]));
    }
    str_set(&o->first_line, str_view(&line));
    str_free(&line);
    strlist_free(&words);
    tex_engine_set_resolver(engine, &resolver);
    const int rc = tex_run(engine);
    tex_engine_free(engine);
    tex_resolver_free(&resolver);
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) return usage();
    const char *cmd = argv[1];
    if (eq(cmd, "pdf-to-png")) return pdf_to_png(argc - 2, argv + 2);
    if (eq(cmd, "compile")) return compile(argc - 2, argv + 2);
    if (eq(cmd, "tex")) return tex(argc - 2, argv + 2);
    return usage();
}
