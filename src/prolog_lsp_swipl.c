#include "prolog_lsp_swipl.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/sort.h"
#include "base/thread.h"

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#include "embed/lsp/prolog_swipl_checker.pl.h"

static Str find_swipl(void) {
    const char *override = getenv("MEP_PROLOG_SWIPL");
    if (override && *override) return str_from_cstr(override);
    StrView rest = sv_from_cstr(getenv("PATH")), dir;
    while (sv_split_next(&rest, ':', &dir)) {
        if (!dir.len) continue;
        Str path = path_join(dir, SV_LIT("swipl"));
        if (access(str_cstr(&path), X_OK) == 0) return path;
        str_free(&path);
    }
    return (Str){0};
}

static void quote_shell(Str *command, StrView word) {
    str_push(command, '\'');
    for (size_t i = 0; i < word.len; ++i) {
        if (word.ptr[i] == '\'') str_append_cstr(command, "'\\''");
        else str_push(command, word.ptr[i]);
    }
    str_push(command, '\'');
}

static int command_output(const Str *command, Str *output) {
    FILE *process = popen(str_cstr(command), "r");
    if (!process) return -1;
    char buffer[512];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), process))) str_append_n(output, buffer, n);
    return pclose(process);
}
#endif

static Once library_once = ONCE_INIT;
static Str library_root;
static StrMap library_modules;

static void read_module(StrView path) {
    Str filename = str_from(path);
    FILE *file = fopen(str_cstr(&filename), "rb");
    if (file) {
        char head[4096];
        const StrView source = {head, fread(head, 1, sizeof(head), file)};
        fclose(file);
        const size_t marker = sv_find(source, SV_LIT(":- module("), 0);
        if (marker != SV_NPOS) {
            size_t start = marker + 10;
            while (start < source.len && isspace((unsigned char)source.ptr[start])) ++start;
            size_t end = start;
            while (end < source.len && (isalnum((unsigned char)source.ptr[end]) || source.ptr[end] == '_')) ++end;
            if (end > start) {
                bool added;
                Str *slot = strmap_put(&library_modules, sv_sub(source, start, end - start), &added);
                if (added) {
                    *slot = filename;
                    return;
                }
            }
        }
    }
    str_free(&filename);
}

static void scan_modules(StrView directory, int depth) {
    StrList entries = {0};
    fs_list_dir_native_order(directory.ptr, &entries, SV_NPOS);
    for (size_t i = 0; i < entries.len; ++i) {
        Str path = path_join(directory, str_view(&entries.items[i]));
        const FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_DIR && depth < 2) scan_modules(str_view(&path), depth + 1);
        else if (sv_ends_with(str_view(&path), SV_LIT(".pl")) && fs_is_file(str_cstr(&path))) read_module(str_view(&path));
        str_free(&path);
    }
    strlist_free(&entries);
}

static void initialize_library(void) {
    strmap_init(&library_modules, sizeof(Str));
#ifndef _WIN32
    Str swipl = find_swipl();
    if (!swipl.len) {
        str_free(&swipl);
        return;
    }
    Str command = {0}, output = {0};
    quote_shell(&command, str_view(&swipl));
    str_append_cstr(&command, " --dump-runtime-variables 2>/dev/null");
    command_output(&command, &output);
    const StrView result = str_view(&output);
    const size_t at = sv_find(result, SV_LIT("PLBASE=\""), 0);
    if (at != SV_NPOS) {
        const StrView tail = sv_tail(result, at + 8);
        library_root = path_join(sv_sub(tail, 0, sv_find_char(tail, '"', 0)), SV_LIT("library"));
        if (!fs_is_dir(str_cstr(&library_root))) str_free(&library_root);
    }
    str_free(&command);
    str_free(&output);
    str_free(&swipl);
#endif
    if (library_root.len) scan_modules(str_view(&library_root), 0);
}

StrView prolog_lsp_swipl_library(void) {
    once_run(&library_once, initialize_library);
    return str_view(&library_root);
}

const PrologFile *prolog_lsp_swipl_module(StrView module) {
    once_run(&library_once, initialize_library);
    const Str *path = strmap_get(&library_modules, module);
    return path ? prolog_lsp_library_file(str_view(path)) : NULL;
}

void prolog_lsp_swipl_library_names(StrList *names) {
    once_run(&library_once, initialize_library);
    for (size_t i = 0; i < strmap_len(&library_modules); ++i) {
        StrView path = str_view(strmap_value_at(&library_modules, i));
        path = sv_tail(path, library_root.len + 1);
        if (sv_ends_with(path, SV_LIT(".pl"))) path.len -= 3;
        strlist_push(names, path);
    }
}

#ifndef _WIN32
static void parse_lint(PrologDiagnostics *out, StrView output, const StrView *lines, size_t count) {
    StrView line;
    while (out->len < 50 && sv_split_next(&output, '\n', &line)) {
        int64_t row, column;
        StrView row_text, col_text;
        if (!sv_split_next(&line, ':', &row_text) || !sv_split_next(&line, ':', &col_text) || !line.ptr ||
            !sv_parse_i64(sv_trim(row_text), &row) || !sv_parse_i64(sv_trim(col_text), &column)) continue;
        size_t r = row > 1 ? (size_t)(row - 1) : 0;
        if (count && r >= count) r = count - 1;
        const StrView source = count ? lines[r] : SV_LIT("");
        size_t col = column > 0 ? (size_t)column : 0;
        if (col > source.len) col = source.len;
        size_t end = col;
        while (end < source.len && !isspace((unsigned char)source.ptr[end])) ++end;
        if (end == col) end = source.len;
        Str message = str_from_cstr("syntax error: ");
        const size_t prefix = message.len;
        str_append(&message, sv_trim(line));
        if (message.len > prefix) message.ptr[prefix] = (char)tolower((unsigned char)message.ptr[prefix]);
        array_push(out, ((PrologDiagnostic){(int)r, (int)col, (int)r, (int)end, "swipl", message, false}));
    }
}
#endif

PrologDiagnostics prolog_lsp_swipl_lint(const StrView *lines, size_t count, bool *ran) {
    if (ran) *ran = false;
    PrologDiagnostics diagnostics = ARRAY_INIT;
#ifndef _WIN32
    if (sv_eq_cstr(sv_from_cstr(getenv("MEP_PROLOG_LINT")), "0")) return diagnostics;
    Str swipl = find_swipl();
    if (!swipl.len || access(str_cstr(&swipl), X_OK) != 0) {
        str_free(&swipl);
        return diagnostics;
    }
    char directory[] = "/tmp/mep-prolog-lint-XXXXXX";
    if (!mkdtemp(directory)) {
        str_free(&swipl);
        return diagnostics;
    }
    Str source = {0};
    for (size_t i = 0; i < count; ++i) {
        str_append(&source, lines[i]);
        str_push(&source, '\n');
    }
    if (!count) str_push(&source, '\n');
    Str file = path_join(sv_from_cstr(directory), SV_LIT("source.pl"));
    Str checker = path_join(sv_from_cstr(directory), SV_LIT("check.pl"));
    Str output = {0}, command = {0};
    int status = -1;
    if (fs_write_file(str_cstr(&file), str_view(&source)) &&
        fs_write_file(str_cstr(&checker), sv_from_cstr(kEmbed_lsp_prolog_swipl_checker_pl))) {
        str_append_cstr(&command, "cd ");
        quote_shell(&command, sv_from_cstr(directory));
        str_append_cstr(&command, " && ");
        quote_shell(&command, str_view(&swipl));
        // Pass the source after -- so SWI-Prolog reads it through the checker.
        str_append_cstr(&command, " -q -f none -s ");
        quote_shell(&command, str_view(&checker));
        str_append_cstr(&command, " -g mep_lint_main -t 'halt(3)' -- ");
        quote_shell(&command, str_view(&file));
        str_append_cstr(&command, " 2>/dev/null");
        status = command_output(&command, &output);
    }
    unlink(str_cstr(&file));
    unlink(str_cstr(&checker));
    rmdir(directory);
    if (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        if (ran) *ran = true;
        parse_lint(&diagnostics, str_view(&output), lines, count);
    }
    str_free(&command);
    str_free(&output);
    str_free(&checker);
    str_free(&file);
    str_free(&source);
    str_free(&swipl);
#else
    (void)lines;
    (void)count;
#endif
    return diagnostics;
}

static int compare_positions(const void *left, const void *right, void *context) {
    (void)context;
    const PrologDiagnostic *a = left, *b = right;
    if (a->line != b->line) return (a->line > b->line) - (a->line < b->line);
    return (a->col > b->col) - (a->col < b->col);
}

PrologDiagnostics prolog_lsp_all_diagnostics(const PrologLspDocument *doc) {
    PrologDiagnostics all = prolog_lsp_tree_diagnostics(&doc->source, &doc->decls->native);
    ARRAY(StrView) lines = ARRAY_INIT;
    for (size_t i = 0; i < doc->source.line_count; ++i)
        array_push(&lines, prolog_lsp_source_line(&doc->source, i));
    bool ran;
    PrologDiagnostics swipl = prolog_lsp_swipl_lint(lines.items, lines.len, &ran);
    array_free(&lines);
    if (ran) {
        size_t count = 0;
        for (size_t i = 0; i < all.len; ++i) {
            PrologDiagnostic *diag = &all.items[i];
            if (diag->warning) all.items[count++] = *diag;
            else str_free(&diag->message);
        }
        all.len = count;
        for (size_t i = 0; i < swipl.len; ++i) array_push(&all, swipl.items[i]);
        sort_stable(all.items, all.len, sizeof(PrologDiagnostic), compare_positions, NULL);
    }
    array_free(&swipl);
    return all;
}
