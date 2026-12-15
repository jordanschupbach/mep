#include "fortran_parse_dispatch.h"
#include "fortran_parse_fixed.h"
#include "fortran_parse_token_access.h"

static bool has_word(const char *const *words, StrView word) {
    for (; *words; words++) {
        if (sv_eq_cstr(word, *words)) return true;
    }
    return false;
}

static bool fail_stmt(const FortranDeclSink *sink, size_t index, const char *statement) {
    Str error = str_printf("Syntax error in %s statement at (1)", statement);
    bool result = sink->fail(sink->context, index, str_cstr(&error));
    str_free(&error);
    return result;
}

static bool fail_keyword(const FortranDeclSink *sink, size_t index, StrView word) {
    Str name = str_from(word);
    str_ascii_upper(&name);
    bool result = fail_stmt(sink, index, str_cstr(&name));
    str_free(&name);
    return result;
}

static void emit_name(FortranExprTokens tokens, size_t index, bool spelling, const FortranUnitSink *unit) {
    FortranExprToken token = fortran_token_at(tokens, index);
    unit->name(unit->stmt.context, token.lower, spelling ? token.text : (StrView){0}, token.pos, token.end);
}

static bool dispatch_statement(FortranExprTokens tokens, size_t k, StrView w,
                                bool action, bool lenient, const FortranDispatchSink *dispatch) {
    const FortranFlowSink *flow = &dispatch->flow;
    const FortranDeclSink *sink = &flow->stmt;
    const FortranUnitSink *unit = &dispatch->unit;
    void *ctx = sink->context;
    size_t n2 = 0;
    // ---- END ----
    if (sv_eq_cstr(w, "end") || (w.len > 3 && sv_starts_with(w, SV_LIT("end")) && !sv_eq_cstr(w, "endfile") && !sv_eq_cstr(w, "entry") &&
                       !sv_eq_cstr(w, "enum") && !sv_eq_cstr(w, "enumerator"))) {
        if (sv_eq_cstr(w, "end") && fortran_token_is_keyword(tokens, k + 1, "file")) return fortran_parse_io(tokens, k + 1, SV_LIT("endfile"), flow);
        if (!sv_eq_cstr(w, "end")) {
            static const char *const kJoined[] = {"endsubroutine", "endfunction", "endprogram", "endmodule",
                                                  "endsubmodule", "endprocedure", "endtype", "endinterface",
                                                  "endenum", "endif", "enddo", "endselect", "endwhere",
                                                  "endforall", "endassociate", "endblock", "endcritical",
                                                  "endteam", "endblockdata", NULL};
            if (!has_word(kJoined, w)) {
                return sink->fail(ctx, k, "Unclassifiable statement at (1)");
            }
        }
        if (action) return sink->fail(ctx, k, "Unclassifiable statement at (1)");
        return fortran_parse_end(tokens, k, unit);
    }
    // ---- specification statements ----
    if (sv_eq_cstr(w, "use") && !action) return fortran_parse_use(tokens, k, unit);
    if (sv_eq_cstr(w, "import") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Import);
        size_t j = k + 1;
        if (fortran_token_is_op(tokens, j, ",")) j += 2;
        if (fortran_token_is_op(tokens, j, "::")) j++;
        if (j < tokens.count && !fortran_decl_entities(tokens, j, tokens.count, false, sink)) return fail_stmt(sink, j, "IMPORT");
        dispatch->import_entities(ctx);
        return true;
    }
    if (sv_eq_cstr(w, "implicit") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Implicit);
        if (fortran_token_is_keyword(tokens, k + 1, "none")) {
            dispatch->implicit_none(ctx, false);
            size_t j = k + 2;
            if (j == tokens.count) return true;
            if (!fortran_token_is_op(tokens, j, "(")) return fail_stmt(sink, j, "IMPLICIT");
            size_t c = fortran_expr_close(tokens, j);
            if (c + 1 != tokens.count) return fail_stmt(sink, j, "IMPLICIT");
            Str spec = fortran_expr_text(tokens, j, c);
            if (sv_find(str_view(&spec), SV_LIT("external"), 0) != SV_NPOS) dispatch->implicit_none(ctx, true);
            str_free(&spec);
            return true;
        }
        // implicit real*8 (a-h, o-z), integer (i-n)
        size_t j = k + 1;
        while (j < tokens.count) {
            size_t tl = fortran_expr_type_spec(tokens, j);
            if (!tl) {
                if (fortran_token_is_keyword(tokens, j, "type") && fortran_token_is_op(tokens, j + 1, "(")) tl = fortran_expr_close(tokens, j + 1) - j + 1;
                else return fail_stmt(sink, j, "IMPLICIT");
            }
            j += tl;
            // the letter list is the last (...) group
            if (!fortran_token_is_op(tokens, j, "(")) {
                // `implicit real (a-h)`: TypeSpecLen ate the letters as a kind selector
                if (j > k && fortran_token_is_op(tokens, j - 1, ")")) {
                    if (j == tokens.count || fortran_token_is_op(tokens, j, ",")) {
                        if (j < tokens.count) j++;
                        continue;
                    }
                }
                return fail_stmt(sink, j, "IMPLICIT");
            }
            size_t c = fortran_expr_close(tokens, j);
            if (c >= tokens.count) return fail_stmt(sink, j, "IMPLICIT");
            j = c + 1;
            if (j < tokens.count) {
                if (!fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, "IMPLICIT");
                j++;
            }
        }
        return true;
    }
    if (!action) {
        if (sv_eq_cstr(w, "type") && (fortran_token_is_keyword(tokens, k + 1, "is"))) {
            sink->set_kind(ctx, FORTRAN_STMT_TypeGuard);
            return fortran_parse_simple_block(tokens, k + 2, FORTRAN_STMT_TypeGuard, true, sink);
        }
        if (sv_eq_cstr(w, "typeis")) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_TypeGuard, true, sink);
        if (sv_eq_cstr(w, "class") && (fortran_token_is_keyword(tokens, k + 1, "is") || fortran_token_is_keyword(tokens, k + 1, "default"))) {
            if (fortran_token_is_keyword(tokens, k + 1, "default")) return fortran_parse_simple_block(tokens, k + 2, FORTRAN_STMT_TypeGuard, false, sink);
            return fortran_parse_simple_block(tokens, k + 2, FORTRAN_STMT_TypeGuard, true, sink);
        }
        if (sv_eq_cstr(w, "classis")) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_TypeGuard, true, sink);
        if (sv_eq_cstr(w, "classdefault")) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_TypeGuard, false, sink);
        if (sv_eq_cstr(w, "type") && !fortran_token_is_op(tokens, k + 1, "(")) return fortran_parse_derived_type(tokens, k, unit);
        size_t tl = fortran_expr_type_spec(tokens, k);
        if (tl) return fortran_decl_parse(tokens, k, tl, sink);
        if (sv_eq_cstr(w, "procedure") && (fortran_token_is_op(tokens, k + 1, "::") || fortran_token_is_op(tokens, k + 1, ",") || fortran_token_is_name(tokens, k + 1))) {
            sink->set_kind(ctx, FORTRAN_STMT_Procedure);
            size_t j = k + 1;
            size_t dc = fortran_expr_find_top(tokens, j, tokens.count, "::");
            if (dc < tokens.count) j = dc + 1;
            // binding: name [=> target] {, ...}
            while (j < tokens.count) {
                if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, "PROCEDURE");
                sink->entity(ctx, j, false, false);
                j++;
                if (fortran_token_is_op(tokens, j, "=>")) {
                    if (!fortran_token_is_name(tokens, j + 1)) return fail_stmt(sink, j + 1, "PROCEDURE");
                    sink->reference(ctx, j + 1, FORTRAN_REF_CALL);
                    j += 2;
                }
                if (j < tokens.count) {
                    if (!fortran_token_is_op(tokens, j, ",")) return fail_stmt(sink, j, "PROCEDURE");
                    j++;
                }
            }
            return true;
        }
        if (sv_eq_cstr(w, "generic")) {
            sink->set_kind(ctx, FORTRAN_STMT_Generic);
            size_t dc = fortran_expr_find_top(tokens, k, tokens.count, "::");
            size_t ar = fortran_expr_find_top(tokens, k, tokens.count, "=>");
            if (dc >= tokens.count || ar >= tokens.count) return fail_stmt(sink, k + 1, "GENERIC");
            if (fortran_token_is_name(tokens, dc + 1)) {
                emit_name(tokens, dc + 1, false, unit);
            }
            for (size_t q = ar + 1; q < tokens.count; q++) {
                if (fortran_token_is_name(tokens, q)) sink->reference(ctx, q, FORTRAN_REF_GENERIC);
            }
            return true;
        }
        if (sv_eq_cstr(w, "final")) {
            sink->set_kind(ctx, FORTRAN_STMT_Final);
            size_t j = k + 1;
            if (fortran_token_is_op(tokens, j, "::")) j++;
            for (; j < tokens.count; j++) {
                if (fortran_token_is_name(tokens, j)) sink->reference(ctx, j, FORTRAN_REF_CALL);
            }
            return true;
        }
        if (sv_eq_cstr(w, "contains")) {
            sink->set_kind(ctx, FORTRAN_STMT_Contains);
            return k + 1 == tokens.count ? true : fail_stmt(sink, k + 1, "CONTAINS");
        }
        if (sv_eq_cstr(w, "sequence")) {
            sink->set_kind(ctx, FORTRAN_STMT_Sequence);
            return true;
        }
        if (sv_eq_cstr(w, "interface")) return fortran_parse_interface(tokens, k, false, unit);
        if (sv_eq_cstr(w, "abstract") && fortran_token_is_keyword(tokens, k + 1, "interface")) return fortran_parse_interface(tokens, k + 1, true, unit);
        if (sv_eq_cstr(w, "enum")) {
            sink->set_kind(ctx, FORTRAN_STMT_Enum);
            return true;
        }
        if (sv_eq_cstr(w, "enumerator")) {
            sink->set_kind(ctx, FORTRAN_STMT_Enumerator);
            size_t j = k + 1;
            if (fortran_token_is_op(tokens, j, "::")) j++;
            if (!fortran_decl_entities(tokens, j, tokens.count, true, sink)) return fail_stmt(sink, j, "ENUMERATOR");
            return true;
        }
        if (sv_eq_cstr(w, "parameter")) {
            sink->set_kind(ctx, FORTRAN_STMT_Parameter);
            if (!fortran_token_is_op(tokens, k + 1, "(")) {
                // legacy `parameter pi = 3.14, e = 2.7` (no parentheses)
                if (!fortran_token_is_name(tokens, k + 1) || !fortran_token_is_op(tokens, k + 2, "=")) return fail_stmt(sink, k + 1, "PARAMETER");
                for (size_t q = k + 1; q < tokens.count;) {
                    if (!fortran_token_is_name(tokens, q) || !fortran_token_is_op(tokens, q + 1, "=")) return fail_stmt(sink, q, "PARAMETER");
                    sink->entity(ctx, q, false, true);
                    size_t comma = fortran_expr_find_top(tokens, q + 2, tokens.count, ",");
                    if (comma == q + 2 || !sink->scan(ctx, q + 2, comma, FORTRAN_REF_READ)) return fail_stmt(sink, q, "PARAMETER");
                    q = comma + 1;
                }
                return true;
            }
            size_t c = fortran_expr_close(tokens, k + 1);
            if (c >= tokens.count || c + 1 != tokens.count) return fail_stmt(sink, k + 1, "PARAMETER");
            for (size_t q = k + 2; q < c;) {
                if (!fortran_token_is_name(tokens, q) || !fortran_token_is_op(tokens, q + 1, "=")) return fail_stmt(sink, q, "PARAMETER");
                sink->entity(ctx, q, false, true);
                size_t comma = fortran_expr_find_top(tokens, q + 2, c, ",");
                if (comma == q + 2 || !sink->scan(ctx, q + 2, comma, FORTRAN_REF_READ)) return fail_stmt(sink, q, "PARAMETER");
                q = comma + 1;
            }
            // the names are refs too (they are declared elsewhere with a type)
            return true;
        }
        if (sv_eq_cstr(w, "common")) {
            sink->set_kind(ctx, FORTRAN_STMT_Common);
            size_t j = k + 1;
            while (j < tokens.count) {
                if (fortran_token_is_op(tokens, j, "//")) {
                    unit->field(ctx, FORTRAN_UNIT_GROUP, SV_LIT(""));
                    j++;
                } else if (fortran_token_is_op(tokens, j, "/")) {
                    if (fortran_token_is_name(tokens, j + 1) && fortran_token_is_op(tokens, j + 2, "/")) {
                        unit->field(ctx, FORTRAN_UNIT_GROUP, fortran_token_at(tokens, j + 1).lower);
                        j += 3;
                    } else if (fortran_token_is_op(tokens, j + 1, "/")) {
                        j += 2;
                    } else {
                        return fail_stmt(sink, j, "COMMON");
                    }
                }
                if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, "COMMON");
                size_t entity = j++;
                bool array = false;
                if (fortran_token_is_op(tokens, j, "(")) {
                    size_t c = fortran_expr_close(tokens, j);
                    if (c >= tokens.count) return fail_stmt(sink, j, "COMMON");
                    array = true;
                    sink->scan(ctx, j + 1, c, FORTRAN_REF_READ);
                    j = c + 1;
                }
                sink->entity(ctx, entity, array, false);
                if (fortran_token_is_op(tokens, j, ",")) j++;
                else if (j < tokens.count && !fortran_token_is_op(tokens, j, "/") && !fortran_token_is_op(tokens, j, "//")) return fail_stmt(sink, j, "COMMON");
            }
            return true;
        }
        if (sv_eq_cstr(w, "namelist")) {
            sink->set_kind(ctx, FORTRAN_STMT_Namelist);
            size_t j = k + 1;
            while (j < tokens.count) {
                if (!fortran_token_is_op(tokens, j, "/") || !fortran_token_is_name(tokens, j + 1) || !fortran_token_is_op(tokens, j + 2, "/")) return fail_stmt(sink, j, "NAMELIST");
                if (dispatch->group_empty(ctx)) unit->field(ctx, FORTRAN_UNIT_GROUP, fortran_token_at(tokens, j + 1).lower);
                j += 3;
                while (j < tokens.count && fortran_token_is_name(tokens, j)) {
                    sink->reference(ctx, j, FORTRAN_REF_READ);
                    j++;
                    if (fortran_token_is_op(tokens, j, ",")) j++;
                }
            }
            return true;
        }
        if (sv_eq_cstr(w, "equivalence")) {
            sink->set_kind(ctx, FORTRAN_STMT_Equivalence);
            return sink->scan(ctx, k + 1, tokens.count, FORTRAN_REF_READ) ? true : fail_stmt(sink, k + 1, "EQUIVALENCE");
        }
        if (sv_eq_cstr(w, "dimension") || sv_eq_cstr(w, "allocatable") || sv_eq_cstr(w, "pointer") || sv_eq_cstr(w, "target") || sv_eq_cstr(w, "optional") ||
            sv_eq_cstr(w, "save") || sv_eq_cstr(w, "external") || sv_eq_cstr(w, "intrinsic") || sv_eq_cstr(w, "public") || sv_eq_cstr(w, "private") || sv_eq_cstr(w, "value") ||
            sv_eq_cstr(w, "volatile") || sv_eq_cstr(w, "protected") || sv_eq_cstr(w, "contiguous") || sv_eq_cstr(w, "asynchronous") || sv_eq_cstr(w, "intent") ||
            sv_eq_cstr(w, "bind") || sv_eq_cstr(w, "codimension") || sv_eq_cstr(w, "static") || sv_eq_cstr(w, "automatic")) {
            sink->set_kind(ctx, FORTRAN_STMT_Attribute);
            size_t j = k + 1;
            if ((sv_eq_cstr(w, "intent") || sv_eq_cstr(w, "bind")) && fortran_token_is_op(tokens, j, "(")) {
                size_t c = fortran_expr_close(tokens, j);
                if (c >= tokens.count) return fail_keyword(sink, j, w);
                j = c + 1;
            }
            if (fortran_token_is_op(tokens, j, "::")) j++;
            if (j == tokens.count) {
                if (sv_eq_cstr(w, "save") || sv_eq_cstr(w, "public") || sv_eq_cstr(w, "private") || sv_eq_cstr(w, "sequence")) return true;
                return fail_keyword(sink, j, w);
            }
            // save /blk/; public operator(+)
            for (size_t q = j; q < tokens.count; q++) {
                if (fortran_token_is_name(tokens, q) && !(fortran_token_is_keyword(tokens, q, "operator") || fortran_token_is_keyword(tokens, q, "assignment")) && !(q > j && fortran_token_is_op(tokens, q - 1, "/"))) {
                    if (q == j || fortran_token_is_op(tokens, q - 1, ",")) sink->entity(ctx, q, false, false);
                }
            }
            if (sv_eq_cstr(w, "dimension") || sv_eq_cstr(w, "allocatable") || sv_eq_cstr(w, "pointer") || sv_eq_cstr(w, "target") || sv_eq_cstr(w, "codimension")) {
                if (!fortran_decl_entities(tokens, j, tokens.count, false, sink)) {
                    // pointer (p, t): Cray pointers
                    if (!sink->scan(ctx, j, tokens.count, FORTRAN_REF_READ)) return fail_keyword(sink, j, w);
                }
                dispatch->dedup_entities(ctx);
            } else if (!sink->scan(ctx, j, tokens.count, FORTRAN_REF_READ)) {
                return fail_keyword(sink, j, w);
            }
            return true;
        }
        if (sv_eq_cstr(w, "data")) {
            sink->set_kind(ctx, FORTRAN_STMT_Data);
            // data obj-list /values/ [,] ...
            size_t j = k + 1;
            while (j < tokens.count) {
                size_t s = j;
                int d = 0;
                while (j < tokens.count && !(d == 0 && fortran_token_is_op(tokens, j, "/"))) {
                    if (fortran_token_is_op(tokens, j, "(")) d++;
                    else if (fortran_token_is_op(tokens, j, ")")) d--;
                    j++;
                }
                if (j >= tokens.count || j == s) return fail_stmt(sink, j, "DATA");
                sink->scan(ctx, s, j, FORTRAN_REF_WRITE);
                j++;
                size_t e = j;
                while (e < tokens.count && !fortran_token_is_op(tokens, e, "/")) e++;
                if (e >= tokens.count) return fail_stmt(sink, e, "DATA");
                sink->scan(ctx, j, e, FORTRAN_REF_READ);
                j = e + 1;
                if (fortran_token_is_op(tokens, j, ",")) j++;
            }
            return true;
        }
        if (sv_eq_cstr(w, "format")) {
            sink->set_kind(ctx, FORTRAN_STMT_Format);
            if (!fortran_token_is_op(tokens, k + 1, "(") && !fortran_token_is_op(tokens, k + 1, "(/"))
                return sink->fail(ctx, k + 1, "Missing leading left parenthesis in format string at (1)");
            return true;
        }
        if (sv_eq_cstr(w, "entry")) {
            sink->set_kind(ctx, FORTRAN_STMT_Entry);
            if (!fortran_token_is_name(tokens, k + 1)) return fail_stmt(sink, k + 1, "ENTRY");
            emit_name(tokens, k + 1, true, unit);
            return true;
        }
        if (sv_eq_cstr(w, "include")) {
            sink->set_kind(ctx, FORTRAN_STMT_Include);
            return true;
        }
    }
    // ---- executable statements ----
    if (sv_eq_cstr(w, "call")) {
        sink->set_kind(ctx, FORTRAN_STMT_Call);
        size_t j = k + 1;
        if (!fortran_token_is_name(tokens, j)) return fail_stmt(sink, j, "CALL");
        size_t e = j + 1;
        for (;;) {
            if (fortran_token_is_op(tokens, e, "(") || fortran_token_is_op(tokens, e, "[")) {
                size_t c = fortran_expr_close(tokens, e);
                if (c >= tokens.count) return fail_stmt(sink, e, "CALL");
                e = c + 1;
            } else if (fortran_token_is_op(tokens, e, "%") && fortran_token_is_name(tokens, e + 1)) {
                e += 2;
            } else {
                break;
            }
        }
        if (e != tokens.count) return fail_stmt(sink, e, "CALL");
        sink->scan(ctx, j, tokens.count, FORTRAN_REF_CALL);
        // alternate-return labels: call s(x, *10)
        for (size_t q = j; q + 1 < tokens.count; q++) {
            if (fortran_token_is_op(tokens, q, "*") && fortran_token_at(tokens, q + 1).kind == FORTRAN_TOKEN_INT && (fortran_token_is_op(tokens, q - 1, ",") || fortran_token_is_op(tokens, q - 1, "(")))
                flow->label(ctx, q + 1);
        }
        // the procedure itself may be a component: call obj%method()
        return true;
    }
    if (sv_eq_cstr(w, "if")) return fortran_parse_if(tokens, k, flow);
    if (sv_eq_cstr(w, "elseif") || (sv_eq_cstr(w, "else") && fortran_token_is_keyword(tokens, k + 1, "if"))) {
        if (action) return sink->fail(ctx, k, "Unclassifiable statement at (1)");
        size_t j = sv_eq_cstr(w, "elseif") ? k : k + 1;
        if (!fortran_token_is_op(tokens, j + 1, "(")) return fail_stmt(sink, j + 1, "ELSE IF");
        size_t c = fortran_expr_close(tokens, j + 1);
        if (c >= tokens.count) return fail_stmt(sink, j + 1, "ELSE IF");
        sink->scan(ctx, j + 2, c, FORTRAN_REF_READ);
        sink->set_kind(ctx, FORTRAN_STMT_ElseIf);
        if (c + 1 == tokens.count) return sink->fail(ctx, c + 1, "Syntax error in ELSE IF statement at (1)");
        if (!fortran_token_is_keyword(tokens, c + 1, "then") || (c + 2 != tokens.count && !fortran_token_is_name(tokens, c + 2))) return sink->fail(ctx, c + 1, "Syntax error in ELSE IF statement at (1)");
        return true;
    }
    if (sv_eq_cstr(w, "else") && !action) {
        if (fortran_token_is_keyword(tokens, k + 1, "where") || fortran_token_is_keyword(tokens, k + 1, "elsewhere")) return fortran_parse_simple_block(tokens, k + 2, FORTRAN_STMT_ElseWhere, false, sink);
        sink->set_kind(ctx, FORTRAN_STMT_Else);
        if (k + 1 != tokens.count && !(fortran_token_is_name(tokens, k + 1) && k + 2 == tokens.count)) return sink->fail(ctx, k + 1, "Unexpected junk after ELSE statement at (1)");
        return true;
    }
    if (sv_eq_cstr(w, "elsewhere") && !action) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_ElseWhere, false, sink);
    if ((sv_eq_cstr(w, "do") || sv_eq_cstr(w, "dowhile") || sv_eq_cstr(w, "doconcurrent")) && !action) {
        if (!sv_eq_cstr(w, "do")) {
            // split the joined word
            FortranExprToken joined = fortran_token_at(tokens, k);
            FortranExprToken parts[] = {joined, joined};
            parts[0].text = sv_sub(joined.text, 0, 2);
            parts[0].lower = SV_LIT("do");
            parts[1].text = sv_tail(joined.text, 2);
            parts[1].lower = sv_tail(joined.lower, 2);
            tokens = dispatch->replace_tokens(ctx, k, k + 1, parts, 2, false);
        }
        return fortran_parse_do(tokens, k, flow);
    }
    if (sv_eq_cstr(w, "cycle") || sv_eq_cstr(w, "exit")) {
        sink->set_kind(ctx, sv_eq_cstr(w, "cycle") ? FORTRAN_STMT_Cycle : FORTRAN_STMT_Exit);
        if (k + 1 < tokens.count) {
            if (!fortran_token_is_name(tokens, k + 1) || k + 2 != tokens.count) return fail_keyword(sink, k + 1, w);
            sink->reference(ctx, k + 1, FORTRAN_REF_CONSTRUCT);
        }
        return true;
    }
    if (sv_eq_cstr(w, "continue")) {
        sink->set_kind(ctx, FORTRAN_STMT_Continue);
        return k + 1 == tokens.count ? true : sink->fail(ctx, k + 1, "Unclassifiable statement at (1)");
    }
    if ((n2 = fortran_expr_keyword_pair(tokens, k, "go", "to")) != 0) {
        size_t j = k + n2;
        if (fortran_token_at(tokens, j).kind == FORTRAN_TOKEN_INT) {
            sink->set_kind(ctx, FORTRAN_STMT_Goto);
            flow->label(ctx, j);
            return j + 1 == tokens.count ? true : fail_stmt(sink, j + 1, "GOTO");
        }
        if (fortran_token_is_op(tokens, j, "(")) {
            sink->set_kind(ctx, FORTRAN_STMT_ComputedGoto);
            size_t c = fortran_expr_close(tokens, j);
            if (c >= tokens.count || !fortran_parse_label_list(tokens, j + 1, c, flow)) return fail_stmt(sink, j, "GOTO");
            j = c + 1;
            if (fortran_token_is_op(tokens, j, ",")) j++;
            if (j == tokens.count || !sink->scan(ctx, j, tokens.count, FORTRAN_REF_READ)) return fail_stmt(sink, j, "GOTO");
            return true;
        }
        if (fortran_token_is_name(tokens, j)) {
            sink->set_kind(ctx, FORTRAN_STMT_AssignedGoto);
            sink->reference(ctx, j, FORTRAN_REF_READ);
            return true;
        }
        return fail_stmt(sink, j, "GOTO");
    }
    if (sv_eq_cstr(w, "assign")) {
        sink->set_kind(ctx, FORTRAN_STMT_Assign);
        if (fortran_token_at(tokens, k + 1).kind == FORTRAN_TOKEN_INT) flow->label(ctx, k + 1);
        // assign 10 to i (fixed form may glue `TOI`)
        for (size_t q = k + 2; q < tokens.count; q++) {
            if (fortran_token_is_name(tokens, q) && !fortran_token_is_keyword(tokens, q, "to")) sink->reference(ctx, q, FORTRAN_REF_WRITE);
        }
        return true;
    }
    if (((n2 = fortran_expr_keyword_pair(tokens, k, "select", "case")) != 0) && !action) {
        if (!fortran_token_is_op(tokens, k + n2, "(")) return sink->fail(ctx, k + n2, "Syntax error in SELECT statement at (1)");
        return fortran_parse_simple_block(tokens, k + n2, FORTRAN_STMT_SelectCase, true, sink);
    }
    if (((n2 = fortran_expr_keyword_pair(tokens, k, "select", "type")) != 0) && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_SelectType);
        size_t j = k + n2;
        if (!fortran_token_is_op(tokens, j, "(")) return fail_stmt(sink, j, "SELECT TYPE");
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count || c + 1 != tokens.count) return fail_stmt(sink, j, "SELECT TYPE");
        if (fortran_token_is_name(tokens, j + 1) && fortran_token_is_op(tokens, j + 2, "=>")) {
            sink->entity(ctx, j + 1, false, false);
            sink->scan(ctx, j + 3, c, FORTRAN_REF_READ);
        } else {
            sink->scan(ctx, j + 1, c, FORTRAN_REF_READ);
        }
        return true;
    }
    if (((n2 = fortran_expr_keyword_pair(tokens, k, "select", "rank")) != 0) && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_SelectRank);
        size_t j = k + n2;
        if (!fortran_token_is_op(tokens, j, "(")) return fail_stmt(sink, j, "SELECT RANK");
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count) return fail_stmt(sink, j, "SELECT RANK");
        if (fortran_token_is_name(tokens, j + 1) && fortran_token_is_op(tokens, j + 2, "=>")) {
            sink->entity(ctx, j + 1, false, false);
            sink->scan(ctx, j + 3, c, FORTRAN_REF_READ);
        } else {
            sink->scan(ctx, j + 1, c, FORTRAN_REF_READ);
        }
        return true;
    }
    if (sv_eq_cstr(w, "case") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Case);
        if (fortran_token_is_keyword(tokens, k + 1, "default")) return k + 2 == tokens.count || (fortran_token_is_name(tokens, k + 2) && k + 3 == tokens.count) ? true : fail_stmt(sink, k + 2, "CASE");
        if (!fortran_token_is_op(tokens, k + 1, "(")) return fail_stmt(sink, k + 1, "CASE");
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count) return fail_stmt(sink, k + 1, "CASE");
        sink->scan(ctx, k + 2, c, FORTRAN_REF_READ);
        if (c + 1 != tokens.count && !(fortran_token_is_name(tokens, c + 1) && c + 2 == tokens.count)) return fail_stmt(sink, c + 1, "CASE");
        return true;
    }
    if (sv_eq_cstr(w, "casedefault") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Case);
        return true;
    }
    if (sv_eq_cstr(w, "rank") && fortran_token_is_op(tokens, k + 1, "(") && !action) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_RankGuard, true, sink);
    if (sv_eq_cstr(w, "rank") && fortran_token_is_keyword(tokens, k + 1, "default") && !action) return fortran_parse_simple_block(tokens, k + 2, FORTRAN_STMT_RankGuard, false, sink);
    if (sv_eq_cstr(w, "where")) {
        if (!fortran_token_is_op(tokens, k + 1, "(")) return fail_stmt(sink, k + 1, "WHERE");
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count) return fail_stmt(sink, k + 1, "WHERE");
        sink->scan(ctx, k + 2, c, FORTRAN_REF_READ);
        if (c + 1 == tokens.count) {
            if (action) return fail_stmt(sink, c + 1, "WHERE");
            sink->set_kind(ctx, FORTRAN_STMT_Where);
            return true;
        }
        sink->set_kind(ctx, FORTRAN_STMT_WhereStmt);
        if (!fortran_assignment_parse(tokens, c + 1, sink)) return !dispatch->failed(ctx) ? fail_stmt(sink, c + 1, "WHERE") : false;
        sink->set_kind(ctx, FORTRAN_STMT_WhereStmt);
        return true;
    }
    if (sv_eq_cstr(w, "forall")) {
        if (!fortran_token_is_op(tokens, k + 1, "(")) return fail_stmt(sink, k + 1, "FORALL");
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count) return fail_stmt(sink, k + 1, "FORALL");
        for (size_t q = k + 2; q < c; q++) {
            if (fortran_token_is_name(tokens, q) && fortran_token_is_op(tokens, q + 1, "=") && (q == k + 2 || fortran_token_is_op(tokens, q - 1, ","))) sink->reference(ctx, q, FORTRAN_REF_WRITE);
        }
        sink->scan(ctx, k + 2, c, FORTRAN_REF_READ);
        if (c + 1 == tokens.count) {
            if (action) return fail_stmt(sink, c + 1, "FORALL");
            sink->set_kind(ctx, FORTRAN_STMT_Forall);
            return true;
        }
        sink->set_kind(ctx, FORTRAN_STMT_ForallStmt);
        if (!fortran_assignment_parse(tokens, c + 1, sink)) return !dispatch->failed(ctx) ? fail_stmt(sink, c + 1, "FORALL") : false;
        sink->set_kind(ctx, FORTRAN_STMT_ForallStmt);
        return true;
    }
    if (sv_eq_cstr(w, "associate") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Associate);
        if (!fortran_token_is_op(tokens, k + 1, "(")) return fail_stmt(sink, k + 1, "ASSOCIATE");
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count || c + 1 != tokens.count) return fail_stmt(sink, k + 1, "ASSOCIATE");
        for (size_t q = k + 2; q < c;) {
            if (!fortran_token_is_name(tokens, q) || !fortran_token_is_op(tokens, q + 1, "=>")) return sink->fail(ctx, q, "Invalid association target at (1)");
            sink->entity(ctx, q, false, false);
            size_t comma = fortran_expr_find_top(tokens, q + 2, c, ",");
            if (comma == q + 2) return sink->fail(ctx, q, "Invalid association target at (1)");
            sink->scan(ctx, q + 2, comma, FORTRAN_REF_READ);
            q = comma + 1;
        }
        return true;
    }
    if (sv_eq_cstr(w, "block") && !action) {
        sink->set_kind(ctx, FORTRAN_STMT_Block);
        return k + 1 == tokens.count ? true : sink->fail(ctx, k + 1, "Unclassifiable statement at (1)");
    }
    if (sv_eq_cstr(w, "critical") && !action) return fortran_parse_simple_block(tokens, k + 1, FORTRAN_STMT_Critical, false, sink);
    if ((n2 = fortran_expr_keyword_pair(tokens, k, "change", "team")) != 0 && !action) return fortran_parse_simple_block(tokens, k + n2, FORTRAN_STMT_ChangeTeam, true, sink);
    if ((n2 = fortran_expr_keyword_pair(tokens, k, "error", "stop")) != 0 || sv_eq_cstr(w, "stop") || sv_eq_cstr(w, "pause")) {
        sink->set_kind(ctx, sv_eq_cstr(w, "pause") ? FORTRAN_STMT_Pause : n2 ? FORTRAN_STMT_ErrorStop : FORTRAN_STMT_Stop);
        size_t j = k + (n2 ? n2 : 1);
        if (j < tokens.count && !sink->scan(ctx, j, tokens.count, FORTRAN_REF_READ)) return fail_stmt(sink, j, sv_eq_cstr(w, "pause") ? "PAUSE" : "STOP");
        return true;
    }
    if (sv_eq_cstr(w, "return")) {
        sink->set_kind(ctx, FORTRAN_STMT_Return);
        if (k + 1 < tokens.count && !sink->scan(ctx, k + 1, tokens.count, FORTRAN_REF_READ)) return fail_stmt(sink, k + 1, "RETURN");
        return true;
    }
    if (sv_eq_cstr(w, "allocate") || sv_eq_cstr(w, "deallocate") || sv_eq_cstr(w, "nullify")) {
        sink->set_kind(ctx, sv_eq_cstr(w, "allocate") ? FORTRAN_STMT_Allocate : sv_eq_cstr(w, "deallocate") ? FORTRAN_STMT_Deallocate : FORTRAN_STMT_Nullify);
        if (!fortran_token_is_op(tokens, k + 1, "(")) return fail_keyword(sink, k + 1, w);
        size_t c = fortran_expr_close(tokens, k + 1);
        if (c >= tokens.count || c + 1 != tokens.count) return fail_keyword(sink, k + 1, w);
        size_t s = k + 2;
        if (sv_eq_cstr(w, "allocate")) {
            size_t tl = fortran_expr_type_spec(tokens, s);
            size_t dc = fortran_expr_find_top(tokens, s, c, "::");
            if (dc < c) s = dc + 1;
            else if (tl && fortran_token_is_op(tokens, s + tl, "::")) s += tl + 1;
        }
        // objects are written; stat=/errmsg=/source=/mold= keywords
        sink->scan(ctx, s, c, FORTRAN_REF_WRITE);
        for (size_t q = s; q < c; q++) {
            if (fortran_token_is_name(tokens, q) && (q == s || fortran_token_is_op(tokens, q - 1, ","))) {
                bool kw = fortran_token_is_op(tokens, q + 1, "=");
                FortranSourcePos pos = fortran_token_at(tokens, q).pos;
                size_t count = flow->reference_count(ctx);
                for (size_t i = 0; i < count; i++) {
                    FortranSourcePos ref = flow->reference_at(ctx, i).pos;
                    if (ref.line == pos.line && ref.col == pos.col) {
                        flow->set_reference_context(ctx, i, kw ? FORTRAN_REF_KEYWORD : FORTRAN_REF_WRITE);
                    }
                }
            }
        }
        return true;
    }
    static const char *const kIo[] = {"read", "write", "print", "open", "close", "inquire", "backspace",
                                      "endfile", "rewind", "flush", "wait", NULL};
    if (has_word(kIo, w)) return fortran_parse_io(tokens, k, w, flow);
    if (sv_eq_cstr(w, "sync") || sv_eq_cstr(w, "lock") || sv_eq_cstr(w, "unlock") || sv_eq_cstr(w, "event") || sv_eq_cstr(w, "fail") || sv_eq_cstr(w, "form") ||
        sv_eq_cstr(w, "notify") || sv_eq_cstr(w, "syncall") || sv_eq_cstr(w, "syncimages") || sv_eq_cstr(w, "syncmemory")) {
        sink->set_kind(ctx, sv_eq_cstr(w, "lock") || sv_eq_cstr(w, "unlock") ? FORTRAN_STMT_Lock : sv_eq_cstr(w, "event") ? FORTRAN_STMT_Event
                 : sv_eq_cstr(w, "fail") ? FORTRAN_STMT_FailImage : sv_eq_cstr(w, "form") ? FORTRAN_STMT_FormTeam : FORTRAN_STMT_Sync);
        return sink->scan(ctx, k + 1, tokens.count, FORTRAN_REF_READ) ? true : fail_keyword(sink, k + 1, w);
    }
    if (action) {
        // a declaration or block statement after IF (...)
        if (fortran_expr_type_spec(tokens, k) || sv_eq_cstr(w, "do") || sv_eq_cstr(w, "select") || sv_eq_cstr(w, "case") || sv_eq_cstr(w, "else") || sv_eq_cstr(w, "block") ||
            sv_eq_cstr(w, "use") || sv_eq_cstr(w, "implicit") || sv_eq_cstr(w, "contains") || sv_eq_cstr(w, "program") || sv_eq_cstr(w, "subroutine") ||
            sv_eq_cstr(w, "function") || sv_eq_cstr(w, "module"))
            return sink->fail(ctx, k, "Syntax error in IF-clause after (1)");
    }
    // A bare name: a macro the reader could not see (an unresolved #include)?
    if (lenient) {
        sink->scan(ctx, k, tokens.count, FORTRAN_REF_READ);
        sink->set_kind(ctx, FORTRAN_STMT_Unknown);
        return true;
    }
    return sink->fail(ctx, k, "Unclassifiable statement at (1)");
}

bool fortran_classify_statement(FortranExprTokens tokens, size_t index, bool fixed, bool action,
                                bool lenient, const FortranDispatchSink *dispatch) {
    const FortranDeclSink *sink = &dispatch->flow.stmt;
    void *ctx = sink->context;
    const char *unclassifiable = "Unclassifiable statement at (1)";
    if (index >= tokens.count) return sink->fail(ctx, index, unclassifiable);
    if (fixed) {
        FortranFixedName merged;
        if (fortran_fixed_merge_name(tokens, index, &merged)) {
            FortranExprToken name = {
                FORTRAN_TOKEN_NAME, str_view(&merged.text), str_view(&merged.lower),
                fortran_token_at(tokens, index).pos, merged.end,
            };
            tokens = dispatch->replace_tokens(ctx, index, merged.end_index, &name, 1, true);
            str_free(&merged.text);
            str_free(&merged.lower);
            if (fortran_assignment_parse(tokens, index, sink)) return true;
            if (dispatch->failed(ctx)) return false;
            tokens = dispatch->restore_tokens(ctx, index);
        }
    }
    if (fortran_assignment_parse(tokens, index, sink)) return true;
    if (dispatch->failed(ctx)) return false;
    FortranExprToken first = fortran_token_at(tokens, index);
    if (first.kind != FORTRAN_TOKEN_NAME) {
        if (first.kind == FORTRAN_TOKEN_OP && sv_eq_cstr(first.text, ";")) {
            return sink->fail(ctx, index, "Semicolon at (1) needs to be preceded by statement");
        }
        return sink->fail(ctx, index, unclassifiable);
    }
    if (fixed) {
        FortranExprToken split[3];
        size_t count = fortran_fixed_split_keyword(first, split);
        if (count) {
            tokens = dispatch->replace_tokens(ctx, index, index + 1, split, count, false);
            first = fortran_token_at(tokens, index);
        }
    }
    if (!action) {
        FortranUnitParse result = fortran_classify_unit(tokens, index, first.lower, &dispatch->unit);
        if (result != FORTRAN_UNIT_UNMATCHED) return result == FORTRAN_UNIT_PARSED;
    }
    return dispatch_statement(tokens, index, first.lower, action, lenient, dispatch);
}

bool fortran_parse_statement(FortranExprTokens tokens, size_t index, bool fixed, bool lenient,
                             const FortranDispatchSink *dispatch) {
    const FortranDeclSink *sink = &dispatch->flow.stmt;
    if (index >= tokens.count) {
        sink->set_kind(sink->context, FORTRAN_STMT_Unknown);
        return true;
    }
    if (fortran_construct_prefix(tokens, index)) {
        dispatch->construct_prefix(sink->context, index);
        index += 2;
    }
    return fortran_classify_statement(tokens, index, fixed, false, lenient, dispatch);
}
