#include "crystal_lsp_diagnostics.h"

#include <ctype.h>

static StrView parent_directory(StrView path) {
    size_t slash = sv_rfind_char(path, '/');
    if (slash == SV_NPOS) return SV_LIT(".");
    return sv_sub(path, 0, slash ? slash : 1);
}

static bool require_resolves(StrView dir, StrView req, const CrystalDiagOps* ops, Str* scratch) {
    str_clear(scratch);
    str_append(scratch, dir);
    str_push(scratch, '/');
    str_append(scratch, req);
    if (sv_ends_with(req, SV_LIT("/*"))) {
        str_truncate(scratch, scratch->len - 2);
        return ops->directory(scratch->ptr);
    }
    if (sv_ends_with(req, SV_LIT("/**"))) {
        str_truncate(scratch, scratch->len - 3);
        return ops->directory(scratch->ptr);
    }
    if (req.len > 3 && sv_ends_with(req, SV_LIT(".cr")))
        return ops->exists(scratch->ptr) && !ops->directory(scratch->ptr);

    str_append(scratch, SV_LIT(".cr"));
    if (ops->exists(scratch->ptr)) return true;
    str_truncate(scratch, scratch->len - 3);
    size_t slash = sv_rfind_char(req, '/');
    str_push(scratch, '/');
    str_append(scratch, slash == SV_NPOS ? req : sv_sub(req, slash + 1, req.len));
    str_append(scratch, SV_LIT(".cr"));
    return ops->exists(scratch->ptr);
}

static CrystalDiagRange error_range(CrystalDiagInput input, const CrystalDiagOps* ops, void* context) {
    int line = input.error_line;
    int col = input.error_col;
    int end = col;
    if (line >= 0 && (size_t)line < input.line_count && col >= 0) {
        StrView text = ops->line(context, (size_t)line);
        while ((size_t)end < text.len && (isalnum((unsigned char)text.ptr[end]) || text.ptr[end] == '_')) ++end;
        if (end == col && (size_t)col < text.len) ++end;
    }
    return (CrystalDiagRange){line, col, line, end};
}

static bool local_maybe_used_by_macro(int scope, size_t count, const CrystalDiagOps* ops, void* context) {
    for (int index = scope; index >= 0;) {
        CrystalDiagScope current = ops->scope(context, (size_t)index);
        if (current.has_macro) return true;
        if (!current.closure) break;
        index = current.parent;
    }
    for (size_t i = 0; i < count; ++i) {
        CrystalDiagScope current = ops->scope(context, i);
        if (!current.has_macro) continue;
        for (int parent = current.parent; parent >= 0; parent = ops->scope(context, (size_t)parent).parent) {
            if (parent == scope) return true;
        }
    }
    return false;
}

static void emit_unused(CrystalDiagLocal local, const CrystalDiagOps* ops, void* context, Str* message) {
    StrView name = local.site.text;
    CrystalDiagnostic d = {local.site.range, CRYSTAL_DIAG_HINT, SV_LIT("unused-variable"), {0}, true};
    str_clear(message);
    if (local.block_parameter || local.parameter) {
        if (!local.block_parameter && local.abstract_owner) return;
        d.code = local.block_parameter ? SV_LIT("unused-block-parameter") : SV_LIT("unused-argument");
        str_append(message, local.block_parameter ? SV_LIT("Unused block parameter '") : SV_LIT("Unused argument '"));
        str_append(message, name);
        str_append(message, SV_LIT("' (name it _"));
        str_append(message, name);
        str_append(message, local.block_parameter ? SV_LIT(" or _ to say so)") : SV_LIT(" to say so)"));
    } else if (local.bind_kind == 0) {
        d.severity = CRYSTAL_DIAG_WARNING;
        str_append(message, SV_LIT("Useless assignment to variable '"));
        str_append(message, name);
        str_push(message, '\'');
    } else {
        str_append(message, SV_LIT("Variable '"));
        str_append(message, name);
        str_append(message, SV_LIT("' is never read"));
    }
    d.message = str_view(message);
    ops->emit(context, d);
}

void crystal_lsp_diagnostics(CrystalDiagInput input, StrView path, const CrystalDiagOps* ops, void* context) {
    for (size_t i = 0; i < input.warning_count; ++i) {
        CrystalDiagSite site = ops->warning(context, i);
        ops->emit(context, (CrystalDiagnostic){site.range, CRYSTAL_DIAG_WARNING, SV_LIT("parser-warning"), site.text, false});
    }
    if (!input.parsed) {
        ops->emit(context, (CrystalDiagnostic){error_range(input, ops, context), CRYSTAL_DIAG_ERROR,
                                              SV_LIT("syntax"), input.error, false});
        return;
    }

    Str message = {0};
    for (size_t i = 0; i < input.local_count; ++i) {
        CrystalDiagLocal local = ops->local(context, i);
        StrView name = local.site.text;
        if (local.reads > 0 || !name.len || name.ptr[0] == '_' || name.ptr[0] == '$') continue;
        if (!local_maybe_used_by_macro(local.scope, input.scope_count, ops, context))
            emit_unused(local, ops, context, &message);
    }
    for (size_t i = 0; i < input.shadow_count; ++i) {
        CrystalDiagSite site = ops->shadow(context, i);
        str_clear(&message);
        str_append(&message, SV_LIT("Block parameter '"));
        str_append(&message, site.text);
        str_append(&message, SV_LIT("' shadows the local variable of the same name"));
        ops->emit(context, (CrystalDiagnostic){site.range, CRYSTAL_DIAG_HINT, SV_LIT("shadowed-variable"),
                                              str_view(&message), false});
    }
    for (size_t i = 0; i < input.unreachable_count; ++i) {
        ops->emit(context, (CrystalDiagnostic){ops->unreachable(context, i), CRYSTAL_DIAG_WARNING,
                                              SV_LIT("unreachable-code"), SV_LIT("Unreachable code"), true});
    }
    if (sv_starts_with(path, SV_LIT("/"))) {
        StrView dir = parent_directory(path);
        for (size_t i = 0; i < input.require_count; ++i) {
            CrystalDiagSite site = ops->require_site(context, i);
            if (!sv_starts_with(site.text, SV_LIT("./")) && !sv_starts_with(site.text, SV_LIT("../"))) continue;
            if (require_resolves(dir, site.text, ops, &message)) continue;
            str_clear(&message);
            str_append(&message, SV_LIT("can't find file '"));
            str_append(&message, site.text);
            str_append(&message, SV_LIT("' relative to '"));
            str_append(&message, dir);
            str_push(&message, '\'');
            ops->emit(context, (CrystalDiagnostic){site.range, CRYSTAL_DIAG_ERROR, SV_LIT("require-not-found"),
                                                  str_view(&message), false});
        }
    }
    str_free(&message);
}

void crystal_lsp_format_diagnostic(Str* out, StrView path, CrystalDiagnostic diagnostic) {
    const char* severity = "info";
    switch (diagnostic.severity) {
    case CRYSTAL_DIAG_ERROR: severity = "error"; break;
    case CRYSTAL_DIAG_WARNING: severity = "warning"; break;
    case CRYSTAL_DIAG_HINT: severity = "hint"; break;
    default: break;
    }
    str_append(out, path);
    str_appendf(out, ":%d:%d: %s: ", diagnostic.range.start_line + 1, diagnostic.range.start_col + 1, severity);
    str_append(out, diagnostic.message);
    str_append(out, SV_LIT(" ["));
    str_append(out, diagnostic.code);
    str_push(out, ']');
}

bool crystal_lsp_diagnostic_fails(CrystalDiagSeverity severity) {
    return severity == CRYSTAL_DIAG_ERROR || severity == CRYSTAL_DIAG_WARNING;
}
