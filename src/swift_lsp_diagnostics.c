#include "swift_lsp_internal.h"
#include "indexed_lsp_scan.h"
#include "base/fs.h"

#include "indexed_lsp_diagnostics.h"
IndexedDiagnostics indexed_diagnostics(IndexedQuery q) {
    return indexed_syntax(q.arena, q.doc->lines, q.doc->tree);
}
#ifndef _WIN32
#include <unistd.h>
static Str compiler(void) {
    const char *env = getenv("MEP_SWIFTC");
    if (env && *env && !access(env, X_OK)) return str_from_cstr(env);
    const char *path = getenv("PATH");
    StrView list = sv_from_cstr(path ? path : ""), dir;
    while (sv_split_next(&list, ':', &dir)) {
        if (!dir.len) continue;
        Str candidate = path_join(dir, SV_LIT("swiftc"));
        if (!access(str_cstr(&candidate), X_OK)) return candidate;
        str_free(&candidate);
    }
    return (Str){0};
}
#endif
IndexedDiagnostics indexed_lint(Arena *a, StrView source, StrView path, bool *ran) {
    (void)path;
    IndexedDiagnostics out = {0};
    if (ran) *ran = false;
#ifdef _WIN32
    (void)a;
    (void)source;
#else
    const char *off = getenv("MEP_SWIFT_LINT");
    if (off && !strcmp(off, "0")) return out;
    Str swiftc = compiler();
    if (!swiftc.len) return out;
    char dir[] = "/tmp/mep-swift-lint-XXXXXX";
    if (mkdtemp(dir)) {
        Str file = path_join(sv_from_cstr(dir), SV_LIT("main.swift")), result = {0};
        char *args[] = {swiftc.ptr, "-parse", file.ptr, NULL};
        int status = fs_write_file(str_cstr(&file), source) ? indexed_capture(NULL, args, &result) : -1;
        StrView prefix = indexed_concat(a, str_view(&file), SV_LIT(":"));
        out = indexed_compiler_output(a, source, str_view(&result), prefix, status, ran);
        fs_remove_all(dir);
        str_free(&file);
        str_free(&result);
    }
    str_free(&swiftc);
#endif
    return out;
}
