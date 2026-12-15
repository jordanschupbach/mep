#include "fortran_parse_structure.h"

#include "base/mem.h"
#include "base/map.h"

typedef enum Phase { PHASE_USE, PHASE_IMPORT, PHASE_IMPLICIT, PHASE_SPEC, PHASE_EXEC, PHASE_CONTAINS } Phase;

typedef struct Frame {
    int construct;
    FortranStmtKind kind;
    Phase phase;
    StrView name, do_label;
    bool implicit_program, saw_else, saw_case;
    StrMap arrays;
} Frame;

struct FortranStructure {
    ARRAY(Frame) stack;
    ARRAY(FortranConstruct) constructs;
    FortranStructureDiag diag;
    void *ctx;
    bool unresolved_include;
};

FortranStructure *fortran_structure_create(bool unresolved_include, FortranStructureDiag diag, void *ctx) {
    FortranStructure *state = xcalloc(1, sizeof *state);
    state->unresolved_include = unresolved_include;
    state->diag = diag;
    state->ctx = ctx;
    FortranConstruct root = {.open = 0, .close = -1, .contains = -1, .parent = -1};
    array_push(&state->constructs, root);
    return state;
}

static void diagnose(FortranStructure *state, const FortranStructureStmt *st, FortranSourcePos pos,
                     const char *message) {
    if (state->unresolved_include) return;
    FortranSourcePos end = pos.line == st->end.line && pos.col < st->end.col
                              ? st->end : (FortranSourcePos){pos.line, pos.col + 1};
    state->diag(state->ctx, pos, end, sv_from_cstr(message));
}

static void unexpected(FortranStructure *state, const FortranStructureStmt *st, const char *what) {
    Str message = str_printf("Unexpected %s statement at (1)", what);
    diagnose(state, st, st->pos, str_cstr(&message));
    str_free(&message);
}

static int current_construct(const FortranStructure *state) {
    return state->stack.len ? array_last(&state->stack).construct : 0;
}

static void open_construct(FortranStructure *state, FortranStmtKind kind, int index, StrView name) {
    FortranConstruct construct = {.kind = kind, .open = index, .close = -1, .contains = -1,
                                  .parent = current_construct(state)};
    int id = (int)state->constructs.len;
    array_push(&state->constructs, construct);
    FortranConstructIds *children = &state->constructs.items[construct.parent].children;
    array_push(children, id);
    Frame frame = {.construct = id, .kind = kind, .name = name};
    strmap_init(&frame.arrays, sizeof(bool));
    array_push(&state->stack, frame);
}

static void discard_frame(FortranStructure *state) {
    strmap_free(&array_last(&state->stack).arrays);
    state->stack.len--;
}

static void close_construct(FortranStructure *state, int index) {
    state->constructs.items[current_construct(state)].close = index;
    discard_frame(state);
}

static Frame *unit_frame(FortranStructure *state) {
    for (size_t i = state->stack.len; i-- > 0;) {
        Frame *frame = &state->stack.items[i];
        FortranStmtKind kind = frame->kind;
        if (fortran_stmt_is_unit(kind) || kind == FORTRAN_STMT_Interface || kind == FORTRAN_STMT_DerivedType ||
            kind == FORTRAN_STMT_Block) return frame;
    }
    return NULL;
}

static void terminate_do(FortranStructure *state, const FortranStructureStmt *st, int index) {
    if (!st->label.len) return;
    StrView label = fortran_label_significant(st->label);
    while (state->stack.len && array_last(&state->stack).kind == FORTRAN_STMT_Do &&
           sv_eq(array_last(&state->stack).do_label, label)) close_construct(state, index);
}

static void end_statement(FortranStructure *state, const FortranStructureStmt *st, int index) {
    if (!state->stack.len) return;  // a bare END is a whole (empty) main program
    const Frame *top = &array_last(&state->stack);
    StrView of = st->end_of;
    bool unit = fortran_stmt_is_unit(top->kind);
    bool match = sv_eq_cstr(of, fortran_stmt_end_word(top->kind)) || (!of.len && unit);
    if (top->kind == FORTRAN_STMT_ModuleProcedureUnit &&
        (sv_eq_cstr(of, "function") || sv_eq_cstr(of, "subroutine"))) match = true;
    const char *end_name = fortran_stmt_end_name(top->kind);
    if (!match) {
        Str message = str_printf("Expecting %s statement at (1)", end_name);
        diagnose(state, st, st->pos, str_cstr(&message));
        str_free(&message);
        // Recover at an enclosing unit to limit cascading errors.
        if (!of.len || sv_eq_cstr(of, "subroutine") || sv_eq_cstr(of, "function") ||
            sv_eq_cstr(of, "program") || sv_eq_cstr(of, "module")) {
            for (size_t i = state->stack.len; i-- > 0;) {
                FortranStmtKind kind = state->stack.items[i].kind;
                if (fortran_stmt_is_unit(kind) && (!of.len || sv_eq_cstr(of, fortran_stmt_end_word(kind)))) {
                    while (state->stack.len > i) close_construct(state, index);
                    break;
                }
            }
        }
        return;
    }

    Str message = {0};
    FortranSourcePos pos = st->name_pos;
    bool type_or_interface = top->kind == FORTRAN_STMT_DerivedType || top->kind == FORTRAN_STMT_Interface;
    if (st->name.len) {
        if (!top->name.len && !unit && !type_or_interface) {
            message = str_printf("Syntax error in %s statement at (1)", end_name);
        } else if (top->name.len && !sv_eq(st->name, top->name) && top->kind != FORTRAN_STMT_Interface) {
            message = str_printf("Expected label '%.*s' for %s statement at (1)",
                                 (int)top->name.len, top->name.ptr, end_name);
        }
    } else if (!unit && top->name.len && !type_or_interface && top->kind != FORTRAN_STMT_Enum) {
        pos = st->pos;
        message = str_printf("Expected block name of '%.*s' in %s statement at (1)",
                             (int)top->name.len, top->name.ptr, end_name);
    }
    if (message.len) diagnose(state, st, pos, str_cstr(&message));
    str_free(&message);
    close_construct(state, index);
    terminate_do(state, st, index);
}

static void statement(FortranStructure *state, FortranStructureStmt *st, int si) {
    FortranStmtKind k = st->kind;
    if (k == FORTRAN_STMT_Unknown && st->token_count == 0) return;
    // `module procedure a` inside an interface block lists, it does not open
    if (k == FORTRAN_STMT_ModuleProcedureUnit && state->stack.len && array_last(&state->stack).kind == FORTRAN_STMT_Interface) {
        st->kind = FORTRAN_STMT_ModuleProcedureList;
        return;
    }
    // Program units at file level (or after CONTAINS / in an interface body)
    if (fortran_stmt_is_unit(k)) {
        Frame *u = unit_frame(state);
        bool ok = !state->stack.len || (u && u == &array_last(&state->stack) &&
                                     ((fortran_stmt_is_unit(u->kind) && u->phase == PHASE_CONTAINS) ||
                                      u->kind == FORTRAN_STMT_Interface));
        if (k == FORTRAN_STMT_Program || k == FORTRAN_STMT_Module || k == FORTRAN_STMT_Submodule || k == FORTRAN_STMT_BlockData) {
            if (state->stack.len) {
                // gfortran: a module/program inside another unit means the outer one never ended
                unexpected(state, st, fortran_stmt_name(k));
                return;
            }
        } else if (!ok) {
            if (state->stack.len) unexpected(state, st, fortran_stmt_name(k));
            return;
        }
        open_construct(state, k, si, st->name);
        return;
    }
    if (k == FORTRAN_STMT_End) {
        end_statement(state, st, si);
        return;
    }
    if (k == FORTRAN_STMT_Include) return;  // the reader does not open included files
    // Anything else at file level starts a main program without a PROGRAM statement.
    if (!state->stack.len) {
        open_construct(state, FORTRAN_STMT_Program, si, (StrView){0});
        array_last(&state->stack).implicit_program = true;
    }
    Frame *u = unit_frame(state);
    Frame *top = &array_last(&state->stack);
    // Inside a derived type / interface body / enum
    if (top->kind == FORTRAN_STMT_DerivedType) {
        if (k == FORTRAN_STMT_Contains) {
            top->phase = PHASE_CONTAINS;
        }
        return;  // components, bindings: not checked
    }
    if (top->kind == FORTRAN_STMT_Interface) {
        if (k == FORTRAN_STMT_ModuleProcedureList || k == FORTRAN_STMT_Procedure) return;
        diagnose(state, st, st->pos, k == FORTRAN_STMT_TypeDecl
                                     ? "Unexpected data declaration statement in INTERFACE block at (1)"
                                     : "Unexpected  statement in INTERFACE block at (1)");
        return;
    }
    if (top->kind == FORTRAN_STMT_Enum) {
        if (k != FORTRAN_STMT_Enumerator) diagnose(state, st, st->pos, "Unexpected statement in ENUM block at (1)");
        return;
    }
    // `f(x, y) = expr` before the first executable statement: a statement function
    if (k == FORTRAN_STMT_Assignment && u && fortran_stmt_is_unit(u->kind) && u->phase < PHASE_EXEC && top == u) {
        size_t j = st->first + 1;
        bool sf = j < st->token_count && sv_eq_cstr(st->tokens[j].text, "(");
        for (j++; sf && j < st->token_count; j += 2) {
            if (!st->tokens[j].name && !(sv_eq_cstr(st->tokens[j].text, ")") && j == st->first + 2)) sf = false;
            else if (sv_eq_cstr(st->tokens[j].text, ")")) break;
            else if (j + 1 < st->token_count && sv_eq_cstr(st->tokens[j + 1].text, ")")) {
                j++;
                break;
            } else if (j + 1 >= st->token_count || !sv_eq_cstr(st->tokens[j + 1].text, ",")) sf = false;
        }
        if (sf && j + 1 < st->token_count && sv_eq_cstr(st->tokens[j + 1].text, "=") && !strmap_has(&u->arrays, st->tokens[st->first].lower)) {
            st->kind = k = FORTRAN_STMT_StatementFunction;
        }
    }
    if (u && (k == FORTRAN_STMT_TypeDecl || k == FORTRAN_STMT_Attribute || k == FORTRAN_STMT_Common)) {
        for (size_t i = 0; i < st->array_count; i++) strmap_put(&u->arrays, st->arrays[i], NULL);
    }
    // phases
    bool spec = k == FORTRAN_STMT_Use || k == FORTRAN_STMT_Import || k == FORTRAN_STMT_Implicit || k == FORTRAN_STMT_TypeDecl ||
                k == FORTRAN_STMT_DerivedType || k == FORTRAN_STMT_Procedure || k == FORTRAN_STMT_Interface ||
                k == FORTRAN_STMT_Parameter || k == FORTRAN_STMT_Common || k == FORTRAN_STMT_Equivalence ||
                k == FORTRAN_STMT_Namelist || k == FORTRAN_STMT_Attribute || k == FORTRAN_STMT_Enum ||
                k == FORTRAN_STMT_StatementFunction || k == FORTRAN_STMT_Generic;
    bool anywhere = k == FORTRAN_STMT_Format || k == FORTRAN_STMT_Entry || k == FORTRAN_STMT_Data || k == FORTRAN_STMT_Include ||
                    k == FORTRAN_STMT_Unknown;
    if (u && u->phase == PHASE_CONTAINS && k != FORTRAN_STMT_Contains) {
        if (k == FORTRAN_STMT_TypeDecl) diagnose(state, st, st->pos, "Unexpected data declaration statement in CONTAINS section at (1)");
        else if (k == FORTRAN_STMT_Use) diagnose(state, st, st->pos, "Unexpected USE statement in CONTAINS section at (1)");
        else if (k == FORTRAN_STMT_Assignment) diagnose(state, st, st->pos, "Unexpected assignment statement in CONTAINS section at (1)");
        else if (!anywhere) diagnose(state, st, st->pos, "Unexpected statement in CONTAINS section at (1)");
        return;
    }
    if (u && spec) {
        bool in_block_construct = top != u && !fortran_stmt_is_unit(top->kind);
        if (k == FORTRAN_STMT_Use) {
            if (u->phase > PHASE_USE && !in_block_construct) diagnose(state, st, st->pos, "Unexpected USE statement at (1)");
        } else if (k == FORTRAN_STMT_Implicit) {
            if (u->phase > PHASE_IMPLICIT) {
                diagnose(state, st, st->pos, "Unexpected IMPLICIT statement at (1)");
            } else {
                u->phase = PHASE_IMPLICIT;
            }
        } else if (k == FORTRAN_STMT_Import) {
            if (u->phase < PHASE_IMPORT) u->phase = PHASE_IMPORT;
        } else if (u->phase == PHASE_EXEC || in_block_construct) {
            if (k == FORTRAN_STMT_TypeDecl) diagnose(state, st, st->pos, "Unexpected data declaration statement at (1)");
        } else {
            u->phase = PHASE_SPEC;
        }
    }
    if (k == FORTRAN_STMT_Contains) {
        if (!u || !fortran_stmt_is_unit(u->kind) || top != u) {
            diagnose(state, st, st->pos, "Unexpected CONTAINS statement at (1)");
            return;
        }
        u->phase = PHASE_CONTAINS;
        state->constructs.items[u->construct].contains = si;
        return;
    }
    if (!spec && !anywhere && u && fortran_stmt_is_unit(u->kind)) {
        if (u->kind == FORTRAN_STMT_Module || u->kind == FORTRAN_STMT_Submodule || u->kind == FORTRAN_STMT_BlockData) {
            unexpected(state, st, k == FORTRAN_STMT_Assignment ? "assignment" : "executable");
            return;
        }
        u->phase = PHASE_EXEC;
    }
    // block constructs
    switch (k) {
        case FORTRAN_STMT_If:
        case FORTRAN_STMT_SelectCase:
        case FORTRAN_STMT_SelectType:
        case FORTRAN_STMT_SelectRank:
        case FORTRAN_STMT_Where:
        case FORTRAN_STMT_Forall:
        case FORTRAN_STMT_Associate:
        case FORTRAN_STMT_Critical:
        case FORTRAN_STMT_ChangeTeam:
        case FORTRAN_STMT_Interface:
        case FORTRAN_STMT_Enum:
        case FORTRAN_STMT_DerivedType:
            open_construct(state, k, si, k == FORTRAN_STMT_DerivedType || k == FORTRAN_STMT_Interface ? st->name : st->construct);
            return;
        case FORTRAN_STMT_Block:
            open_construct(state, k, si, st->construct);
            return;
        case FORTRAN_STMT_Do:
            open_construct(state, k, si, st->construct);
            array_last(&state->stack).do_label = st->do_label;
            return;
        case FORTRAN_STMT_ElseIf:
        case FORTRAN_STMT_Else:
            if (top->kind != FORTRAN_STMT_If) {
                diagnose(state, st, st->pos, k == FORTRAN_STMT_Else ? "Unexpected ELSE statement at (1)"
                                                     : "Unexpected ELSE IF statement at (1)");
                return;
            }
            if (top->saw_else) {
                diagnose(state, st, st->pos, k == FORTRAN_STMT_Else ? "Duplicate ELSE statements at (1) and (2)"
                                                     : "ELSE IF statement at (1) cannot follow ELSE statement at (2)");
                return;
            }
            if (k == FORTRAN_STMT_Else) top->saw_else = true;
            break;
        case FORTRAN_STMT_ElseWhere:
            if (top->kind != FORTRAN_STMT_Where) diagnose(state, st, st->pos, "Unexpected ELSEWHERE statement at (1)");
            break;
        case FORTRAN_STMT_Case:
            if (top->kind != FORTRAN_STMT_SelectCase) diagnose(state, st, st->pos, "Unexpected CASE statement at (1)");
            top->saw_case = true;
            break;
        case FORTRAN_STMT_TypeGuard:
            if (top->kind != FORTRAN_STMT_SelectType) diagnose(state, st, st->pos, "Unexpected TYPE IS statement at (1)");
            top->saw_case = true;
            break;
        case FORTRAN_STMT_RankGuard:
            if (top->kind != FORTRAN_STMT_SelectRank) diagnose(state, st, st->pos, "Unexpected RANK statement at (1)");
            top->saw_case = true;
            break;
        default:
            if ((top->kind == FORTRAN_STMT_SelectCase || top->kind == FORTRAN_STMT_SelectType ||
                 top->kind == FORTRAN_STMT_SelectRank) && !top->saw_case) {
                diagnose(state, st, st->pos,
                     top->kind == FORTRAN_STMT_SelectCase
                         ? "Expected a CASE or END SELECT statement following SELECT CASE at (1)"
                         : top->kind == FORTRAN_STMT_SelectType
                               ? "Expected TYPE IS, CLASS IS or END SELECT statement following SELECT TYPE at (1)"
                               : "Expected RANK or RANK DEFAULT following SELECT RANK at (1)");
                return;
            }
            break;
    }
    terminate_do(state, st, si);
}


FortranStmtKind fortran_structure_step(FortranStructure *state, const FortranStructureStmt *stmt, int index,
                                       int *construct) {
    int before = current_construct(state);
    FortranStructureStmt parsed = *stmt;
    statement(state, &parsed, index);
    // END belongs to the construct it closes.
    *construct = parsed.kind == FORTRAN_STMT_End ? before : current_construct(state);
    return parsed.kind;
}

void fortran_structure_finish(FortranStructure *state, int count, FortranSourcePos end) {
    if (!state->stack.len || state->unresolved_include) return;
    const Frame *top = &array_last(&state->stack);
    // A file containing only declarations may be an include fragment.
    if (state->stack.len == 1 && top->implicit_program && top->phase < PHASE_EXEC) return;
    state->diag(state->ctx, end, end, SV_LIT("Unexpected end of file"));
    state->constructs.items[0].close = count - 1;
}

const FortranConstruct *fortran_structure_constructs(const FortranStructure *state, size_t *count) {
    *count = state->constructs.len;
    return state->constructs.items;
}

void fortran_structure_destroy(FortranStructure *state) {
    while (state->stack.len) discard_frame(state);
    array_free(&state->stack);
    for (size_t i = 0; i < state->constructs.len; i++) array_free(&state->constructs.items[i].children);
    array_free(&state->constructs);
    free(state);
}
