#include "apl_lsp_cli.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apl_lsp_hover.h"
#include "apl_lsp_index.h"
#include "apl_lsp_vocab.h"
#include "base/fs.h"

static void read_stdin(Str *text) {
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), stdin)) != 0) str_append_n(text, buffer, n);
}

static int lint(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (count ? count : 1); i++) {
        const char *path = count ? paths[i] : "-";
        const bool stdin_input = strcmp(path, "-") == 0;
        Str text = STR_INIT;
        if (stdin_input) {
            read_stdin(&text);
        } else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-apl-lsp: cannot read %s\n", path);
            str_free(&text);
            unreadable = true;
            continue;
        }
        const StrView file = sv_from_cstr(path);
        AplAnalysis *doc = apl_lsp_analyze_text(str_view(&text), stdin_input ? (StrView){0} : file);
        str_free(&text);
        for (size_t j = 0; j < doc->diagnostics.len; j++) {
            const AplAnalysisDiagnostic *d = &doc->diagnostics.items[j];
            Str message = apl_lsp_format_diagnostic(file, d->range.line, d->range.col, d->severity,
                                                   str_view(&d->message), sv_from_cstr(d->code));
            printf("%s\n", str_cstr(&message));
            str_free(&message);
            if (apl_lsp_diagnostic_fails(d->severity)) failed = true;
        }
        apl_lsp_analysis_free(doc);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

static int documentation(int count, char **args) {
    const char *root = ".";
    if (count >= 2 && !strcmp(args[0], "--root")) {
        root = args[1];
        count -= 2;
        args += 2;
    }
    if (!count) {
        fprintf(stderr, "usage: mep-apl-lsp --doc [--root DIR] NAME [FILE...]\n");
        return 2;
    }
    AplWorkspaceIndexC *index = apl_lsp_analysis_index_create();
    apl_workspace_index_set_root(index, sv_from_cstr(root));
    for (int i = 1; i < count; i++) {
        Str text = STR_INIT;
        if (fs_read_file(args[i], &text)) {
            const StrView path = sv_from_cstr(args[i]);
            apl_workspace_index_set_open(index, path, apl_lsp_analyze_text(str_view(&text), path));
        }
        str_free(&text);
    }
    AplIndexedViews views = apl_lsp_index_views(index, (StrView){0});
    Str markdown = apl_lsp_doc_for(sv_from_cstr(args[0]), NULL, views.items, views.len);
    array_free(&views);
    apl_workspace_index_free(index);
    const bool found = markdown.len != 0;
    if (found) printf("%s\n", str_cstr(&markdown));
    else fprintf(stderr, "mep-apl-lsp: no documentation for %s\n", args[0]);
    str_free(&markdown);
    return found ? 0 : 1;
}

static int outline(int count, char **args) {
    if (count != 1) {
        fprintf(stderr, "usage: mep-apl-lsp --outline FILE\n");
        return 2;
    }
    Str text = STR_INIT;
    if (!strcmp(args[0], "-")) read_stdin(&text);
    else if (!fs_read_file(args[0], &text)) {
        str_free(&text);
        return 2;
    }
    AplAnalysis *doc = apl_lsp_analyze_text(str_view(&text), sv_from_cstr(args[0]));
    str_free(&text);
    static const char *const kinds[] = {
        [APL_DEF_TRADFN] = "tradfn", [APL_DEF_TRADOP] = "operator", [APL_DEF_DFN] = "dfn", [APL_DEF_DOP] = "dop",
        [APL_DEF_NAMESPACE] = "namespace", [APL_DEF_CLASS] = "class", [APL_DEF_VARIABLE] = "variable",
    };
    for (size_t i = 0; i < doc->definitions.len; i++) {
        const AplAnalysisDefinition *d = &doc->definitions.items[i];
        if (d->kind == APL_DEF_LABEL) continue;
        int depth = 0;
        for (int p = d->parent; p >= 0; p = doc->definitions.items[p].parent) depth++;
        printf("%lld\t%d\t%s\t%s\t%s\n", (long long)d->selection.line + 1, depth, kinds[d->kind],
               str_cstr(&d->qualified), str_cstr(&d->header));
    }
    apl_lsp_analysis_free(doc);
    return 0;
}

static int glyph_list(void) {
    for (size_t i = 0; i < apl_glyph_count; i++) {
        const AplGlyph *g = &apl_glyphs[i];
        printf("%s\t%s\t%s\t%s\t%s%s%s\n", g->glyph, g->kind, g->key, g->names, g->monadic,
               g->monadic[0] && g->dyadic[0] ? " / " : "", g->dyadic);
    }
    return 0;
}

static int zero_based(const char *text) {
    const long value = strtol(text, NULL, 10);
    return value > 0 && value <= INT_MAX ? (int)value - 1 : -1;
}

static int hover_cli(int count, char **args) {
    if (count != 3) {
        fprintf(stderr, "usage: mep-apl-lsp --hover FILE LINE COL\n");
        return 2;
    }
    Str text = STR_INIT;
    if (!fs_read_file(args[0], &text)) {
        str_free(&text);
        return 2;
    }
    const StrView path = sv_from_cstr(args[0]);
    const size_t slash = sv_rfind_char(path, '/');
    const StrView root = slash == SV_NPOS ? SV_LIT(".") : sv_sub(path, 0, slash);
    AplWorkspaceIndexC *index = apl_lsp_analysis_index_create();
    apl_workspace_index_set_root(index, root);
    AplIndexedViews views = apl_lsp_index_views(index, path);
    AplAnalysis *doc = apl_lsp_analyze_text(str_view(&text), path);
    str_free(&text);
    AplAnalysisHover hover = apl_lsp_hover(doc, views.items, views.len, zero_based(args[1]), zero_based(args[2]));
    if (hover.found) printf("%s\n", str_cstr(&hover.text));
    str_free(&hover.text);
    apl_lsp_analysis_free(doc);
    array_free(&views);
    apl_workspace_index_free(index);
    return hover.found ? 0 : 1;
}

int apl_lsp_run_cli(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "--stdio")) return -1;
    const char *mode = argv[1];
    if (!strcmp(mode, "--lint")) return lint(argc - 2, argv + 2);
    if (!strcmp(mode, "--doc")) return documentation(argc - 2, argv + 2);
    if (!strcmp(mode, "--outline")) return outline(argc - 2, argv + 2);
    if (!strcmp(mode, "--glyphs")) return glyph_list();
    if (!strcmp(mode, "--hover")) return hover_cli(argc - 2, argv + 2);
    if (!strcmp(mode, "--help") || !strcmp(mode, "-h")) {
        printf("usage: mep-apl-lsp                        run the language server on stdio\n"
               "       mep-apl-lsp --lint FILE...         print diagnostics (FILE '-' reads stdin)\n"
               "       mep-apl-lsp --doc [--root DIR] NAME [FILE...]\n"
               "                                          documentation of a glyph, ⎕name or function\n"
               "       mep-apl-lsp --outline FILE         the definitions, one per line\n"
               "       mep-apl-lsp --glyphs               the glyph vocabulary, one per line\n"
               "       mep-apl-lsp --hover FILE LINE COL  the hover at a 1-based position\n");
        return 0;
    }
    fprintf(stderr, "mep-apl-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
