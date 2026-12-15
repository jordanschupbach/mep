#include "lisp_lsp_cl_names.h"

#include <string.h>

const LispClDecl *lisp_lsp_find_cl(const char *name) {
    size_t lo = 0, hi = kLispClDeclCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const LispClDecl *decl = &kLispClDecls[mid];
        int order = strcmp(decl->name, name);
        if (order == 0) return decl;
        if (order < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

bool lisp_lsp_cl_has_kind(const LispClDecl *decl, StrView kind) {
    StrView remaining = sv_from_cstr(decl->kinds);
    StrView field;
    while (sv_split_next(&remaining, ',', &field))
        if (sv_eq(field, kind)) return true;
    return false;
}

bool lisp_lsp_cl_is_operator(const LispClDecl *decl) {
    if (!decl) return false;
    // These method-local functions have no global function binding in SBCL.
    if (!strcmp(decl->name, "CALL-NEXT-METHOD") || !strcmp(decl->name, "NEXT-METHOD-P") ||
        !strcmp(decl->name, "MAKE-METHOD")) return true;
    return lisp_lsp_cl_has_kind(decl, SV_LIT("function")) || lisp_lsp_cl_has_kind(decl, SV_LIT("macro")) ||
           lisp_lsp_cl_has_kind(decl, SV_LIT("special-operator")) || lisp_lsp_cl_has_kind(decl, SV_LIT("generic-function"));
}

bool lisp_lsp_cl_is_variable(const LispClDecl *decl) {
    return decl && (lisp_lsp_cl_has_kind(decl, SV_LIT("variable")) || lisp_lsp_cl_has_kind(decl, SV_LIT("constant")));
}
