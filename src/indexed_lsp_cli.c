#include "indexed_lsp_server.h"
#include "indexed_lsp_text.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool read_file(const char *path, Str *out) {
    if (strcmp(path, "-")) return fs_read_file(path, out);
    char data[8192];
    size_t n;
    while ((n = fread(data, 1, sizeof data, stdin)))
        str_append_n(out, data, n);
    return !ferror(stdin);
}
static bool disk_matches(StrView source, StrView path) {
    if (!path.len) return false;
    Str filename = str_from(path), disk = {0};
    bool ok = fs_read_file(str_cstr(&filename), &disk);
    str_free(&filename);
    StrView rest = str_view(&disk), a, b;
    while (ok) {
        bool left = sv_split_next(&source, '\n', &a), right = sv_split_next(&rest, '\n', &b);
        if (!left || !right) {
            ok = left == right;
            break;
        }
        if (a.len && a.ptr[a.len - 1] == '\r') a.len--;
        if (b.len && b.ptr[b.len - 1] == '\r') b.len--;
        ok = sv_eq(a, b);
    }
    str_free(&disk);
    return ok;
}
IndexedDiagnostics indexed_collect_diagnostics(IndexedQuery q, StrView source, StrView path, bool lint, bool cli) {
    IndexedDiagnostics local = indexed_diagnostics(q);
    if (!lint) return local;
    // The Dart analyzer reads from disk. Never report diagnostics for an
    // older version of an unsaved editor buffer. Swift CLI avoids starting
    // the compiler when the parser found no issues.
    if (indexed_language == INDEXED_DART && (!path.len || (!cli && !disk_matches(source, path)))) return local;
    if (indexed_language == INDEXED_SWIFT && cli && !local.len) return local;
    bool ran = false;
    IndexedDiagnostics external = indexed_lint(q.arena, source, path, &ran);
    if (!ran) return local;
    if (cli && indexed_language != INDEXED_ADA) return external;
    IndexedDiagnostics out = {0};
    out.cap = local.len + external.len;
    out.items = arena_calloc(q.arena, out.cap, sizeof(*out.items));
    for (size_t i = 0; i < local.len; i++) {
        IndexedDiagnostic d = local.items[i];
        if (!sv_eq_cstr(d.code, "syntax-error") && !sv_eq_cstr(d.code, "missing")) out.items[out.len++] = d;
    }
    for (size_t i = 0; i < external.len; i++)
        out.items[out.len++] = external.items[i];
    return out;
}
static int documentation(IndexedWorkspace *ws, int argc, char **argv) {
    const char *dir = ".", *name = "";
    int count = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc)
            dir = argv[++i];
        else if (!strcmp(argv[i], "--file") && i + 1 < argc)
            argv[count++] = argv[++i];
        else if (!*name)
            name = argv[i];
        else
            argv[count++] = argv[i];
    }
    if (!*name) {
        fprintf(stderr, "usage: mep-%s-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n", indexed_name);
        return 2;
    }
    StrList roots = {0};
    strlist_push_cstr(&roots, dir);
    indexed_set_workspace(ws, &roots);
    strlist_free(&roots);
    Str out = {0};
    for (int i = 0; i < count && !out.len; i++) {
        Str data = {0};
        if (fs_read_file(argv[i], &data)) {
            IndexedDocument *d = indexed_analyze(ws, str_view(&data), sv_from_cstr(argv[i]));
            str_free(&out);
            out = indexed_doc_for(ws, sv_from_cstr(name), d);
            indexed_document_free(d);
        }
        str_free(&data);
    }
    if (!out.len) {
        str_free(&out);
        out = indexed_doc_for(ws, sv_from_cstr(name), NULL);
    }
    int status = out.len ? 0 : 1;
    if (status)
        fprintf(stderr, "mep-%s-lsp: no documentation for %s\n", indexed_name, name);
    else
        puts(str_cstr(&out));
    str_free(&out);
    return status;
}
static void print_text(StrView text) {
    if (text.len) fwrite(text.ptr, 1, text.len, stdout);
}
static void print_outline(IndexedQuery q) {
    IndexedOutline rows = indexed_outline(q);
    for (size_t i = 0; i < rows.len; i++) {
        IndexedOutlineRow r = rows.items[i];
        printf("%d\t", r.depth);
        print_text(r.kind);
        putchar('\t');
        print_text(r.name);
        printf("\t%d\t", r.line + 1);
        print_text(r.signature);
        putchar('\t');
        print_text(r.summary);
        putchar('\n');
    }
}
static int print_lint(IndexedQuery q, const char *filename, StrView source, StrView path) {
    IndexedDiagnostics all = indexed_collect_diagnostics(q, source, path, true, true);
    int status = 0;
    for (size_t i = 0; i < all.len; i++) {
        IndexedDiagnostic d = all.items[i];
        Str line = indexed_format_diagnostic(filename, d);
        print_text(str_view(&line));
        putchar('\n');
        str_free(&line);
        if (indexed_diagnostic_fails(d)) status = 1;
    }
    return status;
}
static int format_file(const char *file, StrView source, StrView path, int indent) {
    Str error = {0};
    int line = 0;
    Str result = indexed_formatter.text(source, path, indent, &line, &error);
    int status = error.len ? 1 : 0;
    if (!error.len)
        print_text(str_view(&result));
    else if (indexed_language == INDEXED_SWIFT)
        fprintf(stderr, "%s:%d: %s\n", file, line, str_cstr(&error));
    else
        fprintf(stderr, "%s: %s\n", file, str_cstr(&error));
    str_free(&error);
    str_free(&result);
    return status;
}
int indexed_cli(IndexedWorkspace *ws, int count, char **args) {
    const char *flag = *args++;
    count--;
    if (!strcmp(flag, "--help") || !strcmp(flag, "-h")) {
        printf("usage: mep-%s-lsp                  run the language server on stdio\n"
               "       mep-%s-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
               "       mep-%s-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
               "       mep-%s-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n",
               indexed_name, indexed_name, indexed_name, indexed_name);
        if (indexed_language == INDEXED_DART)
            puts("       mep-dart-lsp --format FILE...  the files through dart format");
        if (indexed_language == INDEXED_SWIFT)
            puts("       mep-swift-lsp --format [--indent N] FILE...  the files formatted");
        return 0;
    }
    if (!strcmp(flag, "--doc")) return documentation(ws, count, args);
    bool outline = !strcmp(flag, "--outline"), format = indexed_formatter.text && !strcmp(flag, "--format");
    if (!outline && !format && strcmp(flag, "--lint")) {
        fprintf(stderr, "mep-%s-lsp: unknown argument %s (try --help)\n", indexed_name, flag);
        return 2;
    }
    if (outline && !count) {
        fprintf(stderr, "usage: mep-%s-lsp --outline FILE\n", indexed_name);
        return 2;
    }
    int indent = 4, status = 0;
    if (format && indexed_language == INDEXED_SWIFT) {
        int files = 0;
        for (int i = 0; i < count; i++) {
            if (!strcmp(args[i], "--indent") && i + 1 < count)
                indent = atoi(args[++i]);
            else
                args[files++] = args[i];
        }
        count = files;
    }
    for (int i = 0; i < (outline || !count ? 1 : count); i++) {
        const char *file = count ? args[i] : "-";
        Str data = {0};
        StrView path = strcmp(file, "-") ? sv_from_cstr(file) : SV_LIT("");
        if (!read_file(file, &data)) {
            fprintf(stderr, "mep-%s-lsp: cannot read %s\n", indexed_name, file);
            status = 2;
        } else if (format) {
            if (format_file(file, str_view(&data), path, indent)) status = 1;
        } else {
            IndexedDocument *doc = indexed_analyze(ws, str_view(&data), path);
            Arena arena = {0};
            IndexedQuery q = {.arena = &arena, .doc = doc};
            if (outline)
                print_outline(q);
            else if (print_lint(q, file, str_view(&data), path) && !status)
                status = 1;
            arena_free(&arena);
            indexed_document_free(doc);
        }
        str_free(&data);
    }
    return status;
}
