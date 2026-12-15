#include "fortran_parse_decl.h"
#include "fortran_parse_token_access.h"

static bool fail_stmt(const FortranDeclSink *sink, size_t index, const char *statement) {
    Str error = str_printf("Syntax error in %s statement at (1)", statement);
    bool result = sink->fail(sink->context, index, str_cstr(&error));
    str_free(&error);
    return result;
}

bool fortran_decl_entities(FortranExprTokens tokens, size_t k, size_t to, bool decl,
                           const FortranDeclSink *sink) {
    // name [(spec)] [[cospec]] [*len] [= expr | => expr] {, ...}
    size_t j = k;
    while (j < to) {
        if (!fortran_token_is_name(tokens, j)) return false;
        size_t name = j++;
        bool array = false, init = false;
        if (fortran_token_is_op(tokens, j, "(")) {
            size_t c = fortran_expr_close(tokens, j);
            if (c >= to) return false;
            array = true;
            if (!sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ)) return false;
            j = c + 1;
        }
        if (fortran_token_is_op(tokens, j, "[")) {
            size_t c = fortran_expr_close(tokens, j);
            if (c >= to) return false;
            sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ);
            j = c + 1;
        }
        if (decl && fortran_token_is_op(tokens, j, "*")) {
            if (fortran_token_is_op(tokens, j + 1, "(")) {
                size_t c = fortran_expr_close(tokens, j + 1);
                if (c >= to) return false;
                sink->scan(sink->context, j + 2, c, FORTRAN_REF_READ);
                j = c + 1;
            } else if (fortran_token_at(tokens, j + 1).kind == FORTRAN_TOKEN_INT) {
                j += 2;
            } else {
                return false;
            }
        }
        if (decl && (fortran_token_is_op(tokens, j, "=") || fortran_token_is_op(tokens, j, "=>"))) {
            init = true;
            size_t comma = fortran_expr_find_top(tokens, j + 1, to, ",");
            if (comma == j + 1) return false;
            if (!sink->scan(sink->context, j + 1, comma, FORTRAN_REF_READ)) return false;
            j = comma;
        } else if (decl && fortran_token_is_op(tokens, j, "/")) {
            // old-style initialisation: integer x /3/
            init = true;
            size_t s = j + 1;
            while (s < to && !fortran_token_is_op(tokens, s, "/")) s++;
            if (s >= to) return false;
            j = s + 1;
        }
        sink->entity(sink->context, name, array, init);
        if (j >= to) return true;
        if (!fortran_token_is_op(tokens, j, ",")) return false;
        j++;
        if (j >= to) return false;
    }
    return true;
}

bool fortran_decl_parse(FortranExprTokens tokens, size_t k, size_t tl, const FortranDeclSink *sink) {
    sink->set_kind(sink->context, FORTRAN_STMT_TypeDecl);
    Str type = fortran_expr_text(tokens, k, k + tl);
    sink->set_type(sink->context, str_view(&type));
    str_free(&type);
    // type-spec contents: kind/len expressions and the type's name
    if (tl > 1) {
        if (fortran_token_is_keyword(tokens, k, "type") || fortran_token_is_keyword(tokens, k, "class")) {
            if (fortran_token_is_name(tokens, k + 2) && fortran_token_is_op(tokens, k + 3, ")")) sink->reference(sink->context, k + 2, FORTRAN_REF_TYPE);
        } else if (fortran_token_is_keyword(tokens, k, "procedure")) {
            if (fortran_token_is_name(tokens, k + 2) && fortran_token_is_op(tokens, k + 3, ")")) sink->reference(sink->context, k + 2, FORTRAN_REF_CALL);
        } else {
            sink->scan(sink->context, k + 1, k + tl, FORTRAN_REF_READ);
        }
    }
    const char *what = "data declaration";
    if (fortran_token_is_keyword(tokens, k, "character")) what = "CHARACTER declaration";
    if (fortran_token_is_keyword(tokens, k, "procedure")) what = "PROCEDURE";
    size_t j = k + tl;
    size_t dc = fortran_expr_find_top(tokens, j, tokens.count, "::");
    if (dc < tokens.count) {
        // attributes
        while (j < dc) {
            if (!fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, what);
            j++;
            if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, what);
            StrView a = fortran_token_at(tokens, j).lower;
            static const struct {
                const char *w;
                uint32_t bit;
            } kAttrs[] = {{"parameter", FORTRAN_ATTR_PARAMETER},   {"allocatable", FORTRAN_ATTR_ALLOCATABLE},
                          {"pointer", FORTRAN_ATTR_POINTER},       {"target", FORTRAN_ATTR_TARGET},
                          {"dimension", FORTRAN_ATTR_DIMENSION},   {"optional", FORTRAN_ATTR_OPTIONAL},
                          {"save", FORTRAN_ATTR_SAVE},             {"external", FORTRAN_ATTR_EXTERNAL},
                          {"intrinsic", FORTRAN_ATTR_INTRINSIC},   {"public", FORTRAN_ATTR_PUBLIC},
                          {"private", FORTRAN_ATTR_PRIVATE},       {"value", FORTRAN_ATTR_VALUE},
                          {"volatile", FORTRAN_ATTR_VOLATILE},     {"protected", FORTRAN_ATTR_PROTECTED},
                          {"bind", FORTRAN_ATTR_BIND},             {"contiguous", FORTRAN_ATTR_CONTIGUOUS},
                          {"asynchronous", FORTRAN_ATTR_ASYNCHRONOUS}, {"codimension", FORTRAN_ATTR_CODIMENSION}};
            uint32_t bit = 0;
            for (size_t i = 0; i < sizeof kAttrs / sizeof *kAttrs; i++) {
                if (sv_eq_cstr(a, kAttrs[i].w)) bit = kAttrs[i].bit;
            }
            if (sv_eq_cstr(a, "intent") && fortran_token_is_op(tokens, j + 1, "(")) {
                Str intent = fortran_expr_text(tokens, j + 2, fortran_expr_close(tokens, j + 1));
                StrView view = str_view(&intent);
                if (sv_starts_with(view, SV_LIT("in"))) bit |= FORTRAN_ATTR_INTENT_IN;
                if (sv_find(view, SV_LIT("out"), 0) != SV_NPOS) bit |= FORTRAN_ATTR_INTENT_OUT;
                str_free(&intent);
            }
            if (!bit && !sv_eq_cstr(a, "intent") && !sv_eq_cstr(a, "kind") && !sv_eq_cstr(a, "len") &&
                !sv_eq_cstr(a, "nopass") && !sv_eq_cstr(a, "pass") && !sv_eq_cstr(a, "deferred") &&
                !sv_eq_cstr(a, "non_overridable") && !sv_eq_cstr(a, "automatic") && !sv_eq_cstr(a, "static") &&
                !sv_eq_cstr(a, "device") && !sv_eq_cstr(a, "managed") && !sv_eq_cstr(a, "pinned") &&
                !sv_eq_cstr(a, "shared") && !sv_eq_cstr(a, "constant") && !sv_eq_cstr(a, "texture") &&
                !sv_eq_cstr(a, "rank")) {
                return fail_stmt(sink, j, what);
            }
            sink->add_attrs(sink->context, bit);
            j++;
            if (fortran_token_is_op(tokens, j, "[")) {
                size_t c = fortran_expr_close(tokens, j);
                if (c >= dc) return fail_stmt(sink, j, what);
                j = c + 1;
            }
            if (fortran_token_is_op(tokens, j, "(")) {
                size_t c = fortran_expr_close(tokens, j);
                if (c >= dc) return fail_stmt(sink, j, what);
                sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ);
                j = c + 1;
            }
        }
        j = dc + 1;
        if (j >= tokens.count) return fail_stmt(sink, j, what);
    } else if (fortran_token_is_op(tokens, j, ",")) {
        // `character*1, c`: gfortran takes the comma without `::`
        j++;
    }
    if (!fortran_decl_entities(tokens, j, tokens.count, true, sink)) return fail_stmt(sink, j, what);
    return true;
}

// The whole statement is `designator = expr` or `designator => expr`?
bool fortran_assignment_parse(FortranExprTokens tokens, size_t k, const FortranDeclSink *sink) {
    if (!fortran_token_is_name(tokens, k)) return false;
    size_t j = k + 1;
    for (;;) {
        if (fortran_token_is_op(tokens, j, "(") || fortran_token_is_op(tokens, j, "[")) {
            size_t c = fortran_expr_close(tokens, j);
            if (c >= tokens.count) return false;
            j = c + 1;
        } else if (fortran_token_is_op(tokens, j, "%") && fortran_token_is_name(tokens, j + 1)) {
            j += 2;
        } else {
            break;
        }
    }
    if (!fortran_token_is_op(tokens, j, "=") && !fortran_token_is_op(tokens, j, "=>")) return false;
    bool ptr = fortran_token_is_op(tokens, j, "=>");
    // `do10i=1,10` / `DO 10 I = 1, 10` are DO statements (fixed form)
    if (fortran_expr_find_top(tokens, j + 1, tokens.count, ",") < tokens.count && !ptr) return false;
    sink->set_kind(sink->context, ptr ? FORTRAN_STMT_PointerAssignment : FORTRAN_STMT_Assignment);
    const char *error = "Syntax error in expression at (1)";
    if (j + 1 == tokens.count) return sink->fail(sink->context, j + 1, error);
    sink->scan(sink->context, k, j, FORTRAN_REF_WRITE);
    if (!sink->scan(sink->context, j + 1, tokens.count, FORTRAN_REF_READ)) {
        return sink->fail(sink->context, j + 1, error);
    }
    return true;
}
