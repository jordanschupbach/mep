#define _POSIX_C_SOURCE 200809L
#include "objc_lsp_tools.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "base/fs.h"
#include "base/mem.h"

Str objc_shell_quote(StrView text) {
    Str quoted = str_from_cstr("'");
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\'') str_append_cstr(&quoted, "'\\''");
        else str_push(&quoted, text.ptr[i]);
    }
    str_push(&quoted, '\'');
    return quoted;
}

Str objc_find_tool(const char *override, const char *name) {
#ifndef _WIN32
    const char *path = override ? getenv(override) : NULL;
    if (path && *path && access(path, X_OK) == 0) return str_from_cstr(path);
    StrView dirs = sv_from_cstr(getenv("PATH")), dir;
    while (sv_split_next(&dirs, ':', &dir)) {
        if (!dir.len) continue;
        Str candidate = str_from(dir);
        str_push(&candidate, '/');
        str_append_cstr(&candidate, name);
        if (access(str_cstr(&candidate), X_OK) == 0) return candidate;
        str_free(&candidate);
    }
#else
    (void)override;
    (void)name;
#endif
    return (Str)STR_INIT;
}

Str objc_capture(const char *command, int *status) {
    Str result = STR_INIT;
    *status = -1;
#ifndef _WIN32
    FILE *pipe = popen(command, "r");
    if (pipe) {
        char bytes[4096];
        size_t count;
        while ((count = fread(bytes, 1, sizeof(bytes), pipe)) != 0) str_append_n(&result, bytes, count);
        *status = pclose(pipe);
    }
#else
    (void)command;
#endif
    return result;
}

bool objc_can_format(void) {
    Str tool = objc_find_tool("MEP_CLANG_FORMAT", "clang-format");
    const bool available = tool.len != 0;
    str_free(&tool);
    return available;
}

static void append_quoted(Str *command, StrView text) {
    Str quoted = objc_shell_quote(text);
    str_append(command, str_view(&quoted));
    str_free(&quoted);
}

Str objc_format_text(StrView text, StrView filename, Str *error) {
    Str result = STR_INIT;
#ifdef _WIN32
    (void)text;
    (void)filename;
    str_set(error, SV_LIT("clang-format is not available on this platform"));
#else
    Str tool = objc_find_tool("MEP_CLANG_FORMAT", "clang-format");
    if (!tool.len) {
        str_set(error, SV_LIT("clang-format: not on PATH (or in MEP_CLANG_FORMAT)"));
        return result;
    }
    char directory[] = "/tmp/mep-objc-format-XXXXXX";
    if (!mkdtemp(directory)) {
        str_set(error, SV_LIT("clang-format: cannot create a temporary directory"));
        str_free(&tool);
        return result;
    }

    Str input = str_printf("%s/in", directory);
    Str stderr_path = str_printf("%s/err", directory);
    if (fs_write_file(str_cstr(&input), text)) {
        Str command = objc_shell_quote(str_view(&tool));
        str_append_cstr(&command, " --assume-filename=");
        append_quoted(&command, filename.len ? filename : SV_LIT("input.m"));
        str_append_cstr(&command, " < ");
        append_quoted(&command, str_view(&input));
        str_append_cstr(&command, " 2> ");
        append_quoted(&command, str_view(&stderr_path));
        int status;
        result = objc_capture(str_cstr(&command), &status);
        str_free(&command);

        if (status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            str_clear(error);
        } else {
            Str diagnostics = STR_INIT;
            fs_read_file(str_cstr(&stderr_path), &diagnostics);
            StrView rest = str_view(&diagnostics), first = {0};
            sv_split_next(&rest, '\n', &first);
            if (first.len && first.ptr[first.len - 1] == '\r') --first.len;
            str_set(error, SV_LIT("clang-format: "));
            str_append(error, first.len ? first : SV_LIT("failed"));
            str_free(&diagnostics);
            str_free(&result);
        }
    } else {
        str_set(error, SV_LIT("clang-format: cannot write temporary input"));
    }

    unlink(str_cstr(&input));
    unlink(str_cstr(&stderr_path));
    rmdir(directory);
    str_free(&stderr_path);
    str_free(&input);
    str_free(&tool);
#endif
    return result;
}

Str objc_format_source(StrView text, StrView path, Str *error) {
    Str filename = objc_normalize_workspace_path(path);
    Str result = objc_format_text(text, str_view(&filename), error);
    str_free(&filename);
    return result;
}

static Str runtime_flags(bool link) {
#ifdef __APPLE__
    return str_from_cstr(link ? "-fobjc-arc -framework Foundation" : "-fobjc-arc");
#else
    Str tool = objc_find_tool(NULL, "gnustep-config");
    if (tool.len) {
        Str command = objc_shell_quote(str_view(&tool));
        str_append_cstr(&command, link ? " --objc-flags --base-libs 2>/dev/null" : " --objc-flags 2>/dev/null");
        int status;
        Str captured = objc_capture(str_cstr(&command), &status);
        str_free(&command);
        str_free(&tool);
        if (status == 0) {
            Str flags = STR_INIT;
            const StrView raw = str_view(&captured);
            size_t pos = 0;
            while (pos < raw.len) {
                while (pos < raw.len && isspace((unsigned char)raw.ptr[pos])) ++pos;
                const size_t start = pos;
                while (pos < raw.len && !isspace((unsigned char)raw.ptr[pos])) ++pos;
                const StrView word = sv_sub(raw, start, pos - start);
                if (!word.len || sv_eq_cstr(word, "-MMD") || sv_eq_cstr(word, "-MP") ||
                    sv_eq_cstr(word, "-I.") || sv_starts_with(word, SV_LIT("-MF"))) continue;
                if (flags.len) str_push(&flags, ' ');
                str_append(&flags, word);
            }
            if (link && sv_find(str_view(&flags), SV_LIT("-lgnustep-base"), 0) == SV_NPOS)
                str_append_cstr(&flags, " -lgnustep-base");
            if (link && sv_find(str_view(&flags), SV_LIT("-lobjc"), 0) == SV_NPOS)
                str_append_cstr(&flags, " -lobjc");
            str_free(&captured);
            return flags;
        }
        str_free(&captured);
    } else {
        str_free(&tool);
    }
    return str_from_cstr(link ? "-fobjc-runtime=gnustep-2.0 -fblocks -fobjc-exceptions -lgnustep-base -lobjc" :
                                "-fobjc-runtime=gnustep-2.0 -fblocks -fobjc-exceptions");
#endif
}

static void append_flags(Str *command, StrView directory, bool link, ObjcNormalizePath normalize) {
    Str runtime = runtime_flags(link);
    str_push(command, ' ');
    str_append(command, str_view(&runtime));
    str_free(&runtime);
    if (directory.len) {
        str_append_cstr(command, " -I");
        append_quoted(command, directory);
    }
    StrList dirs = objc_search_dirs(getenv("MEP_OBJC_PATH"), normalize);
    for (size_t i = 0; i < dirs.len; ++i) {
        str_append_cstr(command, " -I");
        append_quoted(command, str_view(&dirs.items[i]));
    }
    strlist_free(&dirs);
    const char *extra = getenv(link ? "MEP_OBJC_FLAGS" : "MEP_OBJC_LINT_FLAGS");
    if (extra) {
        str_push(command, ' ');
        str_append_cstr(command, extra);
    }
}

static Str lint_capture(const StrView *lines, size_t count, StrView directory, bool objcxx, bool *ran) {
    if (ran) *ran = false;
    Str result = STR_INIT;
#ifndef _WIN32
    if (!sv_eq_cstr(sv_from_cstr(getenv("MEP_OBJC_LINT")), "1")) return result;
    Str clang = objc_find_tool("MEP_OBJC_CLANG", "clang");
    if (!clang.len) return result;
    char temp[] = "/tmp/mep-objc-lint-XXXXXX";
    if (mkdtemp(temp)) {
        Str input = str_printf("%s/in.m", temp);
        Str source = STR_INIT;
        for (size_t i = 0; i < count; ++i) {
            if (i) str_push(&source, '\n');
            str_append(&source, lines[i]);
        }
        str_push(&source, '\n');
        if (fs_write_file(str_cstr(&input), str_view(&source))) {
            Str command = objc_shell_quote(str_view(&clang));
            str_append_cstr(&command, objcxx ? " -fsyntax-only -x objective-c++" : " -fsyntax-only -x objective-c");
            append_flags(&command, directory, false, objc_normalize_workspace_path);
            str_append_cstr(&command, " -fno-color-diagnostics -fno-caret-diagnostics -ferror-limit=50 - < ");
            append_quoted(&command, str_view(&input));
            str_append_cstr(&command, " 2>&1");
            int status;
            result = objc_capture(str_cstr(&command), &status);
            if (ran) *ran = status >= 0;
            str_free(&command);
        }
        str_free(&source);
        unlink(str_cstr(&input));
        rmdir(temp);
        str_free(&input);
    }
    str_free(&clang);
#else
    (void)lines;
    (void)count;
    (void)directory;
    (void)objcxx;
#endif
    return result;
}

ObjcLintResult objc_lint_source(const StrView *lines, size_t count, StrView path) {
    ObjcLintResult result = {0};
    Str filename = objc_normalize_workspace_path(path);
    StrView directory = objc_path_parent(str_view(&filename));
    bool objcxx = sv_eq_ignore_ascii_case(path_extension(path), SV_LIT("mm"));
    result.capture = lint_capture(lines, count, directory, objcxx, &result.ran);
    str_free(&filename);
    if (result.ran) result.diagnostics = objc_clang_diagnostics(str_view(&result.capture), lines, count);
    return result;
}

ObjcLintResult objc_lint_lines(const StrList *lines, StrView path) {
    StrView *views = xcalloc(lines->len, sizeof *views);
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    ObjcLintResult result = objc_lint_source(views, lines->len, path);
    free(views);
    return result;
}

void objc_lint_result_free(ObjcLintResult *result) {
    array_free(&result->diagnostics);
    str_free(&result->capture);
    result->ran = false;
}

static Str run_command(StrView source, StrView directory, StrView stem, bool objc_extension, uint64_t cache_key) {
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    Str cache = str_from_cstr(xdg && *xdg ? xdg : home ? home : "/tmp");
    if (!xdg || !*xdg) str_append_cstr(&cache, "/.cache");
    str_appendf(&cache, "/mep/objc/%" PRIu64, cache_key);
    Str binary = str_from(str_view(&cache));
    str_push(&binary, '/');
    str_append(&binary, stem);
    Str clang = objc_find_tool("MEP_OBJC_CLANG", "clang");

    Str command = str_from_cstr("mkdir -p ");
    append_quoted(&command, str_view(&cache));
    str_append_cstr(&command, " && ");
    append_quoted(&command, clang.len ? str_view(&clang) : SV_LIT("clang"));
    str_append_cstr(&command, objc_extension ? " " : " -x objective-c ");
    append_quoted(&command, source);
    if (!objc_extension) str_append_cstr(&command, " -x none");
    append_flags(&command, directory, true, objc_normalize_workspace_path);
    str_append_cstr(&command, " -o ");
    append_quoted(&command, str_view(&binary));
    str_append_cstr(&command, " && ");
    append_quoted(&command, str_view(&binary));

    str_free(&clang);
    str_free(&binary);
    str_free(&cache);
    return command;
}

Str objc_run_source(StrView path, uint64_t (*cache_key)(StrView source)) {
    Str filename = objc_normalize_workspace_path(path);
    StrView source = str_view(&filename);
    StrView extension = path_extension(source);
    bool objc_extension = sv_eq_ignore_ascii_case(extension, SV_LIT("m")) ||
                          sv_eq_ignore_ascii_case(extension, SV_LIT("mm"));
    Str command = run_command(source, objc_path_parent(source), objc_path_stem(source),
                              objc_extension, cache_key(source));
    str_free(&filename);
    return command;
}
