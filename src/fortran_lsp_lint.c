#include "fortran_lsp_lint.h"

#include "base/map.h"
#include "base/mem.h"
#include "fortran_lsp_vocab.h"

typedef struct Lint {
    const FortranLintSource *source;
    void (*emit)(void *ctx, const FortranLintDiag *diag);
    void *ctx;
} Lint;

static bool is_intrinsic(StrView name) {
    if (FortranVocabFind(name.ptr, name.len)) return true;
    static const char *const extras[] = {
        "failed_images", "stopped_images", "image_status", "get_team", "team_number", "coshape",
    };
    for (size_t i = 0; i < sizeof extras / sizeof *extras; i++) {
        if (sv_eq_cstr(name, extras[i])) return true;
    }
    return false;
}

static void add(const Lint *lint, int line, int col, int end_col, int severity, StrView code,
                StrView message, bool unnecessary) {
    FortranLintDiag diag = {
        {line, col}, {line, end_col > col ? end_col : col + 1}, severity, code, message, unnecessary,
    };
    lint->emit(lint->ctx, &diag);
}

static void syntax(const Lint *lint) {
    const FortranLintSource *s = lint->source;
    for (size_t i = 0; i < s->diag_count; i++) {
        FortranLintDiag d = s->diag(s->ctx, i);
        if (d.end.line < d.pos.line || (d.end.line == d.pos.line && d.end.col <= d.pos.col)) {
            d.end = (FortranSourcePos){d.pos.line, d.pos.col + 1};
        }
        if (!d.code.len) d.code = SV_LIT("syntax-error");
        size_t at = sv_find(d.message, SV_LIT(" at (1)"), 0);
        Str message = STR_INIT;
        if (at != SV_NPOS) {
            str_append(&message, sv_sub(d.message, 0, at));
            str_append(&message, sv_tail(d.message, at + 7));
            d.message = str_view(&message);
        }
        lint->emit(lint->ctx, &d);
        str_free(&message);
    }
}

static int label_scope(const FortranLintSource *source, int scope) {
    while (scope > 0) {
        FortranLintScope record = source->scope(source->ctx, scope);
        if (record.kind != FORTRAN_STMT_Block) break;
        scope = record.parent;
    }
    return scope;
}

static void labels(const Lint *lint) {
    const FortranLintSource *s = lint->source;
    IntMap units;
    intmap_init(&units, sizeof(StrMap));
    for (size_t i = 0; i < s->stmt_count; i++) {
        FortranLintStmt stmt = s->stmt(s->ctx, (int)i);
        if (!stmt.label.len) continue;
        int scope = label_scope(s, stmt.scope);
        bool added;
        StrMap *map = intmap_put(&units, (uint64_t)(uint32_t)scope, &added);
        if (added) strmap_init(map, sizeof(bool));
        strmap_put(map, fortran_label_significant(stmt.label), NULL);
    }
    for (size_t i = 0; i < s->stmt_count; i++) {
        FortranLintStmt stmt = s->stmt(s->ctx, (int)i);
        if (!stmt.label_count) continue;
        int scope = label_scope(s, stmt.scope);
        const StrMap *map = intmap_get(&units, (uint64_t)(uint32_t)scope);
        for (size_t j = 0; j < stmt.label_count; j++) {
            FortranSourcePos pos;
            StrView label = s->label_ref(s->ctx, (int)i, j, &pos);
            if (map && strmap_has(map, label)) continue;
            Str message = str_printf("Label %.*s is never defined", (int)label.len, label.ptr);
            add(lint, pos.line, pos.col, pos.col + (int)label.len, 1, SV_LIT("undefined-label"), str_view(&message), false);
            str_free(&message);
        }
    }
    for (size_t i = 0; i < intmap_len(&units); i++) strmap_free(intmap_value_at(&units, i));
    intmap_free(&units);
}

static bool check_implicit(FortranStmtKind kind) {
    switch (kind) {
        case FORTRAN_STMT_Forall: case FORTRAN_STMT_ForallStmt: case FORTRAN_STMT_Do: case FORTRAN_STMT_Data:
        case FORTRAN_STMT_Io: case FORTRAN_STMT_Print: case FORTRAN_STMT_Unknown: case FORTRAN_STMT_Generic:
        case FORTRAN_STMT_Final: case FORTRAN_STMT_Procedure: case FORTRAN_STMT_TypeDecl: case FORTRAN_STMT_Import:
        case FORTRAN_STMT_Namelist: case FORTRAN_STMT_Allocate: case FORTRAN_STMT_Interface: case FORTRAN_STMT_Call:
        case FORTRAN_STMT_Attribute: case FORTRAN_STMT_Common: case FORTRAN_STMT_Equivalence:
        case FORTRAN_STMT_TypeGuard: case FORTRAN_STMT_RankGuard: case FORTRAN_STMT_Sync: case FORTRAN_STMT_Lock:
        case FORTRAN_STMT_Event: case FORTRAN_STMT_FailImage: case FORTRAN_STMT_FormTeam: case FORTRAN_STMT_Entry:
        case FORTRAN_STMT_Parameter:
            return false;
        default:
            return true;
    }
}

static void undeclared(const Lint *lint) {
    const FortranLintSource *s = lint->source;
    for (size_t i = 0; i < s->ref_count; i++) {
        FortranLintRef ref = s->ref(s->ctx, i);
        if (ref.symbol >= 0 || (ref.context != FORTRAN_REF_READ && ref.context != FORTRAN_REF_WRITE)) continue;
        FortranLintStmt stmt = s->stmt(s->ctx, ref.stmt);
        if (!stmt.scope) continue;
        FortranLintScope scope = s->scope(s->ctx, stmt.scope);
        if (!scope.implicit_none || scope.opaque_use || !check_implicit(stmt.kind) ||
            is_intrinsic(ref.name) || (scope.has_uses && s->has_args(s->ctx, &ref)) ||
            s->global_name(s->ctx, ref.name)) continue;
        Str message = str_printf("Symbol '%.*s' has no IMPLICIT type", (int)ref.name.len, ref.name.ptr);
        add(lint, ref.line, ref.col, ref.end_col, 1, SV_LIT("undeclared"), str_view(&message), false);
        str_free(&message);
    }
}

static void unused(const Lint *lint) {
    const FortranLintSource *s = lint->source;
    bool *used = xcalloc(s->symbol_count, sizeof *used);
    StrMap names;
    strmap_init(&names, sizeof(bool));
    for (size_t i = 0; i < s->ref_count; i++) {
        FortranLintRef ref = s->ref(s->ctx, i);
        if (ref.symbol >= 0) used[ref.symbol] = true;
        strmap_put(&names, ref.name, NULL);
    }
    for (size_t i = 0; i < s->symbol_count; i++) {
        FortranLintSymbol sym = s->symbol(s->ctx, i);
        if (!sym.variable || sym.scope <= 0 || used[i]) continue;
        FortranLintScope scope = s->scope(s->ctx, sym.scope);
        if (scope.kind != FORTRAN_STMT_Subroutine && scope.kind != FORTRAN_STMT_Function &&
            scope.kind != FORTRAN_STMT_Program && scope.kind != FORTRAN_STMT_ModuleProcedureUnit) continue;
        uint32_t exempt = FORTRAN_ATTR_SAVE | FORTRAN_ATTR_TARGET | FORTRAN_ATTR_VOLATILE | FORTRAN_ATTR_BIND |
                          FORTRAN_ATTR_EXTERNAL | FORTRAN_ATTR_INTRINSIC | FORTRAN_ATTR_PUBLIC | FORTRAN_ATTR_PRIVATE;
        if (scope.interface_body || sym.in_common || sym.equivalenced || !sym.declared ||
            (sym.attrs & exempt) || strmap_has(&names, sym.name)) continue;
        Str message = str_printf("Unused variable '%.*s' declared", (int)sym.name.len, sym.name.ptr);
        add(lint, sym.line, sym.col, sym.end_col, 2, SV_LIT("unused-variable"), str_view(&message), true);
        str_free(&message);
    }
    strmap_free(&names);
    free(used);
}

static bool code_after_limit(StrView line) {
    size_t first = 0;
    while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) first++;
    if (first < line.len && (line.ptr[first] == '!' || line.ptr[first] == '#')) return false;
    char quote = 0;
    for (size_t i = first; i < line.len; i++) {
        char c = line.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '!') {
            break;
        }
        if (i >= 132 && c != ' ' && c != '\t') return true;
    }
    return false;
}

static void line_lengths(const Lint *lint) {
    const FortranLintSource *s = lint->source;
    IntMap inactive;
    intmap_init(&inactive, sizeof(bool));
    for (size_t i = 0; i < s->inactive_count; i++) intmap_put(&inactive, (uint64_t)(uint32_t)s->inactive_lines[i], NULL);
    for (size_t i = 0; i < s->line_count; i++) {
        StrView line = s->line(s->ctx, i);
        if (line.len > 132 && !intmap_has(&inactive, i) && code_after_limit(line)) {
            add(lint, (int)i, 132, (int)line.len, 2, SV_LIT("line-too-long"),
                SV_LIT("Line longer than 132 characters (gfortran truncates it; -ffree-line-length-none allows it)"), false);
        }
    }
    intmap_free(&inactive);
}

void fortran_lint_run(const FortranLintSource *source, void (*emit)(void *ctx, const FortranLintDiag *diag), void *ctx) {
    Lint lint = {source, emit, ctx};
    if (source->diag_count) {
        syntax(&lint);
        return;
    }
    if (source->blind) return;
    labels(&lint);
    undeclared(&lint);
    unused(&lint);
    if (!source->fixed) line_lengths(&lint);
}
