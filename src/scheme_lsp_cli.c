#include "scheme_lsp.h"
#include "indexed_lsp_server.h"
#include "indexed_lsp_text.h"
#include "base/fs.h"
#include <stdio.h>
#include <string.h>

IndexedDiagnostics indexed_collect_diagnostics(IndexedQuery q, StrView source, StrView path, bool lint, bool cli) {
    (void)source;
    (void)path;
    (void)lint;
    (void)cli;
    return indexed_diagnostics(q);
}
static int lint_files(IndexedWorkspace *ws, int count, char **paths) {
    int status = 0;
    for (int i = 0; i < count || (!count && !i); i++) {
        const char *path = count ? paths[i] : "-";
        Str source = {0};
        if (!strcmp(path, "-")) {
            char buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, stdin)))
                str_append_n(&source, buf, n);
        } else if (!fs_read_file(path, &source)) {
            fprintf(stderr, "mep-scheme-lsp: cannot read %s\n", path);
            status = 2;
            continue;
        }
        IndexedDocument *d = indexed_analyze(ws, str_view(&source), sv_from_cstr(path));
        str_free(&source);
        IndexedDiagnostics diags = indexed_diagnostics((IndexedQuery){.doc = d});
        for (size_t j = 0; j < diags.len; j++) {
            Str msg = indexed_format_diagnostic(path, diags.items[j]);
            puts(str_cstr(&msg));
            str_free(&msg);
            if (!status && indexed_diagnostic_fails(diags.items[j])) status = 1;
        }
        indexed_document_free(d);
    }
    return status;
}
static void verdict(const char *file) {
    printf("%s\t", file);
    Str text = {0};
    if (!fs_read_file(file, &text)) {
        puts("unreadable");
        return;
    }
    SchemeReadResult r = scheme_read(str_view(&text));
    str_free(&text);
    if (!r.errors.len)
        puts("ok");
    else {
        SchemeReadError e = r.errors.items[0];
        if (e.guile_line) printf("%d:%d: ", e.guile_line, e.guile_col);
        fwrite(e.message.ptr, 1, e.message.len, stdout);
        putchar('\n');
    }
    scheme_read_free(&r);
}
static int doc(IndexedWorkspace *ws, Arena *a, int count, char **args) {
    StrView name = {0};
    IndexedStrings dirs = {0}, files = {0}, modules = {0};
    for (int i = 0; i < count; i++) {
        const char *arg = args[i];
        IndexedStrings *list = (!strcmp(arg, "-L") || !strcmp(arg, "--path")) ? &dirs
                               : !strcmp(arg, "--file")                       ? &files
                               : !strcmp(arg, "--module")                     ? &modules
                                                                              : NULL;
        if (list && i + 1 < count) {
            i++;
            arena_push(a, list, sv_from_cstr(args[i]));
        } else if (!name.len)
            name = sv_from_cstr(arg);
    }
    if (!name.len) {
        fprintf(stderr, "mep-scheme-lsp: --doc needs a NAME\n");
        return 2;
    }
    scheme_env_dirs(a, &dirs);
    arena_push(a, &dirs, SV_LIT("."));
    for (size_t i = 0; i < modules.len; i++) {
        StrView file = scheme_module_file(a, modules.items[i], dirs);
        if (file.len) arena_push(a, &files, file);
    }
    SchemeDefDoc def = scheme_find_definition(a, ws, name, files);
    if (def.found) {
        printf("%s\n\n", def.sig.len ? def.sig.ptr : def.name.ptr);
        if (def.doc.len) printf("%s\n\n", def.doc.ptr);
        printf("%s -- %s:%d\n", def.kind.ptr, def.path.ptr, def.line + 1);
        return 0;
    }
    StrView text = scheme_vocab_doc(a, name);
    if (!text.len) return 1;
    fwrite(text.ptr, 1, text.len, stdout);
    return 0;
}
int indexed_cli(IndexedWorkspace *ws, int count, char **args) {
    const char *first = *args++;
    count--;
    if (!strcmp(first, "--lint")) return lint_files(ws, count, args);
    if (!strcmp(first, "--doc")) {
        Arena a = {0};
        int status = doc(ws, &a, count, args);
        arena_free(&a);
        return status;
    }
    bool lists = !strcmp(first, "--guile-check-list");
    if (lists || !strcmp(first, "--guile-check")) {
        for (int i = 0; i < count; i++) {
            if (!lists) {
                verdict(args[i]);
                continue;
            }
            Str text = {0};
            if (!fs_read_file(args[i], &text)) continue;
            StrView rest = str_view(&text), line;
            while (sv_split_next(&rest, '\n', &line))
                if (line.len) {
                    Str path = str_from(line);
                    verdict(str_cstr(&path));
                    str_free(&path);
                }
            str_free(&text);
        }
        return 0;
    }
    if (!strcmp(first, "--help") || !strcmp(first, "-h")) {
        printf("usage: mep-scheme-lsp                  run the language server on stdio\n"
               "       mep-scheme-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
               "       mep-scheme-lsp --guile-check FILE...  the reader's verdict, worded as Guile's read\n"
               "       mep-scheme-lsp --guile-check-list LIST  the same for every path listed in LIST\n"
               "       mep-scheme-lsp --doc NAME [-L DIR]... [--module \"a b\"]... [--file FILE]...\n"
               "                                         a definition's signature and docstring\n");
        return 0;
    }
    fprintf(stderr, "mep-scheme-lsp: unknown argument %s (try --help)\n", first);
    return 2;
}
