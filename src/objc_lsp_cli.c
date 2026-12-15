#define _POSIX_C_SOURCE 200809L

#include "objc_lsp_cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "objc_lsp_clang_diagnostics.h"
#include "objc_lsp_tools.h"
#include "objc_lsp_server_analysis.h"
#include "objc_lsp_server_documents.h"
#include "objc_lsp_transport.h"

static bool read_source(const char *path, bool allow_stdin, Str *text) {
    FILE *file = allow_stdin && strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    if (!file) return false;
    char buffer[16384];
    size_t count;
    while ((count = fread(buffer, 1, sizeof buffer, file)) != 0) {
        str_append_n(text, buffer, count);
    }
    if (file != stdin) fclose(file);
    return true;
}

static StrView source_path(const char *path) {
    return strcmp(path, "-") == 0 ? (StrView){0} : sv_from_cstr(path);
}

static Str lookup_documentation(StrView name, StrView path, const StrView *text) {
    ObjcLspDocument *analysis = NULL;
    if (text) {
        StrList lines = objc_server_split_lines(*text);
        analysis = objc_document_analyze_lines(&lines, path);
        strlist_free(&lines);
    }
    const ObjcQuery query = objc_document_query(analysis);
    Str result = objc_query_documentation(&query, name);
    if (analysis) objc_document_free(analysis);
    return result;
}

static int documentation(int argc, char **argv) {
    const char *name = "", *directory = ".";
    StrList files = STRLIST_INIT;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) directory = argv[++i];
        else if (strcmp(argv[i], "--file") == 0 && i + 1 < argc) strlist_push_cstr(&files, argv[++i]);
        else if (!*name) name = argv[i];
        else strlist_push_cstr(&files, argv[i]);
    }
    if (!*name) {
        strlist_free(&files);
        fputs("usage: mep-objc-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...\n", stderr);
        return 2;
    }
    StrList roots = STRLIST_INIT;
    strlist_push_cstr(&roots, directory);
    objc_document_set_workspace_paths(&roots);
    strlist_free(&roots);
    Str result = STR_INIT;
    for (size_t i = 0; i < files.len && !result.len; ++i) {
        const Str *file = &files.items[i];
        Str text = STR_INIT;
        if (read_source(str_cstr(file), false, &text)) {
            StrView source = str_view(&text);
            str_free(&result);
            result = lookup_documentation(sv_from_cstr(name), str_view(file), &source);
        }
        str_free(&text);
    }
    strlist_free(&files);
    if (!result.len) {
        str_free(&result);
        result = lookup_documentation(sv_from_cstr(name), (StrView){0}, NULL);
    }
    int status = 0;
    if (result.len) puts(str_cstr(&result));
    else {
        fprintf(stderr, "mep-objc-lsp: no documentation for %s\n", name);
        status = 1;
    }
    str_free(&result);
    return status;
}

static void print_outline_row(const ObjcOutlineLine *row, void *context) {
    (void)context;
    Str signature = str_from(row->signature);
    printf("%d\t%s\t%s\t%d\t%s\t%s\n", row->depth, row->kind, str_cstr(&row->name),
           row->line + 1, str_cstr(&signature), str_cstr(&row->summary));
    str_free(&signature);
}

static int outline(int argc, char **argv) {
    if (!argc) {
        fputs("usage: mep-objc-lsp --outline FILE\n", stderr);
        return 2;
    }
    Str text = STR_INIT;
    if (!read_source(argv[0], true, &text)) {
        fprintf(stderr, "mep-objc-lsp: cannot read %s\n", argv[0]);
        return 2;
    }
    StrList lines = objc_server_split_lines(str_view(&text));
    str_free(&text);
    ObjcLspDocument *analysis = objc_document_analyze_lines(&lines, source_path(argv[0]));
    strlist_free(&lines);
    const ObjcQuery query = objc_document_query(analysis);
    objc_query_outline(&query, print_outline_row, NULL);
    objc_document_free(analysis);
    return 0;
}

static int format_files(int argc, char **argv) {
    int status = 0;
    for (int i = 0; i < argc; ++i) {
        Str text = STR_INIT;
        if (!read_source(argv[i], true, &text)) {
            fprintf(stderr, "mep-objc-lsp: cannot read %s\n", argv[i]);
            status = 2;
            continue;
        }
        Str error = STR_INIT;
        Str result = objc_format_source(str_view(&text), source_path(argv[i]), &error);
        if (error.len) {
            fprintf(stderr, "%s: %s\n", argv[i], str_cstr(&error));
            status = 1;
        } else {
            fwrite(str_cstr(&result), 1, result.len, stdout);
        }
        str_free(&result);
        str_free(&error);
        str_free(&text);
    }
    return status;
}

static int run(int argc, char **argv, bool print_only) {
    if (!argc) {
        fputs("usage: mep-objc-lsp --run FILE [ARGS...]\n", stderr);
        return 2;
    }
    Str command = objc_run_source(sv_from_cstr(argv[0]), objc_run_cache_key);
    if (print_only) {
        puts(str_cstr(&command));
        str_free(&command);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        Str quoted = objc_shell_quote(sv_from_cstr(argv[i]));
        str_push(&command, ' ');
        str_append(&command, str_view(&quoted));
        str_free(&quoted);
    }
    fflush(stdout);
#ifdef _WIN32
    int status = system(str_cstr(&command)) == 0 ? 0 : 1;
#else
    execl("/bin/sh", "sh", "-c", str_cstr(&command), (char *)NULL);
    perror("mep-objc-lsp: /bin/sh");
    int status = 127;
#endif
    str_free(&command);
    return status;
}

static bool print_diagnostic(StrView path, int line, int col, ObjcSeverity severity, StrView message, StrView code) {
    Str text = objc_diagnostic_text(path, line, col, severity, message, code);
    puts(str_cstr(&text));
    str_free(&text);
    return objc_diagnostic_fails(severity);
}

static bool lint_file(const char *path, StrView text) {
    StrView filename = source_path(path);
    StrList lines = objc_server_split_lines(text);
    ObjcLspDocument *analysis = objc_document_analyze_lines(&lines, filename);
    ObjcLintResult lint = objc_lint_lines(&lines, filename);
    strlist_free(&lines);
    bool failed = false;
    StrView report_path = sv_from_cstr(path);
    if (lint.ran) {
        for (size_t i = 0; i < lint.diagnostics.len; ++i) {
            const ObjcClangDiagnostic *item = &lint.diagnostics.items[i];
            failed |= print_diagnostic(report_path, item->line, item->col, item->severity,
                                       item->message, SV_LIT("clang"));
        }
    } else {
        const ObjcQuery query = objc_document_query(analysis);
        const ObjcParsedSource *source = query.source;
        ObjcSyntaxDiagnostics syntax = objc_syntax_diagnostics(source->tree, source->lines, source->line_count);
        for (size_t i = 0; i < syntax.len; ++i) {
            const ObjcSyntaxDiagnostic *item = &syntax.items[i];
            failed |= print_diagnostic(report_path, item->line, item->col, OBJC_ERROR,
                                       str_view(&item->message), sv_from_cstr(item->code));
        }
        objc_syntax_diagnostics_free(&syntax);
    }
    objc_lint_result_free(&lint);
    objc_document_free(analysis);
    return failed;
}

static int lint(int argc, char **argv) {
    bool failed = false;
    bool unreadable = false;
    for (int i = 0; i < argc; ++i) {
        Str text = STR_INIT;
        if (!read_source(argv[i], true, &text)) {
            fprintf(stderr, "mep-objc-lsp: cannot read %s\n", argv[i]);
            unreadable = true;
            continue;
        }
        failed |= lint_file(argv[i], str_view(&text));
        str_free(&text);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

int objc_server_cli(ObjcCliMode mode, int argc, char **argv) {
    char stdin_path[] = "-";
    char *stdin_args[] = {stdin_path};
    switch (mode) {
    case OBJC_CLI_LINT: return argc ? lint(argc, argv) : lint(1, stdin_args);
    case OBJC_CLI_DOC: return documentation(argc, argv);
    case OBJC_CLI_OUTLINE: return outline(argc, argv);
    case OBJC_CLI_FORMAT: return argc ? format_files(argc, argv) : format_files(1, stdin_args);
    case OBJC_CLI_RUN: return run(argc, argv, false);
    case OBJC_CLI_RUN_COMMAND: return run(argc, argv, true);
    }
    return 2;
}
