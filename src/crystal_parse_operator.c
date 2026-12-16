#include "crystal_parse_operator.h"

#include <ctype.h>

#include "crystal_lex_text.h"

CrystalPrecedence crystal_operator_precedence(CrystalTokenKind token) {
    switch (token) {
    case CRYSTAL_TOK_OP_BAR_BAR: return CRYSTAL_PREC_OR;
    case CRYSTAL_TOK_OP_AMP_AMP: return CRYSTAL_PREC_AND;
    case CRYSTAL_TOK_OP_LT:
    case CRYSTAL_TOK_OP_LT_EQ:
    case CRYSTAL_TOK_OP_GT:
    case CRYSTAL_TOK_OP_GT_EQ:
    case CRYSTAL_TOK_OP_LT_EQ_GT: return CRYSTAL_PREC_ORDER;
    case CRYSTAL_TOK_OP_EQ_EQ:
    case CRYSTAL_TOK_OP_BANG_EQ:
    case CRYSTAL_TOK_OP_EQ_TILDE:
    case CRYSTAL_TOK_OP_BANG_TILDE:
    case CRYSTAL_TOK_OP_EQ_EQ_EQ: return CRYSTAL_PREC_COMPARE;
    case CRYSTAL_TOK_OP_BAR:
    case CRYSTAL_TOK_OP_CARET: return CRYSTAL_PREC_BIT_OR;
    case CRYSTAL_TOK_OP_AMP: return CRYSTAL_PREC_BIT_AND;
    case CRYSTAL_TOK_OP_LT_LT:
    case CRYSTAL_TOK_OP_GT_GT: return CRYSTAL_PREC_SHIFT;
    case CRYSTAL_TOK_OP_PLUS:
    case CRYSTAL_TOK_OP_MINUS:
    case CRYSTAL_TOK_OP_AMP_PLUS:
    case CRYSTAL_TOK_OP_AMP_MINUS: return CRYSTAL_PREC_ADD;
    case CRYSTAL_TOK_OP_STAR:
    case CRYSTAL_TOK_OP_SLASH:
    case CRYSTAL_TOK_OP_SLASH_SLASH:
    case CRYSTAL_TOK_OP_PERCENT:
    case CRYSTAL_TOK_OP_AMP_STAR: return CRYSTAL_PREC_MULTIPLY;
    case CRYSTAL_TOK_OP_STAR_STAR:
    case CRYSTAL_TOK_OP_AMP_STAR_STAR: return CRYSTAL_PREC_POWER;
    default: return CRYSTAL_PREC_NONE;
    }
}

void* crystal_parse_binary(CrystalPrecedence precedence, const CrystalParseBinaryOps* ops, void* context) {
    CrystalNodeKind kind = CRYSTAL_NODE_Call;
    if (precedence == CRYSTAL_PREC_OR) kind = CRYSTAL_NODE_Or;
    else if (precedence == CRYSTAL_PREC_AND) kind = CRYSTAL_NODE_And;
    void* left = ops->operand(context);
    for (;;) {
        CrystalTokenKind token = ops->token(context);
        if (token == CRYSTAL_TOK_SPACE) {
            ops->space(context);
        } else if (crystal_operator_precedence(token) == precedence) {
            left = ops->combine(context, left, kind, precedence == CRYSTAL_PREC_POWER, 0);
        } else if (precedence == CRYSTAL_PREC_ADD && token == CRYSTAL_TOK_NUMBER) {
            char prefix = ops->number_prefix(context);
            if (prefix != '+' && prefix != '-') return left;
            left = ops->combine(context, left, kind, false, prefix);
        } else {
            return left;
        }
    }
}

void* crystal_parse_prefix(const CrystalParsePrefixOps* ops, void* context) {
    CrystalParseToken token = ops->token(context);
    if (!crystal_token_is_unary(token.kind)) return ops->atomic(context);
    ops->advance(context);
    void* operand = crystal_parse_prefix(ops, context);
    CrystalNodeKind kind = token.kind == CRYSTAL_TOK_OP_BANG ? CRYSTAL_NODE_Not : CRYSTAL_NODE_Call;
    return ops->wrap(context, token, kind, operand);
}

static bool is_range_operator(CrystalTokenKind token) {
    return token == CRYSTAL_TOK_OP_PERIOD_PERIOD || token == CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD;
}

void* crystal_parse_range(const CrystalParseRangeOps* ops, void* context) {
    void* left = ops->start(context, is_range_operator(ops->token(context)));
    for (;;) {
        CrystalTokenKind token = ops->token(context);
        if (!is_range_operator(token)) return left;
        left = ops->append(context, left, token == CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD);
    }
}

bool crystal_parse_omits_range_end(CrystalTokenKind token, bool end_token) {
    return end_token || token == CRYSTAL_TOK_OP_RPAREN || token == CRYSTAL_TOK_OP_COMMA ||
           token == CRYSTAL_TOK_OP_SEMICOLON || token == CRYSTAL_TOK_OP_EQ_GT || token == CRYSTAL_TOK_NEWLINE;
}

CrystalParseEnd crystal_parse_end_token(CrystalTokenKind token, CrystalKeyword keyword) {
    switch (token) {
    case CRYSTAL_TOK_OP_RCURLY:
    case CRYSTAL_TOK_OP_RSQUARE:
    case CRYSTAL_TOK_OP_PERCENT_RCURLY:
    case CRYSTAL_TOK_EOF_: return CRYSTAL_IS_END;
    default: break;
    }
    switch (keyword) {
    case CRYSTAL_KW_DO:
    case CRYSTAL_KW_END:
    case CRYSTAL_KW_ELSE:
    case CRYSTAL_KW_ELSIF:
    case CRYSTAL_KW_WHEN:
    case CRYSTAL_KW_IN:
    case CRYSTAL_KW_RESCUE:
    case CRYSTAL_KW_ENSURE:
    case CRYSTAL_KW_THEN: return CRYSTAL_END_UNLESS_COLON;
    default: return CRYSTAL_NOT_END;
    }
}

static bool delimiter_or_type_suffix(const CrystalParseTypeOps* ops, void* context) {
    while (true) {
        switch (ops->token(context)) {
        case CRYSTAL_TOK_OP_PERIOD:
            ops->move(context, CRYSTAL_TYPE_NEXT_LINE);
            return ops->token(context) == CRYSTAL_TOK_IDENT && ops->keyword(context) == CRYSTAL_KW_CLASS;
        case CRYSTAL_TOK_OP_QUESTION:
        case CRYSTAL_TOK_OP_STAR:
        case CRYSTAL_TOK_OP_STAR_STAR:
            ops->move(context, CRYSTAL_TYPE_NEXT_SPACE);
            break;
        case CRYSTAL_TOK_OP_MINUS_GT:
        case CRYSTAL_TOK_OP_BAR:
        case CRYSTAL_TOK_OP_COMMA:
        case CRYSTAL_TOK_OP_EQ_GT:
        case CRYSTAL_TOK_NEWLINE:
        case CRYSTAL_TOK_EOF_:
        case CRYSTAL_TOK_OP_EQ:
        case CRYSTAL_TOK_OP_SEMICOLON:
        case CRYSTAL_TOK_OP_LPAREN:
        case CRYSTAL_TOK_OP_RPAREN:
        case CRYSTAL_TOK_OP_LSQUARE:
        case CRYSTAL_TOK_OP_RSQUARE: return true;
        default: return false;
        }
    }
}

static bool type_path_start(const CrystalParseTypeOps* ops, void* context) {
    while (ops->token(context) == CRYSTAL_TOK_CONST) {
        ops->move(context, CRYSTAL_TYPE_NEXT);
        if (ops->token(context) != CRYSTAL_TOK_OP_COLON_COLON) break;
        ops->move(context, CRYSTAL_TYPE_NEXT_LINE);
    }
    ops->move(context, CRYSTAL_TYPE_SKIP_SPACE);
    return delimiter_or_type_suffix(ops, context);
}

bool crystal_parse_type_start(const CrystalParseTypeOps* ops, void* context) {
    while (true) {
        switch (ops->token(context)) {
        case CRYSTAL_TOK_OP_LPAREN:
        case CRYSTAL_TOK_OP_LCURLY:
        case CRYSTAL_TOK_OP_STAR:
            ops->move(context, CRYSTAL_TYPE_NEXT_LINE);
            break;
        case CRYSTAL_TOK_IDENT:
            if (ops->named_tuple(context)) return false;
            if (ops->keyword(context) == CRYSTAL_KW_TYPEOF) return true;
            if (ops->keyword(context) != CRYSTAL_KW_SELF && !ops->nullable_self(context)) return false;
            ops->move(context, CRYSTAL_TYPE_NEXT_SPACE);
            return delimiter_or_type_suffix(ops, context);
        case CRYSTAL_TOK_CONST:
            return !ops->named_tuple(context) && type_path_start(ops, context);
        case CRYSTAL_TOK_OP_COLON_COLON:
            ops->move(context, CRYSTAL_TYPE_NEXT);
            return type_path_start(ops, context);
        case CRYSTAL_TOK_UNDERSCORE:
        case CRYSTAL_TOK_OP_MINUS_GT: return true;
        default: return false;
        }
    }
}

CrystalParseAssignment crystal_parse_assignment(CrystalTokenKind token, bool allow_ops, bool allow_suffix) {
    switch (token) {
    case CRYSTAL_TOK_SPACE: return CRYSTAL_ASSIGN_SPACE;
    case CRYSTAL_TOK_IDENT: return allow_suffix ? CRYSTAL_ASSIGN_STOP : CRYSTAL_ASSIGN_UNEXPECTED;
    case CRYSTAL_TOK_OP_EQ: return CRYSTAL_ASSIGN_SIMPLE;
    default:
        if (crystal_token_is_assignment(token)) {
            return allow_ops ? CRYSTAL_ASSIGN_COMPOUND : CRYSTAL_ASSIGN_UNEXPECTED;
        }
        return CRYSTAL_ASSIGN_STOP;
    }
}

bool crystal_parse_assignable(CrystalNodeKind kind, bool assignable_call) {
    switch (kind) {
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_InstanceVar:
    case CRYSTAL_NODE_ClassVar:
    case CRYSTAL_NODE_Path:
    case CRYSTAL_NODE_Global:
    case CRYSTAL_NODE_Underscore: return true;
    case CRYSTAL_NODE_Call: return assignable_call;
    default: return false;
    }
}

bool crystal_parse_assignment_scope(CrystalNodeKind kind, bool inside_def) {
    return kind == CRYSTAL_NODE_Path ||
           (!inside_def && (kind == CRYSTAL_NODE_InstanceVar || kind == CRYSTAL_NODE_ClassVar));
}

CrystalParseSuffix crystal_parse_suffix(CrystalTokenKind token, CrystalKeyword keyword) {
    switch (token) {
    case CRYSTAL_TOK_SPACE: return CRYSTAL_SUFFIX_SPACE;
    case CRYSTAL_TOK_IDENT:
        switch (keyword) {
        case CRYSTAL_KW_IF: return CRYSTAL_SUFFIX_IF;
        case CRYSTAL_KW_UNLESS: return CRYSTAL_SUFFIX_UNLESS;
        case CRYSTAL_KW_WHILE: return CRYSTAL_SUFFIX_WHILE;
        case CRYSTAL_KW_UNTIL: return CRYSTAL_SUFFIX_UNTIL;
        case CRYSTAL_KW_RESCUE: return CRYSTAL_SUFFIX_RESCUE;
        case CRYSTAL_KW_ENSURE: return CRYSTAL_SUFFIX_ENSURE;
        default: return CRYSTAL_SUFFIX_STOP;
        }
    case CRYSTAL_TOK_OP_RPAREN:
    case CRYSTAL_TOK_OP_COMMA:
    case CRYSTAL_TOK_OP_SEMICOLON:
    case CRYSTAL_TOK_OP_PERCENT_RCURLY:
    case CRYSTAL_TOK_NEWLINE:
    case CRYSTAL_TOK_EOF_: return CRYSTAL_SUFFIX_STOP;
    default: return CRYSTAL_SUFFIX_CHECK_END;
    }
}

void* crystal_parse_expression_list(const CrystalParseExpressionListOps* ops, void* context) {
    if (ops->end(context)) return ops->empty(context);
    void* first = ops->parse(context);
    ops->separator(context, true);
    if (ops->end(context)) return first;
    ops->append(context, first);
    do {
        ops->append(context, ops->parse(context));
        ops->separator(context, false);
    } while (!ops->end(context));
    return ops->finish(context);
}

void* crystal_parse_ternary(const CrystalParseTernaryOps* ops, void* context) {
    void* condition = ops->condition(context);
    while (ops->token(context) == CRYSTAL_TOK_OP_QUESTION) {
        ops->before_true(context, condition);
        void* true_value = crystal_parse_ternary(ops, context);
        ops->before_false(context);
        void* false_value = crystal_parse_ternary(ops, context);
        condition = ops->combine(context, condition, true_value, false_value);
    }
    return condition;
}

bool crystal_parse_percent_array(const CrystalPercentArrayParseOps* ops, void* context) {
    for (;;) {
        const CrystalTokenKind token = ops->advance(context);
        if (token == CRYSTAL_TOK_STRING_ARRAY_END) return true;
        if (token != CRYSTAL_TOK_STRING) return false;
        ops->element(context);
    }
}

bool crystal_parse_collection_tail(CrystalTokenKind closing, const CrystalCollectionParseOps* ops, void* context) {
    while (ops->token(context) != closing) {
        ops->element(context, ops->token(context) == CRYSTAL_TOK_OP_STAR);
        ops->skip(context, false);
        if (ops->token(context) != CRYSTAL_TOK_OP_COMMA) {
            ops->skip(context, true);
            return ops->token(context) == closing;
        }
        ops->advance(context);
    }
    return true;
}

bool crystal_parse_branches(const CrystalBranchParseOps* ops, void* context, bool select, bool has_condition) {
    bool has_clause = false;
    bool exhaustive = false;
    for (;;) {
        const CrystalKeyword keyword = ops->keyword(context);
        switch (keyword) {
            case CRYSTAL_KW_IN:
            case CRYSTAL_KW_WHEN: {
                const bool in_clause = keyword == CRYSTAL_KW_IN;
                if (in_clause && select) break;
                if (has_clause && exhaustive != in_clause) {
                    ops->error(context, exhaustive ? "expected 'in', not 'when'" : "expected 'when', not 'in'", false);
                    return false;
                }
                if (in_clause && !has_condition) {
                    ops->error(context, "exhaustive case (case ... in) requires a case expression (case exp; in ..)",
                               false);
                    return false;
                }
                exhaustive = in_clause;
                has_clause = true;
                ops->clause(context, exhaustive);
                continue;
            }
            case CRYSTAL_KW_ELSE:
                if (select && !has_clause) {
                    ops->error(context, "expecting when", true);
                    return false;
                }
                if (exhaustive) {
                    ops->error(context, "exhaustive case (case ... in) doesn't allow an 'else'", false);
                    return false;
                }
                ops->otherwise(context);
                ops->finish(context);
                return false;
            case CRYSTAL_KW_END:
                if (select && !has_clause) break;
                ops->finish(context);
                return exhaustive;
            default:
                break;
        }
        ops->error(context, "expecting when, else or end", true);
        return false;
    }
}

void crystal_parse_when_conditions(const CrystalWhenParseOps* ops, void* context, bool tuple, bool exhaustive) {
    do {
        if (tuple && ops->tuple_start(context)) ops->tuple(context);
        else ops->condition(context, exhaustive && !tuple);
    } while (!ops->end(context));
}

bool crystal_valid_exhaustive_expression(CrystalNodeKind kind, CrystalNodeKind receiver, StrView name,
                                         bool has_arguments) {
    switch (kind) {
        case CRYSTAL_NODE_NilLiteral:
        case CRYSTAL_NODE_BoolLiteral:
        case CRYSTAL_NODE_Path:
        case CRYSTAL_NODE_Generic:
        case CRYSTAL_NODE_Underscore:
            return true;
        case CRYSTAL_NODE_Call:
            if (has_arguments) return false;
            if (receiver == CRYSTAL_NODE_ImplicitObj) return name.len && name.ptr[name.len - 1] == '?';
            return (receiver == CRYSTAL_NODE_Path || receiver == CRYSTAL_NODE_Generic) &&
                   sv_eq(name, sv_from_cstr("class"));
        default:
            return false;
    }
}

bool crystal_valid_select_when(CrystalNodeKind kind, CrystalNodeKind value) {
    return kind == CRYSTAL_NODE_Call || (kind == CRYSTAL_NODE_Assign && value == CRYSTAL_NODE_Call);
}

void crystal_parse_when_tuple(const CrystalWhenTupleOps* ops, void* context) {
    for (;;) {
        ops->element(context);
        if (!ops->comma(context)) return;
        ops->advance(context);
    }
}

CrystalWhenSeparator crystal_when_separator(CrystalTokenKind token, bool then_keyword) {
    if (then_keyword) return CRYSTAL_WHEN_THEN;
    switch (token) {
        case CRYSTAL_TOK_OP_COMMA: return CRYSTAL_WHEN_COMMA;
        case CRYSTAL_TOK_NEWLINE: return CRYSTAL_WHEN_NEWLINE;
        case CRYSTAL_TOK_OP_SEMICOLON: return CRYSTAL_WHEN_SEMICOLON;
        default: return CRYSTAL_WHEN_INVALID;
    }
}

const char* crystal_when_underscore_error(CrystalTokenKind token, bool single, bool exhaustive) {
    if (!single || token != CRYSTAL_TOK_UNDERSCORE) return NULL;
    return exhaustive ? "'when _' is not supported" : "'when _' is not supported, use 'else' block instead";
}

bool crystal_when_constant(const CrystalWhenNodeOps* ops, const void* node) {
    if (!node) return false;
    const CrystalWhenNode n = ops->read(node);
    switch (n.kind) {
        case CRYSTAL_NODE_NilLiteral:
        case CRYSTAL_NODE_BoolLiteral:
        case CRYSTAL_NODE_CharLiteral:
        case CRYSTAL_NODE_NumberLiteral:
        case CRYSTAL_NODE_StringLiteral:
        case CRYSTAL_NODE_SymbolLiteral:
        case CRYSTAL_NODE_Path:
            return true;
        case CRYSTAL_NODE_ArrayLiteral:
        case CRYSTAL_NODE_TupleLiteral:
            for (size_t i = 0; i < n.count; ++i) {
                if (!crystal_when_constant(ops, ops->element(node, i))) return false;
            }
            return true;
        case CRYSTAL_NODE_RegexLiteral:
            return crystal_when_constant(ops, n.left);
        case CRYSTAL_NODE_RangeLiteral:
            return crystal_when_constant(ops, n.left) && crystal_when_constant(ops, n.right);
        default:
            return false;
    }
}

bool crystal_when_equal(const CrystalWhenNodeOps* ops, const void* a, const void* b) {
    if (a == b) return true;
    if (!a || !b) return false;
    const CrystalWhenNode left = ops->read(a);
    const CrystalWhenNode right = ops->read(b);
    if (left.kind != right.kind) return false;
    switch (left.kind) {
        case CRYSTAL_NODE_NilLiteral:
        case CRYSTAL_NODE_Nop:
            return true;
        case CRYSTAL_NODE_BoolLiteral:
            return left.flag == right.flag;
        case CRYSTAL_NODE_CharLiteral:
            return left.detail == right.detail;
        case CRYSTAL_NODE_NumberLiteral:
        case CRYSTAL_NODE_StringLiteral:
        case CRYSTAL_NODE_SymbolLiteral:
            return left.detail == right.detail && sv_eq(left.text, right.text);
        case CRYSTAL_NODE_Path:
            if (left.flag != right.flag || left.count != right.count) return false;
            for (size_t i = 0; i < left.count; ++i) {
                if (!sv_eq(ops->name(a, i), ops->name(b, i))) return false;
            }
            return true;
        case CRYSTAL_NODE_ArrayLiteral:
        case CRYSTAL_NODE_TupleLiteral:
            if (left.count != right.count ||
                !crystal_when_equal(ops, left.left, right.left) ||
                !crystal_when_equal(ops, left.right, right.right)) return false;
            for (size_t i = 0; i < left.count; ++i) {
                if (!crystal_when_equal(ops, ops->element(a, i), ops->element(b, i))) return false;
            }
            return true;
        case CRYSTAL_NODE_RegexLiteral:
            return left.detail == right.detail && crystal_when_equal(ops, left.left, right.left);
        case CRYSTAL_NODE_RangeLiteral:
            return left.flag == right.flag &&
                   crystal_when_equal(ops, left.left, right.left) &&
                   crystal_when_equal(ops, left.right, right.right);
        default:
            return false;
    }
}

static void append_when_text(void* context, const char* text, size_t length) {
    str_append_n(context, text, length);
}

static bool when_symbol_is_plain(StrView text) {
    if (!crystal_name_is_ident(text.ptr, text.len)) return false;
    for (size_t i = 0; i < text.len; ++i) {
        const unsigned char c = (unsigned char)text.ptr[i];
        if (isalnum(c) || c == '_' || c >= 0x80) continue;
        if ((c == '?' || c == '!' || c == '=') && i + 1 == text.len) continue;
        return false;
    }
    return true;
}

static void render_when_node(Str* out, const CrystalWhenNodeOps* ops, const void* node) {
    const CrystalWhenNode n = ops->read(node);
    switch (n.kind) {
        case CRYSTAL_NODE_NilLiteral:
            str_append_cstr(out, "nil");
            break;
        case CRYSTAL_NODE_BoolLiteral:
            str_append_cstr(out, n.flag ? "true" : "false");
            break;
        case CRYSTAL_NODE_CharLiteral:
            crystal_char_inspect(n.detail, append_when_text, out);
            break;
        case CRYSTAL_NODE_NumberLiteral:
            str_append(out, n.text);
            if (n.detail != CRYSTAL_NUM_I32 && n.detail != CRYSTAL_NUM_F64) {
                str_push(out, '_');
                str_append_cstr(out, crystal_number_kind_name((CrystalNumberKind)n.detail));
            }
            break;
        case CRYSTAL_NODE_SymbolLiteral:
            str_push(out, ':');
            if (when_symbol_is_plain(n.text)) str_append(out, n.text);
            else crystal_string_inspect(n.text.ptr, n.text.len, append_when_text, out);
            break;
        case CRYSTAL_NODE_StringLiteral:
            crystal_string_inspect(n.text.ptr, n.text.len, append_when_text, out);
            break;
        case CRYSTAL_NODE_Path:
            if (n.flag) str_append_cstr(out, "::");
            for (size_t i = 0; i < n.count; ++i) {
                if (i) str_append_cstr(out, "::");
                str_append(out, ops->name(node, i));
            }
            break;
        case CRYSTAL_NODE_ArrayLiteral:
        case CRYSTAL_NODE_TupleLiteral:
            str_push(out, n.kind == CRYSTAL_NODE_TupleLiteral ? '{' : '[');
            for (size_t i = 0; i < n.count; ++i) {
                if (i) str_append_cstr(out, ", ");
                render_when_node(out, ops, ops->element(node, i));
            }
            str_push(out, n.kind == CRYSTAL_NODE_TupleLiteral ? '}' : ']');
            break;
        case CRYSTAL_NODE_RangeLiteral:
            render_when_node(out, ops, n.left);
            str_append_cstr(out, n.flag ? "..." : "..");
            render_when_node(out, ops, n.right);
            break;
        case CRYSTAL_NODE_RegexLiteral:
            str_push(out, '/');
            if (n.left) {
                const CrystalWhenNode pattern = ops->read(n.left);
                if (pattern.kind == CRYSTAL_NODE_StringLiteral) {
                    for (size_t i = 0; i < pattern.text.len; ++i) {
                        const char c = pattern.text.ptr[i];
                        if (c == '/') str_push(out, '\\');
                        str_push(out, c);
                    }
                }
            }
            str_push(out, '/');
            if (n.detail & CRYSTAL_REGEX_IGNORE_CASE) str_push(out, 'i');
            if ((n.detail & CRYSTAL_REGEX_MULTILINE) == CRYSTAL_REGEX_MULTILINE) str_push(out, 'm');
            if (n.detail & CRYSTAL_REGEX_EXTENDED) str_push(out, 'x');
            break;
        case CRYSTAL_NODE_Nop:
            break;
        default:
            str_push(out, '?');
            break;
    }
}

void crystal_render_duplicate_when(Str* out, const CrystalWhenNodeOps* ops, const void* node) {
    str_append_cstr(out, "duplicate when ");
    render_when_node(out, ops, node);
    str_append_cstr(out, " in case");
}

void crystal_parse_conditional(const CrystalConditionalParseOps* ops, void* context, CrystalNodeKind kind,
                               bool check_end) {
    ops->start_body(context);
    ops->body(context);
    const bool is_unless = kind == CRYSTAL_NODE_Unless;
    if (kind == CRYSTAL_NODE_If || is_unless) {
        const CrystalKeyword keyword = ops->keyword(context);
        if (keyword == CRYSTAL_KW_ELSE) ops->otherwise(context, false);
        if (!is_unless && keyword == CRYSTAL_KW_ELSIF) ops->otherwise(context, true);
    }
    if (is_unless) ops->check_end(context);
    ops->record_end(context);
    if (check_end) {
        if (!is_unless) ops->check_end(context);
        ops->advance(context);
    }
}

bool crystal_parse_exception_clauses(const CrystalExceptionParseOps* ops, void* context) {
    bool has_rescue = false;
    bool catch_all = false;
    CrystalKeyword keyword = ops->keyword(context);
    while (keyword == CRYSTAL_KW_RESCUE) {
        const bool specific = ops->rescue(context);
        if (catch_all) {
            ops->error(context, specific ? "specific rescue must come before catch-all rescue"
                                        : "catch-all rescue can only be specified once", false);
            return false;
        }
        catch_all = !specific;
        has_rescue = true;
        keyword = ops->keyword(context);
    }
    if (keyword == CRYSTAL_KW_ELSE) {
        if (!has_rescue) {
            ops->error(context, "'else' is useless without 'rescue'", true);
            return false;
        }
        ops->clause(context, keyword);
        keyword = ops->keyword(context);
    }
    if (keyword == CRYSTAL_KW_ENSURE) ops->clause(context, keyword);
    ops->finish(context);
    return has_rescue;
}

void crystal_parse_rescue_header(const CrystalRescueHeaderOps* ops, void* context) {
    const CrystalTokenKind first = ops->token(context);
    if (first == CRYSTAL_TOK_IDENT) {
        ops->name(context);
        if (ops->token(context) != CRYSTAL_TOK_OP_COLON) return;
        ops->typed_name(context);
    } else if (first != CRYSTAL_TOK_CONST && first != CRYSTAL_TOK_OP_COLON_COLON) {
        return;
    }
    for (;;) {
        ops->type(context);
        if (ops->token(context) != CRYSTAL_TOK_OP_BAR) break;
        ops->next_type(context);
    }
    ops->finish_types(context);
}

CrystalTypeVarsResult crystal_parse_type_vars(const CrystalTypeVarsParseOps* ops, void* context,
                                              StrList* names, int* splat_index) {
    *splat_index = -1;
    if (ops->token(context) != CRYSTAL_TOK_OP_LPAREN) return CRYSTAL_TYPE_VARS_ABSENT;
    ops->advance_space(context, true);
    while (ops->token(context) != CRYSTAL_TOK_OP_RPAREN) {
        if (ops->token(context) == CRYSTAL_TOK_OP_STAR) {
            if (*splat_index >= 0) return CRYSTAL_TYPE_VARS_DUPLICATE_SPLAT;
            *splat_index = (int)names->len;
            ops->advance(context);
        }
        const StrView name = ops->name(context);
        if (!crystal_record_unique_parameter_name(names, name)) return CRYSTAL_TYPE_VARS_DUPLICATE_NAME;
        ops->advance_space(context, false);
        if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
            ops->advance_space(context, true);
        } else {
            ops->check_close(context);
        }
    }
    if (!names->len) return CRYSTAL_TYPE_VARS_EMPTY;
    ops->advance(context);
    return CRYSTAL_TYPE_VARS_PRESENT;
}

void crystal_parse_type_declaration(const CrystalTypeDeclarationParseOps* ops, void* context, CrystalNodeKind kind) {
    ops->name(context);
    if (kind == CRYSTAL_NODE_AnnotationDef) {
        ops->statement_end(context, true);
    } else {
        bool found_space = ops->space(context);
        const bool has_type_vars = ops->type_vars(context);
        bool requires_end;
        if (kind == CRYSTAL_NODE_ClassDef) {
            if (has_type_vars) found_space = ops->space(context);
            requires_end = ops->superclass(context) || !found_space;
        } else {
            requires_end = has_type_vars || !found_space;
        }
        ops->statement_end(context, requires_end);
        ops->body(context);
    }
    ops->finish(context);
}

CrystalDeclarationMember crystal_declaration_member(bool library, CrystalTokenKind token, CrystalKeyword keyword) {
    switch (token) {
        case CRYSTAL_TOK_OP_AT_LSQUARE: return CRYSTAL_MEMBER_ANNOTATION;
        case CRYSTAL_TOK_OP_LCURLY_LCURLY: return CRYSTAL_MEMBER_MACRO_EXPRESSION;
        case CRYSTAL_TOK_OP_LCURLY_PERCENT: return CRYSTAL_MEMBER_MACRO_CONTROL;
        case CRYSTAL_TOK_CONST: return CRYSTAL_MEMBER_CONSTANT;
        case CRYSTAL_TOK_GLOBAL: return library ? CRYSTAL_MEMBER_EXTERNAL_VAR : CRYSTAL_MEMBER_INVALID;
        case CRYSTAL_TOK_CLASS_VAR: return library ? CRYSTAL_MEMBER_INVALID : CRYSTAL_MEMBER_CLASS_VAR;
        case CRYSTAL_TOK_NEWLINE:
        case CRYSTAL_TOK_OP_SEMICOLON:
            return library ? CRYSTAL_MEMBER_INVALID : CRYSTAL_MEMBER_SEPARATOR;
        case CRYSTAL_TOK_IDENT:
            if (!library) return CRYSTAL_MEMBER_METHOD;
            switch (keyword) {
                case CRYSTAL_KW_ALIAS: return CRYSTAL_MEMBER_ALIAS;
                case CRYSTAL_KW_FUN: return CRYSTAL_MEMBER_FUN;
                case CRYSTAL_KW_TYPE: return CRYSTAL_MEMBER_TYPE;
                case CRYSTAL_KW_STRUCT: return CRYSTAL_MEMBER_STRUCT;
                case CRYSTAL_KW_UNION: return CRYSTAL_MEMBER_UNION;
                case CRYSTAL_KW_ENUM: return CRYSTAL_MEMBER_ENUM;
                default: return CRYSTAL_MEMBER_INVALID;
            }
        default:
            return CRYSTAL_MEMBER_INVALID;
    }
}

void crystal_parse_declaration_body(const CrystalDeclarationBodyOps* ops, void* context, bool library) {
    for (;;) {
        if (library) ops->skip(context);
        if (ops->end(context)) return;
        ops->member(context);
    }
}

void crystal_parse_member_declaration(const CrystalMemberDeclarationParseOps* ops, void* context, bool library) {
    ops->name(context);
    if (!library && ops->after_name(context) == CRYSTAL_TOK_OP_COLON) ops->base_type(context);
    ops->statement_end(context, library);
    ops->body(context, library);
    ops->finish(context);
}

void crystal_parse_c_fields(const CrystalCFieldsParseOps* ops, void* context, bool inside_struct) {
    for (;;) {
        CrystalCFieldAction action;
        switch (ops->token(context)) {
            case CRYSTAL_TOK_IDENT: {
                const CrystalKeyword keyword = ops->keyword(context);
                if (keyword == CRYSTAL_KW_END) return;
                action = inside_struct && keyword == CRYSTAL_KW_INCLUDE ? CRYSTAL_C_FIELD_INCLUDE
                                                                       : CRYSTAL_C_FIELD_GROUP;
                break;
            }
            case CRYSTAL_TOK_OP_LCURLY_LCURLY: action = CRYSTAL_C_FIELD_MACRO_EXPRESSION; break;
            case CRYSTAL_TOK_OP_LCURLY_PERCENT: action = CRYSTAL_C_FIELD_MACRO_CONTROL; break;
            case CRYSTAL_TOK_NEWLINE:
            case CRYSTAL_TOK_OP_SEMICOLON: action = CRYSTAL_C_FIELD_SEPARATOR; break;
            default: return;
        }
        ops->member(context, action);
    }
}

void crystal_parse_c_field_names(const CrystalCFieldNamesOps* ops, void* context) {
    ops->name(context, true);
    while (ops->advance(context) == CRYSTAL_TOK_OP_COMMA) {
        ops->advance(context);
        ops->name(context, false);
    }
}

CrystalArgumentNameResult crystal_check_argument_name(StrView name, size_t count, CrystalArgumentNameAt name_at,
                                                       void* context, bool require_nonempty) {
    if (require_nonempty && !name.len) return CRYSTAL_ARGUMENT_NAME_EMPTY;
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq(name, name_at(context, i))) return CRYSTAL_ARGUMENT_NAME_DUPLICATE;
    }
    return CRYSTAL_ARGUMENT_NAME_OK;
}

static bool parse_fun_params(const CrystalFunParseOps* ops, void* context, bool top_level) {
    if (ops->token(context) != CRYSTAL_TOK_OP_LPAREN) return false;
    ops->advance(context);
    bool varargs = false;
    size_t parameter_count = 0;
    for (;;) {
        const CrystalTokenKind token = ops->token(context);
        if (token == CRYSTAL_TOK_OP_RPAREN) break;
        if (token == CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD) {
            varargs = true;
            ops->advance(context);
            ops->close(context, false);
            break;
        }
        const bool named = token == CRYSTAL_TOK_IDENT;
        if (!named && top_level) {
            ops->missing_name(context);
            return false;
        }
        const StrView name = ops->parameter(context, named);
        if (named && crystal_check_argument_name(name, parameter_count, ops->parameter_name, context, false) ==
                         CRYSTAL_ARGUMENT_NAME_DUPLICATE) {
            ops->duplicate_parameter(context);
            return false;
        }
        ops->accept_parameter(context, named);
        ++parameter_count;
        if (ops->token(context) != CRYSTAL_TOK_OP_COMMA) {
            ops->close(context, true);
            break;
        }
        ops->advance(context);
    }
    ops->finish(context);
    return varargs;
}

bool crystal_parse_fun_signature(const CrystalFunParseOps* ops, void* context, bool top_level) {
    ops->advance(context);
    ops->name(context, top_level);
    ops->advance(context);
    if (ops->token(context) == CRYSTAL_TOK_OP_EQ) {
        ops->advance(context);
        switch (ops->token(context)) {
            case CRYSTAL_TOK_IDENT:
            case CRYSTAL_TOK_CONST:
                ops->external_name(context, false);
                ops->advance(context);
                break;
            case CRYSTAL_TOK_DELIMITER_START:
                ops->external_name(context, true);
                break;
            default:
                ops->invalid_external_name(context);
                return false;
        }
    }
    const bool varargs = parse_fun_params(ops, context, top_level);
    if (ops->token(context) == CRYSTAL_TOK_OP_COLON) {
        ops->advance(context);
        ops->return_type(context);
    }
    ops->statement_end(context);
    return varargs;
}

static bool ascii_upper(unsigned char c) { return c >= 'A' && c <= 'Z'; }
static bool ascii_lower(unsigned char c) { return c >= 'a' && c <= 'z'; }
static bool ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }

void crystal_parse_external_var(const CrystalExternalVarParseOps* ops, void* context, StrView name) {
    if (ops->advance(context, true) == CRYSTAL_TOK_OP_EQ) {
        ops->advance(context, false);
        ops->alias(context);
        ops->advance(context, false);
    }
    ops->type(context);
    if (name.len && ascii_upper((unsigned char)name.ptr[0])) {
        ops->invalid_name(context);
        return;
    }
    ops->finish(context);
}

void crystal_render_external_var_error(Str* out, StrView name, StrView type) {
    str_append_cstr(out, "external variables must start with lowercase, use for example `$");
    for (size_t i = 0; i < name.len; ++i) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (ascii_upper(c)) {
            const unsigned char previous = i ? (unsigned char)name.ptr[i - 1] : 0;
            const unsigned char next = i + 1 < name.len ? (unsigned char)name.ptr[i + 1] : 0;
            if (i && previous != '_' && (ascii_lower(previous) || ascii_digit(previous) || ascii_lower(next))) {
                str_push(out, '_');
            }
            c = (unsigned char)(c + ('a' - 'A'));
        }
        str_push(out, (char)c);
    }
    str_append_cstr(out, " = ");
    str_append(out, name);
    str_append_cstr(out, " : ");
    str_append(out, type);
    str_push(out, '`');
}

bool crystal_parse_type_list_tail(const CrystalTypeListParseOps* ops, void* context, bool proc) {
    CrystalTokenKind token = ops->token(context);
    if (proc && token == CRYSTAL_TOK_OP_MINUS_GT) return true;
    const CrystalTokenKind separator = proc ? CRYSTAL_TOK_OP_COMMA : CRYSTAL_TOK_OP_BAR;
    bool has_tail = false;
    while (token == separator && (!proc || ops->type_start(context))) {
        ops->next_type(context);
        has_tail = true;
        token = ops->token(context);
    }
    return has_tail;
}

void crystal_parse_type_suffixes(const CrystalTypeSuffixParseOps* ops, void* context) {
    for (;;) {
        const CrystalTokenKind suffix = ops->token(context);
        switch (suffix) {
            case CRYSTAL_TOK_OP_PERIOD:
                ops->advance(context, true);
                ops->metaclass_end(context);
                break;
            case CRYSTAL_TOK_OP_LSQUARE:
                ops->advance(context, true);
                ops->array_size(context);
                ops->array_end(context);
                break;
            case CRYSTAL_TOK_OP_QUESTION:
            case CRYSTAL_TOK_OP_STAR:
            case CRYSTAL_TOK_OP_STAR_STAR:
                break;
            default:
                return;
        }
        ops->advance(context, false);
        ops->apply(context, suffix);
    }
}

static bool is_integer_type_argument(CrystalNodeKind kind) {
    switch (kind) {
        case CRYSTAL_NODE_NumberLiteral:
        case CRYSTAL_NODE_SizeOf:
        case CRYSTAL_NODE_InstanceSizeOf:
        case CRYSTAL_NODE_AlignOf:
        case CRYSTAL_NODE_InstanceAlignOf:
        case CRYSTAL_NODE_OffsetOf:
            return true;
        default:
            return false;
    }
}

bool crystal_parse_generic_arguments(const CrystalGenericArgsParseOps* ops, void* context) {
    if (ops->token(context) == CRYSTAL_TOK_OP_RPAREN) return false;
    bool has_integer = false;
    CrystalTokenKind token;
    do {
        const CrystalNodeKind kind = ops->argument(context);
        has_integer |= is_integer_type_argument(kind);
        token = ops->token(context);
        if (token != CRYSTAL_TOK_OP_COMMA) break;
        ops->advance(context);
        token = ops->token(context);
    } while (token != CRYSTAL_TOK_OP_RPAREN);
    return token == CRYSTAL_TOK_OP_MINUS_GT && !has_integer;
}

CrystalAtomicType crystal_atomic_type(CrystalTokenKind token, CrystalKeyword keyword, StrView identifier) {
    switch (token) {
        case CRYSTAL_TOK_IDENT:
            if (keyword == CRYSTAL_KW_SELF) return CRYSTAL_ATOMIC_TYPE_SELF;
            if (sv_eq(identifier, sv_from_cstr("self?"))) return CRYSTAL_ATOMIC_TYPE_NILABLE_SELF;
            if (keyword == CRYSTAL_KW_TYPEOF) return CRYSTAL_ATOMIC_TYPE_TYPEOF;
            return CRYSTAL_ATOMIC_TYPE_INVALID;
        case CRYSTAL_TOK_UNDERSCORE: return CRYSTAL_ATOMIC_TYPE_UNDERSCORE;
        case CRYSTAL_TOK_CONST:
        case CRYSTAL_TOK_OP_COLON_COLON: return CRYSTAL_ATOMIC_TYPE_GENERIC;
        case CRYSTAL_TOK_OP_LCURLY: return CRYSTAL_ATOMIC_TYPE_TUPLE;
        case CRYSTAL_TOK_OP_MINUS_GT: return CRYSTAL_ATOMIC_TYPE_PROC;
        case CRYSTAL_TOK_OP_LPAREN: return CRYSTAL_ATOMIC_TYPE_GROUP;
        default: return CRYSTAL_ATOMIC_TYPE_INVALID;
    }
}

void crystal_parse_grouped_type(const CrystalGroupedTypeParseOps* ops, void* context) {
    ops->advance(context);
    ops->input(context, true);
    CrystalTokenKind token = ops->token(context);
    if (token == CRYSTAL_TOK_OP_RPAREN) {
        ops->close(context);
        if (ops->token(context) == CRYSTAL_TOK_OP_MINUS_GT) ops->output(context, false);
        else ops->group(context);
        return;
    }
    while (token == CRYSTAL_TOK_OP_COMMA) {
        ops->advance(context);
        if (ops->token(context) == CRYSTAL_TOK_OP_RPAREN) {
            token = CRYSTAL_TOK_OP_RPAREN;
            break;
        }
        ops->input(context, false);
        token = ops->token(context);
    }
    if (token == CRYSTAL_TOK_OP_MINUS_GT) {
        ops->output(context, true);
        ops->close(context);
    } else {
        ops->close(context);
        ops->output(context, false);
    }
}

void crystal_parse_path_segments(const CrystalPathParseOps* ops, void* context) {
    while (ops->segment(context) == CRYSTAL_TOK_OP_COLON_COLON) ops->separator(context);
}

void crystal_parse_comma_list(const CrystalCommaListParseOps* ops, void* context, CrystalTokenKind closing,
                              bool allow_trailing) {
    ops->element(context);
    while (ops->token(context) == CRYSTAL_TOK_OP_COMMA) {
        ops->advance(context);
        if (allow_trailing && ops->token(context) == closing) return;
        ops->element(context);
    }
}

void crystal_parse_named_call_args(const CrystalNamedCallParseOps* ops, void* context, bool allow_newline) {
    bool first = true;
    for (;;) {
        const CrystalTokenKind token = ops->argument(context, first);
        if (token != CRYSTAL_TOK_OP_COMMA) {
            if (token == CRYSTAL_TOK_NEWLINE && allow_newline) ops->newline(context);
            return;
        }
        const CrystalTokenKind next = ops->comma(context);
        if (next == CRYSTAL_TOK_OP_RPAREN || next == CRYSTAL_TOK_OP_AMP || next == CRYSTAL_TOK_OP_RSQUARE) return;
        first = false;
    }
}

static bool call_space(uint32_t c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

void* crystal_parse_call_argument(const CrystalCallArgumentParseOps* ops, void* context, CrystalTokenKind token,
                                  bool out, uint32_t next_char, bool after_double_splat) {
    if (out) {
        if (!after_double_splat) return ops->out_argument(context);
        ops->error(context, "out argument not allowed after double splat", NULL);
        return NULL;
    }
    const bool whitespace = call_space(next_char);
    CrystalNodeKind splat = CRYSTAL_NODE_Nop;
    if (!whitespace) {
        if (token == CRYSTAL_TOK_OP_STAR) splat = CRYSTAL_NODE_Splat;
        if (token == CRYSTAL_TOK_OP_STAR_STAR) splat = CRYSTAL_NODE_DoubleSplat;
    }
    if (after_double_splat && splat == CRYSTAL_NODE_Splat) {
        ops->error(context, "splat not allowed after double splat", NULL);
        return NULL;
    }
    if (splat != CRYSTAL_NODE_Nop) ops->advance(context);
    void* node = ops->expression(context);
    if (after_double_splat && splat != CRYSTAL_NODE_DoubleSplat) {
        ops->error(context, "argument not allowed after double splat", node);
        return NULL;
    }
    return splat == CRYSTAL_NODE_Nop ? node : ops->splat(context, node, splat);
}

void crystal_parse_call_list(const CrystalCallListParseOps* ops, void* context, bool parenthesized) {
    bool after_double_splat = false;
    if (parenthesized) ops->advance(context, false);
    for (;;) {
        const CrystalTokenKind token = ops->token(context);
        if (parenthesized ? token == CRYSTAL_TOK_OP_RPAREN : ops->command_end(context, token)) break;
        if (ops->block(context) || ops->named(context)) return;
        const CrystalCallArgumentResult result = ops->argument(context, after_double_splat);
        if (result == CRYSTAL_CALL_NAMED) return;
        after_double_splat = result == CRYSTAL_CALL_DOUBLE_SPLAT;
        ops->skip_space(context);
        if (ops->token(context) != CRYSTAL_TOK_OP_COMMA) {
            if (parenthesized) ops->check_close(context);
            break;
        }
        ops->advance(context, true);
    }
    if (parenthesized) ops->finish(context);
}

bool crystal_command_argument_start(CrystalTokenKind token, CrystalKeyword keyword, uint32_t next,
                                     bool check_sign, bool allow_curly, bool allow_beginless_range,
                                     bool stop_on_yield, bool (*colon_space)(void* context), void* context) {
    switch (token) {
        case CRYSTAL_TOK_OP_AMP:
        case CRYSTAL_TOK_OP_STAR:
        case CRYSTAL_TOK_OP_STAR_STAR:
        case CRYSTAL_TOK_OP_COLON_COLON:
            if (call_space(next)) return false;
            break;
        case CRYSTAL_TOK_OP_PLUS:
        case CRYSTAL_TOK_OP_MINUS:
            if (check_sign && call_space(next)) return false;
            break;
        case CRYSTAL_TOK_OP_LCURLY:
            if (!allow_curly) return false;
            break;
        case CRYSTAL_TOK_OP_PERIOD_PERIOD:
        case CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD:
            if (!allow_beginless_range) return false;
            break;
        case CRYSTAL_TOK_CHAR: case CRYSTAL_TOK_STRING: case CRYSTAL_TOK_DELIMITER_START:
        case CRYSTAL_TOK_STRING_ARRAY_START: case CRYSTAL_TOK_SYMBOL_ARRAY_START: case CRYSTAL_TOK_NUMBER:
        case CRYSTAL_TOK_IDENT: case CRYSTAL_TOK_SYMBOL: case CRYSTAL_TOK_INSTANCE_VAR: case CRYSTAL_TOK_CLASS_VAR:
        case CRYSTAL_TOK_CONST: case CRYSTAL_TOK_GLOBAL: case CRYSTAL_TOK_OP_DOLLAR_TILDE:
        case CRYSTAL_TOK_OP_DOLLAR_QUESTION: case CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX: case CRYSTAL_TOK_OP_LPAREN:
        case CRYSTAL_TOK_OP_BANG: case CRYSTAL_TOK_OP_LSQUARE: case CRYSTAL_TOK_OP_LSQUARE_RSQUARE:
        case CRYSTAL_TOK_OP_TILDE: case CRYSTAL_TOK_OP_MINUS_GT: case CRYSTAL_TOK_OP_LCURLY_LCURLY:
        case CRYSTAL_TOK_MAGIC_DIR: case CRYSTAL_TOK_MAGIC_END_LINE: case CRYSTAL_TOK_MAGIC_FILE:
        case CRYSTAL_TOK_MAGIC_LINE: case CRYSTAL_TOK_UNDERSCORE:
            break;
        default:
            return false;
    }

    switch (keyword) {
        case CRYSTAL_KW_END: return token != CRYSTAL_TOK_IDENT || colon_space(context);
        case CRYSTAL_KW_IF: case CRYSTAL_KW_UNLESS: case CRYSTAL_KW_WHILE: case CRYSTAL_KW_UNTIL:
        case CRYSTAL_KW_RESCUE: case CRYSTAL_KW_ENSURE:
            return colon_space(context);
        case CRYSTAL_KW_YIELD:
            return !stop_on_yield || colon_space(context);
        default:
            return true;
    }
}

CrystalCallEntry crystal_call_entry(CrystalTokenKind token, bool stop_on_do, bool control,
                                    bool (*consume_space)(void* context), void* context) {
    if (token == CRYSTAL_TOK_OP_LPAREN) return CRYSTAL_CALL_ENTRY_PAREN;
    if (token != CRYSTAL_TOK_SPACE) return CRYSTAL_CALL_ENTRY_NONE;
    if (consume_space(context)) {
        if (stop_on_do) return CRYSTAL_CALL_ENTRY_STOPPED_DO;
        if (control) return CRYSTAL_CALL_ENTRY_INVALID_DO;
    }
    return CRYSTAL_CALL_ENTRY_COMMAND;
}

bool crystal_call_block_arg_follows(CrystalTokenKind token, uint32_t next) {
    return token == CRYSTAL_TOK_OP_AMP && !call_space(next);
}

void crystal_parse_block_arg(const CrystalBlockArgParseOps* ops, void* context, bool parenthesized) {
    if (ops->advance(context) == CRYSTAL_TOK_OP_PERIOD) {
        ops->shorthand(context, ops->next_char(context) == '%');
    } else {
        ops->expression(context);
    }
    ops->finish(context, parenthesized);
}

CrystalSpecialMethod crystal_special_method(CrystalKeyword keyword, bool macro_expression) {
    switch (keyword) {
        case CRYSTAL_KW_IS_A_QUESTION: return CRYSTAL_SPECIAL_METHOD_IS_A;
        case CRYSTAL_KW_AS: return CRYSTAL_SPECIAL_METHOD_AS;
        case CRYSTAL_KW_AS_QUESTION: return CRYSTAL_SPECIAL_METHOD_NILABLE_AS;
        case CRYSTAL_KW_RESPONDS_TO_QUESTION: return CRYSTAL_SPECIAL_METHOD_RESPONDS_TO;
        case CRYSTAL_KW_NIL_QUESTION: return macro_expression ? CRYSTAL_SPECIAL_METHOD_NONE : CRYSTAL_SPECIAL_METHOD_NIL;
        default: return CRYSTAL_SPECIAL_METHOD_NONE;
    }
}

CrystalReceiverSuffix crystal_receiver_suffix(CrystalTokenKind token, CrystalNodeKind receiver, bool immediate) {
    switch (token) {
        case CRYSTAL_TOK_OP_PERIOD: return CRYSTAL_RECEIVER_DOT;
        case CRYSTAL_TOK_OP_LSQUARE_RSQUARE: return CRYSTAL_RECEIVER_EMPTY_INDEX;
        case CRYSTAL_TOK_OP_LSQUARE: return CRYSTAL_RECEIVER_INDEX;
        case CRYSTAL_TOK_SPACE: return immediate ? CRYSTAL_RECEIVER_STOP : CRYSTAL_RECEIVER_SPACE;
        case CRYSTAL_TOK_NEWLINE:
            if (immediate) return CRYSTAL_RECEIVER_STOP;
            switch (receiver) {
                case CRYSTAL_NODE_ClassDef:
                case CRYSTAL_NODE_ModuleDef:
                case CRYSTAL_NODE_EnumDef:
                case CRYSTAL_NODE_FunDef:
                case CRYSTAL_NODE_Def:
                    return CRYSTAL_RECEIVER_STOP;
                default:
                    return CRYSTAL_RECEIVER_NEWLINE;
            }
        default:
            return CRYSTAL_RECEIVER_STOP;
    }
}

CrystalMethodAssignment crystal_method_assignment(CrystalTokenKind token) {
    if (token == CRYSTAL_TOK_OP_EQ) return CRYSTAL_METHOD_SETTER;
    if (crystal_token_is_assignment(token)) return CRYSTAL_METHOD_COMPOUND_ASSIGN;
    return CRYSTAL_METHOD_CALL;
}

void* crystal_parse_setter_argument(const CrystalSetterArgParseOps* ops, void* context) {
    if (ops->advance(context, false) != CRYSTAL_TOK_OP_LPAREN) {
        ops->skip_newlines(context);
        return ops->argument(context, true);
    }
    if (ops->next_char(context) != '*') return ops->argument(context, false);
    ops->advance(context, true);
    void* argument = ops->argument(context, true);
    ops->close(context);
    return argument;
}

bool crystal_parse_index_suffix(const CrystalIndexSuffixParseOps* ops, void* context, bool empty) {
    if (empty) {
        ops->empty(context);
        return false;
    }
    ops->arguments(context);
    const bool question = ops->close(context) == CRYSTAL_TOK_OP_QUESTION;
    ops->finish(context, question);
    return question;
}

void crystal_parse_block_parameters(const CrystalBlockParamsParseOps* ops, void* context, CrystalTokenKind closing) {
    bool found_splat = false;
    for (int index = 0;; ++index) {
        found_splat = ops->parameter(context, found_splat, index);
        const CrystalTokenKind token = ops->advance(context);
        if (token == closing) return;
        if (token != CRYSTAL_TOK_OP_COMMA) {
            ops->invalid_separator(context);
            return;
        }
        if (ops->advance(context) == closing) return;
    }
}

CrystalBlockStart crystal_block_start(CrystalTokenKind token, bool do_keyword, bool stop_on_do, bool has_block) {
    if (do_keyword) {
        if (stop_on_do) return CRYSTAL_BLOCK_NONE;
        return has_block ? CRYSTAL_BLOCK_DUPLICATE : CRYSTAL_BLOCK_DO;
    }
    if (token == CRYSTAL_TOK_OP_LCURLY) return has_block ? CRYSTAL_BLOCK_DUPLICATE : CRYSTAL_BLOCK_CURLY;
    return CRYSTAL_BLOCK_NONE;
}

bool crystal_invalid_parameter_keyword(CrystalKeyword keyword) {
    switch (keyword) {
        case CRYSTAL_KW_BEGIN: case CRYSTAL_KW_NIL: case CRYSTAL_KW_TRUE: case CRYSTAL_KW_FALSE: case CRYSTAL_KW_YIELD:
        case CRYSTAL_KW_WITH: case CRYSTAL_KW_ABSTRACT: case CRYSTAL_KW_DEF: case CRYSTAL_KW_MACRO: case CRYSTAL_KW_REQUIRE:
        case CRYSTAL_KW_CASE: case CRYSTAL_KW_SELECT: case CRYSTAL_KW_IF: case CRYSTAL_KW_UNLESS: case CRYSTAL_KW_INCLUDE:
        case CRYSTAL_KW_EXTEND: case CRYSTAL_KW_CLASS: case CRYSTAL_KW_STRUCT: case CRYSTAL_KW_MODULE: case CRYSTAL_KW_ENUM:
        case CRYSTAL_KW_WHILE: case CRYSTAL_KW_UNTIL: case CRYSTAL_KW_RETURN: case CRYSTAL_KW_NEXT: case CRYSTAL_KW_BREAK:
        case CRYSTAL_KW_LIB: case CRYSTAL_KW_FUN: case CRYSTAL_KW_ALIAS: case CRYSTAL_KW_POINTEROF: case CRYSTAL_KW_SIZEOF:
        case CRYSTAL_KW_OFFSETOF: case CRYSTAL_KW_INSTANCE_SIZEOF: case CRYSTAL_KW_TYPEOF: case CRYSTAL_KW_PRIVATE:
        case CRYSTAL_KW_PROTECTED: case CRYSTAL_KW_ASM: case CRYSTAL_KW_OUT: case CRYSTAL_KW_SELF: case CRYSTAL_KW_IN:
        case CRYSTAL_KW_END: case CRYSTAL_KW_ALIGNOF: case CRYSTAL_KW_INSTANCE_ALIGNOF:
            return true;
        default:
            return false;
    }
}

static StrView parameter_list_name(void* context, size_t index) {
    const StrList* names = context;
    return str_view(&names->items[index]);
}

bool crystal_record_unique_parameter_name(StrList* names, StrView name) {
    if (crystal_check_argument_name(name, names->len, parameter_list_name, names, false) !=
        CRYSTAL_ARGUMENT_NAME_OK) return false;
    strlist_push(names, name);
    return true;
}

void crystal_parse_free_vars(const CrystalFreeVarsParseOps* ops, void* context, StrList* names) {
    for (;;) {
        if (!crystal_record_unique_parameter_name(names, ops->name(context))) {
            ops->duplicate(context);
            return;
        }
        if (ops->advance(context) != CRYSTAL_TOK_OP_COMMA) return;
        ops->advance(context);
    }
}

CrystalParameterPrefix crystal_parameter_prefix(CrystalTokenKind token, bool found_splat, bool found_double_splat) {
    if (token == CRYSTAL_TOK_OP_AMP) return CRYSTAL_PARAM_PREFIX_BLOCK;
    if (found_double_splat) return CRYSTAL_PARAM_PREFIX_AFTER_DOUBLE_SPLAT;
    if (token == CRYSTAL_TOK_OP_STAR) return found_splat ? CRYSTAL_PARAM_PREFIX_DUPLICATE_SPLAT : CRYSTAL_PARAM_PREFIX_SPLAT;
    if (token == CRYSTAL_TOK_OP_STAR_STAR) return CRYSTAL_PARAM_PREFIX_DOUBLE_SPLAT;
    return CRYSTAL_PARAM_PREFIX_PLAIN;
}

const char* crystal_parameter_default_error(CrystalParameterPrefix prefix, bool has_default,
                                            bool found_default, bool found_splat) {
    if (has_default) {
        if (prefix == CRYSTAL_PARAM_PREFIX_SPLAT) return "splat parameter can't have default value";
        if (prefix == CRYSTAL_PARAM_PREFIX_DOUBLE_SPLAT) return "double splat parameter can't have default value";
    } else if (found_default && !found_splat && prefix == CRYSTAL_PARAM_PREFIX_PLAIN) {
        return "parameter must have a default value";
    }
    return NULL;
}

CrystalParameterNameResult crystal_check_parameter_names(CrystalParameterNames names, bool has_external,
    size_t count, CrystalParameterNames (*read)(void* context, size_t index), void* context) {
    for (size_t i = 0; i < count; ++i) {
        const CrystalParameterNames previous = read(context, i);
        if (sv_eq(previous.internal, names.internal)) return CRYSTAL_PARAM_DUPLICATE_INTERNAL;
        if (has_external && sv_eq(previous.external, names.external)) return CRYSTAL_PARAM_DUPLICATE_EXTERNAL;
    }
    return CRYSTAL_PARAM_NAMES_OK;
}

int crystal_parse_declared_parameters(const CrystalDeclaredParamsParseOps* ops, void* context) {
    bool found_default = false;
    int splat_index = -1;
    ops->advance(context);
    for (int index = 0; ops->token(context) != CRYSTAL_TOK_OP_RPAREN; ++index) {
        const CrystalDeclaredParam param = ops->parameter(context, found_default, splat_index >= 0);
        if (ops->token(context) == CRYSTAL_TOK_EOF_) {
            ops->check_close(context, false);
            break;
        }
        found_default |= param.default_value;
        if (splat_index < 0 && param.splat) splat_index = index;
        if (param.block) {
            ops->check_close(context, false);
            break;
        }
        if (ops->token(context) == CRYSTAL_TOK_OP_COMMA) ops->advance(context);
        else ops->check_close(context, true);
    }
    return splat_index;
}

CrystalDeclaredParamsResult crystal_check_declared_parameters(StrView name, size_t count, int splat_index,
    bool last_unnamed, bool double_splat, bool block, bool method) {
    if (method && crystal_name_is_setter(name.ptr, name.len)) {
        if (count > 1 || splat_index >= 0 || double_splat) return CRYSTAL_DECLARED_PARAMS_SETTER_ARITY;
        if (block) return CRYSTAL_DECLARED_PARAMS_SETTER_BLOCK;
    }
    if (splat_index >= 0 && (size_t)splat_index + 1 == count && last_unnamed) {
        return CRYSTAL_DECLARED_PARAMS_BARE_SPLAT;
    }
    return CRYSTAL_DECLARED_PARAMS_OK;
}

void crystal_parse_method_tail(const CrystalMethodTailParseOps* ops, void* context, bool abstract_method) {
    if (ops->token(context) == CRYSTAL_TOK_OP_COLON) ops->return_type(context);
    if (ops->after_space_forall(context)) ops->free_vars(context);
    if (!abstract_method) {
        const bool empty = ops->start_body(context);
        ops->body(context, empty);
    }
}

bool crystal_parse_macro_body(const CrystalMacroBodyParseOps* ops, void* context) {
    bool trim = ops->begin(context);
    for (;;) {
        const CrystalTokenKind token = ops->advance(context, trim);
        trim = false;
        switch (token) {
            case CRYSTAL_TOK_MACRO_LITERAL: ops->literal(context); break;
            case CRYSTAL_TOK_MACRO_EXPRESSION_START:
                trim = ops->expression(context);
                break;
            case CRYSTAL_TOK_MACRO_CONTROL_START:
                if (!ops->control(context, &trim)) return false;
                break;
            case CRYSTAL_TOK_MACRO_VAR: ops->variable(context); break;
            case CRYSTAL_TOK_MACRO_END: return true;
            default:
                ops->error(context, token == CRYSTAL_TOK_EOF_);
                return false;
        }
    }
}

CrystalMacroControl crystal_macro_control(CrystalKeyword keyword) {
    switch (keyword) {
        case CRYSTAL_KW_FOR: return CRYSTAL_MACRO_CONTROL_FOR;
        case CRYSTAL_KW_IF: return CRYSTAL_MACRO_CONTROL_IF;
        case CRYSTAL_KW_UNLESS: return CRYSTAL_MACRO_CONTROL_UNLESS;
        case CRYSTAL_KW_BEGIN: return CRYSTAL_MACRO_CONTROL_BEGIN;
        case CRYSTAL_KW_ELSE:
        case CRYSTAL_KW_ELSIF:
        case CRYSTAL_KW_END: return CRYSTAL_MACRO_CONTROL_STOP;
        case CRYSTAL_KW_VERBATIM: return CRYSTAL_MACRO_CONTROL_VERBATIM;
        default: return CRYSTAL_MACRO_CONTROL_EXPRESSION;
    }
}

void* crystal_parse_macro_if(const CrystalMacroIfParseOps* ops, void* context, bool check_end, bool unless) {
    if (ops->condition(context) != CRYSTAL_TOK_OP_PERCENT_RCURLY && check_end) {
        return ops->inline_expression(context);
    }
    const CrystalKeyword keyword = ops->then_body(context);
    switch (keyword) {
        case CRYSTAL_KW_ELSE:
            ops->else_body(context, false);
            break;
        case CRYSTAL_KW_ELSIF:
            if (unless) {
                ops->error(context);
                return NULL;
            }
            ops->else_body(context, true);
            break;
        case CRYSTAL_KW_END:
            break;
        default:
            ops->error(context);
            return NULL;
    }
    if (check_end) ops->finish(context, keyword != CRYSTAL_KW_END);
    return ops->result(context);
}

bool crystal_macro_trim_marker(uint32_t current, uint32_t next) {
    return current == '\\' && call_space(next);
}

CrystalNodeKind crystal_macro_splat(CrystalTokenKind token) {
    switch (token) {
        case CRYSTAL_TOK_OP_STAR: return CRYSTAL_NODE_Splat;
        case CRYSTAL_TOK_OP_STAR_STAR: return CRYSTAL_NODE_DoubleSplat;
        default: return CRYSTAL_NODE_Nop;
    }
}

CrystalMatchIndex crystal_parse_match_index(StrView text) {
    CrystalMatchIndex index = {.digits = text};
    if (text.len && text.ptr[text.len - 1] == '?') {
        index.question = true;
        --index.digits.len;
    }
    if (!index.digits.len) return index;

    int32_t value = 0;
    for (size_t i = 0; i < index.digits.len; ++i) {
        const unsigned char c = (unsigned char)index.digits.ptr[i];
        if (!ascii_digit(c)) return index;
        const int digit = c - '0';
        if (value > (INT32_MAX - digit) / 10) return index;
        value = value * 10 + digit;
    }
    index.value = value;
    index.valid = true;
    return index;
}

StrView crystal_magic_directory(StrView filename) {
    if (!filename.len) return sv_from_cstr("?");
    const size_t slash = sv_rfind_char(filename, '/');
    if (slash == SV_NPOS) return sv_from_cstr(".");
    return sv_sub(filename, 0, slash ? slash : 1);
}

CrystalNodeKind crystal_type_argument_kind(CrystalTokenKind token, CrystalKeyword keyword) {
    if (token == CRYSTAL_TOK_NUMBER) return CRYSTAL_NODE_NumberLiteral;
    if (token != CRYSTAL_TOK_IDENT) return CRYSTAL_NODE_Union;
    switch (keyword) {
        case CRYSTAL_KW_SIZEOF: return CRYSTAL_NODE_SizeOf;
        case CRYSTAL_KW_INSTANCE_SIZEOF: return CRYSTAL_NODE_InstanceSizeOf;
        case CRYSTAL_KW_ALIGNOF: return CRYSTAL_NODE_AlignOf;
        case CRYSTAL_KW_INSTANCE_ALIGNOF: return CRYSTAL_NODE_InstanceAlignOf;
        case CRYSTAL_KW_OFFSETOF: return CRYSTAL_NODE_OffsetOf;
        default: return CRYSTAL_NODE_Union;
    }
}

const char* crystal_offset_operand_error(CrystalTokenKind token, CrystalNumberKind number) {
    if (token == CRYSTAL_TOK_INSTANCE_VAR) return NULL;
    if (token == CRYSTAL_TOK_NUMBER) {
        return number == CRYSTAL_NUM_I32 ? NULL : "expecting an integer offset, not '";
    }
    return "expecting an instance variable or a integer offset, not '";
}

void crystal_parse_intrinsic(const CrystalIntrinsicParseOps* ops, void* context, CrystalNodeKind kind) {
    const bool offset = kind == CRYSTAL_NODE_OffsetOf;
    ops->advance(context, false);
    ops->check(context, CRYSTAL_TOK_OP_LPAREN);
    ops->advance(context, true);
    ops->operand(context, kind);
    ops->skip(context, !offset);
    if (offset) {
        ops->check(context, CRYSTAL_TOK_OP_COMMA);
        ops->advance(context, true);
        ops->offset(context);
        ops->advance(context, true);
    }
    ops->record_end(context);
    ops->check(context, CRYSTAL_TOK_OP_RPAREN);
    ops->advance(context, false);
}

static uint32_t skip_lookahead_space(uint32_t current, CrystalLookaheadAdvance advance, void* context) {
    while (call_space(current)) current = advance(context);
    return current;
}

bool crystal_lookahead_colon_space(uint32_t current, CrystalLookaheadAdvance advance, void* context) {
    return skip_lookahead_space(current, advance, context) == ':' && call_space(advance(context));
}

bool crystal_lookahead_sign(uint32_t current, CrystalLookaheadAdvance advance, void* context) {
    const uint32_t next = skip_lookahead_space(current, advance, context);
    return next == '+' || next == '-';
}

void crystal_parse_variable_declaration(const CrystalVariableDeclarationParseOps* ops, void* context) {
    ops->advance(context);
    if (ops->type(context) == CRYSTAL_TOK_OP_EQ) {
        ops->advance(context);
        ops->initializer(context);
    }
}

CrystalBraceLiteral crystal_brace_literal(CrystalTokenKind token, bool splat, bool adjacent,
                                          bool string_key, bool empty_key, bool allow_named) {
    switch (token) {
        case CRYSTAL_TOK_OP_COMMA: return CRYSTAL_BRACE_TUPLE_COMMA;
        case CRYSTAL_TOK_OP_RCURLY: return CRYSTAL_BRACE_TUPLE;
        case CRYSTAL_TOK_NEWLINE: return CRYSTAL_BRACE_TUPLE_NEWLINE;
        case CRYSTAL_TOK_OP_COLON:
            if (splat) return CRYSTAL_BRACE_INVALID_SPLAT;
            if (!adjacent) return CRYSTAL_BRACE_INVALID_SPACE;
            if (!string_key) return CRYSTAL_BRACE_HASH;
            if (!allow_named) return CRYSTAL_BRACE_INVALID_NAMED;
            if (empty_key) return CRYSTAL_BRACE_EMPTY_KEY;
            return CRYSTAL_BRACE_NAMED_TUPLE;
        default:
            return splat ? CRYSTAL_BRACE_INVALID_SPLAT : CRYSTAL_BRACE_HASH;
    }
}

const char* crystal_parse_collection_types(const CrystalCollectionTypesParseOps* ops, void* context,
                                           bool hash, bool allow_types, bool has_types, bool empty) {
    if (!allow_types) return NULL;
    if (!has_types) {
        if (!empty) return NULL;
        return hash ? "for empty hashes use '{} of KeyType => ValueType'" : "for empty arrays use '[] of ElementType'";
    }
    ops->advance(context);
    ops->type(context, false);
    if (hash) {
        ops->arrow(context);
        ops->advance(context);
        ops->type(context, true);
    }
    return NULL;
}

CrystalNodeKind crystal_typed_literal(const CrystalTypedLiteralParseOps* ops, void* context, CrystalTokenKind token) {
    if (token != CRYSTAL_TOK_OP_LCURLY) return CRYSTAL_NODE_Nop;
    const CrystalNodeKind body = ops->body(context);
    if (ops->of_after_space(context)) {
        ops->error(context, true);
        return CRYSTAL_NODE_Nop;
    }
    if (body == CRYSTAL_NODE_TupleLiteral) return CRYSTAL_NODE_ArrayLiteral;
    if (body == CRYSTAL_NODE_HashLiteral) return CRYSTAL_NODE_HashLiteral;
    ops->error(context, false);
    return CRYSTAL_NODE_Nop;
}

void crystal_parse_paren_expression(const CrystalParenExpressionParseOps* ops, void* context) {
    if (ops->open(context) == CRYSTAL_TOK_OP_RPAREN) {
        ops->close(context, true);
        return;
    }
    ops->before_expression(context);
    for (;;) {
        CrystalTokenKind token = ops->expression(context);
        if (token == CRYSTAL_TOK_NEWLINE || token == CRYSTAL_TOK_OP_SEMICOLON) {
            token = ops->statement_end(context);
            if (token != CRYSTAL_TOK_OP_RPAREN) continue;
        }
        if (token == CRYSTAL_TOK_OP_RPAREN) ops->close(context, false);
        else ops->error(context);
        return;
    }
}

CrystalControlValue crystal_control_value(size_t count, CrystalNodeKind first) {
    if (!count) return CRYSTAL_CONTROL_NO_VALUE;
    if (count == 1 && first != CRYSTAL_NODE_Splat) return CRYSTAL_CONTROL_SINGLE_VALUE;
    return CRYSTAL_CONTROL_TUPLE_VALUE;
}

int crystal_yield_arity(int previous, bool has_args, size_t count) {
    const int minimum = previous < 0 ? 0 : previous;
    const int arity = (int)count;
    return has_args && arity > minimum ? arity : minimum;
}
