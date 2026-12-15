#include "maxima_operators.h"

#include <stdlib.h>

// Binding powers supplied by the Maxima distribution packages.
#define PACKAGE_OP(spelling, pkg, left, right, prefix, post) \
    {.text = {spelling, sizeof(spelling) - 1}, .package = {pkg, sizeof(pkg) - 1}, \
     .lbp = left, .rbp = right, .prefix_bp = prefix, .postfix = post}
static const MxOperatorDecl package_operators[] = {
    PACKAGE_OP("~", "vect", 134, 133, 0, false),
    PACKAGE_OP("grad", "vect", 0, 0, 142, false),
    PACKAGE_OP("div", "vect", 0, 0, 142, false),
    PACKAGE_OP("curl", "vect", 0, 0, 142, false),
    PACKAGE_OP("laplacian", "vect", 0, 0, 142, false),
    PACKAGE_OP("cross", "vector", 112, 112, 0, false),
    PACKAGE_OP("dotdel", "vector", 108, 108, 0, false),
    PACKAGE_OP("`", "ezunits", 118, 118, 0, false),
    PACKAGE_OP("``", "ezunits", 117, 117, 0, false),
    PACKAGE_OP("=>", "defm", 180, 20, 0, false),
    PACKAGE_OP("=>", "submac", 180, 20, 0, false),
    PACKAGE_OP("@", "diff_form", 200, 201, 0, false),
    PACKAGE_OP("&", "diff_form", 180, 180, 0, false),
    PACKAGE_OP("|", "diff_form", 180, 180, 0, false),
    PACKAGE_OP("~", "ex_calc", 180, 180, 0, false),
    PACKAGE_OP("|", "ex_calc", 180, 180, 0, false),
    PACKAGE_OP("//", "coma", 115, 115, 0, false),
    PACKAGE_OP("/_", "coma", 150, 150, 0, false),
    PACKAGE_OP("//_", "coma", 20, 0, 0, true),
};
#undef PACKAGE_OP

const MxOperatorDecl *mx_package_operators(size_t *count) {
    *count = sizeof(package_operators) / sizeof(package_operators[0]);
    return package_operators;
}

static bool call_starts(const MxLexToken *tokens) {
    return tokens[0].kind == MX_LEX_IDENT && tokens[1].kind == MX_LEX_LPAREN;
}

static bool loads_package(StrView name) {
    return sv_eq(name, SV_LIT("load")) || sv_eq(name, SV_LIT("batch")) ||
           sv_eq(name, SV_LIT("batchload")) || sv_eq(name, SV_LIT("loadfile")) ||
           sv_eq(name, SV_LIT("load_pathname"));
}

void mx_scan_loaded_packages(const MxLexToken *tokens, size_t count, MxPackageNames *out) {
    array_clear(out);
    for (size_t i = 0; i + 2 < count; ++i) {
        if (!call_starts(tokens + i) || !loads_package(tokens[i].text)) continue;
        const MxLexToken arg = tokens[i + 2];
        if (arg.kind != MX_LEX_STR && arg.kind != MX_LEX_IDENT) continue;
        StrView name = arg.text;
        const size_t slash = sv_rfind_char(name, '/');
        if (slash != SV_NPOS) name = sv_sub(name, slash + 1, name.len - slash - 1);
        const size_t dot = sv_rfind_char(name, '.');
        if (dot != SV_NPOS && dot > 0) name = sv_sub(name, 0, dot);
        if (name.len) array_push(out, name);
    }
}

static int binding_power(const MxLexToken *tokens, size_t count, size_t at, int fallback, Str *scratch) {
    if (at >= count || count - at < 2 || tokens[at].kind != MX_LEX_COMMA || tokens[at + 1].kind != MX_LEX_NUM)
        return fallback;
    str_set(scratch, tokens[at + 1].text);
    return atoi(str_cstr(scratch));
}

void mx_scan_operator_declarations(const MxLexToken *tokens, size_t count, MxOperatorDecls *out) {
    array_clear(out);
    enum { default_bp = 180 };
    Str number = {0};
    for (size_t i = 0; i + 2 < count; ++i) {
        if (!call_starts(tokens + i) || tokens[i + 2].kind != MX_LEX_STR || !tokens[i + 2].text.len) continue;
        const StrView name = tokens[i].text;
        MxOperatorDecl op = {.text = tokens[i + 2].text, .range = tokens[i].range};
        op.range.end_line = tokens[i + 2].range.end_line;
        op.range.end_col = tokens[i + 2].range.end_col;
        if (sv_eq(name, SV_LIT("infix")) || sv_eq(name, SV_LIT("nary"))) {
            op.lbp = binding_power(tokens, count, i + 3, default_bp, &number);
            op.rbp = binding_power(tokens, count, i + 5, op.lbp, &number);
        } else if (sv_eq(name, SV_LIT("prefix"))) {
            op.prefix_bp = binding_power(tokens, count, i + 3, default_bp, &number);
        } else if (sv_eq(name, SV_LIT("postfix"))) {
            op.lbp = binding_power(tokens, count, i + 3, default_bp, &number);
            op.postfix = true;
        } else if (sv_eq(name, SV_LIT("matchfix"))) {
            if (count - i > 4 && tokens[i + 3].kind == MX_LEX_COMMA && tokens[i + 4].kind == MX_LEX_STR)
                op.close = tokens[i + 4].text;
        } else if (!sv_eq(name, SV_LIT("nofix"))) {
            continue;
        }
        array_push(out, op);
    }
    str_free(&number);
}

void mx_append_package_operators(const MxPackageNames *names, MxOperatorDecls *out) {
    size_t count;
    const MxOperatorDecl *operators = mx_package_operators(&count);
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = 0; j < names->len; ++j) {
            if (!sv_eq(operators[i].package, names->items[j])) continue;
            array_push(out, operators[i]);
            break;
        }
    }
}
