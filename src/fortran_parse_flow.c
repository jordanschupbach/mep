#include "fortran_parse_flow.h"
#include "fortran_parse_token_access.h"

static bool fail_stmt(const FortranDeclSink *sink, size_t index, const char *statement) {
    Str error = str_printf("Syntax error in %s statement at (1)", statement);
    bool result = sink->fail(sink->context, index, str_cstr(&error));
    str_free(&error);
    return result;
}

static bool fail_io(const FortranDeclSink *sink, size_t index, StrView keyword) {
    Str name = str_from(keyword);
    str_ascii_upper(&name);
    bool result = fail_stmt(sink, index, str_cstr(&name));
    str_free(&name);
    return result;
}

bool fortran_parse_label_list(FortranExprTokens tokens, size_t k, size_t to, const FortranFlowSink *flow) {
    const FortranDeclSink *sink = &flow->stmt;
    for (size_t j = k; j < to; j++) {
        if (fortran_token_at(tokens, j).kind == FORTRAN_TOKEN_INT) {
            flow->label(sink->context, j);
        } else if (!fortran_token_is_op(tokens, j, ",")) {
            return false;
        }
    }
    return true;
}

bool fortran_parse_if(FortranExprTokens tokens, size_t k, const FortranFlowSink *flow) {
    const FortranDeclSink *sink = &flow->stmt;
    size_t j = k + 1;
    if (!fortran_token_is_op(tokens, j, "(")) return sink->fail(sink->context, j, "Unclassifiable statement at (1)");
    size_t c = fortran_expr_close(tokens, j);
    if (c >= tokens.count) return sink->fail(sink->context, tokens.count, "Syntax error in IF-expression at (1)");
    if (c == j + 1) return sink->fail(sink->context, j + 1, "Syntax error in IF-expression at (1)");
    if (!sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ)) {
        return sink->fail(sink->context, j, "Syntax error in IF-expression at (1)");
    }
    j = c + 1;
    if (j == tokens.count) return sink->fail(sink->context, j, "Syntax error in IF-clause after (1)");
    if (fortran_token_is_keyword(tokens, j, "then") && j + 1 == tokens.count) {
        sink->set_kind(sink->context, FORTRAN_STMT_If);
        return true;
    }
    if (fortran_token_at(tokens, j).kind == FORTRAN_TOKEN_INT) {
        sink->set_kind(sink->context, FORTRAN_STMT_ArithmeticIf);
        if (!fortran_parse_label_list(tokens, j, tokens.count, flow)) {
            return sink->fail(sink->context, j, "Syntax error in IF-clause after (1)");
        }
        return true;
    }
    sink->set_kind(sink->context, FORTRAN_STMT_LogicalIf);
    // the action statement
    FortranStmtKind action;
    if (!flow->classify_action(sink->context, j, &action)) return false;
    sink->set_kind(sink->context, FORTRAN_STMT_LogicalIf);
    if (action == FORTRAN_STMT_If || action == FORTRAN_STMT_LogicalIf || action == FORTRAN_STMT_Do ||
        action == FORTRAN_STMT_End || fortran_stmt_is_unit(action) || action == FORTRAN_STMT_TypeDecl ||
        action == FORTRAN_STMT_SelectCase || action == FORTRAN_STMT_Else || action == FORTRAN_STMT_ElseIf) {
        return sink->fail(sink->context, j, "Syntax error in IF-clause after (1)");
    }
    return true;
}

bool fortran_parse_do(FortranExprTokens tokens, size_t k, const FortranFlowSink *flow) {
    const FortranDeclSink *sink = &flow->stmt;
    sink->set_kind(sink->context, FORTRAN_STMT_Do);
    size_t j = k + 1;
    if (fortran_token_at(tokens, j).kind == FORTRAN_TOKEN_INT) {
        flow->do_label(sink->context, fortran_label_significant(fortran_token_at(tokens, j).text));
        flow->label(sink->context, j);
        j++;
        if (fortran_token_is_op(tokens, j, ",")) j++;
    } else if (fortran_token_is_op(tokens, j, ",")) {
        j++;  // `do, i = 1, n`
    }
    if (j == tokens.count) return true;
    if (fortran_token_is_keyword(tokens, j, "while") || fortran_token_is_keyword(tokens, j, "concurrent")) {
        bool conc = fortran_token_is_keyword(tokens, j, "concurrent");
        j++;
        if (!fortran_token_is_op(tokens, j, "(")) return fail_stmt(sink, j, "DO");
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count) return fail_stmt(sink, j, "DO");
        if (conc) {
            // (i = 1:n, j = 1:m, mask): index names are written
            size_t s = j + 1;
            size_t type_len = fortran_expr_type_spec(tokens, s);
            if (type_len && fortran_token_is_op(tokens, s + type_len, "::")) s += type_len + 1;
            for (size_t q = s; q < c; q++) {
                if (fortran_token_is_name(tokens, q) &&
                    fortran_token_is_op(tokens, q + 1, "=") &&
                    (q == s || fortran_token_is_op(tokens, q - 1, ","))) {
                    sink->reference(sink->context, q, FORTRAN_REF_WRITE);
                    q++;
                    size_t comma = fortran_expr_find_top(tokens, q + 1, c, ",");
                    sink->scan(sink->context, q + 1, comma, FORTRAN_REF_READ);
                    q = comma;
                } else {
                    size_t comma = fortran_expr_find_top(tokens, q, c, ",");
                    sink->scan(sink->context, q, comma, FORTRAN_REF_READ);
                    q = comma;
                }
            }
        } else if (!sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ)) {
            return fail_stmt(sink, j, "DO WHILE");
        }
        j = c + 1;
        while (j < tokens.count && fortran_token_is_name(tokens, j)) {  // locality specs: local(x) shared(y) default(none) reduce(+:s)
            if (!fortran_token_is_op(tokens, j + 1, "(")) return fail_stmt(sink, j, "DO");
            c = fortran_expr_close(tokens, j + 1);
            if (c >= tokens.count) return fail_stmt(sink, j, "DO");
            j = c + 1;
        }
        if (j != tokens.count) return fail_stmt(sink, j, "DO");
        return true;
    }
    // var = e1, e2 [, e3]
    if (!fortran_token_is_name(tokens, j) || !fortran_token_is_op(tokens, j + 1, "=")) return fail_stmt(sink, j, "DO");
    sink->reference(sink->context, j, FORTRAN_REF_WRITE);
    size_t c1 = fortran_expr_find_top(tokens, j + 2, tokens.count, ",");
    if (c1 >= tokens.count || c1 == j + 2) return sink->fail(sink->context, c1, "Syntax error in iterator at (1)");
    if (!sink->scan(sink->context, j + 2, tokens.count, FORTRAN_REF_READ)) {
        return sink->fail(sink->context, j, "Syntax error in iterator at (1)");
    }
    return true;
}

bool fortran_parse_io(FortranExprTokens tokens, size_t k, StrView w, const FortranFlowSink *flow) {
    const FortranDeclSink *sink = &flow->stmt;
    bool reading = sv_eq_cstr(w, "read");
    bool writing = sv_eq_cstr(w, "write");
    bool printing = sv_eq_cstr(w, "print");
    FortranRefContext item_context = reading ? FORTRAN_REF_WRITE : FORTRAN_REF_READ;
    sink->set_kind(sink->context, printing ? FORTRAN_STMT_Print : FORTRAN_STMT_Io);
    size_t j = k + 1;

    if (printing || (reading && !fortran_token_is_op(tokens, j, "("))) {
        // format [, items]
        if (j == tokens.count) return fail_io(sink, j, w);
        if (fortran_token_at(tokens, j).kind == FORTRAN_TOKEN_INT) {
            flow->label(sink->context, j);
            j++;
        } else if (fortran_token_is_op(tokens, j, "*")) {
            j++;
        } else {
            size_t c = fortran_expr_find_top(tokens, j, tokens.count, ",");
            if (!sink->scan(sink->context, j, c, FORTRAN_REF_READ)) return fail_io(sink, j, w);
            j = c;
        }
        if (j == tokens.count) return true;
        if (!fortran_token_is_op(tokens, j, ",")) return fail_io(sink, j, w);
        if (j + 1 == tokens.count) return fail_io(sink, j + 1, w);
        if (!sink->scan(sink->context, j + 1, tokens.count, item_context)) return fail_io(sink, j, w);
        return true;
    }
    bool paren_form = reading || writing || sv_eq_cstr(w, "open") || sv_eq_cstr(w, "close") || sv_eq_cstr(w, "inquire") || sv_eq_cstr(w, "wait") ||
                      sv_eq_cstr(w, "flush") || sv_eq_cstr(w, "rewind") || sv_eq_cstr(w, "backspace") || sv_eq_cstr(w, "endfile");
    if (!paren_form) return sink->scan(sink->context, j, tokens.count, FORTRAN_REF_READ) ? true : fail_io(sink, j, w);
    if (!fortran_token_is_op(tokens, j, "(")) {
        if (writing || sv_eq_cstr(w, "open") || sv_eq_cstr(w, "close") || sv_eq_cstr(w, "inquire") || sv_eq_cstr(w, "wait"))
            return fail_io(sink, j, w);
        // rewind 10, flush u
        return sink->scan(sink->context, j, tokens.count, FORTRAN_REF_READ) ? true : fail_io(sink, j, w);
    }
    size_t c = fortran_expr_close(tokens, j);
    if (c >= tokens.count) return fail_io(sink, j, w);
    // control list: labels as ERR=, END=, EOR=, FMT=, or a bare label in 2nd position
    for (size_t q = j + 1; q < c; q++) {
        if (fortran_token_is_name(tokens, q) &&
            fortran_token_is_op(tokens, q + 1, "=") &&
            (fortran_token_is_op(tokens, q - 1, "(") || fortran_token_is_op(tokens, q - 1, ","))) {
            StrView kw = fortran_token_at(tokens, q).lower;
            if ((sv_eq_cstr(kw, "err") || sv_eq_cstr(kw, "end") || sv_eq_cstr(kw, "eor") || sv_eq_cstr(kw, "fmt")) &&
                fortran_token_at(tokens, q + 2).kind == FORTRAN_TOKEN_INT)
                flow->label(sink->context, q + 2);
        } else if (fortran_token_at(tokens, q).kind == FORTRAN_TOKEN_INT &&
            fortran_token_is_op(tokens, q - 1, ",") &&
            (fortran_token_is_op(tokens, q + 1, ",") || q + 1 == c) &&
                   fortran_expr_find_top(tokens, j + 1, c, ",") == q - 1) {
            // the bare format label: second item of the control list, at its top level
            flow->label(sink->context, q);
        }
    }
    if (!sink->scan(sink->context, j, c + 1, FORTRAN_REF_READ)) return fail_io(sink, j, w);
    // control-list keywords are not variables
    size_t reference_count = flow->reference_count(sink->context);
    for (size_t i = 0; i < reference_count; i++) {
        if (flow->reference_at(sink->context, i).context == FORTRAN_REF_WRITE) {
            flow->set_reference_context(sink->context, i, FORTRAN_REF_KEYWORD);
        }
    }
    j = c + 1;
    if (j == tokens.count) return true;
    if (!reading && !writing) {
        if (sv_eq_cstr(w, "inquire") && reference_count > 0) {
            return sink->scan(sink->context, j, tokens.count, FORTRAN_REF_READ) ? true : fail_io(sink, j, w);
        }
        return fail_io(sink, j, w);
    }
    if (fortran_token_is_op(tokens, j, ",")) j++;  // extension: read(...) , x
    if (j == tokens.count) return fail_io(sink, j, w);
    if (!sink->scan(sink->context, j, tokens.count, item_context)) return fail_io(sink, j, w);
    if (reading) {
        // every top-level item is written
        int d = 0;
        for (size_t q = j; q < tokens.count; q++) {
            if (fortran_token_is_op(tokens, q, "(")) d++;
            else if (fortran_token_is_op(tokens, q, ")")) d--;
            else if (d == 0 && fortran_token_is_name(tokens, q) && (q == j || fortran_token_is_op(tokens, q - 1, ","))) {
                FortranSourcePos pos = fortran_token_at(tokens, q).pos;
                size_t count = flow->reference_count(sink->context);
                for (size_t i = 0; i < count; i++) {
                    FortranSourcePos ref = flow->reference_at(sink->context, i).pos;
                    if (ref.line == pos.line && ref.col == pos.col) {
                        flow->set_reference_context(sink->context, i, FORTRAN_REF_WRITE);
                    }
                }
            }
        }
    }
    return true;
}

bool fortran_parse_simple_block(FortranExprTokens tokens, size_t k, FortranStmtKind kind,
                                bool need_parens, const FortranDeclSink *sink) {
    sink->set_kind(sink->context, kind);
    size_t j = k;
    if (need_parens) {
        if (!fortran_token_is_op(tokens, j, "(")) {
            return sink->fail(sink->context, j, "Unclassifiable statement at (1)");
        }
        size_t c = fortran_expr_close(tokens, j);
        if (c >= tokens.count) {
            return sink->fail(sink->context, tokens.count, "Expected a right parenthesis in expression at (1)");
        }
        sink->scan(sink->context, j + 1, c, FORTRAN_REF_READ);
        j = c + 1;
    }
    if (j != tokens.count) {
        if (!sink->scan(sink->context, j, tokens.count, FORTRAN_REF_READ)) {
            return sink->fail(sink->context, j, "Unclassifiable statement at (1)");
        }
    }
    return true;
}
