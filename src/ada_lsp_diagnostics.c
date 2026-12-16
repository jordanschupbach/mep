#include "ada_lsp_internal.h"
#include "indexed_lsp_scan.h"
#include "base/fs.h"

#include "indexed_lsp_diagnostics.h"
IndexedDiagnostics indexed_diagnostics(IndexedQuery q) {
    return indexed_syntax(q.arena, q.doc->lines, q.doc->tree);
}
#ifndef _WIN32
#include <unistd.h>
static Str compiler(void) {
    const char *env = getenv("MEP_GNAT_GCC");
    if (env && *env && !access(env, X_OK)) return indexed_absolute(sv_from_cstr(env));
    const char *path = getenv("PATH");
    StrView list = sv_from_cstr(path ? path : ""), dir;
    while (sv_split_next(&list, ':', &dir)) {
        if (!dir.len) continue;
        Str make = path_join(dir, SV_LIT("gnatmake")), gcc = path_join(dir, SV_LIT("gcc"));
        bool ok = !access(str_cstr(&make), X_OK) && !access(str_cstr(&gcc), X_OK);
        str_free(&make);
        if (ok) {
            Str abs = indexed_absolute(str_view(&gcc));
            str_free(&gcc);
            return abs;
        }
        str_free(&gcc);
    }
    return (Str){0};
}
static Str lint_name(StrView path) {
    StrView base = path.len ? path_basename(path) : SV_LIT("main.adb");
    StrView ext = path_extension(base);
    Str name = str_from(base);
    if (!sv_eq_ignore_ascii_case(ext, SV_LIT("ads")) && !sv_eq_ignore_ascii_case(ext, SV_LIT("adb"))) {
        if (ext.len) str_truncate(&name, name.len - ext.len - 1);
        str_append_cstr(&name, ".adb");
    }
    for (size_t i = 0; i < name.len; i++) {
        char c = name.ptr[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || (c == '-' && i))) name.ptr[i] = '_';
    }
    return name;
}
#endif
IndexedDiagnostics indexed_lint(Arena *a, StrView source, StrView path, bool *ran) {
    IndexedDiagnostics out = {0};
    if (ran) *ran = false;
#ifdef _WIN32
    (void)a;
    (void)source;
    (void)path;
#else
    const char *off = getenv("MEP_ADA_LINT");
    if (off && !strcmp(off, "0")) return out;
    Str gcc = compiler();
    if (!gcc.len) return out;
    char dir[] = "/tmp/mep-ada-lint-XXXXXX";
    if (!mkdtemp(dir)) {
        str_free(&gcc);
        return out;
    }
    Str name = lint_name(path), file = path_join(sv_from_cstr(dir), str_view(&name)), result = {0},
        text = str_from(source);
    str_push(&text, '\n');
    char *args[] = {gcc.ptr, "-c", "-gnats", "-gnat2022", name.ptr, NULL};
    int status = fs_write_file(str_cstr(&file), str_view(&text)) ? indexed_capture(dir, args, &result) : -1;
    fs_remove_all(dir);
    str_free(&gcc);
    str_free(&text);
    str_free(&file);
    StrView prefix = indexed_concat(a, str_view(&name), SV_LIT(":"));
    str_free(&name);
    out = indexed_compiler_output(a, source, str_view(&result), prefix, status, ran);
    str_free(&result);
#endif
    return out;
}
