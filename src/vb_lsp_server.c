// Visual Basic stdio server and command-line queries.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "rpc_stdio.h"
#include "vb_format.h"
#include "vb_lsp_native.h"
#include "vb_lsp_presentation.h"
#include "vb_lsp_project.h"
#include "vb_lsp_resolve.h"
#include "vb_lsp_stdio.h"
#include "vb_lsp_syntax.h"
#include "vb_lsp_xml.h"

static bool read_all(const char *path, Str *out) {
    if (strcmp(path, "-") != 0) return fs_read_file(path, out);
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), stdin)) != 0) str_append_n(out, buffer, n);
    return !ferror(stdin);
}

static VbNativeDocument *analyze(StrView text, StrView path) {
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        array_push(&lines, line);
    }
    VbNativeDocument *doc = vb_lsp_analyze(lines.items, lines.len, path);
    array_free(&lines);
    return doc;
}

static Str documentation(const VbNativeDocument *doc, StrView name) {
    VbNativeFiles files = vb_lsp_files(doc);
    Str out = vb_lsp_doc_for(files.items, files.len, name);
    array_free(&files);
    return out;
}

static int doc_main(int argc, char **argv) {
    const char *name = "", *dir = ".";
    ARRAY(const char *) paths = ARRAY_INIT;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) dir = argv[++i];
        else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) {
            i++;
            array_push(&paths, argv[i]);
        } else if (!name[0]) name = argv[i];
    }
    if (!name[0]) {
        fputs("usage: mep-vb-lsp --doc NAME [--dir DIR] [--file FILE]...\n", stderr);
        array_free(&paths);
        return 2;
    }
    StrView root = sv_from_cstr(dir);
    vb_lsp_set_workspace(&root, 1);
    Str out = STR_INIT;
    for (size_t i = 0; i < paths.len && !out.len; i++) {
        Str source = STR_INIT;
        if (fs_read_file(paths.items[i], &source)) {
            VbNativeDocument *doc = analyze(str_view(&source), sv_from_cstr(paths.items[i]));
            str_free(&out);
            out = documentation(doc, sv_from_cstr(name));
            vb_lsp_document_free(doc);
        }
        str_free(&source);
    }
    array_free(&paths);
    if (!out.len) {
        str_free(&out);
        out = documentation(NULL, sv_from_cstr(name));
    }
    int status = out.len ? 0 : 1;
    if (out.len) puts(str_cstr(&out));
    else fprintf(stderr, "mep-vb-lsp: no documentation for %s\n", name);
    str_free(&out);
    return status;
}

static int outline_main(int argc, char **argv) {
    if (!argc) {
        fputs("usage: mep-vb-lsp --outline FILE\n", stderr);
        return 2;
    }
    const char *path = argv[0];
    Str source = STR_INIT;
    if (!read_all(path, &source)) {
        fprintf(stderr, "mep-vb-lsp: cannot read %s\n", path);
        str_free(&source);
        return 2;
    }
    VbNativeDocument *doc = analyze(str_view(&source), strcmp(path, "-") == 0 ? SV_LIT("") : sv_from_cstr(path));
    const VbDeclarations *decls = &doc->file.declarations;
    for (size_t i = 0; i < decls->len; i++) {
        const VbDeclaration *d = &decls->items[i];
        Str summary = vb_lsp_doc_first_sentence(str_view(&d->doc));
        printf("%d\t%s\t%s\t%d\t%s\t%s\n", d->depth, vb_lsp_kind_word(d->kind), str_cstr(&d->name),
               d->selection.line + 1, str_cstr(&d->signature), str_cstr(&summary));
        str_free(&summary);
    }
    vb_lsp_document_free(doc);
    str_free(&source);
    return 0;
}

static Str default_cache(void) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *user_home = getenv("HOME");
    if (xdg && *xdg) return str_printf("%s/mep/vb-run", xdg);
    if (user_home) return str_printf("%s/.cache/mep/vb-run", user_home);
    return str_from_cstr("/tmp/mep-vb-run");
}

static int project_main(int argc, char **argv) {
    const char *file = "", *cache_arg = "";
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--cache") == 0 && i + 1 < argc) cache_arg = argv[++i];
        else if (!file[0]) file = argv[i];
    }
    if (!file[0]) {
        fputs("usage: mep-vb-lsp --run-project FILE [--cache DIR]\n", stderr);
        return 2;
    }
    Str cache = cache_arg[0] ? str_from_cstr(cache_arg) : default_cache();
    Str error = STR_INIT;
    Str project = vb_lsp_run_project(sv_from_cstr(file), str_view(&cache), &error);
    int status = project.len ? 0 : 1;
    if (project.len) puts(str_cstr(&project));
    else fprintf(stderr, "mep-vb-lsp: %s\n", str_cstr(&error));
    str_free(&project);
    str_free(&error);
    str_free(&cache);
    return status;
}

static int format_main(int argc, char **argv) {
    VbFormatOptions options = {100, 4};
    ARRAY(const char *) paths = ARRAY_INIT;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--indent") == 0 && i + 1 < argc) options.indent = atoi(argv[++i]);
        else array_push(&paths, argv[i]);
    }
    if (!paths.len) array_push(&paths, "-");
    int status = 0;
    for (size_t i = 0; i < paths.len; i++) {
        const char *path = paths.items[i];
        Str source = STR_INIT;
        if (!read_all(path, &source)) {
            fprintf(stderr, "mep-vb-lsp: cannot read %s\n", path);
            str_free(&source);
            status = 2;
            continue;
        }
        VbFormatResult result = vb_format_source(str_view(&source), &options);
        if (result.ok) {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        } else {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        }
        vb_format_result_free(&result);
        str_free(&source);
    }
    array_free(&paths);
    return status;
}

static int lint_main(int argc, char **argv) {
    char stdin_path[] = "-";
    char *fallback[] = {stdin_path};
    if (!argc) {
        argc = 1;
        argv = fallback;
    }
    bool failed = false, unreadable = false;
    for (int i = 0; i < argc; i++) {
        const char *path = argv[i];
        Str source = STR_INIT;
        if (!read_all(path, &source)) {
            fprintf(stderr, "mep-vb-lsp: cannot read %s\n", path);
            str_free(&source);
            unreadable = true;
            continue;
        }
        VbNativeDocument *doc = analyze(str_view(&source), strcmp(path, "-") == 0 ? SV_LIT("") : sv_from_cstr(path));
        VbSyntaxDiagnostics diagnostics = vb_lsp_syntax_diagnostics(doc->source);
        for (size_t j = 0; j < diagnostics.len; j++) {
            const VbSyntaxDiagnostic *d = &diagnostics.items[j];
            Str message = vb_lsp_format_diagnostic(sv_from_cstr(path), d->line, d->col, 1,
                                                   str_view(&d->message), sv_from_cstr(d->code));
            puts(str_cstr(&message));
            str_free(&message);
            failed = true;
        }
        vb_lsp_syntax_diagnostics_free(&diagnostics);
        vb_lsp_document_free(doc);
        str_free(&source);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc == 1 || strcmp(argv[1], "--stdio") == 0) return vb_lsp_stdio_main();
    const char *mode = argv[1];
    char **args = argv + 2;
    int count = argc - 2;
    if (strcmp(mode, "--lint") == 0) return lint_main(count, args);
    if (strcmp(mode, "--doc") == 0) return doc_main(count, args);
    if (strcmp(mode, "--outline") == 0) return outline_main(count, args);
    if (strcmp(mode, "--run-project") == 0) return project_main(count, args);
    if (strcmp(mode, "--format") == 0) return format_main(count, args);
    if (strcmp(mode, "--help") == 0 || strcmp(mode, "-h") == 0) {
        fputs("usage: mep-vb-lsp                  run the language server on stdio\n"
              "       mep-vb-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
              "       mep-vb-lsp --doc NAME [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
              "       mep-vb-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n"
              "       mep-vb-lsp --run-project FILE [--cache DIR]  the .vbproj to `dotnet run --project`\n"
              "       mep-vb-lsp --format [--indent N] FILE...  the files formatted\n", stdout);
        return 0;
    }
    fprintf(stderr, "mep-vb-lsp: unknown argument %s (try --help)\n", mode);
    return 2;
}
