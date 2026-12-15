#include "octave_lsp_cli.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "octave_lsp_diagnostics.h"
#include "octave_lsp_docs.h"
#include "octave_lsp_document.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_queries.h"

#include <string.h>

typedef ARRAY(StrView) Views;

void octave_lsp_env_path(StrList *dirs) {
    StrView rest = sv_from_cstr(getenv("MEP_OCTAVE_PATH"));
#if defined(_WIN32)
    const char separator = ';';
#else
    const char separator = ':';
#endif
    StrView path;
    while (sv_split_next(&rest, separator, &path)) {
        if (path.len) strlist_push(dirs, path);
    }
}

static void split_import_lines(StrView text, Views *lines, bool strip_cr) {
    StrView line;
    while (text.len && sv_split_next(&text, '\n', &line)) {
        if (strip_cr && text.ptr && sv_ends_with(line, SV_LIT("\r"))) --line.len;
        array_push(lines, line);
    }
}

static void read_stdin(Str *text) {
    char bytes[4096];
    size_t count;
    while ((count = fread(bytes, 1, sizeof(bytes), stdin)) != 0) str_append_n(text, bytes, count);
}

static void import_file(const char *path, StrList *imports) {
    Str text = {0};
    if (fs_read_file(path, &text)) {
        Views lines = {0};
#if defined(_WIN32)
        split_import_lines(str_view(&text), &lines, true);
#else
        split_import_lines(str_view(&text), &lines, false);
#endif
        OctaveLspSyntax syntax;
        octave_lsp_syntax_build(lines.items, lines.len, sv_from_cstr(path), &syntax);
        const OctaveParseResult *tree = syntax.has_repair ? &syntax.repaired : &syntax.original;
        octave_lsp_imports(&tree->tokens, imports);
        octave_lsp_syntax_free(&syntax);
        array_free(&lines);
    }
    str_free(&text);
}

static StrView *list_views(const StrList *list) {
    StrView *views = xcalloc(list->len, sizeof(*views));
    for (size_t i = 0; i < list->len; ++i) views[i] = str_view(&list->items[i]);
    return views;
}

static void hover_name(StrView name, OctaveLspNativeHover *hover) {
    OctaveLspNativeDocument document;
    octave_lsp_document_build(&name, 1, SV_LIT(""), &document);
    OctaveLspOutlineInput input;
    octave_lsp_document_outline_input(&document, &input);
    octave_lsp_hover(&input, &name, 1, SV_LIT(""), 0, 0, hover);
    octave_lsp_document_free(&document);
}

static void lookup_doc(StrView name, const StrList *dirs, const StrList *files, OctaveLspNativeHover *hover,
                       StrList *candidates, OctaveLspNativeDoc *doc) {
    for (size_t i = 0; i < files->len; ++i) {
        octave_lsp_doc_find_file(name, str_view(&files->items[i]), doc);
        if (doc->found && doc->signature.len) return;
        octave_lsp_doc_free(doc);
        *doc = (OctaveLspNativeDoc){0};
    }
    StrView *dir_views = list_views(dirs);
    octave_lsp_doc_find_path(name, dir_views, dirs->len, doc);
    if (!doc->found) {
        hover_name(name, hover);
        octave_lsp_doc_free(doc);
        StrList imports = {0};
        for (size_t i = 0; i < files->len; ++i) import_file(str_cstr(&files->items[i]), &imports);
        StrView *import_views = list_views(&imports);
        octave_lsp_doc_resolve(name, dir_views, dirs->len, import_views, imports.len, candidates, doc);
        const bool via_import = doc->found && candidates->len != 1;
        const bool octave_has = sv_find(str_view(&hover->text), SV_LIT("Octave"), 0) != SV_NPOS;
        if (!via_import && octave_has) doc->found = false;
        free(import_views);
        strlist_free(&imports);
    }
    free(dir_views);
}

static void describe_doc(const OctaveLspNativeDoc *doc, StrView name, Str *out) {
    str_push(out, '\'');
    str_append(out, doc->qualified.len ? str_view(&doc->qualified) : name);
    str_append(out, SV_LIT("' is "));
    if (!strcmp(doc->kind, "class")) {
        str_append(out, SV_LIT("a classdef class"));
    } else if (!strcmp(doc->kind, "method") || !strcmp(doc->kind, "static method") || !strcmp(doc->kind, "property")) {
        str_append(out, SV_LIT("a "));
        str_append_cstr(out, doc->kind);
        str_append(out, SV_LIT(" of class "));
        const StrView qualified = str_view(&doc->qualified);
        const size_t dot = sv_rfind_char(qualified, '.');
        str_append(out, sv_sub(qualified, 0, dot));
    } else {
        str_append(out, doc->signature.len ? SV_LIT("a function") : SV_LIT("a script"));
    }
    str_append(out, SV_LIT(" from the file "));
    str_append(out, str_view(&doc->path));
    str_append(out, SV_LIT("\n\n"));
    if (doc->signature.len) {
        str_append(out, SV_LIT("    "));
        str_append(out, str_view(&doc->signature));
        str_append(out, SV_LIT("\n\n"));
    }
    str_append(out, doc->help.len ? str_view(&doc->help) : SV_LIT("(no help text)\n"));
}

static int print_doc(StrView name, const StrList *dirs, const StrList *files) {
    OctaveLspNativeHover hover = {0};
    OctaveLspNativeDoc doc = {0};
    StrList candidates = {0};
    lookup_doc(name, dirs, files, &hover, &candidates, &doc);
    int status = 1;
    if (doc.found) {
        Str output = {0};
        describe_doc(&doc, name, &output);
        fputs(str_cstr(&output), stdout);
        str_free(&output);
        status = 0;
    } else if (hover.found && sv_find(str_view(&hover.text), SV_LIT("Octave"), 0) != SV_NPOS) {
        const StrView fences[] = {SV_LIT("```octave\n"), SV_LIT("```\n")};
        for (size_t i = 0; i < sizeof(fences) / sizeof(*fences); ++i) {
            size_t at;
            while ((at = sv_find(str_view(&hover.text), fences[i], 0)) != SV_NPOS)
                str_erase(&hover.text, at, fences[i].len);
        }
        puts(str_cstr(&hover.text));
        status = 0;
    } else if (candidates.len > 1) {
        fprintf(stderr, "mep-octave-lsp: '%s' is ambiguous:", name.ptr);
        for (size_t i = 0; i < candidates.len; ++i) fprintf(stderr, " %s", str_cstr(&candidates.items[i]));
        fputc('\n', stderr);
    }
    strlist_free(&candidates);
    octave_lsp_doc_free(&doc);
    str_free(&hover.text);
    return status;
}

static int doc_cli(int count, char **args) {
    StrList dirs = {0}, files = {0};
    const char *name = "";
    for (int i = 0; i < count; ++i) {
        if ((!strcmp(args[i], "--path") || !strcmp(args[i], "-p")) && i + 1 < count) {
            strlist_push_cstr(&dirs, args[++i]);
        } else if (!strcmp(args[i], "--file") && i + 1 < count) {
            strlist_push_cstr(&files, args[++i]);
        } else if (!*name) {
            name = args[i];
        }
    }
    int status = 2;
    if (*name) {
        octave_lsp_env_path(&dirs);
        strlist_push(&dirs, SV_LIT("."));
        status = print_doc(sv_from_cstr(name), &dirs, &files);
    } else {
        fputs("mep-octave-lsp: --doc needs a NAME\n", stderr);
    }
    strlist_free(&files);
    strlist_free(&dirs);
    return status;
}

static bool lint_text(StrView path, StrView text) {
    OctaveLspNativeDocument doc;
    octave_lsp_document_build_text(text, path, &doc);
    OctaveLspDiagnosticsList diagnostics = {0};
    octave_lsp_document_diagnostics(&doc, &diagnostics);
    bool failed = false;
    Str line = {0};
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OctaveLspNativeDiagnostic *d = &diagnostics.items[i];
        octave_lsp_format_diagnostic(path, &d->range, d->severity, str_view(&d->message), sv_from_cstr(d->code), &line);
        puts(str_cstr(&line));
        if (octave_lsp_diagnostic_fails(d->severity)) failed = true;
    }
    str_free(&line);
    octave_lsp_diagnostics_free(&diagnostics);
    octave_lsp_document_free(&doc);
    return failed;
}

static int lint_cli(int count, char **paths) {
    int status = 0;
    for (int i = 0; i < count; ++i) {
        const char *path = paths[i];
        Str text = {0};
        if (!strcmp(path, "-")) {
            read_stdin(&text);
        } else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-octave-lsp: cannot read %s\n", path);
            status = 2;
            str_free(&text);
            continue;
        }
        if (lint_text(sv_from_cstr(path), str_view(&text)) && !status) status = 1;
        str_free(&text);
    }
    return status;
}

static int check_cli(int count, char **paths) {
    Str text = {0}, message = {0};
    for (int i = 0; i < count; ++i) {
        if (fs_read_file(paths[i], &text)) {
            octave_lsp_octave_check(str_view(&text), sv_from_cstr(paths[i]), &message);
            puts(str_cstr(&message));
        } else {
            puts("unreadable");
        }
    }
    str_free(&message);
    str_free(&text);
    return 0;
}

int octave_lsp_run_cli(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "--stdio")) return -1;
    const char *mode = argv[1];
    if (!strcmp(mode, "--lint")) {
        char stdin_path[] = "-";
        char *default_paths[] = {stdin_path};
        return argc > 2 ? lint_cli(argc - 2, argv + 2) : lint_cli(1, default_paths);
    }
    if (!strcmp(mode, "--octave-check")) return check_cli(argc - 2, argv + 2);
    if (!strcmp(mode, "--doc")) return doc_cli(argc - 2, argv + 2);
    if (!strcmp(mode, "--help") || !strcmp(mode, "-h")) {
        fputs("usage: mep-octave-lsp                          run the language server on stdio\n"
              "       mep-octave-lsp --doc NAME [--path DIR]... [--file FILE]...\n"
              "                                               NAME's help text from .m comments\n"
              "       mep-octave-lsp --lint FILE...           print diagnostics (FILE '-' reads stdin)\n"
              "       mep-octave-lsp --octave-check FILE...   Octave's own parse verdict, or ok\n", stdout);
        return 0;
    }
    fprintf(stderr, "mep-octave-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
