#include "fortran_lsp_outline.h"

#include "base/mem.h"

typedef struct TypeEntry {
    int id;
    FortranSourcePos pos;
} TypeEntry;

static bool is_module(FortranStmtKind kind) {
    return kind == FORTRAN_STMT_Module || kind == FORTRAN_STMT_Submodule;
}

static FortranOutlineKind outline_kind(FortranStmtKind kind) {
    if (is_module(kind)) return FORTRAN_OUTLINE_MODULE;
    if (kind == FORTRAN_STMT_Program || kind == FORTRAN_STMT_Interface) return FORTRAN_OUTLINE_NAMESPACE;
    if (kind == FORTRAN_STMT_DerivedType) return FORTRAN_OUTLINE_CLASS;
    return FORTRAN_OUTLINE_FUNCTION;
}

static StrView construct_detail(FortranStmtKind kind) {
    switch (kind) {
        case FORTRAN_STMT_Subroutine: return SV_LIT("subroutine");
        case FORTRAN_STMT_Function: return SV_LIT("function");
        case FORTRAN_STMT_Module: return SV_LIT("module");
        case FORTRAN_STMT_Submodule: return SV_LIT("submodule");
        case FORTRAN_STMT_DerivedType: return SV_LIT("type");
        case FORTRAN_STMT_Interface: return SV_LIT("interface");
        case FORTRAN_STMT_Program: return SV_LIT("program");
        default: return SV_LIT("");
    }
}

static FortranOutlineSymbol entity_symbol(FortranOutlineEntity entity, FortranOutlineKind kind, int parent) {
    return (FortranOutlineSymbol){
        entity.spelling, entity.type, kind, entity.pos, entity.end, entity.pos, entity.end, parent,
    };
}

void fortran_lsp_outline(const FortranOutlineSource *source, const FortranOutlineMemberGroup *groups, size_t count,
                         void (*emit)(void *ctx, const FortranOutlineSymbol *symbol), void *ctx) {
    int *outline_ids = xcalloc(source->construct_count, sizeof *outline_ids);
    ARRAY(TypeEntry) types = ARRAY_INIT;
    int next = 0;
    for (size_t i = 1; i < source->construct_count; i++) {
        outline_ids[i] = -1;
        FortranOutlineConstruct c = source->construct(source->ctx, i);
        if (!fortran_stmt_is_unit(c.kind) && c.kind != FORTRAN_STMT_DerivedType && c.kind != FORTRAN_STMT_Interface) {
            continue;
        }
        FortranOutlineStmt open = source->statement(source->ctx, c.open);
        if (c.kind == FORTRAN_STMT_Interface && !open.name.len) continue;
        FortranOutlineSymbol symbol = {
            .name = open.spelling.len ? open.spelling : open.name, .detail = construct_detail(c.kind),
            .kind = outline_kind(c.kind), .pos = {open.pos.line, 0},
            .end = c.close >= 0 ? source->statement(source->ctx, c.close).end
                                : (FortranSourcePos){source->line_count - 1, 0},
            .sel_pos = open.name_pos, .sel_end = open.name_end, .parent = -1,
        };
        if (!open.name.len) {
            symbol.name = c.kind == FORTRAN_STMT_Program ? SV_LIT("main program") : SV_LIT("block data");
            symbol.sel_pos = open.pos;
            symbol.sel_end = (FortranSourcePos){
                open.pos.line, open.end.line == open.pos.line ? open.end.col : open.pos.col + 1,
            };
        }
        int parent = c.parent;
        while (parent > 0 && outline_ids[parent] < 0) parent = source->construct(source->ctx, (size_t)parent).parent;
        if (parent > 0) symbol.parent = outline_ids[parent];
        if (symbol.kind == FORTRAN_OUTLINE_CLASS) {
            TypeEntry entry = {next, symbol.sel_pos};
            array_push(&types, entry);
        }
        outline_ids[i] = next++;
        emit(ctx, &symbol);
    }
    for (size_t i = 0; i < source->entity_count; i++) {
        FortranOutlineEntity entity = source->entity(source->ctx, (int)i);
        if (entity.scope <= 0) continue;
        FortranOutlineScope scope = source->scope(source->ctx, entity.scope);
        if (!is_module(scope.kind) ||
            (entity.kind != FORTRAN_OUTLINE_VARIABLE_ENTITY && entity.kind != FORTRAN_OUTLINE_PARAMETER_ENTITY)) continue;
        FortranOutlineKind kind = entity.kind == FORTRAN_OUTLINE_PARAMETER_ENTITY
                                      ? FORTRAN_OUTLINE_CONSTANT : FORTRAN_OUTLINE_VARIABLE;
        int parent = scope.construct > 0 ? outline_ids[scope.construct] : -1;
        FortranOutlineSymbol symbol = entity_symbol(entity, kind, parent);
        emit(ctx, &symbol);
    }
    for (size_t i = 0; i < count; i++) {
        FortranOutlineEntity owner = source->entity(source->ctx, groups[i].owner);
        int parent = -1;
        for (size_t k = 0; k < types.len; k++) {
            TypeEntry type = types.items[k];
            if (type.pos.line == owner.pos.line && type.pos.col == owner.pos.col) parent = type.id;
        }
        for (size_t j = 0; j < groups[i].count; j++) {
            FortranOutlineEntity member = source->entity(source->ctx, groups[i].members[j]);
            FortranOutlineKind kind = member.kind == FORTRAN_OUTLINE_BINDING_ENTITY
                                          ? FORTRAN_OUTLINE_METHOD : FORTRAN_OUTLINE_FIELD;
            FortranOutlineSymbol symbol = entity_symbol(member, kind, parent);
            emit(ctx, &symbol);
        }
    }
    array_free(&types);
    free(outline_ids);
}

typedef struct Fold {
    int start, end;
    bool comment;
} Fold;

static int compare_folds(const void *left, const void *right) {
    const Fold *a = left, *b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->end != b->end) return a->end > b->end ? -1 : 1;
    return (int)a->comment - (int)b->comment;
}

void fortran_lsp_folds(const FortranOutlineSource *source,
                       void (*emit)(void *ctx, int start, int end, bool comment), void *ctx) {
    ARRAY(Fold) folds = ARRAY_INIT;
    for (size_t i = 1; i < source->construct_count; i++) {
        FortranOutlineConstruct construct = source->construct(source->ctx, i);
        if (construct.close < 0 || construct.open < 0) continue;
        int a = source->statement(source->ctx, construct.open).pos.line;
        int b = source->statement(source->ctx, construct.close).pos.line;
        if (b > a) {
            Fold fold = {a, b, false};
            array_push(&folds, fold);
        }
    }
    int start = -1, last = -1;
    for (size_t i = 0; i < source->comment_count; i++) {
        int line = source->comment_line(source->ctx, i);
        if (start >= 0 && line == last + 1) {
            last = line;
            continue;
        }
        if (start >= 0 && last > start) {
            Fold fold = {start, last, true};
            array_push(&folds, fold);
        }
        start = last = line;
    }
    if (start >= 0 && last > start) {
        Fold fold = {start, last, true};
        array_push(&folds, fold);
    }
    if (folds.len > 1) qsort(folds.items, folds.len, sizeof *folds.items, compare_folds);
    for (size_t i = 0; i < folds.len; i++) {
        Fold fold = folds.items[i];
        emit(ctx, fold.start, fold.end, fold.comment);
    }
    array_free(&folds);
}
