#include "fortran_lsp_decl.h"
#include "fortran_parse_token_access.h"

int fortran_declaration_end(FortranSourcePos start, FortranSourcePos end, StrView name) {
    return end.line == start.line ? end.col : start.col + (int)name.len;
}

bool fortran_declaration_replaces(bool existing_placeholder, bool incoming_placeholder) {
    return existing_placeholder && !incoming_placeholder;
}

FortranDeclarationSite fortran_declaration_site(StrView name, StrView spelling, FortranSymbolKind kind,
                                                 FortranSourcePos start, FortranSourcePos end,
                                                 int stmt, bool placeholder) {
    return (FortranDeclarationSite){spelling.len ? spelling : name, start,
                                   fortran_declaration_end(start, end, name), stmt, kind, placeholder};
}

FortranSymbolKind fortran_unit_symbol_kind(FortranStmtKind kind) {
    switch (kind) {
        case FORTRAN_STMT_Function:
        case FORTRAN_STMT_ModuleProcedureUnit: return FORTRAN_SYMBOL_FUNCTION;
        case FORTRAN_STMT_Subroutine: return FORTRAN_SYMBOL_SUBROUTINE;
        case FORTRAN_STMT_Program: return FORTRAN_SYMBOL_PROGRAM;
        default: return FORTRAN_SYMBOL_MODULE;
    }
}

FortranSymbolKind fortran_entity_symbol_kind(FortranStmtKind stmt, StrView type, uint32_t attrs) {
    if (stmt == FORTRAN_STMT_Procedure || sv_starts_with(type, SV_LIT("procedure"))) return FORTRAN_SYMBOL_FUNCTION;
    return (attrs & FORTRAN_ATTR_PARAMETER) ? FORTRAN_SYMBOL_PARAMETER : FORTRAN_SYMBOL_VARIABLE;
}

FortranSymbolKind fortran_component_symbol_kind(FortranStmtKind stmt, StrView type, bool after_contains) {
    return stmt == FORTRAN_STMT_Procedure || (after_contains && sv_starts_with(type, SV_LIT("procedure")))
               ? FORTRAN_SYMBOL_BINDING : FORTRAN_SYMBOL_COMPONENT;
}

void fortran_declare_typed(FortranDeclaredSymbol *symbol, FortranSymbolKind kind, uint32_t attrs, bool array,
                           int stmt, FortranSourcePos start, FortranSourcePos end, StrView name) {
    if (symbol->stmt < 0 && (symbol->kind == FORTRAN_SYMBOL_DUMMY || symbol->kind == FORTRAN_SYMBOL_RESULT)) {
        symbol->stmt = stmt;
        symbol->decl_line = start.line;
        symbol->decl_end = fortran_declaration_end(start, end, name);
    }
    if (symbol->kind == FORTRAN_SYMBOL_VARIABLE && kind == FORTRAN_SYMBOL_PARAMETER) symbol->kind = kind;
    symbol->attrs |= attrs;
    symbol->array = symbol->array || array || (attrs & FORTRAN_ATTR_DIMENSION);
    symbol->declared = true;
    if ((attrs & FORTRAN_ATTR_EXTERNAL) && symbol->kind == FORTRAN_SYMBOL_VARIABLE) symbol->kind = FORTRAN_SYMBOL_FUNCTION;
}

void fortran_declare_attribute(FortranDeclaredSymbol *symbol, FortranStmtKind stmt, StrView word, bool array) {
    if (stmt == FORTRAN_STMT_Common) symbol->in_common = true;
    if (array) symbol->array = true;
    if (sv_eq_cstr(word, "public")) symbol->attrs |= FORTRAN_ATTR_PUBLIC;
    else if (sv_eq_cstr(word, "private")) symbol->attrs |= FORTRAN_ATTR_PRIVATE;
    else if (sv_eq_cstr(word, "external")) {
        if (symbol->kind == FORTRAN_SYMBOL_VARIABLE) symbol->kind = FORTRAN_SYMBOL_FUNCTION;
        symbol->attrs |= FORTRAN_ATTR_EXTERNAL;
    } else if (sv_eq_cstr(word, "intrinsic")) symbol->attrs |= FORTRAN_ATTR_INTRINSIC;
    else if (sv_eq_cstr(word, "parameter")) symbol->kind = FORTRAN_SYMBOL_PARAMETER;
}

FortranUsePolicy fortran_declare_use(StrView module, bool known, bool only, bool explicit_intrinsic) {
    static const char *const intrinsic_modules[] = {
        "iso_c_binding", "iso_fortran_env", "ieee_arithmetic", "ieee_exceptions", "ieee_features",
        "omp_lib", "omp_lib_kinds", "openacc", "mpi", "mpi_f08",
    };
    bool intrinsic = false;
    for (size_t i = 0; i < sizeof intrinsic_modules / sizeof *intrinsic_modules; i++) {
        if (sv_eq_cstr(module, intrinsic_modules[i])) {
            intrinsic = true;
            break;
        }
    }
    bool vocabulary = intrinsic && (sv_starts_with(module, SV_LIT("iso")) || sv_starts_with(module, SV_LIT("ieee")));
    bool mpi = sv_eq_cstr(module, "mpi") || sv_eq_cstr(module, "mpi_f08");
    return (FortranUsePolicy){!known && !only && !vocabulary, !known && !explicit_intrinsic && (!intrinsic || mpi)};
}

FortranBindingDetails fortran_binding_details(FortranExprTokens tokens, size_t start,
                                              FortranSourcePos pos, StrView name) {
    FortranBindingDetails binding = {0};
    size_t separator = start;
    while (separator < tokens.count && !sv_eq_cstr(fortran_token_at(tokens, separator).text, "::")) separator++;
    size_t attrs_end = separator == tokens.count ? start + 1 : separator;
    for (size_t i = start + 1; i < attrs_end; i++) {
        if (fortran_token_is_keyword(tokens, i, "nopass")) binding.pass = SV_LIT("-");
        else if (fortran_token_is_keyword(tokens, i, "deferred")) binding.deferred = true;
        else if (fortran_token_is_keyword(tokens, i, "pass") && i + 2 < attrs_end &&
                 sv_eq_cstr(fortran_token_at(tokens, i + 1).text, "(") && fortran_token_is_name(tokens, i + 2)) {
            binding.pass = fortran_token_at(tokens, i + 2).lower;
        }
    }
    if (tokens.count > start + 3 && sv_eq_cstr(fortran_token_at(tokens, start).lower, "procedure") &&
        sv_eq_cstr(fortran_token_at(tokens, start + 1).text, "(") && fortran_token_is_name(tokens, start + 2)) {
        binding.target = fortran_token_at(tokens, start + 2).lower;
    }
    for (size_t i = separator == tokens.count ? start : separator; i < tokens.count; i++) {
        FortranSourcePos at = fortran_token_at(tokens, i).pos;
        if (at.line == pos.line && at.col == pos.col) {
            if (sv_eq_cstr(fortran_token_at(tokens, i + 1).text, "=>") && fortran_token_is_name(tokens, i + 2)) {
                binding.target = fortran_token_at(tokens, i + 2).lower;
            }
            break;
        }
    }
    if (!binding.target.len) binding.target = name;
    return binding;
}

static FortranSpecialEntity token_entity(FortranExprTokens tokens, size_t index) {
    FortranExprToken t = fortran_token_at(tokens, index);
    return (FortranSpecialEntity){t.lower, t.text, t.pos, t.end, false};
}

bool fortran_declare_special(const FortranSpecialDeclaration *stmt, const FortranSpecialSink *sink) {
    void *ctx = sink->ctx;
    FortranExprTokens tokens = stmt->tokens;
    size_t first = stmt->first;
    switch (stmt->kind) {
        case FORTRAN_STMT_Attribute:
        case FORTRAN_STMT_Common: {
            StrView keyword = fortran_token_at(tokens, first).lower;
            bool attribute = stmt->kind == FORTRAN_STMT_Attribute;
            if (attribute && !stmt->entity_count && stmt->enclosing == FORTRAN_STMT_Module &&
                (sv_eq_cstr(keyword, "private") || sv_eq_cstr(keyword, "public"))) {
                sink->visibility(ctx, stmt->scope, sv_eq_cstr(keyword, "private"));
            }
            for (size_t i = 0; i < stmt->entity_count; i++) {
                FortranSpecialEntity entity = sink->entity(ctx, i);
                int id = sink->add(ctx, stmt->scope, &entity, FORTRAN_SYMBOL_VARIABLE, attribute);
                sink->attribute(ctx, id, stmt->kind, keyword, entity.array);
            }
            return true;
        }
        case FORTRAN_STMT_Parameter:
        case FORTRAN_STMT_Enumerator:
        case FORTRAN_STMT_Associate:
        case FORTRAN_STMT_SelectType:
        case FORTRAN_STMT_SelectRank: {
            bool parameter = stmt->kind == FORTRAN_STMT_Parameter || stmt->kind == FORTRAN_STMT_Enumerator;
            FortranSymbolKind kind = parameter ? FORTRAN_SYMBOL_PARAMETER : FORTRAN_SYMBOL_ASSOCIATE;
            for (size_t i = 0; i < stmt->entity_count; i++) {
                FortranSpecialEntity entity = sink->entity(ctx, i);
                int id = sink->add(ctx, stmt->scope, &entity, kind, false);
                if (parameter) sink->parameter(ctx, id, stmt->kind == FORTRAN_STMT_Enumerator);
            }
            return true;
        }
        case FORTRAN_STMT_Namelist:
            if (stmt->group.len) {
                for (size_t i = first; i + 1 < tokens.count; i++) {
                    if (sv_eq_cstr(fortran_token_at(tokens, i).text, "/") && fortran_token_is_name(tokens, i + 1)) {
                        FortranSpecialEntity entity = token_entity(tokens, i + 1);
                        sink->add(ctx, stmt->scope, &entity, FORTRAN_SYMBOL_NAMELIST, false);
                        i += 2;
                    }
                }
            }
            return true;
        case FORTRAN_STMT_Entry:
            if (stmt->name.len) {
                FortranSpecialEntity entity = {stmt->name, stmt->spelling, stmt->name_pos, stmt->name_end, false};
                sink->add(ctx, stmt->parent >= 0 ? stmt->parent : 0, &entity, FORTRAN_SYMBOL_ENTRY, false);
            }
            return true;
        case FORTRAN_STMT_StatementFunction:
            if (tokens.count) {
                FortranSpecialEntity entity = token_entity(tokens, first);
                int id = sink->add(ctx, stmt->scope, &entity, FORTRAN_SYMBOL_FUNCTION, false);
                sink->statement_function(ctx, id);
                for (size_t i = first + 2; i < tokens.count; i++) {
                    FortranExprToken t = fortran_token_at(tokens, i);
                    if (sv_eq_cstr(t.text, ")")) break;
                    if (t.kind == FORTRAN_TOKEN_NAME) sink->dummy(ctx, id, t.text);
                }
            }
            return true;
        case FORTRAN_STMT_Equivalence:
            for (size_t i = 0; i < stmt->ref_count; i++) {
                sink->equivalence(ctx, stmt->scope, sink->reference(ctx, i));
            }
            return true;
        default:
            return false;
    }
}

bool fortran_declare_unit(const FortranUnitDeclaration *unit, const FortranUnitDeclarationSink *sink) {
    if (!fortran_stmt_is_unit(unit->kind) || unit->construct_open != unit->index) return false;
    void *ctx = sink->ctx;
    int host = unit->parent >= 0 ? unit->parent : 0;
    if (unit->interface_body) {
        int construct = unit->construct_parent;
        while (construct > 0 && sink->scope_of(ctx, construct) < 0) construct = sink->parent_of(ctx, construct);
        host = construct >= 0 ? sink->scope_of(ctx, construct) : 0;
    }
    if (unit->name.name.len) {
        int procedure = sink->add(ctx, host, &unit->name, fortran_unit_symbol_kind(unit->kind));
        bool result = unit->kind == FORTRAN_STMT_Function && !sv_eq(unit->result, unit->name.name);
        sink->procedure(ctx, procedure, unit->scope, unit->type, unit->prefix, unit->result,
                        result, unit->kind == FORTRAN_STMT_ModuleProcedureUnit);
        for (size_t i = 0; i < unit->dummy_count; i++) {
            sink->add_dummy(ctx, procedure, sink->dummy(ctx, i).spelling);
        }
        if (unit->interface_body && unit->construct_parent > 0 &&
            sink->construct_kind(ctx, unit->construct_parent) == FORTRAN_STMT_Interface) {
            sink->specific(ctx, host, unit->construct_parent, unit->name.name);
        }
    }
    for (size_t i = 0; i < unit->dummy_count; i++) {
        FortranSpecialEntity dummy = sink->dummy(ctx, i);
        if (sv_eq_cstr(dummy.name, "*")) continue;
        int id = sink->add(ctx, unit->scope, &dummy, FORTRAN_SYMBOL_DUMMY);
        sink->formal(ctx, id, unit->index, false, SV_LIT(""));
    }
    if (unit->kind == FORTRAN_STMT_Function) {
        FortranSpecialEntity result = unit->name;
        if (unit->result.len) result.name = unit->result;
        if (!sv_eq(result.name, unit->name.name)) result.spelling = result.name;
        for (size_t i = 0; i < unit->entity_count; i++) {
            FortranSpecialEntity entity = sink->entity(ctx, i);
            if (sv_eq(entity.name, result.name)) {
                result.pos = entity.pos;
                result.end = entity.end;
            }
        }
        int id = sink->add(ctx, unit->scope, &result, FORTRAN_SYMBOL_RESULT);
        sink->formal(ctx, id, unit->index, true, unit->type);
    }
    return true;
}

bool fortran_declare_type(const FortranTypeDeclaration *stmt, const FortranTypeDeclarationSink *sink) {
    void *ctx = sink->ctx;
    switch (stmt->kind) {
        case FORTRAN_STMT_DerivedType: {
            int id = sink->add(ctx, &stmt->name, FORTRAN_SYMBOL_TYPE);
            StrView extends = {0};
            for (size_t i = 0; i < stmt->ref_count; i++) {
                StrView name;
                if (sink->reference(ctx, i, &name) == FORTRAN_REF_TYPE) extends = name;
            }
            sink->type(ctx, id, &stmt->name, stmt->stmt, sink->kind(ctx, id) == FORTRAN_SYMBOL_INTERFACE,
                       extends, stmt->abstract);
            return true;
        }
        case FORTRAN_STMT_Interface:
            if (stmt->name.name.len && !stmt->generic_spec) {
                int id = sink->add(ctx, &stmt->name, FORTRAN_SYMBOL_INTERFACE);
                if (sink->kind(ctx, id) == FORTRAN_SYMBOL_TYPE) sink->constructor(ctx, id);
            }
            return true;
        case FORTRAN_STMT_ModuleProcedureList:
            if (stmt->enclosing == FORTRAN_STMT_Interface) {
                for (size_t i = 0; i < stmt->entity_count; i++) {
                    sink->specific(ctx, stmt->scope, stmt->construct, sink->entity(ctx, i));
                }
            }
            return true;
        case FORTRAN_STMT_Generic:
            if (stmt->enclosing == FORTRAN_STMT_DerivedType && stmt->name.name.len) {
                int owner = sink->lookup(ctx, stmt->owner);
                if (owner < 0) return true;
                FortranSpecialEntity entity = stmt->name;
                entity.spelling = entity.name;
                StrView line = sink->line(ctx, entity.pos.line);
                if (line.ptr && entity.pos.col >= 0 && entity.end.col >= entity.pos.col &&
                    (size_t)entity.end.col <= line.len) {
                    entity.spelling = sv_sub(line, (size_t)entity.pos.col, (size_t)(entity.end.col - entity.pos.col));
                }
                int binding = sink->binding(ctx, owner, &entity, stmt->stmt);
                for (size_t i = 0; i < stmt->ref_count; i++) {
                    StrView name;
                    if (sink->reference(ctx, i, &name) == FORTRAN_REF_GENERIC) sink->binding_specific(ctx, binding, name);
                }
            }
            return true;
        default:
            return false;
    }
}

void fortran_declare_entities(const FortranTypedDeclaration *stmt, const FortranTypedSink *sink) {
    void *ctx = sink->ctx;
    bool in_type = stmt->enclosing == FORTRAN_STMT_DerivedType;
    bool interface_proc = stmt->enclosing == FORTRAN_STMT_Interface && stmt->kind == FORTRAN_STMT_Procedure;
    if (interface_proc) {
        for (size_t i = 0; i < stmt->count; i++) {
            sink->specific(ctx, stmt->scope, stmt->construct, sink->entity(ctx, i).name);
        }
    }
    int owner = in_type ? sink->owner(ctx, stmt->owner) : -1;
    if (in_type && owner < 0) return;
    bool after_contains = stmt->contains >= 0 && stmt->stmt > stmt->contains;
    FortranSymbolKind kind = in_type ? fortran_component_symbol_kind(stmt->kind, stmt->type, after_contains)
                                     : fortran_entity_symbol_kind(stmt->kind, stmt->type, stmt->attrs);
    for (size_t i = 0; i < stmt->count; i++) {
        FortranSpecialEntity entity = sink->entity(ctx, i);
        if (in_type) {
            FortranBindingDetails binding = {0};
            if (kind == FORTRAN_SYMBOL_BINDING) {
                binding = fortran_binding_details(stmt->tokens, stmt->first, entity.pos, entity.name);
            }
            sink->component(ctx, owner, &entity, kind, stmt->type, stmt->attrs, stmt->stmt, binding);
        } else {
            int id = sink->add(ctx, stmt->scope, &entity, kind, interface_proc);
            FortranDeclaredSymbol state = sink->state(ctx, id);
            fortran_declare_typed(&state, kind, stmt->attrs, entity.array, stmt->stmt, entity.pos, entity.end, entity.name);
            sink->update(ctx, id, &state, stmt->type);
        }
    }
}

void fortran_symbol_lists_free(FortranSymbolLists *lists) {
    strlist_free(&lists->dummies);
    strlist_free(&lists->specifics);
}

void fortran_symbol_dummy(FortranSymbolLists *lists, StrView name) {
    strlist_push(&lists->dummies, name);
}

void fortran_symbol_specific(FortranSymbolLists *lists, StrView name, bool unique) {
    if (unique) {
        for (size_t i = 0; i < lists->specifics.len; i++) {
            if (sv_eq(str_view(&lists->specifics.items[i]), name)) return;
        }
    }
    strlist_push(&lists->specifics, name);
}
