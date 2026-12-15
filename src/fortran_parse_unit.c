#include "fortran_parse_unit.h"
#include "fortran_parse_token_access.h"

static bool contains_word(const char *const *words, StrView word) {
    for (; *words; words++) {
        if (sv_eq_cstr(word, *words)) return true;
    }
    return false;
}

bool fortran_unit_prefix(StrView word) {
    static const char *const prefixes[] = {
        "recursive", "pure", "elemental", "impure", "non_recursive", "simple", "module", NULL,
    };
    return contains_word(prefixes, word);
}

static void append_prefix(Str *prefix, StrView word) {
    if (prefix->len) str_push(prefix, ' ');
    str_append(prefix, word);
}

static void emit_name(FortranExprTokens tokens, size_t index, const FortranUnitSink *unit) {
    FortranExprToken name = fortran_token_at(tokens, index);
    unit->name(unit->stmt.context, name.lower, name.text, name.pos, name.end);
}

static bool fail_stmt(const FortranDeclSink *sink, size_t index, const char *statement) {
    Str error = str_printf("Syntax error in %s statement at (1)", statement);
    bool result = sink->fail(sink->context, index, str_cstr(&error));
    str_free(&error);
    return result;
}

static bool fail_end(const FortranDeclSink *sink, size_t index, StrView kind) {
    if (!kind.len) return fail_stmt(sink, index, "END");
    Str what = str_from_cstr("END ");
    str_append(&what, sv_eq_cstr(kind, "blockdata") ? SV_LIT("block data") : kind);
    str_ascii_upper(&what);
    bool result = fail_stmt(sink, index, str_cstr(&what));
    str_free(&what);
    return result;
}

// PROGRAM / MODULE / SUBMODULE / [prefix] SUBROUTINE / FUNCTION / BLOCK DATA /
// MODULE PROCEDURE (separate module subprogram).
bool fortran_parse_unit(FortranExprTokens tokens, size_t k, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    size_t j = k;
    Str prefix = STR_INIT;
    Str type = STR_INIT;
    // prefixes: recursive pure elemental impure module non_recursive, a type-spec
    for (;;) {
        if (fortran_token_is_name(tokens, j) && fortran_unit_prefix(fortran_token_at(tokens, j).lower) &&
            !(fortran_token_is_keyword(tokens, j, "module") && !fortran_token_is_name(tokens, j + 1))) {
            if (fortran_token_is_keyword(tokens, j, "module") && fortran_token_is_keyword(tokens, j + 1, "procedure")) {
                sink->set_kind(sink->context, FORTRAN_STMT_ModuleProcedureUnit);
                append_prefix(&prefix, SV_LIT("module"));
                str_free(&type);
                j += 2;
                if (!fortran_token_is_name(tokens, j) || j + 1 != tokens.count) {
                    str_free(&prefix);
                    return fail_stmt(sink, j, "MODULE PROCEDURE");
                }
                emit_name(tokens, j, unit);
                unit->field(sink->context, FORTRAN_UNIT_PREFIX, str_view(&prefix));
                str_free(&prefix);
                return true;
            }
            append_prefix(&prefix, fortran_token_at(tokens, j).lower);
            j++;
            continue;
        }
        if (!type.len) {
            size_t tl = fortran_expr_type_spec(tokens, j);
            if (tl && (fortran_token_is_keyword(tokens, j + tl, "function") || (fortran_token_is_name(tokens, j + tl) && fortran_unit_prefix(fortran_token_at(tokens, j + tl).lower)))) {
                str_free(&type);
                type = fortran_expr_text(tokens, j, j + tl);
                sink->scan(sink->context, j + 1, j + tl, FORTRAN_REF_READ);
                j += tl;
                continue;
            }
        }
        break;
    }
    unit->field(sink->context, FORTRAN_UNIT_PREFIX, str_view(&prefix));
    str_free(&prefix);
    unit->field(sink->context, FORTRAN_UNIT_TYPE, str_view(&type));
    str_free(&type);
    bool function = false;
    const char *what = "SUBROUTINE";
    if (fortran_token_is_keyword(tokens, j, "subroutine")) {
        sink->set_kind(sink->context, FORTRAN_STMT_Subroutine);
    } else if (fortran_token_is_keyword(tokens, j, "function")) {
        sink->set_kind(sink->context, FORTRAN_STMT_Function);
        function = true;
        what = "FUNCTION";
    } else {
        return sink->fail(sink->context, j, "Unclassifiable statement at (1)");
    }
    j++;
    if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, what);
    FortranExprToken name = fortran_token_at(tokens, j);
    emit_name(tokens, j, unit);
    j++;
    if (fortran_token_is_op(tokens, j, "(")) {
        unit->flag(sink->context, FORTRAN_UNIT_HAS_ARGS, true);
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count) return fail_stmt(sink, j, what);
        j++;
        while (j < c) {
            if (fortran_token_is_name(tokens, j)) {
                unit->dummy(sink->context, j, false);
            } else if (fortran_token_is_op(tokens, j, "*") && !function) {
                unit->dummy(sink->context, j, true);
            } else {
                return fail_stmt(sink, j, what);
            }
            j++;
            if (j < c && !fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, what);
            if (fortran_token_is_op(tokens, j, ",")) {
                j++;
                if (j >= c) return fail_stmt(sink, j, what);
            }
        }
        j = c + 1;
    } else if (function) {
        return sink->fail(sink->context, j, "Expected formal argument list in function definition at (1)");
    }
    bool has_result = false;
    // suffix: RESULT(name), BIND(C[, name=...]) in any order
    while (j < tokens.count) {
        if (function && fortran_token_is_keyword(tokens, j, "result") && fortran_token_is_op(tokens, j + 1, "(") && fortran_token_is_name(tokens, j + 2) &&
            fortran_token_is_op(tokens, j + 3, ")")) {
            unit->field(sink->context, FORTRAN_UNIT_RESULT, fortran_token_at(tokens, j + 2).lower);
            has_result = true;
            sink->entity(sink->context, j + 2, false, false);
            j += 4;
        } else if (fortran_token_is_keyword(tokens, j, "bind") && fortran_token_is_op(tokens, j + 1, "(")) {
            size_t c = fortran_expr_close(tokens, j + 1);
            if (c >= tokens.count) return fail_stmt(sink, j, what);
            j = c + 1;
        } else {
            return fail_stmt(sink, j, what);
        }
    }
    if (function && !has_result) {
        unit->field(sink->context, FORTRAN_UNIT_RESULT, name.lower);
    }
    return true;
}

bool fortran_parse_end(FortranExprTokens tokens, size_t k, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    // end [kind [name]] -- kinds may be joined (enddo, endsubroutine, end blockdata)
    sink->set_kind(sink->context, FORTRAN_STMT_End);
    static const char *const kEnds[] = {"subroutine", "function", "program", "module", "submodule", "procedure",
                                        "type", "interface", "enum", "if", "do", "select", "where", "forall",
                                        "associate", "block", "critical", "team", "blockdata", NULL};
    size_t j = k;
    StrView w = fortran_token_at(tokens, j).lower;
    StrView kind = SV_LIT("");
    if (sv_eq_cstr(w, "end")) {
        j++;
        if (fortran_token_is_name(tokens, j)) {
            if (fortran_token_is_keyword(tokens, j, "block") && fortran_token_is_keyword(tokens, j + 1, "data")) {
                kind = SV_LIT("blockdata");
                j += 2;
            } else if (contains_word(kEnds, fortran_token_at(tokens, j).lower)) {
                kind = fortran_token_at(tokens, j).lower;
                j++;
            } else {
                return sink->fail(sink->context, j, "Syntax error in END statement at (1)");
            }
        }
    } else {
        kind = sv_tail(w, 3);
        j++;
        if (sv_eq_cstr(kind, "block") && fortran_token_is_keyword(tokens, j, "data")) {
            kind = SV_LIT("blockdata");
            j++;
        }
    }
    unit->field(sink->context, FORTRAN_UNIT_END_OF, kind);
    if (j < tokens.count) {
        if (!kind.len || !fortran_token_is_name(tokens, j) || j + 1 != tokens.count) {
            // `end type t`, `end interface operator(+)`, `end interface assignment(=)`
            if (sv_eq_cstr(kind, "interface") && j < tokens.count) return true;
            return fail_end(sink, j, kind);
        }
        emit_name(tokens, j, unit);
        sink->reference(sink->context, j, FORTRAN_REF_CONSTRUCT);
    }
    return true;
}

bool fortran_parse_use(FortranExprTokens tokens, size_t k, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    sink->set_kind(sink->context, FORTRAN_STMT_Use);
    size_t j = k + 1;
    if (fortran_token_is_op(tokens, j, ",")) {
        if (fortran_token_is_keyword(tokens, j + 1, "intrinsic")) unit->flag(sink->context, FORTRAN_UNIT_INTRINSIC, true);
        else if (!fortran_token_is_keyword(tokens, j + 1, "non_intrinsic")) return fail_stmt(sink, j + 1, "USE");
        j += 2;
        if (!fortran_token_is_op(tokens, j, "::")) return fail_stmt(sink, j, "USE");
        j++;
    } else if (fortran_token_is_op(tokens, j, "::")) {
        j++;
    }
    if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, "USE");
    unit->field(sink->context, FORTRAN_UNIT_GROUP, fortran_token_at(tokens, j).lower);
    sink->reference(sink->context, j, FORTRAN_REF_MODULE);
    j++;
    if (j == tokens.count) return true;
    if (!fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, "USE");
    j++;
    if (fortran_token_is_keyword(tokens, j, "only") && fortran_token_is_op(tokens, j + 1, ":")) {
        unit->flag(sink->context, FORTRAN_UNIT_ONLY, true);
        j += 2;
        if (j == tokens.count) return true;
    }
    while (j < tokens.count) {
        // [local =>] name | operator(.x.) [=> operator(.y.)] | assignment(=)
        if ((fortran_token_is_keyword(tokens, j, "operator") || fortran_token_is_keyword(tokens, j, "assignment") || fortran_token_is_keyword(tokens, j, "read") || fortran_token_is_keyword(tokens, j, "write")) &&
            fortran_token_is_op(tokens, j + 1, "(")) {
            size_t c = fortran_expr_close(tokens, j + 1);
            if (c >= tokens.count) return fail_stmt(sink, j, "USE");
            j = c + 1;
            if (fortran_token_is_op(tokens, j, "=>")) {
                j++;
                if (!fortran_token_is_keyword(tokens, j, "operator") || !fortran_token_is_op(tokens, j + 1, "(")) return fail_stmt(sink, j, "USE");
                c = fortran_expr_close(tokens, j + 1);
                if (c >= tokens.count) return fail_stmt(sink, j, "USE");
                j = c + 1;
            }
        } else if (fortran_token_is_name(tokens, j)) {
            size_t entity = j++;
            StrView rename = SV_LIT("");
            if (fortran_token_is_op(tokens, j, "=>")) {
                j++;
                if (fortran_token_is_keyword(tokens, j, "operator") && fortran_token_is_op(tokens, j + 1, "(")) {
                    size_t c = fortran_expr_close(tokens, j + 1);
                    if (c >= tokens.count) return fail_stmt(sink, j, "USE");
                    j = c + 1;
                } else {
                    if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, "USE");
                    rename = fortran_token_at(tokens, j).lower;
                    j++;
                }
            }
            unit->use_entity(sink->context, entity, rename);
        } else {
            return fail_stmt(sink, j, "USE");
        }
        if (j == tokens.count) return true;
        if (!fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, "USE");
        j++;
        if (j == tokens.count) return fail_stmt(sink, j, "USE");
    }
    return true;
}

bool fortran_parse_derived_type(FortranExprTokens tokens, size_t k, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    // type [, attrs ::] name [(params)]   |   type :: name
    sink->set_kind(sink->context, FORTRAN_STMT_DerivedType);
    size_t j = k + 1;
    if (fortran_token_is_op(tokens, j, ",") || fortran_token_is_op(tokens, j, "::")) {
        size_t dc = fortran_expr_find_top(tokens, j, tokens.count, "::");
        if (dc >= tokens.count) return sink->fail(sink->context, j, "Mangled derived type definition at (1)");
        for (size_t q = j; q < dc; q++) {
            if (fortran_token_is_keyword(tokens, q, "extends") && fortran_token_is_op(tokens, q + 1, "(") && fortran_token_is_name(tokens, q + 2)) sink->reference(sink->context, q + 2, FORTRAN_REF_TYPE);
            if (fortran_token_is_keyword(tokens, q, "abstract")) unit->flag(sink->context, FORTRAN_UNIT_ABSTRACT, true);
        }
        j = dc + 1;
    }
    if (!fortran_token_is_name(tokens, j)) return sink->fail(sink->context, j, "Mangled derived type definition at (1)");
    emit_name(tokens, j, unit);
    j++;
    if (fortran_token_is_op(tokens, j, "(")) {
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count) return sink->fail(sink->context, j, "Mangled derived type definition at (1)");
        j = c + 1;
    }
    if (j != tokens.count) return sink->fail(sink->context, j, "Mangled derived type definition at (1)");
    return true;
}

bool fortran_parse_interface(FortranExprTokens tokens, size_t k, bool abstract, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    sink->set_kind(sink->context, FORTRAN_STMT_Interface);
    unit->flag(sink->context, FORTRAN_UNIT_ABSTRACT, abstract);
    size_t j = k + 1;
    if (j == tokens.count) return true;
    if (fortran_token_is_keyword(tokens, j, "operator") && fortran_token_is_op(tokens, j + 1, "(/")) {
        // `interface operator (/ /)`: the tokens read `(/` ... `)`
        unit->flag(sink->context, FORTRAN_UNIT_GENERIC, true);
        unit->name(sink->context, SV_LIT("operator(/)"), (StrView){0}, fortran_token_at(tokens, j).pos,
                   fortran_token_at(tokens, tokens.count - 1).end);
        return true;
    }
    if (fortran_token_is_keyword(tokens, j, "operator") || fortran_token_is_keyword(tokens, j, "assignment") || fortran_token_is_keyword(tokens, j, "read") || fortran_token_is_keyword(tokens, j, "write")) {
        unit->flag(sink->context, FORTRAN_UNIT_GENERIC, true);
        if (!fortran_token_is_op(tokens, j + 1, "(")) return fail_stmt(sink, j, "INTERFACE");
        size_t c = fortran_expr_close(tokens, j + 1);
        if (c >= tokens.count) return fail_stmt(sink, j, "INTERFACE");
        Str name = fortran_expr_text(tokens, j, c + 1);
        unit->name(sink->context, str_view(&name), (StrView){0}, fortran_token_at(tokens, j).pos,
                   fortran_token_at(tokens, c).end);
        str_free(&name);
        return c + 1 == tokens.count ? true : fail_stmt(sink, c + 1, "INTERFACE");
    }
    if (!fortran_token_is_name(tokens, j) || j + 1 != tokens.count) return fail_stmt(sink, j, "INTERFACE");
    emit_name(tokens, j, unit);
    return true;
}

FortranUnitParse fortran_classify_unit(FortranExprTokens tokens, size_t k, StrView w, const FortranUnitSink *unit) {
    const FortranDeclSink *sink = &unit->stmt;
    if (sv_eq_cstr(w, "program")) {
        sink->set_kind(sink->context, FORTRAN_STMT_Program);
        if (k + 1 < tokens.count) {
            if (!fortran_token_is_name(tokens, k + 1) || k + 2 != tokens.count) {
                fail_stmt(sink, k + 1, "PROGRAM");
                return FORTRAN_UNIT_INVALID;
            }
            emit_name(tokens, k + 1, unit);
        }
        return FORTRAN_UNIT_PARSED;
    }
    if (sv_eq_cstr(w, "module")) {
        if (fortran_token_is_keyword(tokens, k + 1, "procedure")) {
            bool double_colon = fortran_token_is_op(tokens, k + 2, "::");
            if (double_colon || fortran_expr_find_top(tokens, k + 2, tokens.count, ",") < tokens.count) {
                sink->set_kind(sink->context, FORTRAN_STMT_ModuleProcedureList);
                size_t j = k + (double_colon ? 3 : 2);
                if (!fortran_decl_entities(tokens, j, tokens.count, false, sink)) {
                    fail_stmt(sink, j, "MODULE PROCEDURE");
                    return FORTRAN_UNIT_INVALID;
                }
                return FORTRAN_UNIT_PARSED;
            }
        } else {
            FortranExprToken next = fortran_token_at(tokens, k + 1);
            bool single_name = next.kind == FORTRAN_TOKEN_NAME && k + 2 == tokens.count;
            bool procedure_header = next.kind == FORTRAN_TOKEN_NAME && !single_name &&
                (fortran_unit_prefix(next.lower) || sv_eq_cstr(next.lower, "subroutine") ||
                 sv_eq_cstr(next.lower, "function") || fortran_expr_type_spec(tokens, k + 1));
            if (!procedure_header) {
                sink->set_kind(sink->context, FORTRAN_STMT_Module);
                if (!single_name) {
                    sink->fail(sink->context, k + 1, "Unclassifiable statement at (1)");
                    return FORTRAN_UNIT_INVALID;
                }
                emit_name(tokens, k + 1, unit);
                return FORTRAN_UNIT_PARSED;
            }
        }
    }
    if (sv_eq_cstr(w, "submodule")) {
        sink->set_kind(sink->context, FORTRAN_STMT_Submodule);
        if (!fortran_token_is_op(tokens, k + 1, "(")) {
            fail_stmt(sink, k + 1, "SUBMODULE");
            return FORTRAN_UNIT_INVALID;
        }
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count || !fortran_token_is_name(tokens, c + 1) || c + 2 != tokens.count) {
            fail_stmt(sink, k + 1, "SUBMODULE");
            return FORTRAN_UNIT_INVALID;
        }
        if (fortran_token_is_name(tokens, k + 2)) {
            unit->field(sink->context, FORTRAN_UNIT_PARENT, fortran_token_at(tokens, k + 2).lower);
            sink->reference(sink->context, k + 2, FORTRAN_REF_MODULE);
        }
        emit_name(tokens, c + 1, unit);
        return FORTRAN_UNIT_PARSED;
    }
    size_t n2 = fortran_expr_keyword_pair(tokens, k, "block", "data");
    if (n2) {
        sink->set_kind(sink->context, FORTRAN_STMT_BlockData);
        size_t j = k + n2;
        if (j < tokens.count) {
            if (!fortran_token_is_name(tokens, j) || j + 1 != tokens.count) {
                fail_stmt(sink, j, "BLOCK DATA");
                return FORTRAN_UNIT_INVALID;
            }
            emit_name(tokens, j, unit);
        }
        return FORTRAN_UNIT_PARSED;
    }
    if (sv_eq_cstr(w, "subroutine") || sv_eq_cstr(w, "function") || fortran_unit_prefix(w)) {
        // a prefix word could also start a declaration: `module` handled above
        return fortran_parse_unit(tokens, k, unit) ? FORTRAN_UNIT_PARSED : FORTRAN_UNIT_INVALID;
    }
    size_t tl = fortran_expr_type_spec(tokens, k);
    if (tl) {
        FortranExprToken next = fortran_token_at(tokens, k + tl);
        if (next.kind == FORTRAN_TOKEN_NAME &&
            (sv_eq_cstr(next.lower, "function") ||
             (fortran_unit_prefix(next.lower) && fortran_expr_find_top(tokens, k, tokens.count, "::") == tokens.count))) {
            return fortran_parse_unit(tokens, k, unit) ? FORTRAN_UNIT_PARSED : FORTRAN_UNIT_INVALID;
        }
    }
    return FORTRAN_UNIT_UNMATCHED;
}
