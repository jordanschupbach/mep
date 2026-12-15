#include "fortran_parse_pass.h"

static bool keep_failed_header(FortranStmtKind kind) {
    return kind == FORTRAN_STMT_Do || kind == FORTRAN_STMT_If ||
           kind == FORTRAN_STMT_SelectCase || kind == FORTRAN_STMT_End;
}

void fortran_statement_pass(size_t count, bool unresolved_include, const FortranStatementPassOps *ops, void *ctx) {
    for (size_t i = 0; i < count; i++) {
        FortranStatementInput input = ops->input(ctx, i);
        if (!input.token_count) {
            if (input.label.len) {
                FortranSourcePos end = input.label_pos;
                end.col += (int)input.label.len;
                ops->diagnostic(ctx, input.label_pos, end, SV_LIT("Statement label without statement at (1)"));
            }
            continue;
        }
        FortranStatementFailure failure = {0};
        if (!ops->parse(ctx, i, unresolved_include, &failure)) {
            FortranSourcePos end = failure.pos;
            end.col++;
            ops->diagnostic(ctx, failure.pos, end, str_view(&failure.message));
            if (!keep_failed_header(failure.kind)) ops->discard(ctx, i);
        }
        str_free(&failure.message);
    }

    FortranStructure *structure = fortran_structure_create(unresolved_include, ops->diagnostic, ctx);
    FortranSourcePos end = {0};
    for (size_t i = 0; i < count; i++) {
        FortranStructureStmt view = ops->structure_view(ctx, i);
        int construct;
        FortranStmtKind kind = fortran_structure_step(structure, &view, (int)i, &construct);
        ops->structure_result(ctx, i, kind, construct);
        end = view.end;
    }
    fortran_structure_finish(structure, (int)count, end);
    size_t construct_count;
    const FortranConstruct *constructs = fortran_structure_constructs(structure, &construct_count);
    ops->constructs(ctx, constructs, construct_count);
    fortran_structure_destroy(structure);
}
