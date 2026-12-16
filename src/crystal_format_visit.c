#include "crystal_format_internal.h"
typedef struct {
    CrFormatter *f;
    CrNode *node;
    CrystalTokenKind prefix;
} LiteralList;
static CrystalListState list_state(const void *data) {
    CrFormatter *f = ((const LiteralList *)data)->f;
    return (CrystalListState){f->tok_->type, f->state.indent_, f->state.column_,
                              sv_starts_with(f->tok_->raw, SV_LIT("%")), f->lexer_.heredocs.len != 0};
}
static void list_open(void *data, CrystalTokenKind prefix) {
    CrFormatter *f = ((LiteralList *)data)->f;
    cf_slash_is_regex(f);
    cf_write_token(f, prefix);
}
static bool list_space(void *data) { return cf_skip_space(((LiteralList *)data)->f, false, true); }
static void list_line(void *data, int indent) {
    CrFormatter *f = ((LiteralList *)data)->f;
    int prev = crystal_format_enter_indent(&f->state, indent);
    cf_consume_newlines(f, false);
    crystal_format_leave_indent(&f->state, prev, true);
    cf_skip_space_or_newline(f, false, false, false);
}
static void list_empty(void *data, int indent, CrystalTokenKind token) {
    CrFormatter *f = ((LiteralList *)data)->f;
    cf_skip_space_or_newline_at(f, indent, true, true, false);
    cf_write_token(f, token);
}
static void list_write(void *data, const char *text) { cf_write(((LiteralList *)data)->f, sv_from_cstr(text)); }
static void list_element(void *data, size_t i, int indent, bool line) {
    LiteralList *list = data;
    CrFormatter *f = list->f;
    CrNode *n = list->node;
    bool hash = n->kind == CRYSTAL_NODE_HashLiteral;
    bool named = n->kind == CRYSTAL_NODE_NamedTupleLiteral;
    if (line && (hash || named || n->exps.items[i]->kind != CRYSTAL_NODE_Nop))
        cf_write_indent(f, indent);
    int prev = crystal_format_enter_indent(&f->state, indent);
    if (hash)
        cf_format_hash_entry(f, f->state.current_hash_, n->entries.items[i]);
    else if (named)
        cf_format_named_tuple_entry(f, f->state.current_hash_, n->named_entries.items[i]);
    else
        cf_accept(f, n->exps.items[i]);
    crystal_format_leave_indent(&f->state, prev, true);
}
static bool list_comment(void *data, int indent, bool comma) {
    return cf_skip_space_at(((LiteralList *)data)->f, indent, comma);
}
static void list_advance(void *data) {
    CrFormatter *f = ((LiteralList *)data)->f;
    cf_slash_is_regex(f);
    cf_next_token(f);
}
static void list_finish(void *data, CrystalTokenKind suffix, bool nl, bool comment, bool first, bool space) {
    cf_finish_list(((LiteralList *)data)->f, suffix, nl, comment, first, space);
}
static void literal_elements(CrFormatter *f, CrNode *node, CrystalTokenKind prefix, CrystalTokenKind suffix) {
    static const CrystalListOps ops = {list_state, list_open,    list_space,   list_line,    list_empty,
                                       list_write, list_element, list_comment, list_advance, list_finish};
    LiteralList list = {f, node, prefix};
    size_t count = node->kind == CRYSTAL_NODE_HashLiteral         ? node->entries.len
                   : node->kind == CRYSTAL_NODE_NamedTupleLiteral ? node->named_entries.len
                                                                  : node->exps.len;
    crystal_format_list(count, prefix, suffix, &ops, &list);
}

void cf_accept(CrFormatter *self, CrNode *node) {
    if (self->error.len || self->lexer_.error.message.len)
        return;
    if (!node) {
        cf_error(self, SV_LIT("BUG: nil node"));
        return;
    }
    cf_visit(self, node);
    // end_visit_any
    if (!(node->kind == CRYSTAL_NODE_StringInterpolation))
        self->state.last_is_heredoc_ = false;
}
bool cf_visit(CrFormatter *self, CrNode *node) {
    const CrystalNodeKind kind = node->kind;

    switch (node->kind) {
    case CRYSTAL_NODE_Nop:
        return false;
    case CRYSTAL_NODE_Expressions:
        return cf_visit_expressions(self, node);
    case CRYSTAL_NODE_NilLiteral:
    case CRYSTAL_NODE_BoolLiteral:
    case CRYSTAL_NODE_CharLiteral:
    case CRYSTAL_NODE_SymbolLiteral:
    case CRYSTAL_NODE_NumberLiteral:
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_InstanceVar:
    case CRYSTAL_NODE_ClassVar:
    case CRYSTAL_NODE_Global:
    case CRYSTAL_NODE_MagicConstant:
    case CRYSTAL_NODE_Underscore:
        return cf_visit_simple_node(self, node);
    case CRYSTAL_NODE_StringLiteral:
        return cf_visit_string_literal(self, node);
    case CRYSTAL_NODE_StringInterpolation:
        if (self->tok_->delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_HEREDOC) {
            // For heredoc, only write the start: on a newline will print it
            CrToken *saved = xmalloc(sizeof(*saved));
            *saved = *self->tok_;
            CrystalFormatHeredoc *info = crystal_format_queue_heredoc(&self->state, node, saved);
            arena_push(self->lexer_.arena, &self->lexer_.heredocs,
                       ((CrystalQueuedHeredoc){self->tok_->delimiter_state, info}));

            cf_write(self, self->tok_->raw);
            cf_next_token(self);
            return false;
        }
        cf_check(self, CRYSTAL_TOK_DELIMITER_START);
        return cf_visit_string_interpolation(self, node, self->tok_, self->state.line_, self->state.column_,
                                             self->state.indent_, self->state.string_continuation_, false);
    case CRYSTAL_NODE_RegexLiteral:
        return cf_visit_regex_literal(self, node);
    case CRYSTAL_NODE_ArrayLiteral:
        return cf_visit_array_literal(self, node);
    case CRYSTAL_NODE_TupleLiteral:
        literal_elements(self, node, CRYSTAL_TOK_OP_LCURLY, CRYSTAL_TOK_OP_RCURLY);
        return false;
    case CRYSTAL_NODE_HashLiteral:
        return cf_visit_hash_literal(self, node);
    case CRYSTAL_NODE_NamedTupleLiteral:
        return cf_visit_named_tuple_literal(self, node);
    case CRYSTAL_NODE_RangeLiteral:
        return cf_visit_joined_expression(self, node, node->left, node->right, NULL);
    case CRYSTAL_NODE_Path:
        return cf_visit_path(self, node);
    case CRYSTAL_NODE_Generic:
        return cf_visit_generic(self, node);
    case CRYSTAL_NODE_Union:
        return cf_visit_union(self, node);
    case CRYSTAL_NODE_If:
        if (node->ternary)
            return cf_visit_joined_expression(self, node, node->cond, node->then_, node->else_);
        return cf_visit_if_or_unless(self, node, crystal_format_node_keyword(kind));
    case CRYSTAL_NODE_Unless:
        return cf_visit_if_or_unless(self, node, crystal_format_node_keyword(kind));
    case CRYSTAL_NODE_While:
    case CRYSTAL_NODE_Until:
        return cf_format_while_or_until(self, node, crystal_format_node_keyword(kind));
    case CRYSTAL_NODE_Def:
        return cf_visit_def(self, node);
    case CRYSTAL_NODE_FunDef:
        return cf_visit_fun_def(self, node);
    case CRYSTAL_NODE_Macro:
        return cf_visit_macro(self, node);
    case CRYSTAL_NODE_MacroLiteral:
        return cf_visit_macro_literal(self, node);
    case CRYSTAL_NODE_MacroVerbatim:
        return cf_visit_macro_verbatim(self, node);
    case CRYSTAL_NODE_MacroExpression:
        return cf_visit_macro_expression(self, node);
    case CRYSTAL_NODE_MacroIf:
        return cf_visit_macro_if(self, node);
    case CRYSTAL_NODE_MacroFor:
        return cf_visit_macro_for(self, node);
    case CRYSTAL_NODE_MacroVar:
        return cf_visit_macro_var(self, node);
    case CRYSTAL_NODE_Arg:
        return cf_visit_arg(self, node);
    case CRYSTAL_NODE_Splat:
    case CRYSTAL_NODE_DoubleSplat:
        return cf_visit_splat(self, node, crystal_format_node_operator(kind).token);
    case CRYSTAL_NODE_ProcNotation:
        return cf_visit_proc_notation(self, node);
    case CRYSTAL_NODE_Self:
        cf_check_open_paren(self);
        cf_write_keyword(self, CRYSTAL_KW_SELF);
        cf_check_close_paren(self);
        return false;
    case CRYSTAL_NODE_ReadInstanceVar:
        return cf_visit_joined_expression(self, node, node->obj, NULL, NULL);
    case CRYSTAL_NODE_Call:
        return cf_visit_call(self, node);
    case CRYSTAL_NODE_NamedArgument:
        return cf_visit_named_argument(self, node);
    case CRYSTAL_NODE_Or:
    case CRYSTAL_NODE_And: {
        const CrystalNodeOperator op = crystal_format_node_operator(kind);
        return cf_format_binary(self, node, op.token, op.assignment);
    }
    case CRYSTAL_NODE_Not:
        return cf_visit_not(self, node);
    case CRYSTAL_NODE_Assign:
        return cf_visit_assign(self, node);
    case CRYSTAL_NODE_OpAssign:
        return cf_visit_op_assign(self, node);
    case CRYSTAL_NODE_Require:
        cf_write_keyword_after(self, crystal_format_node_keyword(kind), " ", true);
        cf_accept(self, cf_string_literal(self, node->value));
        return false;
    case CRYSTAL_NODE_VisibilityModifier:
        return cf_visit_visibility_modifier(self, node);
    case CRYSTAL_NODE_ModuleDef:
        return cf_visit_module_def(self, node);
    case CRYSTAL_NODE_AnnotationDef:
        return cf_visit_annotation_def(self, node);
    case CRYSTAL_NODE_ClassDef:
        return cf_visit_class_def(self, node);
    case CRYSTAL_NODE_CStructOrUnionDef:
        return cf_visit_c_struct_or_union_def(self, node);
    case CRYSTAL_NODE_Include:
    case CRYSTAL_NODE_Extend:
        cf_write_keyword_after(self, crystal_format_node_keyword(kind), " ", true);
        cf_accept(self, node->name_node);
        return false;
    case CRYSTAL_NODE_LibDef:
        return cf_visit_lib_def(self, node);
    case CRYSTAL_NODE_EnumDef:
        return cf_visit_enum_def(self, node);
    case CRYSTAL_NODE_TypeDeclaration:
        return cf_visit_type_declaration(self, node);
    case CRYSTAL_NODE_UninitializedVar:
        return cf_visit_uninitialized_var(self, node);
    case CRYSTAL_NODE_Return:
    case CRYSTAL_NODE_Break:
    case CRYSTAL_NODE_Next:
        return cf_format_control_expression(self, node, crystal_format_node_keyword(kind));
    case CRYSTAL_NODE_Yield:
        return cf_visit_yield(self, node);
    case CRYSTAL_NODE_Case:
        return cf_visit_case(self, node);
    case CRYSTAL_NODE_ImplicitObj:
        return false;
    case CRYSTAL_NODE_Select:
        return cf_visit_select(self, node);
    case CRYSTAL_NODE_Annotation:
        return cf_visit_annotation(self, node);
    case CRYSTAL_NODE_IsA:
    case CRYSTAL_NODE_RespondsTo:
    case CRYSTAL_NODE_Cast:
    case CRYSTAL_NODE_NilableCast:
    case CRYSTAL_NODE_TypeOf:
    case CRYSTAL_NODE_SizeOf:
    case CRYSTAL_NODE_InstanceSizeOf:
    case CRYSTAL_NODE_AlignOf:
    case CRYSTAL_NODE_InstanceAlignOf:
    case CRYSTAL_NODE_OffsetOf:
    case CRYSTAL_NODE_PointerOf:
        return cf_visit_builtin_call(self, node);
    case CRYSTAL_NODE_MultiAssign:
        return cf_visit_multi_assign(self, node);
    case CRYSTAL_NODE_ExceptionHandler:
        return cf_visit_exception_handler(self, node);
    case CRYSTAL_NODE_Alias:
        return cf_format_type_binding(self, node, crystal_format_node_keyword(kind), node->value_node);
    case CRYSTAL_NODE_TypeDef:
        return cf_format_type_binding(self, node, crystal_format_node_keyword(kind), node->restriction);
    case CRYSTAL_NODE_ProcPointer:
        return cf_visit_proc_pointer(self, node);
    case CRYSTAL_NODE_ProcLiteral:
        return cf_visit_proc_literal(self, node);
    case CRYSTAL_NODE_ExternalVar:
        return cf_visit_external_var(self, node);
    case CRYSTAL_NODE_Out:
        cf_write_keyword_after(self, crystal_format_node_keyword(kind), " ", true);
        cf_accept(self, node->exp);
        return false;
    case CRYSTAL_NODE_Metaclass:
        return cf_visit_metaclass(self, node);
    case CRYSTAL_NODE_Block:  // Handled in format_block
    case CRYSTAL_NODE_When:   // Handled in format_when
    case CRYSTAL_NODE_Rescue: // Handled in visit(node : ExceptionHandler)
        return false;
    case CRYSTAL_NODE_Asm:
        return cf_visit_asm(self, node);
    case CRYSTAL_NODE_AsmOperand:
        return cf_visit_asm_operand(self, node);
    }
    cf_error(self, cr_concat(self->lexer_.arena, SV_LIT("BUG: unexpected node: "),
                             sv_from_cstr(crystal_node_kind_name(node->kind))));
    return false;
}
bool cf_visit_builtin_call(CrFormatter *self, CrNode *node) {
    const CrystalBuiltinCall call = crystal_format_builtin_call(node->kind, node->nil_check);
    switch (call.arguments) {
    case CRYSTAL_BUILTIN_RECEIVER:
        return cf_visit(self, cf_new_call(self, node->obj, sv_from_cstr(call.name), (CrNodes){0}));
    case CRYSTAL_BUILTIN_RECEIVER_RIGHT:
        return cf_visit(self, cf_new_call(self, node->obj, sv_from_cstr(call.name),
                                          cf_nodes(self->lexer_.arena, (CrNode *[]){node->right}, 1)));
    case CRYSTAL_BUILTIN_SYMBOL: {
        CrNode *symbol = cf_make(self, CRYSTAL_NODE_SymbolLiteral);
        symbol->value = node->name;
        return cf_visit(self, cf_new_call(self, node->obj, sv_from_cstr(call.name),
                                          cf_nodes(self->lexer_.arena, (CrNode *[]){symbol}, 1)));
    }
    case CRYSTAL_BUILTIN_EXPRESSIONS:
        return cf_visit(self, cf_new_call(self, NULL, sv_from_cstr(call.name), node->exps));
    case CRYSTAL_BUILTIN_EXPRESSION:
        return cf_visit(self, cf_new_call(self, NULL, sv_from_cstr(call.name),
                                          cf_nodes(self->lexer_.arena, (CrNode *[]){node->exp}, 1)));
    case CRYSTAL_BUILTIN_PAIR:
        return cf_visit(self, cf_new_call(self, NULL, sv_from_cstr(call.name),
                                          cf_nodes(self->lexer_.arena, (CrNode *[]){node->left, node->right}, 2)));
    }
    cf_error(self, SV_LIT("BUG: unexpected builtin call arguments"));
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitSimpleNodeContext;
static CrystalTokenKind cf_visit_simple_node_token(const void *data) {
    return ((const CrVisitSimpleNodeContext *)data)->formatter->tok_->type;
}
static void cf_visit_simple_node_check(void *data, CrystalTokenKind token) {
    cf_check(((CrVisitSimpleNodeContext *)data)->formatter, token);
}
static void cf_visit_simple_node_keyword(void *data, CrystalKeyword keyword) {
    cf_write_keyword(((CrVisitSimpleNodeContext *)data)->formatter, keyword);
}
static void cf_visit_simple_node_boolean(void *data, bool value) {
    CrFormatter *formatter = ((CrVisitSimpleNodeContext *)data)->formatter;
    cf_check_keyword_either(formatter, CRYSTAL_KW_FALSE, CRYSTAL_KW_TRUE);
    cf_write(formatter, (value ? SV_LIT("true") : SV_LIT("false")));
}
static void cf_visit_simple_node_raw(void *data) {
    CrFormatter *formatter = ((CrVisitSimpleNodeContext *)data)->formatter;
    cf_write(formatter, formatter->tok_->raw);
}
static void cf_visit_simple_node_name(void *data) {
    CrVisitSimpleNodeContext *ctx = ((CrVisitSimpleNodeContext *)data);
    cf_write(ctx->formatter, ctx->node->name);
}
static void cf_visit_simple_node_magic(void *data) {
    CrVisitSimpleNodeContext *ctx = ((CrVisitSimpleNodeContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (ctx->node->kind == CRYSTAL_NODE_MagicConstant) {
        cf_check(formatter, ctx->node->magic);
        cf_write_tok(formatter, ctx->node->magic);
    } else {
        cf_write_tok(formatter, formatter->tok_->type);
    }
}
static void cf_visit_simple_node_write(void *data, const char *text) {
    cf_write(((CrVisitSimpleNodeContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_simple_node_advance(void *data) { cf_next_token(((CrVisitSimpleNodeContext *)data)->formatter); }
bool cf_visit_simple_node(CrFormatter *self, CrNode *node) {
    CrVisitSimpleNodeContext context = (CrVisitSimpleNodeContext){.formatter = self, .node = node};
    const CrystalSimpleNodeOps ops = {
        cf_visit_simple_node_token,   cf_visit_simple_node_check, cf_visit_simple_node_keyword,
        cf_visit_simple_node_boolean, cf_visit_simple_node_raw,   cf_visit_simple_node_name,
        cf_visit_simple_node_magic,   cf_visit_simple_node_write, cf_visit_simple_node_advance,
    };
    crystal_format_simple_node(node->kind, node->bool_value, &ops, &context);
    return false;
}
static CrystalTokenKind cf_visit_expressions_token(const void *data) { return ((const CrFormatter *)data)->tok_->type; }
static bool cf_visit_expressions_advance_space(void *data) { return cf_next_token_skip_space_b(((CrFormatter *)data)); }
static void cf_visit_expressions_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token(formatter);
}
static void cf_visit_expressions_write(void *data, const char *text) {
    cf_write(((CrFormatter *)data), sv_from_cstr(text));
}
static void cf_visit_expressions_line(void *data) { cf_write_line(((CrFormatter *)data)); }
static void cf_visit_expressions_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatter *)data), false, false, false);
}
static void cf_visit_expressions_indent(void *data) { cf_write_indent_here(((CrFormatter *)data)); }
static void cf_visit_expressions_close_paren(void *data) {
    cf_write_token(((CrFormatter *)data), CRYSTAL_TOK_OP_RPAREN);
}
static void cf_visit_expressions_check_end(void *data) { cf_check_end(((CrFormatter *)data)); }
typedef struct {
    CrFormatter *formatter;
    CrNode *expression;
} CrVisitExpressionsContext;
static CrystalTokenKind cf_visit_expressions_callback(const void *data) {
    return ((const CrVisitExpressionsContext *)data)->formatter->tok_->type;
}
static void cf_visit_expressions_callback_2(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitExpressionsContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token(formatter);
}
static void cf_visit_expressions_callback_3(void *data, const char *text) {
    cf_write(((CrVisitExpressionsContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_expressions_callback_4(void *data) {
    cf_write_line(((CrVisitExpressionsContext *)data)->formatter);
}
static void cf_visit_expressions_callback_5(void *data) {
    cf_skip_space_or_newline(((CrVisitExpressionsContext *)data)->formatter, false, false, false);
}
static void cf_visit_expressions_callback_6(void *data) {
    cf_write_indent_here(((CrVisitExpressionsContext *)data)->formatter);
}
static void cf_visit_expressions_callback_7(void *data) {
    cf_write_token(((CrVisitExpressionsContext *)data)->formatter, CRYSTAL_TOK_OP_RPAREN);
}
static void cf_visit_expressions_expression(void *data) {
    cf_next_token_skip_space(((CrVisitExpressionsContext *)data)->formatter);
}
static void cf_visit_expressions_skip_space(void *data, bool indented) {
    CrVisitExpressionsContext *ctx = ((CrVisitExpressionsContext *)data);
    if (indented)
        cf_write_indent_at(ctx->formatter, ctx->formatter->state.indent_ + 2, ctx->expression);
    else
        cf_accept(ctx->formatter, ctx->expression);
}
static void cf_visit_expressions_trailing_line(void *data) {
    cf_skip_space(((CrVisitExpressionsContext *)data)->formatter, false, true);
}
static void cf_visit_expressions_inner_indent(void *data) {
    cf_skip_space_write_line(((CrVisitExpressionsContext *)data)->formatter);
}
static void cf_visit_expressions_callback_8(void *data) {
    CrFormatter *formatter = ((CrVisitExpressionsContext *)data)->formatter;
    cf_write_indent(formatter, formatter->state.indent_ + 2);
}
static CrystalTokenKind cf_visit_expressions_token_2(const void *data) {
    return ((const CrFormatter *)data)->tok_->type;
}
static bool cf_visit_expressions_action(void *data, CrystalExpressionAction action) {
    CrFormatter *formatter = ((CrFormatter *)data);
    switch (action) {
    case CRYSTAL_EXPR_SKIP_SPACE:
        return cf_skip_space(formatter, false, true);
    case CRYSTAL_EXPR_SKIP_SEMICOLON:
        return cf_skip_semicolon_or_space(formatter);
    case CRYSTAL_EXPR_SKIP_SEMICOLON_LAYOUT:
        cf_skip_semicolon_or_space_or_newline(formatter);
        break;
    case CRYSTAL_EXPR_SKIP_LAYOUT:
        return cf_skip_space_or_newline(formatter, false, false, false);
    case CRYSTAL_EXPR_SKIP_LAST:
        return cf_skip_space_or_newline(formatter, true, false, true);
    case CRYSTAL_EXPR_ADVANCE_SPACE:
        cf_next_token_skip_space(formatter);
        break;
    case CRYSTAL_EXPR_LINE:
        cf_write_line(formatter);
        break;
    case CRYSTAL_EXPR_SEPARATOR:
        cf_write(formatter, SV_LIT("; "));
        break;
    case CRYSTAL_EXPR_CONSUME_LINES:
        cf_consume_newlines(formatter, false);
        break;
    }
    return false;
}
bool cf_visit_expressions(CrFormatter *self, CrNode *node) {
    CrNodes exps = node->exps;
    const int old_indent = self->state.indent_;
    const bool empty_expressions = exps.len == 1 && (exps.items[0]->kind == CRYSTAL_NODE_Nop);
    const CrystalExpressionDelimOps delim_ops = {
        cf_visit_expressions_token,  cf_visit_expressions_advance_space, cf_visit_expressions_advance,
        cf_visit_expressions_write,  cf_visit_expressions_line,          cf_visit_expressions_skip,
        cf_visit_expressions_indent, cf_visit_expressions_close_paren,   cf_visit_expressions_check_end,
    };
    if (exps.len == 1 && self->tok_->type == CRYSTAL_TOK_OP_LPAREN) {
        CrVisitExpressionsContext context = (CrVisitExpressionsContext){.formatter = self, .expression = exps.items[0]};
        const CrystalSingleExpressionOps single_ops = {
            {
                cf_visit_expressions_callback,
                NULL,
                cf_visit_expressions_callback_2,
                cf_visit_expressions_callback_3,
                cf_visit_expressions_callback_4,
                cf_visit_expressions_callback_5,
                cf_visit_expressions_callback_6,
                cf_visit_expressions_callback_7,
                NULL,
            },
            cf_visit_expressions_expression,
            cf_visit_expressions_skip_space,
            cf_visit_expressions_trailing_line,
            cf_visit_expressions_inner_indent,
            cf_visit_expressions_callback_8,
        };
        crystal_format_single_expression(&single_ops, &context);
        return false;
    }
    const CrystalExpressionDelimiters delimiters = crystal_format_expression_open(
        node->keyword == CR_EXP_PAREN, node->keyword == CR_EXP_BEGIN && cr_is_keyword((*self->tok_), CRYSTAL_KW_BEGIN),
        empty_expressions, &self->state.indent_, &delim_ops, self);
    bool next_needs_indent = delimiters.newline;

    CrNode *last_aligned_assign = NULL;
    bool last_found_comment = false;
    int max_length = 0;
    bool has_length = false;
    cf_skip_space(self, false, true);

    const CrystalExpressionSeparatorOps separator_ops = {
        cf_visit_expressions_token_2,
        cf_visit_expressions_action,
    };
    for (size_t i = 0; i < exps.len; i++) {
        CrNode *exp = exps.items[i];
        const bool is_assign = cf_assign_p(self, exp);
        if (is_assign && !last_aligned_assign) {
            CrChunk chunk = cf_find_assign_chunk(self, exps, i);
            last_aligned_assign = chunk.first;
            max_length = chunk.second;
            has_length = true;
        } else if (!is_assign) {
            has_length = false;
            max_length = 0;
        }

        bool needs_two_lines = 0;
        if ((i + 1 == exps.len)) {
            needs_two_lines = false;
        } else {
            needs_two_lines = cf_needs_two_lines_p(self, exp, exps.items[i + 1]);
        }

        self->state.has_assign_length_ = has_length;
        self->state.assign_length_ = max_length;

        if (next_needs_indent) {
            cf_write_indent_at(self, self->state.indent_, exp);
        } else {
            cf_indent_node_at(self, self->state.indent_, exp);
        }

        const bool last = (i + 1 == exps.len);
        const CrystalExpressionSeparator separator = crystal_format_expression_separator(
            last, needs_two_lines, next_needs_indent, &self->state.exp_needs_indent_, &self->state.wrote_newline_,
            &self->state.wrote_double_newlines_, &separator_ops, self);
        next_needs_indent = separator.indent_next;
        if (last)
            last_found_comment = separator.last_comment;

        if (last_aligned_assign == exp)
            last_aligned_assign = NULL;
    }

    self->state.indent_ = old_indent;

    crystal_format_expression_close(delimiters, empty_expressions, last_found_comment, self->state.wrote_newline_,
                                    &delim_ops, self);
    return false;
}
bool cf_assign_p(CrFormatter *self, CrNode *exp) {
    switch (exp->kind) {
    case CRYSTAL_NODE_Assign:
        return (exp->target->kind == CRYSTAL_NODE_Path);
    case CRYSTAL_NODE_VisibilityModifier:
        return cf_assign_p(self, exp->exp);
    case CRYSTAL_NODE_Arg:
        return true;
    default:
        return false;
    }
}
int cf_assign_length(CrFormatter *self, CrNode *exp) {
    switch (exp->kind) {
    case CRYSTAL_NODE_Assign:
        return cf_assign_length(self, exp->target);
    case CRYSTAL_NODE_Arg:
        return ((int)cr_length(exp->name));
    case CRYSTAL_NODE_VisibilityModifier:
        return cf_assign_length(self, exp->exp);
    case CRYSTAL_NODE_Path:
        if (!exp->names.len) {
            cf_error(self, SV_LIT("Index out of bounds"));
            return 0;
        }
        return ((int)cr_length(exp->names.items[0]));
    default:
        return 0;
    }
}
typedef struct {
    CrFormatter *formatter;
    CrNodes expressions;
} CrFindAssignChunkContext;
static bool cf_find_assign_chunk_line(const void *data, size_t index, int *line) {
    const CrLocation location = cr_loc(((const CrFindAssignChunkContext *)data)->expressions.items[index]);
    if (!(location.line > 0))
        return false;
    (*line) = location.line;
    return true;
}
static int cf_find_assign_chunk_length(void *data, size_t index) {
    CrFindAssignChunkContext *ctx = ((CrFindAssignChunkContext *)data);
    return cf_assign_length(ctx->formatter, ctx->expressions.items[index]);
}
CrChunk cf_find_assign_chunk(CrFormatter *self, CrNodes expressions, size_t i) {
    CrFindAssignChunkContext context = (CrFindAssignChunkContext){.formatter = self, .expressions = expressions};
    const CrystalAssignmentGroupOps ops = {
        cf_find_assign_chunk_line,
        cf_find_assign_chunk_length,
    };
    const CrystalAssignmentGroup group = crystal_format_assignment_group(i, expressions.len, &ops, &context);
    return (CrChunk){expressions.items[group.last], group.width};
}
bool cf_needs_two_lines_p(CrFormatter *self, CrNode *node, CrNode *next_node) {
    (void)self;
    const CrystalNodeKind kind = node->kind;
    while (node->kind == CRYSTAL_NODE_VisibilityModifier)
        node = node->exp;
    while (next_node->kind == CRYSTAL_NODE_VisibilityModifier)
        next_node = next_node->exp;
    return crystal_format_blank_between(kind, node->kind, node->is_abstract, next_node->kind, next_node->is_abstract);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *expression;
    bool regex;
} CrVisitStringLiteralContext;
static CrystalTokenKind cf_visit_string_literal_token(const void *data) {
    return ((const CrVisitStringLiteralContext *)data)->formatter->tok_->type;
}
static void cf_visit_string_literal_text(void *data) {
    CrVisitStringLiteralContext *ctx = ((CrVisitStringLiteralContext *)data);
    cf_write_sanitized_string_body(ctx->formatter, ctx->formatter->tok_->delimiter_state.allow_escapes && !ctx->regex);
}
static void cf_visit_string_literal_interpolation(void *data) {
    CrVisitStringLiteralContext *ctx = ((CrVisitStringLiteralContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_write(formatter, SV_LIT("#{"));
    cf_next_token_skip_space_or_newline(formatter);
    cf_indent_node_at(formatter, formatter->state.column_, ctx->expression);
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_check(formatter, CRYSTAL_TOK_OP_RCURLY);
    cf_write(formatter, SV_LIT("}"));
}
static void cf_visit_string_literal_advance(void *data) {
    cf_next_string_token(((CrVisitStringLiteralContext *)data)->formatter);
}
bool cf_visit_string_literal(CrFormatter *self, CrNode *node) {
    const int column = self->state.column_;

    if (self->tok_->type == CRYSTAL_TOK_MAGIC_FILE || self->tok_->type == CRYSTAL_TOK_MAGIC_DIR) {
        cf_write_tok(self, self->tok_->type);
        cf_next_token(self);
        return false;
    }

    cf_check(self, CRYSTAL_TOK_DELIMITER_START);
    const bool is_regex = self->tok_->delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_REGEX;

    cf_write(self, self->tok_->raw);
    cf_next_string_token(self);
    const int start_line = self->state.line_;

    CrVisitStringLiteralContext context =
        (CrVisitStringLiteralContext){.formatter = self, .expression = node, .regex = is_regex};
    const CrystalStringPartsOps ops = {
        cf_visit_string_literal_token,
        cf_visit_string_literal_text,
        cf_visit_string_literal_interpolation,
        cf_visit_string_literal_advance,
    };
    if (!crystal_format_string_parts(&ops, &context))
        cf_error(self, cr_concat(self->lexer_.arena, SV_LIT("Bug: unexpected token: "),
                                 sv_from_cstr(crystal_token_name(self->tok_->type))));

    // A multi-line literal's line ends are part of its value. Crystal's
    // formatter strips them anyway (changing the string); mep keeps them.
    crystal_format_preserve_lines(&self->state, start_line, self->state.line_);
    cf_write(self, self->tok_->raw);
    if (is_regex)
        cf_format_regex_modifiers(self);

    if (cf_space_slash_newline_p(self)) {
        const int old_indent = self->state.indent_;
        if (self->state.string_continuation_ == 0)
            self->state.indent_ = column;
        self->state.string_continuation_++;
        cf_write(self, SV_LIT(" \\"));
        cf_write_line(self);
        cf_write_indent_here(self);
        cf_next_token_skip_space_or_newline(self);
        cf_visit(self, node);
        self->state.indent_ = old_indent;
        self->state.string_continuation_--;
    } else {
        cf_next_token(self);
    }

    return false;
}
static void cf_write_sanitized_string_body_callback(void *data, const char *text, size_t size) {
    str_append_n(data, text, size);
}
void cf_write_sanitized_string_body(CrFormatter *self, bool escape) {
    const StrView body = (self->tok_->invalid_escape ? cr_value(self->lexer_.arena, (*self->tok_)) : self->tok_->raw);
    if (!escape) {
        cf_write(self, body);
        return;
    }
    Str escaped = {0};
    crystal_format_escape_bidi((CrystalFormatView){body.ptr, body.len}, cf_write_sanitized_string_body_callback,
                               &escaped);
    cf_write(self, str_view(&escaped));
    str_free(&escaped);
}
static bool only_space(StrView v) {
    for (size_t i = 0; i < v.len; i++)
        if (!AsciiWhitespace((unsigned char)v.ptr[i]))
            return false;
    return true;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes expressions;
    CrystalDelimiterState *delimiter;
    int initial_column;
    bool regex;
} CrVisitStringInterpolationContext;
static CrystalTokenKind cf_visit_string_interpolation_token(const void *data) {
    return ((const CrVisitStringInterpolationContext *)data)->formatter->tok_->type;
}
static bool cf_visit_string_interpolation_literal(const void *data, size_t index) {
    return (((const CrVisitStringInterpolationContext *)data)->expressions.items[index]->kind ==
            CRYSTAL_NODE_StringLiteral);
}
static void cf_visit_string_interpolation_continuation(void *data) {
    CrVisitStringInterpolationContext *ctx = ((CrVisitStringInterpolationContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (formatter->state.string_continuation_ == 0)
        formatter->state.indent_ = ctx->initial_column;
    ++formatter->state.string_continuation_;
    cf_write(formatter, formatter->tok_->raw);
    cf_write(formatter, SV_LIT(" \\"));
    cf_write_line(formatter);
    cf_next_token_skip_space_or_newline(formatter);
    cf_check(formatter, CRYSTAL_TOK_DELIMITER_START);
    cf_write_indent_here(formatter);
    cf_write(formatter, formatter->tok_->raw);
    cf_next_string_token(formatter);
}
static void cf_visit_string_interpolation_text(void *data) {
    CrVisitStringInterpolationContext *ctx = ((CrVisitStringInterpolationContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_check(formatter, CRYSTAL_TOK_STRING);
    cf_write_sanitized_string_body(formatter, ctx->delimiter->allow_escapes && !ctx->regex);
    cf_next_string_token(formatter);
}
static void cf_visit_string_interpolation_expression(void *data, size_t index, bool literal) {
    CrVisitStringInterpolationContext *ctx = ((CrVisitStringInterpolationContext *)data);
    CrFormatter *formatter = ctx->formatter;
    CrNode *exp = ctx->expressions.items[index];
    if (!literal)
        cf_check(formatter, CRYSTAL_TOK_INTERPOLATION_START);
    cf_write(formatter, SV_LIT("#{"));
    (*ctx->delimiter) = formatter->tok_->delimiter_state;
    if (literal) {
        cf_next_token_skip_space_or_newline(formatter);
        cf_indent_node_at(formatter, formatter->state.column_, exp);
    } else {
        const bool comment = cf_next_token_skip_space_b(formatter);
        const bool newline = comment || formatter->tok_->type == CRYSTAL_TOK_NEWLINE;
        cf_skip_space_or_newline(formatter, false, false, false);
        if (newline) {
            if (!comment)
                cf_write_line(formatter);
            cf_write_indent(formatter, formatter->state.column_ + 2);
            cf_indent_node_at(formatter, formatter->state.column_ + 2, exp);
            if (!cf_skip_space_or_newline(formatter, false, false, false))
                cf_write_line(formatter);
        } else {
            cf_indent_node_at(formatter, formatter->state.column_, exp);
        }
    }
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_check(formatter, CRYSTAL_TOK_OP_RCURLY);
    cf_write(formatter, SV_LIT("}"));
    formatter->tok_->delimiter_state = (*ctx->delimiter);
    cf_next_string_token(formatter);
}
bool cf_visit_string_interpolation(CrFormatter *self, CrNode *node, CrToken *token, int line, int column,
                                   int old_indent, int old_string_continuation, bool wrote_token) {
    (void)line;
    self->tok_ = token;

    const bool is_regex = token->delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_REGEX;
    const int indent_difference = token->column_number - (column + 1);

    if (!wrote_token)
        cf_write(self, token->raw);
    cf_next_string_token(self);

    CrystalDelimiterState delimiter_state = token->delimiter_state;
    const bool is_heredoc = token->delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_HEREDOC;
    self->state.last_is_heredoc_ = is_heredoc;

    const int heredoc_line = self->state.line_;

    // To detect the first content of interpolation of string literal correctly,
    // we should consume the first string token if this token contains only removed indentation of heredoc.
    if (is_heredoc && self->tok_->type == CRYSTAL_TOK_STRING) {
        const StrView raw = self->tok_->raw;
        const bool token_is_indent = ((int)raw.len) == node->heredoc_indent && only_space(raw);
        if (token_is_indent) {
            cf_write(self, self->tok_->raw);
            cf_next_string_token(self);
        }
    }

    CrVisitStringInterpolationContext context = (CrVisitStringInterpolationContext){.formatter = self,
                                                                                    .expressions = node->exps,
                                                                                    .delimiter = &delimiter_state,
                                                                                    .initial_column = column,
                                                                                    .regex = is_regex};
    const CrystalInterpolatedStringOps ops = {
        cf_visit_string_interpolation_token,        cf_visit_string_interpolation_literal,
        cf_visit_string_interpolation_continuation, cf_visit_string_interpolation_text,
        cf_visit_string_interpolation_expression,
    };
    crystal_format_interpolated_parts(node->exps.len, is_heredoc, &ops, &context);

    const int heredoc_end = self->state.line_;

    cf_check(self, CRYSTAL_TOK_DELIMITER_END);
    cf_write(self, self->tok_->raw);

    if (is_heredoc) {
        if (indent_difference > 0) {
            const CrystalFormatHeredocFix fix =
                (CrystalFormatHeredocFix){heredoc_line, self->state.line_, indent_difference};
            crystal_format_add_heredoc(&self->state, &fix);
        }
        crystal_format_preserve_lines(&self->state, heredoc_line, heredoc_end);
        cf_write_line(self);
    } else {
        // A multi-line literal's line ends are part of its value. Crystal's
        // formatter strips them anyway (changing the string); mep keeps them.
        crystal_format_preserve_lines(&self->state, heredoc_line, heredoc_end);
    }

    if (is_regex)
        cf_format_regex_modifiers(self);
    cf_next_token(self);

    self->state.string_continuation_ = old_string_continuation;
    if (!is_heredoc)
        self->state.indent_ = old_indent;

    return false;
}
void cf_consume_heredocs(CrFormatter *self) {
    self->state.consuming_heredocs_ = true;
    CrystalHeredocQueue *q = &self->lexer_.heredocs;
    for (size_t i = 0; i < q->len / 2; i++) {
        CrystalQueuedHeredoc tmp = q->items[i];
        q->items[i] = q->items[q->len - i - 1];
        q->items[q->len - i - 1] = tmp;
    }
    while (q->len) {
        CrystalFormatHeredoc *info = q->items[--q->len].item;

        cf_visit_string_interpolation(self, ((CrNode *)info->node), ((CrToken *)info->token), info->line, info->column,
                                      info->indent, info->continuation, true);
    }
    self->state.consuming_heredocs_ = false;
}
bool cf_visit_regex_literal(CrFormatter *self, CrNode *node) {
    // Go back and tokenize again if slash is recognized as divide operator.
    // In this case, slash is tokenized on comment skipping (#4626).
    // However this slash must be a start delimiter of regex because
    // this is parsed as regex literal once before.
    if (self->tok_->type == CRYSTAL_TOK_OP_SLASH) {
        cr_previous(&self->lexer_);
        self->lexer_.cursor.column_number -= 1;
        cf_slash_is_regex(self);
        cf_next_token(self);
    }

    cf_accept(self, node->value_node);
    return false;
}
static uint32_t cf_format_regex_modifiers_callback(const void *data) {
    return ((const CrFormatter *)data)->lexer_.cursor.cur_;
}
static void cf_format_regex_modifiers_callback_2(void *data) { cr_next_char(&((CrFormatter *)data)->lexer_); }
static void cf_format_regex_modifiers_callback_3(void *data, const char *text, size_t size) {
    cf_write(data, sv_make(text, size));
}
void cf_format_regex_modifiers(CrFormatter *self) {
    crystal_format_regex_modifiers(cf_format_regex_modifiers_callback, cf_format_regex_modifiers_callback_2,
                                   cf_format_regex_modifiers_callback_3, self);
}
static uint32_t cf_space_then_callback(const void *data) { return ((const CrLexer *)data)->cursor.cur_; }
static void cf_space_then_callback_2(void *data) { cr_next_char(((CrLexer *)data)); }
bool cf_space_then(CrFormatter *self, uint32_t expected) {
    const int pos = self->lexer_.cursor.pos_, line = self->lexer_.cursor.line_number,
              col = self->lexer_.cursor.column_number;
    const bool found =
        crystal_format_space_then(expected, cf_space_then_callback, cf_space_then_callback_2, &self->lexer_);
    cr_decode(&self->lexer_, pos);
    if (!found) {
        self->lexer_.cursor.line_number = line;
        self->lexer_.cursor.column_number = col;
    }
    return found;
}
bool cf_space_slash_newline_p(CrFormatter *self) { return cf_space_then(self, '\\'); }
bool cf_space_newline_p(CrFormatter *self) { return cf_space_then(self, '\n'); }
static bool cf_visit_array_literal_newline(void *data) { return cf_space_newline_p(((CrFormatter *)data)); }
static void cf_visit_array_literal_line(void *data, bool closing) {
    CrFormatter *formatter = ((CrFormatter *)data);
    cf_write_line(formatter);
    if (closing)
        cf_write_indent_here(formatter);
    else
        cf_write_indent(formatter, formatter->state.indent_ + 2);
}
static CrystalTokenKind cf_visit_array_literal_advance(void *data) {
    CrFormatter *formatter = ((CrFormatter *)data);
    cf_next_string_array_token(formatter);
    return formatter->tok_->type;
}
static void cf_visit_array_literal_raw(void *data, bool space) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (space)
        cf_write(formatter, SV_LIT(" "));
    cf_write(formatter, formatter->tok_->raw);
}
static void cf_visit_array_literal_finish(void *data) { cf_next_token(((CrFormatter *)data)); }
bool cf_visit_array_literal(CrFormatter *self, CrNode *node) {
    if (self->tok_->type == CRYSTAL_TOK_OP_LSQUARE) {
        literal_elements(self, node, CRYSTAL_TOK_OP_LSQUARE, CRYSTAL_TOK_OP_RSQUARE);
    } else if (self->tok_->type == CRYSTAL_TOK_OP_LSQUARE_RSQUARE) {
        cf_write(self, SV_LIT("[]"));
        cf_next_token(self);
    } else if (self->tok_->type == CRYSTAL_TOK_STRING_ARRAY_START ||
               self->tok_->type == CRYSTAL_TOK_SYMBOL_ARRAY_START) {
        const CrystalPercentArrayOps ops = {
            cf_visit_array_literal_newline, cf_visit_array_literal_line,   cf_visit_array_literal_advance,
            cf_visit_array_literal_raw,     cf_visit_array_literal_finish,
        };
        if (!crystal_format_percent_array(node->exps.len, &ops, self))
            cf_error(self, cr_concat(self->lexer_.arena, SV_LIT("Bug: unexpected token "),
                                     sv_from_cstr(crystal_token_name(self->tok_->type))));
        return false;
    } else {
        CrNode *name = node->name_node;
        if (!name) {
            cf_error(self, SV_LIT("Nil assertion failed"));
            return false;
        }
        cf_accept(self, name);
        cf_skip_space(self, false, true);
        literal_elements(self, node, CRYSTAL_TOK_OP_LCURLY, CRYSTAL_TOK_OP_RCURLY);
    }

    if (node->of) {
        cf_write_keyword_both(self, " ", CRYSTAL_KW_OF, " ");
        cf_accept(self, node->of);
    }

    return false;
}
bool cf_visit_hash_literal(CrFormatter *self, CrNode *node) {
    if (node->name_node) {
        cf_accept(self, node->name_node);
        cf_skip_space(self, false, true);
    }

    void *old_hash = self->state.current_hash_;
    self->state.current_hash_ = node;
    literal_elements(self, node, CRYSTAL_TOK_OP_LCURLY, CRYSTAL_TOK_OP_RCURLY);
    self->state.current_hash_ = old_hash;

    if (node->has_of) {
        cf_write_keyword_both(self, " ", CRYSTAL_KW_OF, " ");
        cf_format_hash_entry(self, NULL, (CrEntry){node->of_key, node->of_value});
    }

    crystal_format_finish_hash(&self->state, Id(node));

    return false;
}
void cf_format_hash_entry(CrFormatter *self, CrNode *hash, CrEntry entry) {
    cf_format_collection_entry(self, hash, entry.first, NULL, entry.second);
}
bool cf_visit_named_tuple_literal(CrFormatter *self, CrNode *node) {
    void *old_hash = self->state.current_hash_;
    self->state.current_hash_ = node;
    literal_elements(self, node, CRYSTAL_TOK_OP_LCURLY, CRYSTAL_TOK_OP_RCURLY);
    self->state.current_hash_ = old_hash;

    crystal_format_finish_hash(&self->state, Id(node));

    return false;
}
void cf_format_named_tuple_entry(CrFormatter *self, CrNode *hash, CrNamedEntry entry) {
    cf_format_collection_entry(self, hash, NULL, &entry.first, entry.second);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *hash;
    CrNode *key;
    const StrView *name;
    CrNode *value;
    int start_line;
    int start_column;
} CrFormatCollectionEntryContext;
static int cf_format_collection_entry_column(const void *data) {
    return ((const CrFormatCollectionEntryContext *)data)->formatter->state.column_;
}
static CrystalTokenKind cf_format_collection_entry_token(const void *data) {
    return ((const CrFormatCollectionEntryContext *)data)->formatter->tok_->type;
}
static void cf_format_collection_entry_key(void *data) {
    CrFormatCollectionEntryContext *ctx = ((CrFormatCollectionEntryContext *)data);
    if (ctx->name)
        cf_format_named_argument_name(ctx->formatter, (*ctx->name));
    else
        cf_accept(ctx->formatter, ctx->key);
}
static void cf_format_collection_entry_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatCollectionEntryContext *)data)->formatter, false, false, false);
}
static void cf_format_collection_entry_separator(void *data, CrystalTokenKind token, bool literal) {
    CrFormatter *formatter = ((CrFormatCollectionEntryContext *)data)->formatter;
    if (literal)
        cf_write(formatter, SV_LIT(": "));
    cf_slash_is_regex(formatter);
    if (literal)
        cf_next_token(formatter);
    else if (token == CRYSTAL_TOK_OP_COLON)
        cf_write_token_after(formatter, CRYSTAL_TOK_OP_COLON, " ");
    else
        cf_write_token_both(formatter, " ", CRYSTAL_TOK_OP_EQ_GT, " ");
}
static bool cf_format_collection_entry_alignment(void *data, int middle) {
    CrFormatCollectionEntryContext *ctx = ((CrFormatCollectionEntryContext *)data);
    return cf_check_hash_info(ctx->formatter, ctx->hash, ctx->key, ctx->start_line, ctx->start_column, middle);
}
static void cf_format_collection_entry_value(void *data) {
    CrFormatCollectionEntryContext *ctx = ((CrFormatCollectionEntryContext *)data);
    cf_accept(ctx->formatter, ctx->value);
}
static void cf_format_collection_entry_same_line(void *data) {
    CrFormatCollectionEntryContext *ctx = ((CrFormatCollectionEntryContext *)data);
    if (ctx->hash || ctx->name)
        crystal_format_mark_hash(&ctx->formatter->state, Id(ctx->hash));
}
void cf_format_collection_entry(CrFormatter *self, CrNode *hash, CrNode *key, const StrView *name, CrNode *value) {
    CrFormatCollectionEntryContext context = (CrFormatCollectionEntryContext){.formatter = self,
                                                                              .hash = hash,
                                                                              .key = key,
                                                                              .name = name,
                                                                              .value = value,
                                                                              .start_line = self->state.line_,
                                                                              .start_column = self->state.column_};
    const CrystalHashEntryOps ops = {
        cf_format_collection_entry_column, cf_format_collection_entry_token,     cf_format_collection_entry_key,
        cf_format_collection_entry_skip,   cf_format_collection_entry_separator, cf_format_collection_entry_alignment,
        cf_format_collection_entry_value,  cf_format_collection_entry_same_line,
    };
    crystal_format_hash_entry(name != NULL, key && (key->kind == CRYSTAL_NODE_StringLiteral), &ops, &context);
}
void cf_format_named_argument_name(CrFormatter *self, StrView name) {
    if (self->tok_->type == CRYSTAL_TOK_DELIMITER_START) {
        cf_accept(self, cf_string_literal(self, name));
    } else {
        cf_write(self, cr_spelling(self->lexer_.arena, (*self->tok_)));
        self->lexer_.wants_symbol = false;
        cf_next_token(self);
        self->lexer_.wants_symbol = true;
    }
}
static bool cf_finish_list_skip(void *data) {
    return cf_skip_space_or_newline(((CrFormatter *)data), false, false, false);
}
static bool cf_finish_list_wrote_newline(const void *data) { return ((const CrFormatter *)data)->state.wrote_newline_; }
static void cf_finish_list_check(void *data, CrystalTokenKind token) { cf_check(((CrFormatter *)data), token); }
static void cf_finish_list_indent(void *data) { cf_write_indent_here(((CrFormatter *)data)); }
static void cf_finish_list_line(void *data) { cf_write_line(((CrFormatter *)data)); }
static void cf_finish_list_write(void *data, const char *text) { cf_write(((CrFormatter *)data), sv_from_cstr(text)); }
static void cf_finish_list_close(void *data, CrystalTokenKind token) { cf_write_token(((CrFormatter *)data), token); }
void cf_finish_list(CrFormatter *self, CrystalTokenKind suffix, bool has_newlines, bool found_comment,
                    bool found_first_newline, bool write_space_at_end) {
    const CrystalCloseListOps ops = {
        cf_finish_list_skip, cf_finish_list_wrote_newline, cf_finish_list_check, cf_finish_list_indent,
        cf_finish_list_line, cf_finish_list_write,         cf_finish_list_close,
    };
    crystal_format_close_list(self->tok_->type, suffix, has_newlines, found_comment, found_first_newline,
                              write_space_at_end, &ops, self);
}
bool cf_check_hash_info(CrFormatter *self, CrNode *hash, const CrNode *key, int start_line, int start_column,
                        int middle_column) {
    const int end_column = self->state.column_;
    bool found_in_same_line = false;
    if (self->state.line_ == start_line) {
        if (self->state.hash_infos_.len &&
            self->state.hash_infos_.items[self->state.hash_infos_.len - 1].line == self->state.line_) {
            found_in_same_line = true;
        } else if (hash) {
            const bool number = key && (key->kind == CRYSTAL_NODE_NumberLiteral);
            cf_add_align(&self->state.hash_infos_, (CrystalFormatAlignInfo){Id(hash), self->state.line_, start_column,
                                                                            middle_column, end_column, number});
        }
    }
    return found_in_same_line;
}
typedef struct {
    CrFormatter *formatter;
    CrNode node;
    CrNode *expressions[3];
} CrVisitJoinedExpressionContext;
static void cf_visit_joined_expression_expression(void *data, size_t index) {
    CrVisitJoinedExpressionContext *ctx = ((CrVisitJoinedExpressionContext *)data);
    cf_accept(ctx->formatter, ctx->expressions[index]);
}
static void cf_visit_joined_expression_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitJoinedExpressionContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_visit_joined_expression_token(void *data, CrystalTokenKind token, bool spaces) {
    CrFormatter *formatter = ((CrVisitJoinedExpressionContext *)data)->formatter;
    if (spaces)
        cf_write_token_both(formatter, " ", token, " ");
    else
        cf_write_token(formatter, token);
}
static void cf_visit_joined_expression_member(void *data) {
    CrVisitJoinedExpressionContext *ctx = ((CrVisitJoinedExpressionContext *)data);
    cf_write(ctx->formatter, ctx->node.name);
    cf_next_token(ctx->formatter);
}
bool cf_visit_joined_expression(CrFormatter *self, CrNode *node, CrNode *left, CrNode *right, CrNode *tail) {
    CrVisitJoinedExpressionContext context =
        (CrVisitJoinedExpressionContext){.formatter = self, .node = (*node), .expressions = {left, right, tail}};
    const CrystalJoinedExpressionOps ops = {
        cf_visit_joined_expression_expression,
        cf_visit_joined_expression_skip,
        cf_visit_joined_expression_token,
        cf_visit_joined_expression_member,
    };
    crystal_format_joined_expression(node->kind, node->exclusive, &ops, &context);
    return false;
}
static CrystalTokenKind cf_ops_token_2(const void *data) { return ((const CrFormatter *)data)->tok_->type; }
static void cf_ops_write_2(void *data, const char *text) { cf_write(((CrFormatter *)data), sv_from_cstr(text)); }
static void cf_ops_write_token(void *data, CrystalTokenKind token) { cf_write_token(((CrFormatter *)data), token); }
static void cf_ops_advance_2(void *data, bool space, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else if (space)
        cf_next_token_skip_space(formatter);
    else
        cf_next_token(formatter);
}
static void cf_ops_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_ops_constant(void *data) {
    CrFormatter *formatter = ((CrFormatter *)data);
    cf_check(formatter, CRYSTAL_TOK_CONST);
    cf_write(formatter, cr_value(formatter->lexer_.arena, (*formatter->tok_)));
}
const CrystalTypeTokenOps type_token_ops_ = {
    cf_ops_token_2, cf_ops_write_2, cf_ops_write_token, cf_ops_advance_2, cf_ops_skip, cf_ops_constant,
};
bool cf_check_open_paren(CrFormatter *self) {
    return crystal_format_type_open(&self->state.paren_count_, &type_token_ops_, self);
}
void cf_check_close_paren(CrFormatter *self) {
    crystal_format_type_close(&self->state.paren_count_, &type_token_ops_, self);
}
bool cf_visit_path(CrFormatter *self, CrNode *node) {
    cf_check_open_paren(self);
    crystal_format_type_path(node->names.len, node->global, &type_token_ops_, self);
    cf_check_close_paren(self);
    return false;
}
bool cf_visit_generic(CrFormatter *self, CrNode *node) {
    const bool r = cf_visit_generic_inner(self, node);
    cf_check_close_paren(self); // the original's `ensure`
    return r;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *generic;
} CrVisitGenericInnerContext;
static void cf_visit_generic_inner_step_pointer(void *data, size_t index) {
    CrVisitGenericInnerContext *ctx = ((CrVisitGenericInnerContext *)data);
    cf_accept(ctx->formatter, ctx->generic->exps.items[index]);
}
static bool cf_visit_generic_inner_callback(void *data) {
    CrVisitGenericInnerContext *ctx = ((CrVisitGenericInnerContext *)data);
    if (!ctx->generic->exps.len) {
        cf_error(ctx->formatter, SV_LIT("Index out of bounds"));
        return false;
    }
    CrNode *type = ctx->generic->exps.items[0];
    if (!(type->kind == CRYSTAL_NODE_Generic) || type->suffix != CR_SUFFIX_ASTERISK)
        return false;
    ctx->generic = type;
    return true;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes elements;
    bool missing;
} CrTupleContext;
static bool cf_visit_generic_inner_skip(void *data) {
    CrTupleContext *ctx = ((CrTupleContext *)data);
    const bool comment = cf_skip_space_or_newline(ctx->formatter, false, false, false);
    if (ctx->missing)
        cf_error(ctx->formatter, SV_LIT("Nil assertion failed"));
    return comment;
}
static void cf_visit_generic_inner_token(void *data, CrystalTokenKind token) {
    cf_write_token(((CrTupleContext *)data)->formatter, token);
}
static CrystalListState cf_visit_generic_inner_state(const void *data) {
    CrFormatter formatter = (*((const CrTupleContext *)data)->formatter);
    return (CrystalListState){formatter.tok_->type, formatter.state.indent_, formatter.state.column_,
                              sv_starts_with(formatter.tok_->raw, SV_LIT("%")), false};
}
static void cf_visit_generic_inner_element(void *data, size_t i) {
    CrTupleContext *ctx = ((CrTupleContext *)data);
    cf_accept(ctx->formatter, ctx->elements.items[i]);
}
static void cf_visit_generic_inner_write(void *data, const char *text) {
    cf_write(((CrTupleContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_generic_inner_advance(void *data) {
    cf_next_token_skip_space_or_newline(((CrTupleContext *)data)->formatter);
}

static bool cf_visit_generic_inner_line_indent(void *data, bool named) {
    CrVisitGenericInnerContext *ctx = ((CrVisitGenericInnerContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (named)
        return (cf_format_named_args(formatter, (CrNodes){0}, ctx->generic->named_args, formatter->state.indent_ + 2))
            .a;
    literal_elements(formatter, ctx->generic, CRYSTAL_TOK_OP_LPAREN, CRYSTAL_TOK_OP_RPAREN);
    return false;
}
static void cf_visit_generic_inner_callback_2(void *data) {
    CrFormatter *formatter = ((CrVisitGenericInnerContext *)data)->formatter;
    cf_write_line(formatter);
    cf_write_indent_here(formatter);
}
bool cf_visit_generic_inner(CrFormatter *self, CrNode *node) {
    cf_check_open_paren(self);

    CrNode *name = node->name_node;
    crystal_format_type_global(name->global, &type_token_ops_, self);

    if (node->suffix != CR_SUFFIX_NONE) {
        CrVisitGenericInnerContext context = (CrVisitGenericInnerContext){.formatter = self, .generic = node};
        const CrystalTypeSuffixOps ops = {
            &type_token_ops_,
            cf_visit_generic_inner_step_pointer,
            cf_visit_generic_inner_callback,
        };
        const CrystalTokenKind suffix = node->suffix == CR_SUFFIX_QUESTION   ? CRYSTAL_TOK_OP_QUESTION
                                        : node->suffix == CR_SUFFIX_ASTERISK ? CRYSTAL_TOK_OP_STAR
                                                                             : CRYSTAL_TOK_OP_LSQUARE;
        crystal_format_type_suffix(((CrystalTokenKind)suffix), &ops, &context, self);
        return false;
    }

    // NOTE: not `name.single_name?` as this is only for the expanded tuple literals
    StrView first_name = SV_LIT("");
    if (name->global && name->names.len == 1)
        first_name = name->names.items[0];

    const bool named_tuple = sv_eq(first_name, SV_LIT("NamedTuple"));
    if ((sv_eq(first_name, SV_LIT("Tuple")) || named_tuple) &&
        !(self->tok_->vkind != CR_NONE && sv_eq(cr_value(self->lexer_.arena, (*self->tok_)), first_name))) {
        CrTupleContext context = (CrTupleContext){.formatter = self,
                                                  .elements = named_tuple ? node->named_args : node->exps,
                                                  .missing = named_tuple && !node->has_named_args};
        const CrystalTupleTypeOps ops = {
            cf_visit_generic_inner_skip,    cf_visit_generic_inner_token, cf_visit_generic_inner_state,
            cf_visit_generic_inner_element, cf_visit_generic_inner_write, cf_visit_generic_inner_advance,
        };
        crystal_format_tuple_type(context.elements.len, named_tuple, &ops, &context);
        return false;
    }

    cf_accept(self, name);
    cf_skip_space_or_newline(self, false, false, false);

    CrVisitGenericInnerContext context = (CrVisitGenericInnerContext){.formatter = self, .generic = node};
    const CrystalGenericArgsOps ops = {
        &type_token_ops_,
        cf_visit_generic_inner_line_indent,
        cf_visit_generic_inner_callback_2,
    };
    crystal_format_generic_args(node->has_named_args, &self->state.paren_count_, &ops, &context, self);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes operands;
} CrVisitUnionContext;
static void cf_visit_union_line(void *data, size_t i) {
    CrVisitUnionContext *ctx = ((CrVisitUnionContext *)data);
    cf_accept(ctx->formatter, ctx->operands.items[i]);
}
static void cf_visit_union_callback(void *data, int column) {
    CrFormatter *formatter = ((CrVisitUnionContext *)data)->formatter;
    cf_write_line(formatter);
    cf_write_indent(formatter, column);
}
bool cf_visit_union(CrFormatter *self, CrNode *node) {
    cf_check_open_paren(self);

    const bool nilable_self =
        self->tok_->type == CRYSTAL_TOK_IDENT && sv_eq(cr_value(self->lexer_.arena, (*self->tok_)), SV_LIT("self?")) &&
        node->exps.len == 2 && (node->exps.items[0]->kind == CRYSTAL_NODE_Self) &&
        node->exps.items[1]->kind == CRYSTAL_NODE_Path && node->exps.items[1]->global &&
        node->exps.items[1]->names.len == 1 && sv_eq_cstr(node->exps.items[1]->names.items[0], "Nil");
    CrVisitUnionContext context = (CrVisitUnionContext){.formatter = self, .operands = node->exps};
    const CrystalUnionTypeOps ops = {
        &type_token_ops_,
        cf_visit_union_line,
        cf_visit_union_callback,
    };
    crystal_format_union_type(node->exps.len, self->state.column_, &self->state.paren_count_, nilable_self, &ops,
                              &context, self);
    return false;
}
bool cf_visit_if_or_unless(CrFormatter *self, CrNode *node, CrystalKeyword keyword) {
    if (!cr_is_keyword((*self->tok_), keyword) && (node->else_->kind == CRYSTAL_NODE_Nop)) {
        // Suffix if/unless
        cf_accept(self, node->then_);
        cf_write_keyword_both(self, " ", keyword, " ");
        {
            int saved_inside_cond_ = self->state.inside_cond_;
            self->state.inside_cond_ = self->state.inside_cond_ + 1;
            cf_indent_node_at(self, self->state.column_, node->cond);
            self->state.inside_cond_ = saved_inside_cond_;
        };
        return false;
    }

    cf_write_keyword_after(self, keyword, " ", true);
    cf_format_if_at_cond(self, node, keyword, true);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *conditional;
    CrystalKeyword keyword;
} CrFormatIfAtCondContext;
static void cf_format_if_at_cond_condition(void *data) {
    CrFormatIfAtCondContext *ctx = ((CrFormatIfAtCondContext *)data);
    CrFormatter *formatter = ctx->formatter;
    {
        int saved_inside_cond_ = formatter->state.inside_cond_;
        formatter->state.inside_cond_ = formatter->state.inside_cond_ + 1;
        cf_indent_node_at(formatter, formatter->state.column_, ctx->conditional->cond);
        formatter->state.inside_cond_ = saved_inside_cond_;
    };
}
static void cf_format_if_at_cond_body(void *data, bool otherwise) {
    CrFormatIfAtCondContext *ctx = ((CrFormatIfAtCondContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_skip_space_at(formatter, formatter->state.indent_ + 2, false);
    cf_skip_semicolon(formatter);
    cf_format_nested_here(formatter, otherwise ? ctx->conditional->else_ : ctx->conditional->then_);
}
static void cf_format_if_at_cond_after_body(void *data) {
    CrFormatter *formatter = ((CrFormatIfAtCondContext *)data)->formatter;
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, true, false, false);
    cf_jump_semicolon(formatter);
}
static CrystalKeyword cf_format_if_at_cond_keyword(const void *data) {
    CrToken token = (*((const CrFormatIfAtCondContext *)data)->formatter->tok_);
    if (cr_is_keyword(token, CRYSTAL_KW_ELSE))
        return CRYSTAL_KW_ELSE;
    if (cr_is_keyword(token, CRYSTAL_KW_ELSIF))
        return CRYSTAL_KW_ELSIF;
    return CRYSTAL_KW_None;
}
static void cf_format_if_at_cond_else_header(void *data) {
    CrFormatter *formatter = ((CrFormatIfAtCondContext *)data)->formatter;
    cf_write_indent_here(formatter);
    cf_write(formatter, SV_LIT("else"));
    cf_next_token(formatter);
}
static void cf_format_if_at_cond_elsif(void *data) {
    CrFormatIfAtCondContext *ctx = ((CrFormatIfAtCondContext *)data);
    cf_format_elsif(ctx->formatter, ctx->conditional->else_, ctx->keyword);
}
static void cf_format_if_at_cond_end(void *data) {
    CrFormatter *formatter = ((CrFormatIfAtCondContext *)data)->formatter;
    cf_format_end(formatter, formatter->state.indent_);
}
void cf_format_if_at_cond(CrFormatter *self, CrNode *node, CrystalKeyword keyword, bool check_end) {
    CrFormatIfAtCondContext context =
        (CrFormatIfAtCondContext){.formatter = self, .conditional = node, .keyword = keyword};
    const CrystalIfOps ops = {
        cf_format_if_at_cond_condition, cf_format_if_at_cond_body,        cf_format_if_at_cond_after_body,
        cf_format_if_at_cond_keyword,   cf_format_if_at_cond_else_header, cf_format_if_at_cond_elsif,
        cf_format_if_at_cond_end,
    };
    crystal_format_if((node->else_->kind == CRYSTAL_NODE_If), check_end, &ops, &context);
}
void cf_format_elsif(CrFormatter *self, CrNode *node_else, CrystalKeyword keyword) {
    cf_write_indent_here(self);
    cf_write(self, SV_LIT("elsif "));
    cf_next_token_skip_space_or_newline(self);
    cf_format_if_at_cond(self, node_else, keyword, false);
}
bool cf_format_while_or_until(CrFormatter *self, CrNode *node, CrystalKeyword keyword) {
    cf_write_keyword_after(self, keyword, " ", true);
    {
        int saved_inside_cond_ = self->state.inside_cond_;
        self->state.inside_cond_ = self->state.inside_cond_ + 1;
        cf_indent_node_at(self, self->state.column_, node->cond);
        self->state.inside_cond_ = saved_inside_cond_;
    };

    cf_format_nested_with_end_here(self, node->body);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *body;
} CrFormatNestedContext;
static void cf_format_nested_regex(void *data) { cf_slash_is_regex(((CrFormatNestedContext *)data)->formatter); }
static void cf_format_nested_line(void *data) { cf_skip_space_write_line(((CrFormatNestedContext *)data)->formatter); }
static void cf_format_nested_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatNestedContext *)data)->formatter, false, false, false);
}
static void cf_format_nested_body(void *data, bool indented, int column) {
    CrFormatNestedContext *ctx = ((CrFormatNestedContext *)data);
    if (indented)
        cf_write_indent_at(ctx->formatter, column, ctx->body);
    else
        cf_accept(ctx->formatter, ctx->body);
}
void cf_format_nested(CrFormatter *self, CrNode *node, int indent, bool write_end_line, bool write_indent) {
    CrFormatNestedContext context = (CrFormatNestedContext){.formatter = self, .body = node};
    const CrystalNestedBodyOps ops = {
        cf_format_nested_regex,
        cf_format_nested_line,
        cf_format_nested_skip,
        cf_format_nested_body,
    };
    crystal_format_nested_body((node->kind == CRYSTAL_NODE_Nop), write_end_line, write_indent, indent,
                               &self->state.indent_, &self->state.passed_backslash_newline_, &ops, &context);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *body;
} CrFormatNestedWithEndContext;
static CrystalTokenKind cf_format_nested_with_end_skip(void *data, int indent) {
    CrFormatter *formatter = ((CrFormatNestedWithEndContext *)data)->formatter;
    cf_skip_space_at(formatter, indent, false);
    return formatter->tok_->type;
}
static void cf_format_nested_with_end_inline_end(void *data) {
    CrFormatter *formatter = ((CrFormatNestedWithEndContext *)data)->formatter;
    cf_skip_semicolon_or_space_or_newline(formatter);
    cf_check_end(formatter);
    cf_write(formatter, SV_LIT("; end"));
    cf_next_token(formatter);
}
static void cf_format_nested_with_end_advance(void *data) {
    cf_next_token_skip_space(((CrFormatNestedWithEndContext *)data)->formatter);
}
static void cf_format_nested_with_end_body(void *data, int body_column, bool end_line) {
    CrFormatNestedWithEndContext *ctx = ((CrFormatNestedWithEndContext *)data);
    cf_format_nested(ctx->formatter, ctx->body, body_column, end_line, true);
}
static void cf_format_nested_with_end_end(void *data, int end_column) {
    cf_format_end(((CrFormatNestedWithEndContext *)data)->formatter, end_column);
}
bool cf_format_nested_with_end(CrFormatter *self, CrNode *node, int column, bool write_end_line) {
    CrFormatNestedWithEndContext context = (CrFormatNestedWithEndContext){.formatter = self, .body = node};
    const CrystalNestedEndOps ops = {
        cf_format_nested_with_end_skip, cf_format_nested_with_end_inline_end, cf_format_nested_with_end_advance,
        cf_format_nested_with_end_body, cf_format_nested_with_end_end,
    };
    return crystal_format_nested_end((node->kind == CRYSTAL_NODE_Nop), column, write_end_line, &ops, &context);
}
void cf_format_end(CrFormatter *self, int column) {
    cf_skip_space_or_newline_at(self, column + 2, true, false, false);
    cf_check_end(self);
    cf_write_indent(self, column);
    cf_write(self, SV_LIT("end"));
    cf_next_token(self);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *definition;
} CrVisitDefContext;
static int cf_visit_def_parameters(void *data) {
    CrVisitDefContext *ctx = ((CrVisitDefContext *)data);
    return cf_format_def_args(ctx->formatter, ctx->definition);
}
static void cf_visit_def_return_type(void *data) {
    CrVisitDefContext *ctx = ((CrVisitDefContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_skip_space(formatter, false, true);
    cf_write_token_both(formatter, " ", CRYSTAL_TOK_OP_COLON, " ");
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_accept(formatter, ctx->definition->return_type);
}
static void cf_visit_def_skip(void *data) {
    cf_skip_space_or_newline(((CrVisitDefContext *)data)->formatter, false, false, false);
}
static void cf_visit_def_write(void *data, const char *text) {
    cf_write(((CrVisitDefContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_def_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitDefContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token(formatter);
}
static void cf_visit_def_name(void *data, size_t index) {
    CrVisitDefContext *ctx = ((CrVisitDefContext *)data);
    cf_check(ctx->formatter, CRYSTAL_TOK_CONST);
    cf_write(ctx->formatter, ctx->definition->names.items[index]);
}
static CrystalTokenKind cf_visit_def_token(const void *data) {
    return ((const CrVisitDefContext *)data)->formatter->tok_->type;
}
static void cf_visit_def_body(void *data, int skip, bool emit) {
    CrVisitDefContext *ctx = ((CrVisitDefContext *)data);
    CrNode *body = cf_remove_to_skip(ctx->formatter, ctx->definition, skip);
    if (emit)
        cf_format_nested_with_end_here(ctx->formatter, body);
}
bool cf_visit_def(CrFormatter *self, CrNode *node) {
    self->state.implicit_exception_handler_indent_ = self->state.indent_;
    self->state.inside_def_++;
    crystal_format_push_scope(&self->state);

    if (node->is_abstract)
        cf_write_keyword_after(self, CRYSTAL_KW_ABSTRACT, " ", true);

    cf_write_keyword_after(self, CRYSTAL_KW_DEF, " ", false);

    if (node->receiver) {
        cf_skip_space_or_newline(self, false, false, false);
        cf_accept(self, node->receiver);
        cf_skip_space_or_newline(self, false, false, false);
        cf_write_token(self, CRYSTAL_TOK_OP_PERIOD);
    }

    self->lexer_.wants_def_or_macro_name = true;
    cf_skip_space_or_newline(self, false, false, false);
    self->lexer_.wants_def_or_macro_name = false;

    cf_write(self, node->name);

    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = self->state.indent_ + 2;
        cf_next_token(self);

        // this formats `def foo # ...` to `def foo(&) # ...` for yielding
        // methods before consuming the comment line
        if (node->block_arity >= 0 && (!node->args.len) && !node->block_arg && !node->double_splat)
            cf_write(self, SV_LIT("(&)"));

        cf_skip_space(self, false, false);
        if (self->tok_->type == CRYSTAL_TOK_OP_EQ)
            cf_next_token_skip_space(self);
        self->state.indent_ = saved_indent_;
    };

    CrVisitDefContext context = (CrVisitDefContext){.formatter = self, .definition = node};
    const CrystalDefTailOps ops = {
        cf_visit_def_parameters, cf_visit_def_return_type, cf_visit_def_skip,  cf_visit_def_write,
        cf_visit_def_advance,    cf_visit_def_name,        cf_visit_def_token, cf_visit_def_body,
    };
    crystal_format_def_tail(node->return_type != NULL, node->has_names, node->names.len, node->is_abstract, &ops,
                            &context);

    crystal_format_pop_scope(&self->state);
    self->state.inside_def_--;

    return false;
}
int cf_format_def_args(CrFormatter *self, CrNode *node) {
    const bool yields = (node->kind == CRYSTAL_NODE_Def) && node->block_arity >= 0;
    return cf_format_def_args_at(self, node->args, node->block_arg, node->splat_index, false, node->double_splat,
                                 yields);
}
typedef struct {
    CrFormatter *formatter;
    CrNodes args;
    CrNode *block;
    CrNode *double_splat;
    int old_indent;
    int to_skip;
} CrFormatDefArgsAtContext;
static void cf_format_def_args_at_empty(void *data) {
    CrFormatter *formatter = ((CrFormatDefArgsAtContext *)data)->formatter;
    if (formatter->tok_->type == CRYSTAL_TOK_OP_LPAREN) {
        cf_next_token_skip_space_or_newline(formatter);
        cf_check(formatter, CRYSTAL_TOK_OP_RPAREN);
        cf_next_token(formatter);
    }
}
static bool cf_format_def_args_at_open(void *data) {
    CrFormatDefArgsAtContext *ctx = ((CrFormatDefArgsAtContext *)data);
    CrFormatter *formatter = ctx->formatter;
    formatter->state.indent_ = formatter->state.column_ + 1;
    cf_write_token(formatter, CRYSTAL_TOK_OP_LPAREN);
    cf_skip_space(formatter, false, true);
    if (formatter->tok_->type != CRYSTAL_TOK_NEWLINE)
        return false;
    formatter->state.indent_ = ctx->old_indent + 2;
    cf_write_line(formatter);
    cf_next_token_skip_space_or_newline(formatter);
    return true;
}
typedef struct {
    CrFormatDefArgsAtContext *ctx;
    CrystalDefParam kind;
    size_t index;
} DefArg;
static CrFormatter *arg_formatter(const void *data) { return ((const DefArg *)data)->ctx->formatter; }
static CrystalTokenKind arg_token(const void *data) { return arg_formatter(data)->tok_->type; }
static void arg_indent(void *data) { cf_write_indent_here(arg_formatter(data)); }
static void arg_write(void *data, const char *text) { cf_write(arg_formatter(data), sv_from_cstr(text)); }
static bool arg_skip(void *data, bool last) {
    return last ? cf_skip_space_or_newline(arg_formatter(data), true, false, false)
                : cf_skip_space(arg_formatter(data), false, true);
}
static void arg_consume(void *data) { cf_consume_newlines(arg_formatter(data), false); }
static bool arg_next(void *data) { return cf_next_token_skip_space_b(arg_formatter(data)); }
static void arg_body(void *data) {
    DefArg *arg = data;
    CrFormatDefArgsAtContext *ctx = arg->ctx;
    CrFormatter *formatter = ctx->formatter;
    CrystalDefParam kind = arg->kind;
    size_t index = arg->index;

    switch (kind) {
    case CRYSTAL_PARAM_SPLAT:
        cf_write_token(formatter, CRYSTAL_TOK_OP_STAR);
        cf_skip_space_or_newline(formatter, false, false, false);
        if ((!ctx->args.items[index]->external_name.len))
            return;
        goto positional;
    case CRYSTAL_PARAM_POSITIONAL:
    positional:
        cf_format_parameter_annotations(formatter, ctx->args.items[index]);
        cf_accept(formatter, ctx->args.items[index]);
        if (formatter->state.last_arg_is_skip_)
            ++ctx->to_skip;
        break;
    case CRYSTAL_PARAM_DOUBLE_SPLAT:
        cf_write_token(formatter, CRYSTAL_TOK_OP_STAR_STAR);
        cf_skip_space_or_newline(formatter, false, false, false);
        if (cf_at_skip_p(formatter))
            ++ctx->to_skip;
        cf_accept(formatter, ctx->double_splat);
        break;
    case CRYSTAL_PARAM_BLOCK:
        cf_format_parameter_annotations(formatter, ctx->block);
        cf_write_token(formatter, CRYSTAL_TOK_OP_AMP);
        cf_skip_space_or_newline(formatter, false, false, false);
        if (cf_at_skip_p(formatter))
            ++ctx->to_skip;
        cf_accept(formatter, ctx->block);
        break;
    case CRYSTAL_PARAM_YIELDS:
        cf_write(formatter, SV_LIT("&"));
        cf_skip_space_or_newline(formatter, false, false, false);
        break;
    case CRYSTAL_PARAM_VARIADIC:
        cf_write_token(formatter, CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD);
        break;
    }
}
static bool cf_format_def_args_at_argument(void *data, CrystalDefParam kind, size_t index, bool newline, bool more,
                                           bool trailing) {
    DefArg arg = {data, kind, index};
    static const CrystalDefArgOps ops = {arg_token, arg_indent, arg_body, arg_write, arg_skip, arg_consume, arg_next};
    return crystal_format_def_arg(newline, more, trailing, &ops, &arg);
}

static void cf_format_def_args_at_close(void *data, bool first_newline, bool newline) {
    CrFormatDefArgsAtContext *ctx = ((CrFormatDefArgsAtContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (first_newline && !newline)
        cf_write_line(formatter);
    if (first_newline || newline)
        cf_write_indent(formatter, first_newline ? ctx->old_indent : formatter->state.indent_);
    cf_write_token(formatter, CRYSTAL_TOK_OP_RPAREN);
    formatter->state.indent_ = ctx->old_indent;
}
int cf_format_def_args_at(CrFormatter *self, CrNodes args, CrNode *block_arg, int splat_index, bool variadic,
                          CrNode *double_splat, bool yields) {
    CrFormatDefArgsAtContext context = (CrFormatDefArgsAtContext){.formatter = self,
                                                                  .args = args,
                                                                  .block = block_arg,
                                                                  .double_splat = double_splat,
                                                                  .old_indent = self->state.indent_};
    const CrystalDefParamsOps ops = {
        cf_format_def_args_at_empty,
        cf_format_def_args_at_open,
        cf_format_def_args_at_argument,
        cf_format_def_args_at_close,
    };
    crystal_format_def_params(args.len, splat_index, double_splat != NULL, block_arg != NULL, yields, variadic, &ops,
                              &context);
    return context.to_skip;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes annotations;
} CrFormatParameterAnnotationsContext;
static bool cf_format_parameter_annotations_newline(const void *data) {
    return ((const CrFormatParameterAnnotationsContext *)data)->formatter->tok_->type == CRYSTAL_TOK_NEWLINE;
}
static void cf_format_parameter_annotations_annotation(void *data, size_t index) {
    CrFormatParameterAnnotationsContext *ctx = ((CrFormatParameterAnnotationsContext *)data);
    cf_accept(ctx->formatter, ctx->annotations.items[index]);
}
static void cf_format_parameter_annotations_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatParameterAnnotationsContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_format_parameter_annotations_separator(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatParameterAnnotationsContext *)data)->formatter;
    if (newline) {
        cf_write_line(formatter);
        cf_write_indent_here(formatter);
    } else {
        cf_write(formatter, SV_LIT(" "));
    }
}
void cf_format_parameter_annotations(CrFormatter *self, CrNode *node) {
    if (!node->has_annotations)
        return;

    CrFormatParameterAnnotationsContext context =
        (CrFormatParameterAnnotationsContext){.formatter = self, .annotations = node->annotations};
    const CrystalParameterAnnotationOps ops = {
        cf_format_parameter_annotations_newline,
        cf_format_parameter_annotations_annotation,
        cf_format_parameter_annotations_skip,
        cf_format_parameter_annotations_separator,
    };
    crystal_format_parameter_annotations(node->annotations.len, &ops, &context);
}
bool cf_at_skip_p(CrFormatter *self) {
    return self->tok_->type == CRYSTAL_TOK_INSTANCE_VAR || self->tok_->type == CRYSTAL_TOK_CLASS_VAR;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *definition;
} CrVisitFunDefContext;
static CrystalTokenKind cf_visit_fun_def_token(const void *data) {
    return ((const CrVisitFunDefContext *)data)->formatter->tok_->type;
}
static void cf_visit_fun_def_name(void *data) {
    CrVisitFunDefContext *ctx = ((CrVisitFunDefContext *)data);
    cf_check_either(ctx->formatter, CRYSTAL_TOK_IDENT, CRYSTAL_TOK_CONST);
    cf_write(ctx->formatter, ctx->definition->name);
}
static void cf_visit_fun_def_write(void *data, const char *text) {
    cf_write(((CrVisitFunDefContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_fun_def_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitFunDefContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token_skip_space(formatter);
}
static void cf_visit_fun_def_line(void *data) { cf_write_line(((CrVisitFunDefContext *)data)->formatter); }
static void cf_visit_fun_def_indent(void *data) {
    CrFormatter *formatter = ((CrVisitFunDefContext *)data)->formatter;
    cf_write_indent(formatter, formatter->state.indent_ + 2);
}
static void cf_visit_fun_def_alias(void *data, bool quoted) {
    CrVisitFunDefContext *ctx = ((CrVisitFunDefContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (quoted)
        cf_indent_node_at(formatter, formatter->state.column_, cf_string_literal(formatter, ctx->definition->value));
    else
        cf_write(formatter, ctx->definition->value);
}
static void cf_visit_fun_def_parameters(void *data) {
    CrVisitFunDefContext *ctx = ((CrVisitFunDefContext *)data);
    cf_format_def_args_at(ctx->formatter, ctx->definition->args, NULL, -1, ctx->definition->varargs, NULL, false);
}
static void cf_visit_fun_def_return_type(void *data) {
    CrVisitFunDefContext *ctx = ((CrVisitFunDefContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_skip_space(formatter, false, true);
    cf_write_token_both(formatter, " ", CRYSTAL_TOK_OP_COLON, " ");
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_accept(formatter, ctx->definition->return_type);
}
static void cf_visit_fun_def_body(void *data) {
    CrVisitFunDefContext *ctx = ((CrVisitFunDefContext *)data);
    cf_format_nested_with_end_here(ctx->formatter, ctx->definition->body);
}
bool cf_visit_fun_def(CrFormatter *self, CrNode *node) {
    cf_write_keyword_after(self, CRYSTAL_KW_FUN, " ", true);

    CrVisitFunDefContext context = (CrVisitFunDefContext){.formatter = self, .definition = node};
    const CrystalForeignDefOps ops = {
        cf_visit_fun_def_token,       cf_visit_fun_def_name,   cf_visit_fun_def_write, cf_visit_fun_def_advance,
        cf_visit_fun_def_line,        cf_visit_fun_def_indent, cf_visit_fun_def_alias, cf_visit_fun_def_parameters,
        cf_visit_fun_def_return_type, cf_visit_fun_def_body,
    };
    crystal_format_foreign_def(node->return_type != NULL, node->body != NULL, &ops, &context);

    return false;
}
bool cf_visit_macro(CrFormatter *self, CrNode *node) {
    cf_reset_macro_state(self);

    const int macro_node_line = self->state.line_;

    cf_write_keyword_after(self, CRYSTAL_KW_MACRO, " ", true);

    cf_write(self, node->name);
    cf_next_token(self);

    if (self->tok_->type == CRYSTAL_TOK_OP_EQ && !(!node->name.len) && node->name.ptr[node->name.len - 1] == '=')
        cf_next_token(self);

    cf_skip_space(self, false, false);

    cf_format_def_args(self, node);

    StrView macro_literal_source = cf_macro_literal_contents(self, node->body);
    if (macro_literal_source.ptr) {
        cf_format_macro_literal_only(self, node, macro_literal_source, macro_node_line);

    } else {
        cf_format_macro_body(self, node);
    }

    return false;
}
void cf_format_macro_literal_only(CrFormatter *self, CrNode *node, StrView source, int macro_node_line) {
    CrChecked check = cr_parse_for_check(source, false);
    bool valid = check.root != NULL;
    arena_free(&check.ast.arena);
    if (valid) {

        const StrView value = cf_subformat(self, source, macro_node_line + 1);

        cf_write_line(self);
        cf_write(self, value);

        cf_next_macro_token(self);

        while (self->tok_->type != CRYSTAL_TOK_MACRO_END) {
            if (self->error.len || self->lexer_.error.message.len)
                return;
            if (self->tok_->type == CRYSTAL_TOK_EOF_) {
                cf_error(self, SV_LIT("expected macro end"));
                return;
            }
            cf_next_macro_token(self);
        }

        cf_skip_space_or_newline(self, false, false, false);
        cf_check(self, CRYSTAL_TOK_MACRO_END);
        cf_write_indent_here(self);
        cf_write(self, SV_LIT("end"));
        cf_next_token(self);
    } else {
        cf_format_macro_body(self, node);
    }
}
typedef struct {
    CrFormatter *formatter;
    CrNode *body;
} CrFormatMacroBodyContext;
static bool cf_format_macro_body_keyword_end(const void *data) {
    return cr_is_keyword((*((const CrFormatMacroBodyContext *)data)->formatter->tok_), CRYSTAL_KW_END);
}
static CrystalTokenKind cf_format_macro_body_token(const void *data) {
    return ((const CrFormatMacroBodyContext *)data)->formatter->tok_->type;
}
static void cf_format_macro_body_advance(void *data) {
    cf_next_macro_token(((CrFormatMacroBodyContext *)data)->formatter);
}
static void cf_format_macro_body_body(void *data) {
    CrFormatMacroBodyContext *ctx = ((CrFormatMacroBodyContext *)data);
    CrFormatter *formatter = ctx->formatter;
    {
        int saved_inside_macro_ = formatter->state.inside_macro_;
        formatter->state.inside_macro_ = formatter->state.inside_macro_ + 1;
        {
            int saved_indent_ = formatter->state.indent_;
            formatter->state.indent_ = 0;
            cf_format_nested(formatter, ctx->body, formatter->state.indent_, false, false);
            formatter->state.indent_ = saved_indent_;
        };
        formatter->state.inside_macro_ = saved_inside_macro_;
    };
}
static void cf_format_macro_body_end(void *data, bool empty) {
    CrFormatter *formatter = ((CrFormatMacroBodyContext *)data)->formatter;
    if (empty) {
        cf_format_macro_end(formatter);
    } else {
        cf_skip_space_or_newline(formatter, false, false, false);
        cf_check(formatter, CRYSTAL_TOK_MACRO_END);
        cf_write(formatter, SV_LIT("end"));
        cf_next_token(formatter);
    }
}
bool cf_format_macro_body(CrFormatter *self, CrNode *node) {
    CrNode *body = node->body;
    CrFormatMacroBodyContext context = (CrFormatMacroBodyContext){.formatter = self, .body = body};
    const CrystalMacroBodyOps ops = {
        cf_format_macro_body_keyword_end, cf_format_macro_body_token, cf_format_macro_body_advance,
        cf_format_macro_body_body,        cf_format_macro_body_end,
    };
    crystal_format_macro_body(body && (body->kind == CRYSTAL_NODE_Expressions) && (!body->exps.len), &ops, &context);
    return false;
}
bool cf_format_macro_end(CrFormatter *self) {
    cf_write_line(self);
    cf_write_indent_here(self);
    cf_write(self, SV_LIT("end"));
    cf_next_token(self);
    return false;
}
static void cf_visit_macro_literal_callback(void *data, int line) {
    crystal_format_preserve_line(&((CrFormatter *)data)->state, line);
}
bool cf_visit_macro_literal(CrFormatter *self, CrNode *node) {
    (void)node;
    const StrView raw = self->tok_->raw;
    const CrystalFormatView view = (CrystalFormatView){raw.ptr, raw.len};
    const size_t nesting = self->state.subformat_nesting > 0 ? ((size_t)self->state.subformat_nesting) : 0;
    const size_t size =
        crystal_format_macro_literal_size(view, self->state.line_, nesting, cf_visit_macro_literal_callback, self);
    if (size == raw.len) {
        cf_write(self, raw);
    } else {
        char *escaped = arena_alloc(self->lexer_.arena, size + 1);
        crystal_format_macro_literal_escape(view, nesting, escaped);
        cf_write(self, sv_make(escaped, size));
    }
    cf_next_macro_token(self);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *expression;
} CrVisitMacroVerbatimContext;
static void cf_visit_macro_verbatim_check(void *data, CrystalTokenKind token) {
    cf_check(((CrVisitMacroVerbatimContext *)data)->formatter, token);
}
static void cf_visit_macro_verbatim_keyword(void *data, CrystalKeyword keyword) {
    cf_check_keyword(((CrVisitMacroVerbatimContext *)data)->formatter, keyword);
}
static void cf_visit_macro_verbatim_write(void *data, const char *text) {
    cf_write(((CrVisitMacroVerbatimContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_macro_verbatim_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitMacroVerbatimContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token_skip_space(formatter);
}
static void cf_visit_macro_verbatim_body(void *data) {
    CrVisitMacroVerbatimContext *ctx = ((CrVisitMacroVerbatimContext *)data);
    CrFormatter *formatter = ctx->formatter;
    ++formatter->macro_state_.state.control_nest;
    cf_check_macro_whitespace(formatter);
    cf_next_macro_token(formatter);
    {
        int saved_inside_macro_ = formatter->state.inside_macro_;
        formatter->state.inside_macro_ = formatter->state.inside_macro_ + 1;
        cf_no_indent(formatter, ctx->expression);
        formatter->state.inside_macro_ = saved_inside_macro_;
    };
    --formatter->macro_state_.state.control_nest;
}
static void cf_visit_macro_verbatim_finish(void *data) {
    CrFormatter *formatter = ((CrVisitMacroVerbatimContext *)data)->formatter;
    if (cf_inside_macro_p(formatter)) {
        cf_check_macro_whitespace(formatter);
        cf_next_macro_token(formatter);
    } else {
        cf_next_token(formatter);
    }
}
bool cf_visit_macro_verbatim(CrFormatter *self, CrNode *node) {
    cf_reset_macro_state(self);

    CrVisitMacroVerbatimContext context = (CrVisitMacroVerbatimContext){.formatter = self, .expression = node->exp};
    const CrystalMacroVerbatimOps ops = {
        cf_visit_macro_verbatim_check,   cf_visit_macro_verbatim_keyword, cf_visit_macro_verbatim_write,
        cf_visit_macro_verbatim_advance, cf_visit_macro_verbatim_body,    cf_visit_macro_verbatim_finish,
    };
    crystal_format_macro_verbatim(cf_inside_macro_p(self), &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *expression;
    CrMacro saved;
} CrVisitMacroExpressionContext;
static CrystalTokenKind cf_visit_macro_expression_token(const void *data) {
    return ((const CrVisitMacroExpressionContext *)data)->formatter->tok_->type;
}
static int cf_visit_macro_expression_column(const void *data) {
    return ((const CrVisitMacroExpressionContext *)data)->formatter->state.column_;
}
static bool cf_visit_macro_expression_wrote_newline(const void *data) {
    return ((const CrVisitMacroExpressionContext *)data)->formatter->state.wrote_newline_;
}
static void cf_visit_macro_expression_check(void *data, CrystalTokenKind token) {
    cf_check(((CrVisitMacroExpressionContext *)data)->formatter, token);
}
static void cf_visit_macro_expression_write(void *data, const char *text) {
    cf_write(((CrVisitMacroExpressionContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_macro_expression_slashes(void *data) {
    cf_write_macro_slashes(((CrVisitMacroExpressionContext *)data)->formatter);
}
static void cf_visit_macro_expression_advance(void *data) {
    cf_next_token(((CrVisitMacroExpressionContext *)data)->formatter);
}
static void cf_visit_macro_expression_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitMacroExpressionContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_visit_macro_expression_line(void *data) {
    cf_write_line(((CrVisitMacroExpressionContext *)data)->formatter);
}
static void cf_visit_macro_expression_indent(void *data, int column) {
    CrFormatter *formatter = ((CrVisitMacroExpressionContext *)data)->formatter;
    if (column < 0)
        cf_write_indent_here(formatter);
    else
        cf_write_indent(formatter, column);
}
static void cf_visit_macro_expression_expression(void *data, bool multiline, int column) {
    CrVisitMacroExpressionContext *ctx = ((CrVisitMacroExpressionContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (multiline && formatter->state.line_output_.len == 0)
        cf_write_indent_at(formatter, column, ctx->expression);
    else
        cf_indent_node_at(formatter, column, ctx->expression);
}
static void cf_visit_macro_expression_macro_state(void *data, bool save) {
    CrVisitMacroExpressionContext *ctx = ((CrVisitMacroExpressionContext *)data);
    if (save)
        ctx->saved = ctx->formatter->macro_state_;
    else
        ctx->formatter->macro_state_ = ctx->saved;
}
static void cf_visit_macro_expression_finish(void *data) {
    CrFormatter *formatter = ((CrVisitMacroExpressionContext *)data)->formatter;
    if (cf_inside_macro_p(formatter)) {
        cf_check_macro_whitespace(formatter);
        cf_next_macro_token(formatter);
    } else {
        cf_next_token(formatter);
    }
}
bool cf_visit_macro_expression(CrFormatter *self, CrNode *node) {
    cf_reset_macro_state(self);

    CrVisitMacroExpressionContext context =
        (CrVisitMacroExpressionContext){.formatter = self, .expression = node->exp, .saved = cr_macro()};
    const CrystalMacroExpressionOps ops = {
        cf_visit_macro_expression_token,         cf_visit_macro_expression_column,
        cf_visit_macro_expression_wrote_newline, cf_visit_macro_expression_check,
        cf_visit_macro_expression_write,         cf_visit_macro_expression_slashes,
        cf_visit_macro_expression_advance,       cf_visit_macro_expression_skip,
        cf_visit_macro_expression_line,          cf_visit_macro_expression_indent,
        cf_visit_macro_expression_expression,    cf_visit_macro_expression_macro_state,
        cf_visit_macro_expression_finish,
    };
    crystal_format_macro_expression(node->output, cf_inside_macro_p(self), &self->state.indent_, &ops, &context);
    return false;
}
bool cf_visit_macro_if(CrFormatter *self, CrNode *node) {
    cf_reset_macro_state(self);

    if (cf_inside_macro_p(self)) {
        cf_check(self, CRYSTAL_TOK_MACRO_CONTROL_START);
    } else {
        cf_check(self, CRYSTAL_TOK_OP_LCURLY_PERCENT);
    }

    cf_write_macro_slashes(self);
    cf_write(self, SV_LIT("{% "));

    cf_next_token_skip_space_or_newline(self);

    if (cr_is_keyword((*self->tok_), CRYSTAL_KW_BEGIN)) {
        // This is rewritten to `if true`
        cf_write(self, SV_LIT("begin"));
        cf_next_token(self);
    } else if (cr_is_keyword((*self->tok_), CRYSTAL_KW_UNLESS)) {
        // This is rewritten to `if !...`
        {
            CrNode *swap = node->then_;
            node->then_ = node->else_;
            node->else_ = swap;
        };
        cf_write(self, SV_LIT("unless "));
        cf_next_token_skip_space_or_newline(self);

        {
            int saved_inside_macro_ = self->state.inside_macro_;
            self->state.inside_macro_ = 0;
            cf_indent_node_at(self, self->state.column_, node->cond);
            self->state.inside_macro_ = saved_inside_macro_;
        };
    } else {
        cf_write_keyword_after(self, CRYSTAL_KW_IF, " ", true);
        {
            int saved_inside_macro_ = self->state.inside_macro_;
            self->state.inside_macro_ = 0;
            cf_indent_node_at(self, self->state.column_, node->cond);
            self->state.inside_macro_ = saved_inside_macro_;
        };
    }

    return cf_format_macro_if_epilogue(self, node, self->macro_state_, true);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *conditional;
    CrMacro saved;
} CrFormatMacroIfEpilogueContext;
static void cf_format_macro_if_epilogue_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatMacroIfEpilogueContext *)data)->formatter, false, false, false);
}
static void cf_format_macro_if_epilogue_check(void *data, CrystalTokenKind token) {
    cf_check(((CrFormatMacroIfEpilogueContext *)data)->formatter, token);
}
static void cf_format_macro_if_epilogue_write(void *data, const char *text) {
    cf_write(((CrFormatMacroIfEpilogueContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_format_macro_if_epilogue_advance(void *data) {
    cf_next_token_skip_space_or_newline(((CrFormatMacroIfEpilogueContext *)data)->formatter);
}
static void cf_format_macro_if_epilogue_slashes(void *data) {
    cf_write_macro_slashes(((CrFormatMacroIfEpilogueContext *)data)->formatter);
}
static void cf_format_macro_if_epilogue_body(void *data, bool otherwise) {
    CrFormatMacroIfEpilogueContext *ctx = ((CrFormatMacroIfEpilogueContext *)data);
    CrFormatter *formatter = ctx->formatter;
    formatter->macro_state_ = ctx->saved;
    ++formatter->macro_state_.state.control_nest;
    cf_check_macro_whitespace(formatter);
    const int body_line = formatter->state.line_;
    cf_next_macro_token(formatter);
    cf_format_macro_contents(formatter, otherwise ? ctx->conditional->else_ : ctx->conditional->then_, body_line);
}
static bool cf_format_macro_if_epilogue_is_elsif(const void *data) {
    return cr_is_keyword((*((const CrFormatMacroIfEpilogueContext *)data)->formatter->tok_), CRYSTAL_KW_ELSIF);
}
static void cf_format_macro_if_epilogue_elsif(void *data) {
    CrFormatMacroIfEpilogueContext *ctx = ((CrFormatMacroIfEpilogueContext *)data);
    CrFormatter *formatter = ctx->formatter;
    CrNode *branch = ctx->conditional->else_;
    if (!(branch->kind == CRYSTAL_NODE_MacroIf))
        cf_error(formatter, SV_LIT("Cast failed: expected MacroIf"));
    cf_next_token_skip_space_or_newline(formatter);
    cf_write_macro_slashes(formatter);
    cf_write(formatter, SV_LIT("{% elsif "));
    {
        int saved_inside_macro_ = formatter->state.inside_macro_;
        formatter->state.inside_macro_ = 0;
        cf_indent_node_at(formatter, formatter->state.column_, branch->cond);
        formatter->state.inside_macro_ = saved_inside_macro_;
    };
    cf_format_macro_if_epilogue(formatter, branch, ctx->saved, false);
}
static void cf_format_macro_if_epilogue_else_keyword(void *data) {
    cf_check_keyword(((CrFormatMacroIfEpilogueContext *)data)->formatter, CRYSTAL_KW_ELSE);
}
static void cf_format_macro_if_epilogue_restore(void *data) {
    CrFormatMacroIfEpilogueContext *ctx = ((CrFormatMacroIfEpilogueContext *)data);
    ctx->formatter->macro_state_ = ctx->saved;
}
static void cf_format_macro_if_epilogue_end_keyword(void *data) {
    cf_check_end(((CrFormatMacroIfEpilogueContext *)data)->formatter);
}
static void cf_format_macro_if_epilogue_finish(void *data) {
    CrFormatter *formatter = ((CrFormatMacroIfEpilogueContext *)data)->formatter;
    if (cf_inside_macro_p(formatter)) {
        cf_check_macro_whitespace(formatter);
        cf_next_macro_token(formatter);
    } else {
        cf_next_token(formatter);
    }
}
bool cf_format_macro_if_epilogue(CrFormatter *self, CrNode *node, CrMacro macro_state, bool check_end) {
    CrFormatMacroIfEpilogueContext context =
        (CrFormatMacroIfEpilogueContext){.formatter = self, .conditional = node, .saved = macro_state};
    const CrystalMacroIfOps ops = {
        cf_format_macro_if_epilogue_skip,         cf_format_macro_if_epilogue_check,
        cf_format_macro_if_epilogue_write,        cf_format_macro_if_epilogue_advance,
        cf_format_macro_if_epilogue_slashes,      cf_format_macro_if_epilogue_body,
        cf_format_macro_if_epilogue_is_elsif,     cf_format_macro_if_epilogue_elsif,
        cf_format_macro_if_epilogue_else_keyword, cf_format_macro_if_epilogue_restore,
        cf_format_macro_if_epilogue_end_keyword,  cf_format_macro_if_epilogue_finish,
    };
    crystal_format_macro_if(!(node->else_->kind == CRYSTAL_NODE_Nop), check_end, &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *loop;
    CrMacro saved;
} CrVisitMacroForContext;
static void cf_visit_macro_for_check(void *data, CrystalTokenKind token) {
    cf_check(((CrVisitMacroForContext *)data)->formatter, token);
}
static void cf_visit_macro_for_write(void *data, const char *text) {
    cf_write(((CrVisitMacroForContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_macro_for_slashes(void *data) {
    cf_write_macro_slashes(((CrVisitMacroForContext *)data)->formatter);
}
static void cf_visit_macro_for_advance(void *data) {
    cf_next_token_skip_space_or_newline(((CrVisitMacroForContext *)data)->formatter);
}
static void cf_visit_macro_for_header(void *data) {
    CrVisitMacroForContext *ctx = ((CrVisitMacroForContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_write_keyword_after(formatter, CRYSTAL_KW_FOR, " ", true);
    {
        int saved_inside_macro_ = formatter->state.inside_macro_;
        formatter->state.inside_macro_ = 0;
        CrNodes variables = ctx->loop->exps;
        for (size_t i = 0; i < variables.len; ++i) {
            cf_no_indent(formatter, variables.items[i]);
            if (i + 1 == variables.len)
                break;
            cf_skip_space_or_newline(formatter, false, false, false);
            if (formatter->tok_->type == CRYSTAL_TOK_OP_COMMA) {
                cf_write(formatter, SV_LIT(", "));
                cf_next_token_skip_space_or_newline(formatter);
            }
        }
        formatter->state.inside_macro_ = saved_inside_macro_;
    };
    cf_write_keyword_both(formatter, " ", CRYSTAL_KW_IN, " ");
    {
        int saved_inside_macro_ = formatter->state.inside_macro_;
        formatter->state.inside_macro_ = 0;
        cf_indent_node_at(formatter, formatter->state.column_, ctx->loop->exp);
        formatter->state.inside_macro_ = saved_inside_macro_;
    };
}
static void cf_visit_macro_for_skip(void *data) {
    cf_skip_space_or_newline(((CrVisitMacroForContext *)data)->formatter, false, false, false);
}
static void cf_visit_macro_for_body(void *data) {
    CrVisitMacroForContext *ctx = ((CrVisitMacroForContext *)data);
    CrFormatter *formatter = ctx->formatter;
    ++formatter->macro_state_.state.control_nest;
    cf_check_macro_whitespace(formatter);
    const int body_line = formatter->state.line_;
    cf_next_macro_token(formatter);
    cf_format_macro_contents(formatter, ctx->loop->body, body_line);
    formatter->macro_state_ = ctx->saved;
}
static void cf_visit_macro_for_check_end(void *data) { cf_check_end(((CrVisitMacroForContext *)data)->formatter); }
static void cf_visit_macro_for_finish(void *data) {
    CrFormatter *formatter = ((CrVisitMacroForContext *)data)->formatter;
    if (cf_inside_macro_p(formatter)) {
        cf_check_macro_whitespace(formatter);
        cf_next_macro_token(formatter);
    } else {
        cf_next_token(formatter);
    }
}
bool cf_visit_macro_for(CrFormatter *self, CrNode *node) {
    cf_reset_macro_state(self);
    CrVisitMacroForContext context =
        (CrVisitMacroForContext){.formatter = self, .loop = node, .saved = self->macro_state_};
    const CrystalMacroForOps ops = {
        cf_visit_macro_for_check,   cf_visit_macro_for_write,     cf_visit_macro_for_slashes,
        cf_visit_macro_for_advance, cf_visit_macro_for_header,    cf_visit_macro_for_skip,
        cf_visit_macro_for_body,    cf_visit_macro_for_check_end, cf_visit_macro_for_finish,
    };
    crystal_format_macro_for(cf_inside_macro_p(self), &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes expressions;
} CrVisitMacroVarContext;
static bool cf_visit_macro_var_skip(void *data) {
    return cf_skip_space_or_newline(((CrVisitMacroVarContext *)data)->formatter, false, false, false);
}
static CrystalListState cf_visit_macro_var_state(const void *data) {
    CrFormatter formatter = (*((const CrVisitMacroVarContext *)data)->formatter);
    return (CrystalListState){formatter.tok_->type, 0, 0, false, false};
}
static void cf_visit_macro_var_element(void *data, size_t i) {
    CrVisitMacroVarContext *ctx = ((CrVisitMacroVarContext *)data);
    cf_indent_node_at(ctx->formatter, ctx->formatter->state.column_, ctx->expressions.items[i]);
}
static void cf_visit_macro_var_write(void *data, const char *text) {
    cf_write(((CrVisitMacroVarContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_macro_var_advance(void *data) {
    cf_next_token_skip_space_or_newline(((CrVisitMacroVarContext *)data)->formatter);
}
bool cf_visit_macro_var(CrFormatter *self, CrNode *node) {
    cf_check(self, CRYSTAL_TOK_MACRO_VAR);
    cf_write(self, SV_LIT("%"));
    cf_write(self, node->name);

    if (node->has_exps) {
        cf_next_token(self);
        cf_write_token(self, CRYSTAL_TOK_OP_LCURLY);
        cf_skip_space_or_newline(self, false, false, false);
        CrVisitMacroVarContext context = (CrVisitMacroVarContext){.formatter = self, .expressions = node->exps};
        const CrystalTupleTypeOps ops = {
            cf_visit_macro_var_skip,  NULL,
            cf_visit_macro_var_state, cf_visit_macro_var_element,
            cf_visit_macro_var_write, cf_visit_macro_var_advance,
        };
        crystal_format_tuple_items(node->exps.len, &ops, &context);
        cf_check(self, CRYSTAL_TOK_OP_RCURLY);
        cf_write(self, SV_LIT("}"));
    }

    cf_next_macro_token(self);
    return false;
}
void cf_write_macro_slashes(CrFormatter *self) {
    for (int i = 0; i < self->state.subformat_nesting; i++)
        cf_write(self, SV_LIT("\\"));
}
void cf_format_macro_contents(CrFormatter *self, CrNode *node, int macro_node_line) {
    // If macro contents don't have interpolations nor newlines, and we
    // are at the top-level (not already inside a macro) then the content
    // must be a valid Crystal expression and we can format it.
    CrOptString value = (CrOptString){0};
    if (!cf_inside_macro_p(self) && (value = cf_macro_literal_contents(self, node)).ptr &&
        sv_find_char(value, '\n', 0) != SV_NPOS) {
        // Format the value and append 2 more spaces of indentation
        StrView formatted = cf_subformat(self, value, macro_node_line + 1);

        cf_write_line(self);
        cf_write(self, formatted);
        // No need to append a newline because the formatter value
        // will already have it.
        cf_write_indent_here(self);

        int line_count = 0;
        for (size_t start = 0; start < formatted.len;) {
            const size_t nl = sv_find_char(formatted, '\n', start);
            line_count++;
            if (nl == SV_NPOS)
                break;
            start = nl + 1;
        }
        cf_increment_lines(self, macro_node_line + line_count + 1 - self->state.line_);

        const int line = self->state.line_;

        // We have to potentially skip multiple macro literal tokens
        while (!self->lexer_.error.message.len && self->tok_->type == CRYSTAL_TOK_MACRO_LITERAL)
            cf_next_macro_token(self);

        // Skipping the macro literal tokens might have altered `@line`:
        // restore it to what it was before the macro tokens (we are
        // already accounting for the lines in a different way).
        if (self->state.line_ != line)
            cf_increment_lines(self, line - self->state.line_);
    } else {
        {
            int saved_inside_macro_ = self->state.inside_macro_;
            self->state.inside_macro_ = self->state.inside_macro_ + 1;
            cf_no_indent(self, node);
            self->state.inside_macro_ = saved_inside_macro_;
        };
    }
}
CrOptString cf_macro_literal_contents(CrFormatter *self, CrNode *node) {
    if (!cf_only_macro_literal_p(self, node))
        return (StrView){0};
    StrView io = SV_LIT("");
    cf_extract_macro_literal_contents(self, node, &io);
    return io;
}
bool cf_only_macro_literal_p(CrFormatter *self, CrNode *node) {
    switch (node->kind) {
    case CRYSTAL_NODE_MacroLiteral:
        return true;
    case CRYSTAL_NODE_Expressions:
        for (size_t i = 0; i < node->exps.len; i++)
            if (!cf_only_macro_literal_p(self, node->exps.items[i]))
                return false;
        return true;
    default:
        return false;
    }
}
void cf_extract_macro_literal_contents(CrFormatter *self, CrNode *node, StrView *io) {
    if (node->kind == CRYSTAL_NODE_MacroLiteral) {
        (*io) = cr_concat(self->lexer_.arena, (*io), node->value);
    } else {
        for (size_t item1 = 0; item1 < node->exps.len; ++item1) {
            CrNode *exp = node->exps.items[item1];
            cf_extract_macro_literal_contents(self, exp, io);
        }
    }
}
StrView cf_subformat(CrFormatter *self, StrView source, int preserve_offset) {

    CrParseMode mode = (CrParseMode){0};
    if (self->state.inside_struct_or_union > 0) {
        mode = CR_MODE_LibStructOrUnion;
    } else if (self->state.inside_enum < 0) {
        mode = CR_MODE_Enum;
    } else if (self->state.inside_lib > 0) {
        mode = CR_MODE_Lib;
    } else {
        mode = CR_MODE_Normal;
    }

    CrAst ast = {0};
    CrParser parser;
    cr_parser_init(&parser, &ast, source);
    if (self->state.scopes_.len)
        parser.var_scopes.len = 0;
    for (size_t i = 0; i < self->state.scopes_.len; i++) {
        StrMap *scope = &self->state.scopes_.items[i];
        CrStrings names = {0};
        for (size_t j = 0; j < strmap_len(scope); j++)
            arena_push(&ast.arena, &names, strmap_key_at(scope, j));
        arena_push(&ast.arena, &parser.var_scopes, names);
    }
    CrNode *nodes = cr_parse_mode(&parser, mode);
    if (!nodes || parser.lex.error.message.len) {
        cf_error(self, cr_keep(self->lexer_.arena, parser.lex.error.message));
        arena_free(&ast.arena);
        return source;
    }
    CrFormatter formatter;
    cf_init(&formatter, source);

    formatter.state.inside_lib = self->state.inside_lib;
    formatter.state.inside_enum = self->state.inside_enum;
    formatter.state.inside_struct_or_union = self->state.inside_struct_or_union;
    formatter.state.indent_ = self->state.indent_ + 2;
    cf_skip_space_or_newline(&formatter, false, false, false);
    cf_write_indent_here(&formatter);
    formatter.state.subformat_nesting = self->state.subformat_nesting + 1;
    cf_accept(&formatter, nodes);
    StrView result = cf_finish(&formatter);
    crystal_format_merge_preserved(&self->state, &formatter.state, preserve_offset);
    result = cr_keep(self->lexer_.arena, result);
    if (formatter.error.len)
        cf_error(self, cr_keep(self->lexer_.arena, formatter.error));
    cf_free(&formatter);
    arena_free(&ast.arena);
    return result;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *argument;
} CrVisitArgContext;
static CrystalTokenKind cf_visit_arg_token(const void *data) {
    return ((const CrVisitArgContext *)data)->formatter->tok_->type;
}
static void cf_visit_arg_skip(void *data) {
    cf_skip_space_or_newline(((CrVisitArgContext *)data)->formatter, false, false, false);
}
static void cf_visit_arg_declare(void *data) {
    CrVisitArgContext *ctx = ((CrVisitArgContext *)data);
    cf_declare_var(ctx->formatter, ctx->argument->name);
}
static void cf_visit_arg_external_name(void *data, CrystalTokenKind token) {
    CrVisitArgContext *ctx = ((CrVisitArgContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if ((!ctx->argument->external_name.len))
        cf_write(formatter, SV_LIT("_"));
    else if (token == CRYSTAL_TOK_DELIMITER_START)
        cf_accept(formatter, cf_string_literal(formatter, ctx->argument->external_name));
    else
        cf_write(formatter, cr_value(formatter->lexer_.arena, (*formatter->tok_)));
    cf_write(formatter, SV_LIT(" "));
    cf_next_token_skip_space_or_newline(formatter);
}
static void cf_visit_arg_name(void *data) {
    CrFormatter *formatter = ((CrVisitArgContext *)data)->formatter;
    cf_write(formatter, cr_value(formatter->lexer_.arena, (*formatter->tok_)));
    cf_next_token(formatter);
}
static void cf_visit_arg_type(void *data, bool bare) {
    CrVisitArgContext *ctx = ((CrVisitArgContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (!bare) {
        cf_skip_space_or_newline(formatter, false, false, false);
        cf_write_token_both(formatter, " ", CRYSTAL_TOK_OP_COLON, " ");
        cf_skip_space_or_newline(formatter, false, false, false);
    }
    cf_accept(formatter, ctx->argument->restriction);
}
static void cf_visit_arg_value(void *data) {
    CrVisitArgContext *ctx = ((CrVisitArgContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_skip_space_or_newline(formatter, false, false, false);
    const bool align = cf_check_assign_length(formatter, ctx->argument);
    cf_write_token_both(formatter, " ", CRYSTAL_TOK_OP_EQ, " ");
    const int before_column = formatter->state.column_;
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_accept(formatter, ctx->argument->default_value);
    if (align)
        cf_check_assign_align(formatter, before_column, ctx->argument->default_value);
}
static void cf_visit_arg_semicolon(void *data) {
    CrFormatter *formatter = ((CrVisitArgContext *)data)->formatter;
    cf_next_token(formatter);
    cr_skip(&formatter->lexer_, CRYSTAL_LEX_SKIP_SPACE);
}
static void cf_visit_arg_comment(void *data) {
    cf_write_comment(((CrVisitArgContext *)data)->formatter, true, true, false);
}
static void cf_visit_arg_write(void *data, const char *text) {
    cf_write(((CrVisitArgContext *)data)->formatter, sv_from_cstr(text));
}
bool cf_visit_arg(CrFormatter *self, CrNode *node) {
    CrVisitArgContext context = (CrVisitArgContext){.formatter = self, .argument = node};
    const CrystalParameterOps ops = {
        cf_visit_arg_token, cf_visit_arg_skip,  cf_visit_arg_declare,   cf_visit_arg_external_name, cf_visit_arg_name,
        cf_visit_arg_type,  cf_visit_arg_value, cf_visit_arg_semicolon, cf_visit_arg_comment,       cf_visit_arg_write,
    };
    crystal_format_parameter(self->state.inside_lib > 0, !(!node->name.len), !sv_eq(node->external_name, node->name),
                             node->restriction != NULL, node->default_value != NULL, &self->state.last_arg_is_skip_,
                             &self->state.exp_needs_indent_, &ops, &context);
    return false;
}
void cf_reset_macro_state(CrFormatter *self) {
    if (!cf_inside_macro_p(self))
        self->macro_state_ = cr_macro();
}
bool cf_visit_splat(CrFormatter *self, CrNode *node, CrystalTokenKind token) {
    cf_write_token(self, token);
    cf_skip_space_or_newline(self, false, false, false);
    cf_accept(self, node->exp);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *notation;
} CrVisitProcNotationContext;
static void cf_visit_proc_notation_output(void *data, size_t index) {
    CrVisitProcNotationContext *ctx = ((CrVisitProcNotationContext *)data);
    cf_accept(ctx->formatter, ctx->notation->exps.items[index]);
}
static void cf_visit_proc_notation_callback(void *data) {
    CrVisitProcNotationContext *ctx = ((CrVisitProcNotationContext *)data);
    cf_accept(ctx->formatter, ctx->notation->right);
}
bool cf_visit_proc_notation(CrFormatter *self, CrNode *node) {
    CrVisitProcNotationContext context = (CrVisitProcNotationContext){.formatter = self, .notation = node};
    const CrystalProcTypeOps ops = {
        &type_token_ops_,
        cf_visit_proc_notation_output,
        cf_visit_proc_notation_callback,
    };
    crystal_format_proc_type(node->has_exps, node->exps.len, node->right != NULL, &self->state.paren_count_, &ops,
                             &context, self);
    return false;
}
