#include "crystal_format_internal.h"
static bool cf_visit_call_newline(const void *data) {
    CrFormatter formatter = (*((const CrFormatter *)data));
    return formatter.tok_->type == CRYSTAL_TOK_NEWLINE || formatter.state.wrote_newline_;
}
static void cf_visit_call_consume(void *data, int indent) {
    CrFormatter *formatter = ((CrFormatter *)data);
    {
        int saved_indent_ = formatter->state.indent_;
        formatter->state.indent_ = indent;
        cf_consume_newlines(formatter, false);
        crystal_format_leave_indent(&formatter->state, saved_indent_, true);
    };
}
static void cf_visit_call_indent(void *data, int indent) { cf_write_indent(((CrFormatter *)data), indent); }
static void cf_visit_call_operator_context(void *data) { cf_slash_is_not_regex(((CrFormatter *)data)); }
static void cf_visit_call_next_dot(void *data) {
    CrFormatter *formatter = ((CrFormatter *)data);
    formatter->lexer_.wants_def_or_macro_name = true;
    cf_next_token(formatter);
    formatter->lexer_.wants_def_or_macro_name = false;
}
static void cf_visit_call_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_visit_call_dot(void *data) { cf_write(((CrFormatter *)data), SV_LIT(".")); }
typedef struct {
    CrFormatter *formatter;
    CrNode *block;
    CrNode *value;
} CrVisitCallIndexContext;
static CrystalTokenKind cf_visit_call_token(const void *data) {
    CrFormatter formatter = (*((const CrVisitCallIndexContext *)data)->formatter);
    return formatter.tok_->type;
}
static void cf_visit_call_write(void *data, const char *text) {
    cf_write(((CrVisitCallIndexContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_call_close(void *data) {
    cf_write_token(((CrVisitCallIndexContext *)data)->formatter, CRYSTAL_TOK_OP_RSQUARE);
}
static bool cf_visit_call_skip_2(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitCallIndexContext *)data)->formatter;
    return newline ? cf_skip_space_or_newline(formatter, false, false, false) : cf_skip_space(formatter, false, true);
}
static bool cf_visit_call_advance(void *data, bool spaces, bool newline) {
    CrFormatter *formatter = ((CrVisitCallIndexContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else if (spaces)
        return cf_next_token_skip_space_b(formatter);
    else
        cf_next_token(formatter);
    return false;
}
static void cf_visit_call_line(void *data) { cf_write_line(((CrVisitCallIndexContext *)data)->formatter); }
static void cf_visit_call_indent_2(void *data) { cf_write_indent_here(((CrVisitCallIndexContext *)data)->formatter); }
static void cf_visit_call_block(void *data, bool has_args) {
    CrVisitCallIndexContext *ctx = ((CrVisitCallIndexContext *)data);
    cf_format_block(ctx->formatter, ctx->block, has_args);
}
static void cf_visit_call_assignment(void *data) {
    CrVisitCallIndexContext *ctx = ((CrVisitCallIndexContext *)data);
    cf_next_token_skip_space(ctx->formatter);
    cf_accept_assign_value_after_equals(ctx->formatter, ctx->value, false);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *call;
} CrVisitCallInfixContext;
static void cf_visit_call_space(void *data) { cf_write(((CrVisitCallInfixContext *)data)->formatter, SV_LIT(" ")); }
static bool cf_visit_call_operator_token(void *data) {
    CrVisitCallInfixContext *ctx = ((CrVisitCallInfixContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_write(formatter, ctx->call->name);
    // Signed numeric tokens also represent operators in expressions such as a-1.
    if (formatter->tok_->type == CRYSTAL_TOK_NUMBER)
        cr_decode(&formatter->lexer_, formatter->tok_->start + 1);
    cf_slash_is_regex(formatter);
    cf_next_token(formatter);
    return formatter->tok_->passed_backslash_newline;
}
static bool cf_visit_call_line_break(void *data) {
    CrFormatter *formatter = ((CrVisitCallInfixContext *)data)->formatter;
    return cf_skip_space(formatter, false, true) || formatter->tok_->type == CRYSTAL_TOK_NEWLINE;
}
static void cf_visit_call_right(void *data, bool wrapped, int column) {
    CrVisitCallInfixContext *ctx = ((CrVisitCallInfixContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (wrapped) {
        {
            int saved_indent_ = formatter->state.indent_;
            formatter->state.indent_ = column;
            cf_skip_space_write_line(formatter);
            cf_skip_space_or_newline(formatter, false, false, false);
            crystal_format_leave_indent(&formatter->state, saved_indent_, true);
        };
        cf_write_indent_at(formatter, column, Last(ctx->call->args));
    } else {
        {
            int saved_inside_call_or_assign_ = formatter->state.inside_call_or_assign_;
            formatter->state.inside_call_or_assign_ = formatter->state.inside_call_or_assign_ + 1;
            cf_accept(formatter, Last(ctx->call->args));
            formatter->state.inside_call_or_assign_ = saved_inside_call_or_assign_;
        };
    }
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
    int indent;
} CrVisitCallContext;
static CrystalTokenKind cf_visit_call_token_2(const void *data) {
    return ((const CrVisitCallContext *)data)->formatter->tok_->type;
}
static void cf_visit_call_open(void *data) {
    CrFormatter *formatter = ((CrVisitCallContext *)data)->formatter;
    cf_slash_is_regex(formatter);
    cf_next_token(formatter);
}
static void cf_visit_call_discard_empty(void *data) {
    CrFormatter *formatter = ((CrVisitCallContext *)data)->formatter;
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_check(formatter, CRYSTAL_TOK_OP_RPAREN);
    cf_next_token(formatter);
}
static void cf_visit_call_write_2(void *data, const char *text) {
    cf_write(((CrVisitCallContext *)data)->formatter, sv_from_cstr(text));
}
static bool cf_visit_call_skip_space(void *data) {
    return cf_skip_space(((CrVisitCallContext *)data)->formatter, false, true);
}
static CrystalFormatArgsResult cf_visit_call_arguments(void *data, bool parenthesized) {
    CrVisitCallContext *ctx = ((CrVisitCallContext *)data);
    CrArgs result_newline = cf_format_call_args(ctx->formatter, ctx->node, parenthesized, ctx->indent);
    bool newline = result_newline.a;
    bool comment = result_newline.b;
    int unused = result_newline.c;
    (void)unused;
    return (CrystalFormatArgsResult){newline, comment};
}
static void cf_visit_call_trailing_space(void *data, bool newline) {
    CrVisitCallContext *ctx = ((CrVisitCallContext *)data);
    CrFormatter *formatter = ctx->formatter;
    {
        int saved_indent_ = formatter->state.indent_;
        formatter->state.indent_ = ctx->indent + 2;
        cf_skip_space_or_newline(formatter, true, newline, false);
        crystal_format_leave_indent(&formatter->state, saved_indent_, true);
    };
}
static bool cf_visit_call_wrote_newline(const void *data) {
    return ((const CrVisitCallContext *)data)->formatter->state.wrote_newline_;
}
static void cf_visit_call_advance_2(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitCallContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token(formatter);
}
static void cf_visit_call_skip_3(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitCallContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static bool cf_visit_call_comma_comment(void *data, int indent) {
    return cf_skip_space_at(((CrVisitCallContext *)data)->formatter, indent, true);
}
static void cf_visit_call_line_2(void *data) { cf_write_line(((CrVisitCallContext *)data)->formatter); }
static void cf_visit_call_indent_3(void *data, int column) {
    CrFormatter *formatter = ((CrVisitCallContext *)data)->formatter;
    if (column < 0)
        cf_write_indent_here(formatter);
    else
        cf_write_indent(formatter, column);
}
static void cf_visit_call_block_2(void *data, int column, bool needs_space) {
    CrVisitCallContext *ctx = ((CrVisitCallContext *)data);
    {
        int saved_indent_ = ctx->formatter->state.indent_;
        ctx->formatter->state.indent_ = column;
        cf_format_block(ctx->formatter, ctx->node, needs_space);
        crystal_format_leave_indent(&ctx->formatter->state, saved_indent_, true);
    };
}
bool cf_visit_call(CrFormatter *self, CrNode *node) {
    // This is the case of `...`
    if (sv_eq(node->name, SV_LIT("`"))) {
        cf_accept(self, node->args.items[0]);
        return false;
    }

    const bool special_call = crystal_format_special_call(node->name.ptr, node->name.len);

    CrNode *obj = node->obj;

    if (obj && crystal_format_implicit_receiver(special_call, (obj->kind == CRYSTAL_NODE_Nop),
                                                (obj->kind == CRYSTAL_NODE_Var) && sv_eq(obj->name, SV_LIT("self")),
                                                cr_is_keyword((*self->tok_), CRYSTAL_KW_SELF)))
        obj = NULL;

    const int column = self->state.column_;
    // The indent for arguments and block belonging to this node.
    int base_indent = self->state.indent_;

    // Special case: $1, $2, ...
    if (self->tok_->type == CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX && obj && (obj->kind == CRYSTAL_NODE_Global) &&
        crystal_format_index_call(node->name.ptr, node->name.len, CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX) !=
            CRYSTAL_INDEX_NONE) {
        cf_write(self, SV_LIT("$"));
        cf_write(self, cr_value(self->lexer_.arena, (*self->tok_)));
        cf_next_token(self);
        return false;
    }

    if (node->global)
        cf_write_token(self, CRYSTAL_TOK_OP_COLON_COLON);

    if (obj) {
        // This handles unary operators written in prefix notation.
        // The relevant distinction is that the call has a receiver and the
        // current token is not that object but a unary operator.
        if (crystal_token_is_unary(self->tok_->type) &&
            sv_eq(node->name, sv_from_cstr(crystal_token_name(self->tok_->type))) && !cr_has_args(node)) {
            cf_write_tok(self, self->tok_->type);
            cf_next_token_skip_space_or_newline(self);
            cf_accept(self, obj);
            return false;
        }

        cf_accept(self, obj);

        const bool passed_backslash_newline = self->tok_->passed_backslash_newline;
        const bool needs_space = crystal_format_operator_space(self->tok_->type, node->name.ptr, node->name.len);
        const CrystalReceiverOps receiver_ops = {
            cf_visit_call_newline,  cf_visit_call_consume, cf_visit_call_indent, cf_visit_call_operator_context,
            cf_visit_call_next_dot, cf_visit_call_skip,    cf_visit_call_dot,
        };
        base_indent = crystal_format_receiver(false, base_indent, &self->state.indent_, &receiver_ops, self);

        if (self->tok_->type != CRYSTAL_TOK_OP_PERIOD) {
            // It's an operator
            if (self->tok_->type == CRYSTAL_TOK_OP_LSQUARE) {
                cf_write(self, SV_LIT("["));
                cf_next_token_skip_space(self);

                CrNodes *args = &node->args;

                CrNode *last_arg = NULL;
                if (sv_eq(node->name, SV_LIT("[]="))) {
                    last_arg = Last((*args));
                    --args->len;
                }

                CrArgs result_has_newlines =
                    cf_format_args(self, (*args), true, node->has_named_args ? &node->named_args : NULL, NULL,
                                   self->state.indent_ + 2, false);
                bool has_newlines = result_has_newlines.a;
                bool comment = result_has_newlines.b;
                int unused = result_has_newlines.c;
                (void)comment;
                (void)unused;
                CrVisitCallIndexContext index_context =
                    (CrVisitCallIndexContext){.formatter = self, .block = node->block, .value = last_arg};
                const CrystalIndexCloseOps index_ops = {
                    cf_visit_call_token,    cf_visit_call_write,   cf_visit_call_close,
                    cf_visit_call_skip_2,   cf_visit_call_advance, cf_visit_call_line,
                    cf_visit_call_indent_2, cf_visit_call_block,   cf_visit_call_assignment,
                };
                crystal_format_index_close(has_newlines, node->block != NULL, !(!args->len) || node->has_named_args,
                                           sv_eq(node->name, SV_LIT("[]?")), last_arg != NULL, &index_ops,
                                           &index_context);

                return false;
            } else if (self->tok_->type == CRYSTAL_TOK_OP_LSQUARE_RSQUARE) {
                cf_write(self, SV_LIT("[]"));
                cf_next_token(self);

                if (sv_eq(node->name, SV_LIT("[]="))) {
                    cf_skip_space_or_newline(self, false, false, false);
                    cf_write_token_both(self, " ", CRYSTAL_TOK_OP_EQ, " ");
                    cf_skip_space_or_newline(self, false, false, false);
                    {
                        int saved_inside_call_or_assign_ = self->state.inside_call_or_assign_;
                        self->state.inside_call_or_assign_ = self->state.inside_call_or_assign_ + 1;
                        cf_accept(self, Last(node->args));
                        self->state.inside_call_or_assign_ = saved_inside_call_or_assign_;
                    };
                }

                return false;
            }

            CrVisitCallInfixContext infix_context = (CrVisitCallInfixContext){.formatter = self, .call = node};
            const CrystalInfixCallOps infix_ops = {
                cf_visit_call_space,
                cf_visit_call_operator_token,
                cf_visit_call_line_break,
                cf_visit_call_right,
            };
            crystal_format_infix_call(needs_space, passed_backslash_newline, column, &self->state.indent_,
                                      &self->state.inside_call_or_assign_, &infix_ops, &infix_context);

            return false;
        }

        base_indent = crystal_format_receiver(true, base_indent, &self->state.indent_, &receiver_ops, self);
    }

    const CrystalIndexCall index = crystal_format_index_call(node->name.ptr, node->name.len, self->tok_->type);
    if (self->tok_->type == CRYSTAL_TOK_OP_LSQUARE &&
        (index == CRYSTAL_INDEX_READ || index == CRYSTAL_INDEX_OPTIONAL)) {
        cf_write(self, SV_LIT("["));
        cf_next_token_skip_space_or_newline(self);
        cf_format_call_args(self, node, false, base_indent);
        cf_skip_space_or_newline(self, false, false, false);
        cf_write_token(self, CRYSTAL_TOK_OP_RSQUARE);
        if (index == CRYSTAL_INDEX_OPTIONAL)
            cf_write_token(self, CRYSTAL_TOK_OP_QUESTION);
        return false;
    }
    if (index == CRYSTAL_INDEX_ASSIGN)
        return cf_format_setter(self, node, base_indent, self->tok_->type);

    const bool assignment = crystal_name_is_setter(node->name.ptr, node->name.len);

    if (assignment) {
        cf_write(self, sv_sub(node->name, 0, node->name.len - 1));
    } else {
        cf_write(self, node->name);
    }
    cf_next_token(self);

    const bool passed_backslash_newline = self->tok_->passed_backslash_newline;

    if (assignment)
        return cf_format_setter(self, node, base_indent, CRYSTAL_TOK_OP_EQ);

    const bool has_args = cr_has_args(node);

    // For special calls we want to format `.as (Int32)` into `.as(Int32)`
    // so we remove the space between "as" and "(".
    if (special_call)
        cf_skip_space(self, false, true);

    CrNode *argument = node->args.len == 1 ? node->args.items[0] : NULL;
    const bool parenthesized_expression = argument && (argument->kind == CRYSTAL_NODE_Expressions) &&
                                          argument->keyword == CR_EXP_PAREN && argument->exps.len == 1;
    const bool empty_expression = parenthesized_expression && (argument->exps.items[0]->kind == CRYSTAL_NODE_Nop);
    if (crystal_format_unwrap_call_arg(node->args.len, self->tok_->type, node->has_named_args,
                                       node->block_arg || node->block, parenthesized_expression, empty_expression)) {
        cf_skip_space(self, false, true);
        node->args.items[0] = argument->exps.items[0];
    }

    CrVisitCallContext context = (CrVisitCallContext){.formatter = self, .node = node, .indent = base_indent};
    const CrystalCallArgsLayoutOps ops = {
        cf_visit_call_token_2,    cf_visit_call_open,      cf_visit_call_discard_empty,  cf_visit_call_write_2,
        cf_visit_call_skip_space, cf_visit_call_arguments, cf_visit_call_trailing_space,
    };
    const bool remove_empty = (obj || special_call) && !has_args && !node->block_arg && !node->block;
    CrystalCallArgsLayout layout = crystal_format_call_args_layout(remove_empty, has_args || node->block_arg,
                                                                   passed_backslash_newline, &ops, &context);
    if (layout.ended)
        return false;
    CrNode *block = node->block;
    if (block) {
        context.node = block;
        const CrystalCallBlockOps block_ops = {
            ops.token,
            cf_visit_call_wrote_newline,
            cf_visit_call_advance_2,
            cf_visit_call_skip_3,
            cf_visit_call_comma_comment,
            ops.write,
            cf_visit_call_line_2,
            cf_visit_call_indent_3,
            cf_visit_call_block_2,
        };
        if (crystal_format_call_block(&layout, has_args, base_indent, &block_ops, &context))
            return false;
    }
    cf_finish_args(self, layout.parenthesized, layout.newlines, layout.ends_with_newline, layout.comment, base_indent);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *call;
    int indent;
    CrNode *value;
} CrFormatSetterContext;
static CrystalTokenKind cf_format_setter_token(const void *data) {
    return ((const CrFormatSetterContext *)data)->formatter->tok_->type;
}
static void cf_format_setter_token_write(void *data, CrystalTokenKind token) {
    cf_write_token(((CrFormatSetterContext *)data)->formatter, token);
}
static void cf_format_setter_write(void *data, const char *text) {
    cf_write(((CrFormatSetterContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_format_setter_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatSetterContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_format_setter_advance(void *data, bool skip_space, bool newline) {
    CrFormatter *formatter = ((CrFormatSetterContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else if (skip_space)
        cf_next_token_skip_space(formatter);
    else
        cf_next_token(formatter);
}
static void cf_format_setter_regex(void *data) { cf_slash_is_regex(((CrFormatSetterContext *)data)->formatter); }
static void cf_format_setter_arguments(void *data, bool indexed) {
    CrFormatSetterContext *ctx = ((CrFormatSetterContext *)data);
    if (indexed) {
        ctx->value = Last(ctx->call->args);
        --ctx->call->args.len;
    }
    cf_format_call_args(ctx->formatter, ctx->call, true, ctx->indent);
}
static void cf_format_setter_value(void *data) {
    CrFormatSetterContext *ctx = ((CrFormatSetterContext *)data);
    cf_accept_assign_value_after_equals(ctx->formatter, ctx->value ? ctx->value : Last(ctx->call->args), false);
}
bool cf_format_setter(CrFormatter *self, CrNode *node, int indent, CrystalTokenKind index) {
    CrFormatSetterContext context =
        (CrFormatSetterContext){.formatter = self, .call = node, .indent = indent, .value = NULL};
    const CrystalSetterOps ops = {
        cf_format_setter_token,   cf_format_setter_token_write, cf_format_setter_write,     cf_format_setter_skip,
        cf_format_setter_advance, cf_format_setter_regex,       cf_format_setter_arguments, cf_format_setter_value,
    };
    crystal_format_setter(index, &ops, &context);
    return false;
}
CrArgs cf_format_call_args(CrFormatter *self, CrNode *node, bool has_parentheses, int base_indent) {
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = base_indent;
        CrArgs value_ =
            cf_format_args(self, node->args, has_parentheses, node->has_named_args ? &node->named_args : NULL,
                           node->block_arg, self->state.indent_ + 2, false);
        crystal_format_leave_indent(&self->state, saved_indent_, true);
        return value_;
    }
}
typedef struct {
    CrFormatter *formatter;
    CrNodes args;
    const CrNodes *named;
    CrNode *block;
} CrFormatArgsContext;
static CrystalCallArgsResult cf_format_args_positional(void *data, int indent, bool consume) {
    CrFormatArgsContext *state = ((CrFormatArgsContext *)data);
    CrArgs result_newlines = cf_format_args_simple(state->formatter, state->args, indent, consume);
    bool newlines = result_newlines.a;
    bool comment = result_newlines.b;
    int final_indent = result_newlines.c;
    return (CrystalCallArgsResult){newlines, comment, final_indent};
}
static CrystalCallArgsResult cf_format_args_named(void *data, int indent) {
    CrFormatArgsContext *state = ((CrFormatArgsContext *)data);
    CrArgs result_newlines = cf_format_named_args(state->formatter, state->args, (*state->named), indent);
    bool newlines = result_newlines.a;
    bool comment = result_newlines.b;
    int final_indent = result_newlines.c;
    return (CrystalCallArgsResult){newlines, comment, final_indent};
}
static bool cf_format_args_block(void *data, int indent) {
    CrFormatArgsContext *state = ((CrFormatArgsContext *)data);
    return cf_format_block_arg(state->formatter, state->block, indent);
}
CrArgs cf_format_args(CrFormatter *self, CrNodes args, bool has_parentheses, const CrNodes *named_args,
                      CrNode *block_arg, int needed_indent, bool do_consume_newlines) {
    (void)has_parentheses;
    CrFormatArgsContext context =
        (CrFormatArgsContext){.formatter = self, .args = args, .named = named_args, .block = block_arg};
    static const CrystalCallArgsOps ops = {
        cf_format_args_positional,
        cf_format_args_named,
        cf_format_args_block,
    };
    ++self->state.inside_call_or_assign_;
    const CrystalCallArgsResult result = crystal_format_call_arguments(
        !(!args.len), named_args != NULL, block_arg != NULL, needed_indent, do_consume_newlines, &ops, &context);
    --self->state.inside_call_or_assign_;
    return (CrArgs){result.newlines, result.comment, result.indent};
}
typedef struct {
    CrFormatter *formatter;
    CrNodes args;
} CrFormatArgsSimpleContext;
static CrystalFormatArgsState cf_format_args_simple_state(const void *data) {
    CrFormatter formatter = (*((const CrFormatArgsSimpleContext *)data)->formatter);
    return (CrystalFormatArgsState){formatter.tok_->type, formatter.tok_->passed_backslash_newline,
                                    formatter.state.last_is_heredoc_};
}
static void cf_format_args_simple_action(void *data, CrystalFormatArgsAction action, int indent) {
    CrFormatter *formatter = ((CrFormatArgsSimpleContext *)data)->formatter;
    switch (action) {
    case CRYSTAL_ARGS_CONSUME_NEWLINES: {
        int saved_indent_ = formatter->state.indent_;
        formatter->state.indent_ = indent;
        cf_consume_newlines(formatter, false);
        crystal_format_leave_indent(&formatter->state, saved_indent_, true);
    }; break;
    case CRYSTAL_ARGS_ADVANCE_LINE: {
        int saved_indent_ = formatter->state.indent_;
        formatter->state.indent_ = indent;
        cf_next_token_skip_space_or_newline(formatter);
        crystal_format_leave_indent(&formatter->state, saved_indent_, true);
    }; break;
    case CRYSTAL_ARGS_SKIP_NEWLINES:
        cf_skip_space_or_newline(formatter, false, false, false);
        break;
    case CRYSTAL_ARGS_WRITE_LINE:
        cf_write_line(formatter);
        break;
    case CRYSTAL_ARGS_WRITE_INDENT:
        cf_write_indent_here(formatter);
        break;
    case CRYSTAL_ARGS_SKIP_SPACE:
        cf_skip_space(formatter, false, true);
        break;
    case CRYSTAL_ARGS_WRITE_COMMA:
        cf_slash_is_regex(formatter);
        cf_write_token(formatter, CRYSTAL_TOK_OP_COMMA);
        break;
    case CRYSTAL_ARGS_WRITE_SPACE:
        cf_write(formatter, SV_LIT(" "));
        break;
    }
}
static void cf_format_args_simple_argument(void *data, size_t index, bool new_line, int indent) {
    CrFormatArgsSimpleContext *state = ((CrFormatArgsSimpleContext *)data);
    if (new_line)
        cf_write_indent_at(state->formatter, indent, state->args.items[index]);
    else
        cf_indent_node_at(state->formatter, state->formatter->state.indent_, state->args.items[index]);
}
static bool cf_format_args_simple_comment(void *data, int indent) {
    CrFormatter *formatter = ((CrFormatArgsSimpleContext *)data)->formatter;
    const bool comment = cf_skip_space_at(formatter, indent, false);
    if (comment)
        cf_write_indent(formatter, indent);
    return comment;
}
CrArgs cf_format_args_simple(CrFormatter *self, CrNodes args, int needed_indent, bool do_consume_newlines) {
    CrFormatArgsSimpleContext context = (CrFormatArgsSimpleContext){.formatter = self, .args = args};
    static const CrystalFormatArgsOps ops = {
        cf_format_args_simple_state,
        cf_format_args_simple_action,
        cf_format_args_simple_argument,
        cf_format_args_simple_comment,
    };
    const CrystalFormatArgsResult result =
        crystal_format_positional_args(args.len, needed_indent, do_consume_newlines, &ops, &context);
    return (CrArgs){result.newlines, result.comment, needed_indent};
}
CrArgs cf_format_named_args(CrFormatter *self, CrNodes args, CrNodes named_args, int needed_indent) {
    cf_format_argument_separator(self, true, !(!args.len), needed_indent);
    return cf_format_args(self, named_args, false, NULL, NULL, needed_indent, true);
}
static CrystalFormatArgsState cf_format_argument_separator_state(const void *data) {
    CrFormatter formatter = (*((const CrFormatter *)data));
    return (CrystalFormatArgsState){formatter.tok_->type, formatter.tok_->passed_backslash_newline,
                                    formatter.state.last_is_heredoc_};
}
static void cf_format_argument_separator_action(void *data, CrystalExtraArgAction action, int column) {
    CrFormatter *formatter = ((CrFormatter *)data);
    switch (action) {
    case CRYSTAL_ARG_TOKEN_COMMA:
        cf_write_token(formatter, CRYSTAL_TOK_OP_COMMA);
        break;
    case CRYSTAL_ARG_RAW_COMMA:
        cf_write(formatter, SV_LIT(","));
        break;
    case CRYSTAL_ARG_TOKEN_AMP:
        cf_write_token(formatter, CRYSTAL_TOK_OP_AMP);
        break;
    case CRYSTAL_ARG_LINE:
        cf_write_line(formatter);
        break;
    case CRYSTAL_ARG_INDENT:
        cf_write_indent(formatter, column);
        break;
    case CRYSTAL_ARG_SPACE:
        cf_write(formatter, SV_LIT(" "));
        break;
    case CRYSTAL_ARG_SKIP_NEWLINES:
        cf_skip_space_or_newline(formatter, false, false, false);
        break;
    case CRYSTAL_ARG_ADVANCE_SPACE:
        cf_next_token_skip_space(formatter);
        break;
    }
}
static bool cf_format_argument_separator_skip(void *data, int column) {
    return cf_skip_space_at(((CrFormatter *)data), column, false);
}
bool cf_format_argument_separator(CrFormatter *self, bool named, bool positional, int indent) {
    static const CrystalExtraArgOps ops = {
        cf_format_argument_separator_state,
        cf_format_argument_separator_action,
        cf_format_argument_separator_skip,
    };
    if (!named)
        return crystal_format_block_separator(indent, &ops, self);
    crystal_format_named_separator(positional, indent, &ops, self);
    return false;
}
bool cf_format_block_arg(CrFormatter *self, CrNode *block_arg, int needed_indent) {
    const bool has_newlines = cf_format_argument_separator(self, false, false, needed_indent);
    cf_accept(self, block_arg);
    return has_newlines;
}
static CrystalTokenKind cf_finish_args_token(const void *data) { return ((const CrFormatter *)data)->tok_->type; }
static bool cf_finish_args_wrote_newline(const void *data) { return ((const CrFormatter *)data)->state.wrote_newline_; }
static void cf_finish_args_action(void *data, CrystalCloseArgsAction action, int indent) {
    CrFormatter *formatter = ((CrFormatter *)data);
    switch (action) {
    case CRYSTAL_CLOSE_ADVANCE:
        cf_next_token(formatter);
        break;
    case CRYSTAL_CLOSE_COMMA:
        cf_write(formatter, SV_LIT(","));
        break;
    case CRYSTAL_CLOSE_LINE:
        cf_write_line(formatter);
        break;
    case CRYSTAL_CLOSE_INDENT:
        cf_write_indent(formatter, indent);
        break;
    case CRYSTAL_CLOSE_CHECK:
        cf_check(formatter, CRYSTAL_TOK_OP_RPAREN);
        break;
    case CRYSTAL_CLOSE_PAREN:
        cf_write(formatter, SV_LIT(")"));
        break;
    }
}
static bool cf_finish_args_skip(void *data, int indent, bool comma) {
    CrFormatter *formatter = ((CrFormatter *)data);
    return comma ? cf_skip_space_at(formatter, indent, true)
                 : cf_skip_space_or_newline_at(formatter, indent, false, false, false);
}
void cf_finish_args(CrFormatter *self, bool has_parentheses, bool has_newlines, bool ends_with_newline,
                    bool found_comment, int column) {
    if (!has_parentheses)
        return;
    static const CrystalCloseArgsOps ops = {
        cf_finish_args_token,
        cf_finish_args_wrote_newline,
        cf_finish_args_action,
        cf_finish_args_skip,
    };
    crystal_format_close_arguments(column, has_newlines, ends_with_newline, found_comment, &ops, self);
}
void cf_format_parenthesized_args(CrFormatter *self, CrNodes args, const CrNodes *named_args) {
    cf_write(self, SV_LIT("("));
    cf_next_token_skip_space(self);
    CrArgs result_has_newlines = cf_format_args(self, args, true, named_args, NULL, self->state.indent_ + 2, false);
    bool has_newlines = result_has_newlines.a;
    bool found_comment = result_has_newlines.b;
    int unused = result_has_newlines.c;
    (void)unused;
    cf_skip_space(self, false, true);
    bool ends_with_newline = false;
    if (self->tok_->type == CRYSTAL_TOK_NEWLINE) {
        ends_with_newline = true;
        cf_next_token(self);
    }
    cf_skip_space_or_newline(self, false, false, false);
    cf_finish_args(self, true, has_newlines, ends_with_newline, found_comment, self->state.indent_);
}
bool cf_visit_named_argument(CrFormatter *self, CrNode *node) {
    cf_format_named_argument_name(self, node->name);
    cf_skip_space_or_newline(self, false, false, false);
    cf_write_token_after(self, CRYSTAL_TOK_OP_COLON, " ");

    cf_slash_is_regex(self);

    cf_skip_space_or_newline(self, false, false, false);
    cf_accept(self, node->value_node);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
    CrNode *body;
} CrFormatBlockContext;
static CrystalTokenKind cf_format_block_token(const void *data) {
    return ((const CrFormatBlockContext *)data)->formatter->tok_->type;
}
static bool cf_format_block_is_do(const void *data) {
    return cr_is_keyword((*((const CrFormatBlockContext *)data)->formatter->tok_), CRYSTAL_KW_DO);
}
static void cf_format_block_advance(void *data) { cf_next_token(((CrFormatBlockContext *)data)->formatter); }
static void cf_format_block_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatBlockContext *)data)->formatter, false, false, false);
}
static void cf_format_block_write(void *data, const char *text) {
    cf_write(((CrFormatBlockContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_format_block_do_block(void *data, bool after_comment) {
    CrFormatBlockContext *ctx = ((CrFormatBlockContext *)data);
    CrFormatter *formatter = ctx->formatter;
    if (after_comment) {
        formatter->state.indent_ += 2;
        cf_write_indent_here(formatter);
    } else {
        cf_write(formatter, SV_LIT(" "));
    }
    cf_write(formatter, SV_LIT("do"));
    cf_next_token(formatter);
    cf_skip_space_at(formatter, formatter->state.indent_ + 2, false);
    CrNode *body = cf_format_block_args(formatter, ctx->node->exps, ctx->node);
    const int old_indent = formatter->state.implicit_exception_handler_indent_;
    formatter->state.implicit_exception_handler_indent_ = formatter->state.indent_;
    cf_format_nested_with_end_here(formatter, body);
    formatter->state.implicit_exception_handler_indent_ = old_indent;
    formatter->state.indent_ -= 2;
}
static bool cf_format_block_brace_open(void *data) {
    CrFormatBlockContext *ctx = ((CrFormatBlockContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_write(formatter, SV_LIT(" {"));
    cf_next_token_skip_space(formatter);
    ctx->body = cf_format_block_args(formatter, ctx->node->exps, ctx->node);
    if (formatter->tok_->type == CRYSTAL_TOK_OP_SEMICOLON)
        cf_next_token_skip_space_or_newline(formatter);
    return (ctx->body->kind == CRYSTAL_NODE_Nop);
}
static void cf_format_block_brace_body(void *data, bool nested) {
    CrFormatBlockContext *ctx = ((CrFormatBlockContext *)data);
    if (nested)
        cf_format_nested_here(ctx->formatter, ctx->body);
    else
        cf_accept(ctx->formatter, ctx->body);
}
static void cf_format_block_brace_close(void *data) {
    cf_write_token(((CrFormatBlockContext *)data)->formatter, CRYSTAL_TOK_OP_RCURLY);
}
static void cf_format_block_short_block(void *data) {
    CrFormatBlockContext *ctx = ((CrFormatBlockContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_write_token(formatter, CRYSTAL_TOK_OP_AMP);
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_write(formatter, SV_LIT("."));
    formatter->lexer_.wants_def_or_macro_name = true;
    cf_next_token_skip_space_or_newline(formatter);
    formatter->lexer_.wants_def_or_macro_name = false;

    CrNode *body = ctx->node->body;
    switch (body->kind) {
    case CRYSTAL_NODE_Call:
        cf_clear_object(formatter, body);
        cf_indent_node_at(formatter, formatter->state.indent_, body);
        break;
    case CRYSTAL_NODE_IsA:
        if (body->obj->kind == CRYSTAL_NODE_Var) {
            CrNode *call = body->nil_check
                               ? cf_new_call(formatter, NULL, SV_LIT("nil?"), (CrNodes){0})
                               : cf_new_call(formatter, NULL, SV_LIT("is_a?"),
                                             cf_nodes(formatter->lexer_.arena, (CrNode *[]){body->right}, 1));
            cf_accept(formatter, call);
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    case CRYSTAL_NODE_RespondsTo:
        if (body->obj->kind == CRYSTAL_NODE_Var) {
            CrNode *sym = cf_make(formatter, CRYSTAL_NODE_SymbolLiteral);
            sym->value = body->name;
            cf_accept(formatter, cf_new_call(formatter, NULL, SV_LIT("responds_to?"),
                                             cf_nodes(formatter->lexer_.arena, (CrNode *[]){sym}, 1)));
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    case CRYSTAL_NODE_Cast:
        if (body->obj->kind == CRYSTAL_NODE_Var) {
            cf_accept(formatter, cf_new_call(formatter, NULL, SV_LIT("as"),
                                             cf_nodes(formatter->lexer_.arena, (CrNode *[]){body->right}, 1)));
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    case CRYSTAL_NODE_NilableCast:
        if (body->obj->kind == CRYSTAL_NODE_Var) {
            cf_accept(formatter, cf_new_call(formatter, NULL, SV_LIT("as?"),
                                             cf_nodes(formatter->lexer_.arena, (CrNode *[]){body->right}, 1)));
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    case CRYSTAL_NODE_ReadInstanceVar:
        if (body->obj->kind == CRYSTAL_NODE_Var) {
            cf_accept(formatter, cf_new_call(formatter, NULL, body->name, (CrNodes){0}));
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    case CRYSTAL_NODE_Not:
        if (body->exp->kind == CRYSTAL_NODE_Var) {
            cf_accept(formatter, cf_new_call(formatter, NULL, SV_LIT("!"), (CrNodes){0}));
        } else {
            cf_clear_object(formatter, body);
            cf_accept(formatter, body);
        }
        break;
    default:
        cf_error(formatter, cr_concat(formatter->lexer_.arena, SV_LIT("BUG: unexpected node for &. argument, not "),
                                      sv_from_cstr(crystal_node_kind_name(body->kind))));
    }
}
static void cf_format_block_indent(void *data) { cf_write_indent_here(((CrFormatBlockContext *)data)->formatter); }
void cf_format_block(CrFormatter *self, CrNode *node, bool needs_space) {
    const int old_inside_call_or_assign = self->state.inside_call_or_assign_;
    self->state.inside_call_or_assign_ = 0;
    CrFormatBlockContext context = (CrFormatBlockContext){.formatter = self, .node = node};
    const CrystalBlockLayoutOps ops = {
        cf_format_block_token,       cf_format_block_is_do,      cf_format_block_advance,
        cf_format_block_skip,        cf_format_block_write,      cf_format_block_do_block,
        cf_format_block_brace_open,  cf_format_block_brace_body, cf_format_block_brace_close,
        cf_format_block_short_block, cf_format_block_indent,
    };
    crystal_format_block_layout(needs_space, &self->state.indent_, &ops, &context);

    self->state.inside_call_or_assign_ = old_inside_call_or_assign;
}
void cf_clear_object(CrFormatter *self, CrNode *node) {
    if (!node)
        return;
    switch (node->kind) {
    case CRYSTAL_NODE_Call:
        if (node->obj && (node->obj->kind == CRYSTAL_NODE_Var)) {
            node->obj = NULL;
        } else {
            cf_clear_object(self, node->obj);
        }
        break;
    case CRYSTAL_NODE_IsA:
    case CRYSTAL_NODE_RespondsTo:
    case CRYSTAL_NODE_Cast:
    case CRYSTAL_NODE_NilableCast:
        if (node->obj && (node->obj->kind == CRYSTAL_NODE_Var)) {
            node->obj = cf_nop(self);
        } else {
            cf_clear_object(self, node->obj);
        }
        break;
    case CRYSTAL_NODE_Not:
        if (node->exp && (node->exp->kind == CRYSTAL_NODE_Var)) {
            node->exp = cf_nop(self);
        } else {
            cf_clear_object(self, node->exp);
        }
        break;
    default:
        break;
    }
}
static CrystalTokenKind cf_format_block_args_token(const void *data) { return ((const CrFormatter *)data)->tok_->type; }
static void cf_format_block_args_write_token(void *data, CrystalTokenKind token, bool leading_space) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (leading_space)
        cf_write_token_before(formatter, " ", token);
    else
        cf_write_token(formatter, token);
}
static void cf_format_block_args_write(void *data, const char *text) {
    cf_write(((CrFormatter *)data), sv_from_cstr(text));
}
static void cf_format_block_args_identifier(void *data) {
    CrFormatter *formatter = ((CrFormatter *)data);
    cf_write(formatter, cr_value(formatter->lexer_.arena, (*formatter->tok_)));
}
static void cf_format_block_args_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token(formatter);
}
static void cf_format_block_args_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
CrNode *cf_format_block_args(CrFormatter *self, CrNodes args, CrNode *node) {
    const CrystalBlockArgsOps ops = {
        cf_format_block_args_token,      cf_format_block_args_write_token, cf_format_block_args_write,
        cf_format_block_args_identifier, cf_format_block_args_advance,     cf_format_block_args_skip,
    };
    if (!crystal_format_block_args(args.len, &ops, self))
        cf_error(self, cr_concat(self->lexer_.arena, SV_LIT("BUG: unexpected token "),
                                 sv_from_cstr(crystal_token_name(self->tok_->type))));
    return node->body;
}
CrNode *cf_remove_to_skip(CrFormatter *self, CrNode *node, int to_skip) {
    if (to_skip <= 0)
        return node->body;
    CrNode *body = node->body;
    if ((body->kind == CRYSTAL_NODE_ExceptionHandler) && body->implicit) {
        CrNode *sub_body = cf_remove_to_skip(self, body, to_skip);
        body->body = sub_body;
        return body;
    }

    if (body->kind == CRYSTAL_NODE_Expressions) {
        if ((size_t)to_skip > body->exps.len) {
            cf_error(self, SV_LIT("Index out of bounds"));
            return cf_nop(self);
        }
        if (to_skip) {
            body->exps.items += to_skip;
            body->exps.len -= (size_t)to_skip;
            body->exps.cap = body->exps.len;
        }

        switch (body->exps.len) {
        case 0:
            return cf_nop(self);
        case 1:
            return body->exps.items[0];
        default:
            return body;
        }
    }
    return cf_nop(self);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *binary;
} CrFormatBinaryContext;
static CrystalTokenKind cf_format_binary_token(const void *data) {
    return ((const CrFormatBinaryContext *)data)->formatter->tok_->type;
}
static CrystalBinaryIndent cf_format_binary_indent(const void *data) {
    CrFormatter formatter = (*((const CrFormatBinaryContext *)data)->formatter);
    return (CrystalBinaryIndent){formatter.state.indent_, formatter.state.inside_call_or_assign_ != 0,
                                 formatter.state.inside_cond_ != 0};
}
static void cf_format_binary_left(void *data) {
    CrFormatBinaryContext *state = ((CrFormatBinaryContext *)data);
    cf_accept(state->formatter, state->binary->left);
}
static void cf_format_binary_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatBinaryContext *)data)->formatter, false, false, false);
}
static void cf_format_binary_assignment(void *data, CrystalTokenKind alternative_token) {
    CrFormatBinaryContext *state = ((CrFormatBinaryContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_write(formatter, SV_LIT(" "));
    cf_write_tok(formatter, alternative_token);
    cf_write(formatter, SV_LIT(" "));
    cf_next_token_skip_space(formatter);
    CrNode *right = state->binary->right;
    if (right->kind == CRYSTAL_NODE_Assign) {
        cf_accept_assign_value(formatter, right->value_node, false);
    } else if (right->kind == CRYSTAL_NODE_Call) {
        cf_accept_assign_value(formatter, Last(right->args), false);
    } else {
        cf_error(formatter, SV_LIT("BUG: expected Assign or Call after op assign"));
    }
}
static bool cf_format_binary_operator_token(void *data, CrystalTokenKind operator_token) {
    CrFormatter *formatter = ((CrFormatBinaryContext *)data)->formatter;
    cf_write_token_before(formatter, " ", operator_token);
    return cf_skip_space(formatter, false, true);
}
static void cf_format_binary_right(void *data, bool multiline, int indent) {
    CrFormatBinaryContext *state = ((CrFormatBinaryContext *)data);
    CrFormatter *formatter = state->formatter;
    if (multiline) {
        {
            int saved_indent_ = formatter->state.indent_;
            formatter->state.indent_ = indent;
            cf_skip_space_write_line(formatter);
            cf_skip_space_or_newline(formatter, false, false, false);
            crystal_format_leave_indent(&formatter->state, saved_indent_, true);
        };
        cf_write_indent_at(formatter, indent, state->binary->right);
    } else {
        cf_write(formatter, SV_LIT(" "));
        cf_accept(formatter, state->binary->right);
    }
}
bool cf_format_binary(CrFormatter *self, CrNode *node, CrystalTokenKind token, CrystalTokenKind alternative) {
    CrFormatBinaryContext context = (CrFormatBinaryContext){.formatter = self, .binary = node};
    static const CrystalBinaryLayoutOps ops = {
        cf_format_binary_token,      cf_format_binary_indent,         cf_format_binary_left,  cf_format_binary_skip,
        cf_format_binary_assignment, cf_format_binary_operator_token, cf_format_binary_right,
    };
    crystal_format_binary_layout(token, alternative, self->state.column_, &ops, &context);
    return false;
}
bool cf_visit_not(CrFormatter *self, CrNode *node) {
    if (self->tok_->type == CRYSTAL_TOK_OP_BANG) {
        cf_write_token(self, CRYSTAL_TOK_OP_BANG);
        cf_skip_space_or_newline(self, false, false, false);
        cf_accept(self, node->exp);
    } else {
        // Can be `exp.!`
        cf_accept(self, node->exp);
        cf_skip_space_or_newline(self, false, false, false);
        cf_write_token(self, CRYSTAL_TOK_OP_PERIOD);
        cf_skip_space_or_newline(self, false, false, false);
        cf_write_token(self, CRYSTAL_TOK_OP_BANG);
    }
    return false;
}
bool cf_visit_assign(CrFormatter *self, CrNode *node) {
    CrNode *target = node->target;
    if (target->kind == CRYSTAL_NODE_Var)
        cf_declare_var(self, target->name);

    cf_accept(self, target);
    cf_skip_space_or_newline(self, false, false, false);

    const bool check_align = cf_check_assign_length(self, node->target);
    cf_slash_is_regex(self);
    cf_write_token_before(self, " ", CRYSTAL_TOK_OP_EQ);
    cf_skip_space(self, false, false);
    cf_accept_assign_value_after_equals(self, node->value_node, check_align);

    return false;
}
bool cf_visit_op_assign(CrFormatter *self, CrNode *node) {
    cf_accept(self, node->target);
    cf_skip_space_or_newline(self, false, false, false);

    cf_slash_is_regex(self);
    cf_write(self, SV_LIT(" "));
    cf_write(self, node->value);
    cf_write(self, SV_LIT("="));
    cf_next_token_skip_space(self);
    cf_accept_assign_value_after_equals(self, node->value_node, false);

    return false;
}
void cf_accept_assign_value_after_equals(CrFormatter *self, CrNode *value, bool check_align) {
    cf_format_assignment_value(self, value, true, check_align);
}
void cf_accept_assign_value(CrFormatter *self, CrNode *value, bool check_align) {
    cf_format_assignment_value(self, value, false, check_align);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *value;
} CrFormatAssignmentValueContext;
static CrystalAssignLayoutState cf_format_assignment_value_state(const void *data) {
    CrFormatter formatter = (*((const CrFormatAssignmentValueContext *)data)->formatter);
    CrToken token = (*formatter.tok_);
    CrystalKeyword keyword = CRYSTAL_KW_None;
    if (cr_is_keyword(token, CRYSTAL_KW_IF))
        keyword = CRYSTAL_KW_IF;
    else if (cr_is_keyword(token, CRYSTAL_KW_CASE))
        keyword = CRYSTAL_KW_CASE;
    return (CrystalAssignLayoutState){token.type, keyword, formatter.state.column_};
}
static void cf_format_assignment_value_space(void *data) {
    cf_write(((CrFormatAssignmentValueContext *)data)->formatter, SV_LIT(" "));
}
static void cf_format_assignment_value_multiline(void *data) {
    CrFormatAssignmentValueContext *state = ((CrFormatAssignmentValueContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_next_token_skip_space_or_newline(formatter);
    cf_write_line(formatter);
    cf_write_indent_at(formatter, formatter->state.indent_ + 2, state->value);
}
static void cf_format_assignment_value_inline_value(void *data, bool align_to_column) {
    CrFormatAssignmentValueContext *state = ((CrFormatAssignmentValueContext *)data);
    CrFormatter *formatter = state->formatter;
    if (align_to_column)
        cf_indent_node_at(formatter, formatter->state.column_, state->value);
    else {
        int saved_inside_call_or_assign_ = formatter->state.inside_call_or_assign_;
        formatter->state.inside_call_or_assign_ = formatter->state.inside_call_or_assign_ + 1;
        cf_accept(formatter, state->value);
        formatter->state.inside_call_or_assign_ = saved_inside_call_or_assign_;
    };
}
static void cf_format_assignment_value_align(void *data, int column) {
    CrFormatAssignmentValueContext *state = ((CrFormatAssignmentValueContext *)data);
    cf_check_assign_align(state->formatter, column, state->value);
}
void cf_format_assignment_value(CrFormatter *self, CrNode *value, bool after_equals, bool check_align) {
    CrFormatAssignmentValueContext context = (CrFormatAssignmentValueContext){.formatter = self, .value = value};
    static const CrystalAssignLayoutOps ops = {
        cf_format_assignment_value_state,        cf_format_assignment_value_space, cf_format_assignment_value_multiline,
        cf_format_assignment_value_inline_value, cf_format_assignment_value_align,
    };
    crystal_format_assignment_value(value->kind, after_equals, check_align, &ops, &context);
}
bool cf_check_assign_length(CrFormatter *self, CrNode *exp) {
    int gap = 0;
    if (!self->state.has_assign_length_ ||
        !crystal_format_assignment_gap(&self->state, cf_assign_length(self, exp), &gap))
        return false;
    for (int i = 0; i < gap; ++i)
        cf_write(self, SV_LIT(" "));
    return true;
}
void cf_check_assign_align(CrFormatter *self, int before_column, CrNode *exp) {
    if (exp->kind == CRYSTAL_NODE_NumberLiteral)
        cf_add_align(&self->state.assign_infos_,
                     (CrystalFormatAlignInfo){0, self->state.line_, before_column, self->state.column_,
                                              self->state.column_, true});
}
bool cf_visit_visibility_modifier(CrFormatter *self, CrNode *node) {
    switch (node->modifier) {
    case CR_PRIVATE:
        cf_write_keyword_after(self, CRYSTAL_KW_PRIVATE, " ", true);
        break;
    case CR_PROTECTED:
        cf_write_keyword_after(self, CRYSTAL_KW_PROTECTED, " ", true);
        break;
    case CR_PUBLIC:
        // no keyword needed
        break;
    }
    cf_accept(self, node->exp);
    return false;
}
bool cf_visit_module_def(CrFormatter *self, CrNode *node) {
    return cf_format_declaration(self, node, CRYSTAL_KW_MODULE, NULL, NULL);
}
static void cf_visit_annotation_def_skip(void *data, bool semicolon) {
    CrFormatter *formatter = ((CrFormatter *)data);
    if (semicolon)
        cf_skip_semicolon_or_space_or_newline(formatter);
    else
        cf_skip_space_or_newline(formatter, false, false, false);
}
static void cf_visit_annotation_def_check_end(void *data) { cf_check_end(((CrFormatter *)data)); }
static void cf_visit_annotation_def_line_indent(void *data) {
    CrFormatter *formatter = ((CrFormatter *)data);
    cf_write_line(formatter);
    cf_write_indent_here(formatter);
}
static void cf_visit_annotation_def_write(void *data, const char *text) {
    cf_write(((CrFormatter *)data), sv_from_cstr(text));
}
bool cf_visit_annotation_def(CrFormatter *self, CrNode *node) {
    cf_write_keyword_after(self, CRYSTAL_KW_ANNOTATION, " ", true);

    cf_accept(self, node->name_node);

    cf_skip_space_at(self, self->state.indent_ + 2, false);

    const CrystalAnnotationEndOps ops = {
        cf_visit_annotation_def_skip,
        cf_visit_annotation_def_check_end,
        cf_visit_annotation_def_line_indent,
        cf_visit_annotation_def_write,
    };
    crystal_format_annotation_end(self->tok_->type, &ops, self);

    cf_next_token(self);
    return false;
}
bool cf_visit_class_def(CrFormatter *self, CrNode *node) {
    return cf_format_declaration(self, node, CRYSTAL_KW_CLASS, node->superclass, NULL);
}
typedef struct {
    CrFormatter *formatter;
    CrNode node;
} CrFormatTypeVarsContext;
static void cf_format_type_vars_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatTypeVarsContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_format_type_vars_token(void *data, CrystalTokenKind token) {
    cf_write_token(((CrFormatTypeVarsContext *)data)->formatter, token);
}
static void cf_format_type_vars_name(void *data, size_t index) {
    CrFormatTypeVarsContext *ctx = ((CrFormatTypeVarsContext *)data);
    cf_write(ctx->formatter, ctx->node.names.items[index]);
}
static CrystalTokenKind cf_format_type_vars_advance(void *data) {
    CrFormatter *formatter = ((CrFormatTypeVarsContext *)data)->formatter;
    cf_next_token_skip_space_or_newline(formatter);
    return formatter->tok_->type;
}
static void cf_format_type_vars_separator(void *data) {
    cf_write(((CrFormatTypeVarsContext *)data)->formatter, SV_LIT(", "));
}
void cf_format_type_vars(CrFormatter *self, CrNode *node) {
    if (!node->has_names)
        return;
    CrFormatTypeVarsContext context = (CrFormatTypeVarsContext){.formatter = self, .node = (*node)};
    const CrystalTypeVarsOps ops = {
        cf_format_type_vars_skip,    cf_format_type_vars_token,     cf_format_type_vars_name,
        cf_format_type_vars_advance, cf_format_type_vars_separator,
    };
    crystal_format_type_vars(node->names.len, node->splat_index, &ops, &context);
}
bool cf_visit_c_struct_or_union_def(CrFormatter *self, CrNode *node) {
    return cf_format_declaration(self, node, CRYSTAL_KW_STRUCT, NULL, &self->state.inside_struct_or_union);
}
bool cf_visit_lib_def(CrFormatter *self, CrNode *node) {
    return cf_format_declaration(self, node, CRYSTAL_KW_LIB, NULL, &self->state.inside_lib);
}
bool cf_visit_enum_def(CrFormatter *self, CrNode *node) {
    return cf_format_declaration(self, node, CRYSTAL_KW_ENUM, node->restriction, &self->state.inside_enum);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
    CrNode *base;
    bool is_enum;
} CrFormatDeclarationContext;
static void cf_format_declaration_keyword(void *data, CrystalKeyword spelling) {
    cf_write_keyword_after(((CrFormatDeclarationContext *)data)->formatter, spelling, " ", true);
}
static void cf_format_declaration_name(void *data, bool foreign) {
    CrFormatDeclarationContext *ctx = ((CrFormatDeclarationContext *)data);
    if (foreign) {
        cf_write(ctx->formatter, ctx->node->name);
        cf_next_token(ctx->formatter);
    } else {
        cf_accept(ctx->formatter, ctx->node->name_node);
    }
}
static void cf_format_declaration_type_vars(void *data) {
    CrFormatDeclarationContext *ctx = ((CrFormatDeclarationContext *)data);
    cf_format_type_vars(ctx->formatter, ctx->node);
}
static void cf_format_declaration_base(void *data, CrystalTokenKind separator) {
    CrFormatDeclarationContext *ctx = ((CrFormatDeclarationContext *)data);
    if (separator == CRYSTAL_TOK_OP_COLON)
        cf_skip_space(ctx->formatter, false, true);
    else
        cf_skip_space_or_newline(ctx->formatter, false, false, false);
    cf_write_token_both(ctx->formatter, " ", separator, " ");
    cf_skip_space_or_newline(ctx->formatter, false, false, false);
    cf_accept(ctx->formatter, ctx->base);
}
static void cf_format_declaration_body(void *data) {
    CrFormatDeclarationContext *ctx = ((CrFormatDeclarationContext *)data);
    CrFormatter *formatter = ctx->formatter;
    cf_format_nested_with_end_here(formatter,
                                   ctx->is_enum ? cf_expressions_from(formatter, ctx->node->exps) : ctx->node->body);
}
bool cf_format_declaration(CrFormatter *self, CrNode *node, CrystalKeyword keyword, CrNode *base, int *depth) {
    CrFormatDeclarationContext context = (CrFormatDeclarationContext){
        .formatter = self, .node = node, .base = base, .is_enum = keyword == CRYSTAL_KW_ENUM};
    const CrystalDeclarationOps ops = {
        cf_format_declaration_keyword, cf_format_declaration_name, cf_format_declaration_type_vars,
        cf_format_declaration_base,    cf_format_declaration_body,
    };
    const bool special = keyword == CRYSTAL_KW_STRUCT ? node->is_union : node->is_struct;
    crystal_format_declaration(keyword, node->is_abstract, special, base != NULL, depth, &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitTypeDeclarationContext;
static void cf_visit_type_declaration_check(void *data, CrystalTokenKind token) {
    cf_check(((CrVisitTypeDeclarationContext *)data)->formatter, token);
}
static void cf_visit_type_declaration_advance(void *data) {
    cf_next_token_skip_space_or_newline(((CrVisitTypeDeclarationContext *)data)->formatter);
}
static void cf_visit_type_declaration_write(void *data, const char *text) {
    cf_write(((CrVisitTypeDeclarationContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_visit_type_declaration_expression(void *data, bool value) {
    CrVisitTypeDeclarationContext *ctx = ((CrVisitTypeDeclarationContext *)data);
    cf_accept(ctx->formatter, value ? ctx->node->value_node : ctx->node->declared_type);
}
static void cf_visit_type_declaration_skip_space(void *data) {
    cf_skip_space(((CrVisitTypeDeclarationContext *)data)->formatter, false, true);
}
static void cf_visit_type_declaration_next(void *data) {
    cf_next_token(((CrVisitTypeDeclarationContext *)data)->formatter);
}
bool cf_visit_type_declaration(CrFormatter *self, CrNode *node) {
    cf_accept(self, node->var);
    cf_skip_space_or_newline(self, false, false, false);

    CrVisitTypeDeclarationContext context = (CrVisitTypeDeclarationContext){.formatter = self, .node = node};
    const CrystalTypeDeclarationOps ops = {
        cf_visit_type_declaration_check,      cf_visit_type_declaration_advance,    cf_visit_type_declaration_write,
        cf_visit_type_declaration_expression, cf_visit_type_declaration_skip_space, cf_visit_type_declaration_next,
    };
    crystal_format_type_declaration(self->tok_->type, node->value_node != NULL, &self->state.exp_needs_indent_, &ops,
                                    &context);
    return false;
}
bool cf_visit_uninitialized_var(CrFormatter *self, CrNode *node) {
    CrNode *var = node->var;

    if (var->kind == CRYSTAL_NODE_Var)
        cf_declare_var(self, var->name);

    return cf_format_type_binding(self, node, CRYSTAL_KW_UNINITIALIZED, node->declared_type);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *expression;
} CrFormatControlExpressionContext;
static CrystalTokenKind cf_format_control_expression_token(const void *data) {
    return ((const CrFormatControlExpressionContext *)data)->formatter->tok_->type;
}
static void cf_format_control_expression_open(void *data) {
    CrFormatter *formatter = ((CrFormatControlExpressionContext *)data)->formatter;
    cf_write(formatter, SV_LIT("("));
    cf_next_token_skip_space_or_newline(formatter);
}
static void cf_format_control_expression_space(void *data) {
    cf_write(((CrFormatControlExpressionContext *)data)->formatter, SV_LIT(" "));
}
static void cf_format_control_expression_skip(void *data) {
    cf_skip_space(((CrFormatControlExpressionContext *)data)->formatter, false, true);
}
static int cf_format_control_expression_opening_braces(void *data) {
    return cf_opening_curly_brace_count(((CrFormatControlExpressionContext *)data)->formatter);
}
static bool cf_format_control_expression_tuple(const void *data, const void **first) {
    CrNode expression = (*((const CrNode *)data));
    if (!(expression.kind == CRYSTAL_NODE_TupleLiteral))
        return false;
    (*first) = (!expression.exps.len) ? NULL : expression.exps.items[0];
    return true;
}
static void cf_format_control_expression_expression(void *data, bool argument_list, bool parenthesized) {
    CrFormatControlExpressionContext *state = ((CrFormatControlExpressionContext *)data);
    if (argument_list)
        cf_format_args_here(state->formatter, state->expression->exps, parenthesized);
    else
        cf_indent_node_at(state->formatter, state->formatter->state.indent_, state->expression);
}
static void cf_format_control_expression_close(void *data) {
    cf_write_token(((CrFormatControlExpressionContext *)data)->formatter, CRYSTAL_TOK_OP_RPAREN);
}
bool cf_format_control_expression(CrFormatter *self, CrNode *node, CrystalKeyword keyword) {
    cf_write_keyword(self, keyword);

    CrFormatControlExpressionContext context =
        (CrFormatControlExpressionContext){.formatter = self, .expression = node->exp};
    static const CrystalControlLayoutOps ops = {
        cf_format_control_expression_token,          cf_format_control_expression_open,
        cf_format_control_expression_space,          cf_format_control_expression_skip,
        cf_format_control_expression_opening_braces, cf_format_control_expression_tuple,
        cf_format_control_expression_expression,     cf_format_control_expression_close,
    };
    crystal_format_control_layout(node->exp, &ops, &context);
    return false;
}
int cf_opening_curly_brace_count(CrFormatter *self) {
    int count = 0;
    CrLexer look = self->lexer_;
    while (!look.error.message.len && look.token.type == CRYSTAL_TOK_OP_LCURLY) {
        count++;
        cr_next_skip(&look, CRYSTAL_LEX_SKIP_LINES);
    }

    return count;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitYieldContext;
static void cf_visit_yield_scope(void *data) {
    CrVisitYieldContext *state = ((CrVisitYieldContext *)data);
    cf_write_keyword_after(state->formatter, CRYSTAL_KW_WITH, " ", true);
    cf_accept(state->formatter, state->node->scope);
    cf_skip_space_or_newline(state->formatter, false, false, false);
}
static void cf_visit_yield_keyword(void *data) {
    cf_write_keyword(((CrVisitYieldContext *)data)->formatter, CRYSTAL_KW_YIELD);
}
static CrystalTokenKind cf_visit_yield_token(const void *data) {
    return ((const CrVisitYieldContext *)data)->formatter->tok_->type;
}
static void cf_visit_yield_parenthesized(void *data) {
    CrVisitYieldContext *state = ((CrVisitYieldContext *)data);
    cf_format_parenthesized_args(state->formatter, state->node->exps, NULL);
}
static void cf_visit_yield_space(void *data) { cf_write(((CrVisitYieldContext *)data)->formatter, SV_LIT(" ")); }
static void cf_visit_yield_arguments(void *data) {
    CrVisitYieldContext *state = ((CrVisitYieldContext *)data);
    cf_skip_space(state->formatter, false, true);
    cf_format_args_here(state->formatter, state->node->exps, false);
}
bool cf_visit_yield(CrFormatter *self, CrNode *node) {
    CrVisitYieldContext context = (CrVisitYieldContext){.formatter = self, .node = node};
    static const CrystalYieldLayoutOps ops = {
        cf_visit_yield_scope,         cf_visit_yield_keyword, cf_visit_yield_token,
        cf_visit_yield_parenthesized, cf_visit_yield_space,   cf_visit_yield_arguments,
    };
    crystal_format_yield_layout(node->scope != NULL, !(!node->exps.len), &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitCaseContext;
static void cf_visit_case_begin(void *data) {
    CrVisitCaseContext *state = ((CrVisitCaseContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_slash_is_regex(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_CASE);
    cf_skip_space(formatter, false, true);
    if (state->node->cond) {
        cf_write(formatter, SV_LIT(" "));
        cf_accept(formatter, state->node->cond);
    }
    cf_skip_space_write_line(formatter);
}
static bool cf_visit_case_arm(const void *data, size_t index) {
    const CrNode *arm = ((const CrVisitCaseContext *)data)->node->exps.items[index];
    return arm->exps.len == 1 && (arm->exps.items[0]->kind == CRYSTAL_NODE_NumberLiteral);
}
static void cf_visit_case_after_arm(void *data, size_t index, bool numeric) {
    CrVisitCaseContext *state = ((CrVisitCaseContext *)data);
    cf_format_when(state->formatter, state->node, state->node->exps.items[index], numeric);
}
static void cf_visit_case_before_else(void *data) {
    CrFormatter *formatter = ((CrVisitCaseContext *)data)->formatter;
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, false, false, false);
}
static void cf_visit_case_else_header(void *data) {
    cf_skip_space_or_newline(((CrVisitCaseContext *)data)->formatter, false, false, false);
}
static bool cf_visit_case_token(void *data) {
    CrFormatter *formatter = ((CrVisitCaseContext *)data)->formatter;
    cf_write_indent_here(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_ELSE);
    return cf_skip_space_at(formatter, formatter->state.indent_ + 2, false);
}
static CrystalTokenKind cf_visit_case_line(const void *data) {
    return ((const CrVisitCaseContext *)data)->formatter->tok_->type;
}
static void cf_visit_case_else_nested(void *data) { cf_write_line(((CrVisitCaseContext *)data)->formatter); }
static void cf_visit_case_else_inline(void *data) {
    CrVisitCaseContext *state = ((CrVisitCaseContext *)data);
    cf_format_nested_here(state->formatter, state->node->else_);
}
static void cf_visit_case_end(void *data) {
    CrVisitCaseContext *state = ((CrVisitCaseContext *)data);
    CrFormatter *formatter = state->formatter;
    while (formatter->tok_->type == CRYSTAL_TOK_OP_SEMICOLON)
        cf_next_token_skip_space(formatter);
    const int column = formatter->state.column_;
    cf_add_align(&formatter->state.when_infos_,
                 (CrystalFormatAlignInfo){Id(state->node), formatter->state.line_, column, column, column, false});
    cf_write(formatter, SV_LIT(" "));
    cf_accept(formatter, state->node->else_);
    const bool newline = formatter->state.wrote_newline_;
    if (!cf_skip_space_or_newline(formatter, false, false, false) && !newline)
        cf_write_line(formatter);
}
static void cf_visit_case_callback(void *data) {
    CrFormatter *formatter = ((CrVisitCaseContext *)data)->formatter;
    cf_check_end(formatter);
    cf_write_indent_here(formatter);
    cf_write(formatter, SV_LIT("end"));
    cf_next_token(formatter);
}
bool cf_visit_case(CrFormatter *self, CrNode *node) {
    CrVisitCaseContext context = (CrVisitCaseContext){.formatter = self, .node = node};
    static const CrystalCaseLayoutOps ops = {
        cf_visit_case_begin,       cf_visit_case_arm,   cf_visit_case_after_arm, cf_visit_case_before_else,
        cf_visit_case_else_header, cf_visit_case_token, cf_visit_case_line,      cf_visit_case_else_nested,
        cf_visit_case_else_inline, cf_visit_case_end,   cf_visit_case_callback,
    };
    crystal_format_case_layout(node->exps.len, node->else_ != NULL, &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *arm;
    int column;
} CrFormatWhenContext;
static void cf_format_when_condition(void *data, size_t index, bool indent) {
    CrFormatWhenContext *state = ((CrFormatWhenContext *)data);
    if (indent)
        cf_write_indent(state->formatter, state->column);
    cf_accept(state->formatter, state->arm->exps.items[index]);
}
static CrystalTokenKind cf_format_when_skip(void *data) {
    CrFormatter *formatter = ((CrFormatWhenContext *)data)->formatter;
    cf_skip_space_or_newline(formatter, false, false, false);
    return formatter->tok_->type;
}
static void cf_format_when_comma(void *data) {
    CrFormatter *formatter = ((CrFormatWhenContext *)data)->formatter;
    cf_write(formatter, SV_LIT(","));
    cf_slash_is_regex(formatter);
    cf_next_token(formatter);
}
static bool cf_format_when_comment(void *data) {
    return cf_skip_space(((CrFormatWhenContext *)data)->formatter, false, true);
}
static CrystalTokenKind cf_format_when_token(const void *data) {
    return ((const CrFormatWhenContext *)data)->formatter->tok_->type;
}
static void cf_format_when_line(void *data) { cf_write_line(((CrFormatWhenContext *)data)->formatter); }
static void cf_format_when_space(void *data) { cf_write(((CrFormatWhenContext *)data)->formatter, SV_LIT(" ")); }
typedef struct {
    CrFormatter *formatter;
    CrNode *case_node;
    CrNode *arm;
    int start_column, middle_column;
    bool numeric;
    StrView separator;
} CrFormatWhenBodyContext;
static CrystalWhenBodyState cf_format_when_state(const void *data) {
    CrFormatter formatter = (*((const CrFormatWhenBodyContext *)data)->formatter);
    CrToken token = (*formatter.tok_);
    const CrystalKeyword keyword = cr_is_keyword(token, CRYSTAL_KW_THEN) ? CRYSTAL_KW_THEN : CRYSTAL_KW_None;
    return (CrystalWhenBodyState){token.type, keyword, formatter.state.line_, formatter.state.column_,
                                  formatter.state.wrote_newline_};
}
static void cf_format_when_advance(void *data, bool semicolon) {
    CrFormatWhenBodyContext *state = ((CrFormatWhenBodyContext *)data);
    state->separator = cr_spelling(state->formatter->lexer_.arena, (*state->formatter->tok_));
    cf_slash_is_regex(state->formatter);
    if (semicolon)
        cf_skip_semicolon_or_space(state->formatter);
    else
        cf_next_token_skip_space(state->formatter);
}
static void cf_format_when_separator(void *data) {
    CrFormatWhenBodyContext *state = ((CrFormatWhenBodyContext *)data);
    if (sv_eq(state->separator, SV_LIT("then")))
        cf_write(state->formatter, SV_LIT(" "));
    cf_write(state->formatter, state->separator);
    cf_write(state->formatter, SV_LIT(" "));
}
static void cf_format_when_body(void *data, bool nested) {
    CrFormatWhenBodyContext *state = ((CrFormatWhenBodyContext *)data);
    if (nested)
        cf_format_nested(state->formatter, state->arm->body, state->formatter->state.indent_, true, true);
    else
        cf_accept(state->formatter, state->arm->body);
}
static void cf_format_when_align(void *data, int column) {
    CrFormatWhenBodyContext *state = ((CrFormatWhenBodyContext *)data);
    cf_add_align(&state->formatter->state.when_infos_,
                 (CrystalFormatAlignInfo){Id(state->case_node), state->formatter->state.line_, state->start_column,
                                          state->middle_column, column, state->numeric});
}
static bool cf_format_when_comment_2(void *data) {
    return cf_skip_space(((CrFormatWhenBodyContext *)data)->formatter, false, true);
}
static void cf_format_when_line_2(void *data) { cf_write_line(((CrFormatWhenBodyContext *)data)->formatter); }
bool cf_format_when(CrFormatter *self, CrNode *case_node, CrNode *node, bool align_number) {
    cf_skip_space_or_newline(self, false, false, false);

    cf_slash_is_regex(self);
    cf_write_indent_here(self);
    cf_write_keyword_after(self, node->exhaustive ? CRYSTAL_KW_IN : CRYSTAL_KW_WHEN, " ", true);
    const int base_indent = self->state.column_;
    const int when_start_line = self->state.line_;
    const int when_start_column = self->state.column_;
    CrFormatWhenContext context = (CrFormatWhenContext){.formatter = self, .arm = node, .column = base_indent};
    static const CrystalWhenConditionsOps ops = {
        cf_format_when_condition, cf_format_when_skip, cf_format_when_comma, cf_format_when_comment,
        cf_format_when_token,     cf_format_when_line, cf_format_when_space,
    };
    crystal_format_when_conditions(node->exps.len, &ops, &context);
    const int when_column_middle = self->state.column_;
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = self->state.indent_ + 2;
        cf_skip_space(self, false, true);
        self->state.indent_ = saved_indent_;
    };
    CrFormatWhenBodyContext body = (CrFormatWhenBodyContext){.formatter = self,
                                                             .case_node = case_node,
                                                             .arm = node,
                                                             .start_column = when_start_column,
                                                             .middle_column = when_column_middle,
                                                             .numeric = align_number};
    static const CrystalWhenBodyOps body_ops = {
        cf_format_when_state, cf_format_when_advance,   cf_format_when_separator, cf_format_when_body,
        cf_format_when_align, cf_format_when_comment_2, cf_format_when_line_2,
    };
    crystal_format_when_body(when_start_line, &body_ops, &body);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitSelectContext;
static void cf_visit_select_begin(void *data) {
    CrFormatter *formatter = ((CrVisitSelectContext *)data)->formatter;
    cf_slash_is_regex(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_SELECT);
    cf_skip_space_write_line(formatter);
    cf_skip_space_or_newline(formatter, false, false, false);
}
static bool cf_visit_select_condition(void *data, size_t index) {
    CrVisitSelectContext *state = ((CrVisitSelectContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_write_indent_here(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_WHEN);
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, false, false, false);
    cf_write(formatter, SV_LIT(" "));
    cf_accept(formatter, state->node->exps.items[index]->exps.items[0]);
    return cf_skip_space_at(formatter, formatter->state.indent_ + 2, false);
}
static CrystalAssignLayoutState cf_visit_select_state(const void *data) {
    CrFormatter formatter = (*((const CrVisitSelectContext *)data)->formatter);
    CrToken token = (*formatter.tok_);
    const CrystalKeyword keyword = cr_is_keyword(token, CRYSTAL_KW_THEN) ? CRYSTAL_KW_THEN : CRYSTAL_KW_None;
    return (CrystalAssignLayoutState){token.type, keyword, formatter.state.column_};
}
static void cf_visit_select_advance(void *data) {
    CrFormatter *formatter = ((CrVisitSelectContext *)data)->formatter;
    cf_next_token(formatter);
    cf_skip_space_at(formatter, formatter->state.indent_ + 2, false);
}
static void cf_visit_select_separator(void *data, bool then_keyword) {
    cf_write(((CrVisitSelectContext *)data)->formatter, (then_keyword ? SV_LIT(" then ") : SV_LIT("; ")));
}
static void cf_visit_select_line(void *data) { cf_write_line(((CrVisitSelectContext *)data)->formatter); }
static void cf_visit_select_skip(void *data) {
    CrFormatter *formatter = ((CrVisitSelectContext *)data)->formatter;
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, false, false, false);
}
static void cf_visit_select_body(void *data, size_t index, bool nested) {
    CrVisitSelectContext *state = ((CrVisitSelectContext *)data);
    CrNode *body = state->node->exps.items[index]->body;
    if (nested)
        cf_format_nested_here(state->formatter, body);
    else
        cf_accept(state->formatter, body);
}
static void cf_visit_select_otherwise(void *data) {
    CrVisitSelectContext *state = ((CrVisitSelectContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_write_indent_here(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_ELSE);
    if (!cf_skip_space_at(formatter, formatter->state.indent_ + 2, false))
        cf_write_line(formatter);
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, false, false, false);
    cf_format_nested_here(formatter, state->node->else_);
    cf_skip_space_or_newline_at(formatter, formatter->state.indent_ + 2, false, false, false);
}
static void cf_visit_select_end(void *data) {
    CrFormatter *formatter = ((CrVisitSelectContext *)data)->formatter;
    cf_write_indent_here(formatter);
    cf_write_keyword(formatter, CRYSTAL_KW_END);
}
bool cf_visit_select(CrFormatter *self, CrNode *node) {
    CrVisitSelectContext context = (CrVisitSelectContext){.formatter = self, .node = node};
    static const CrystalSelectLayoutOps ops = {
        cf_visit_select_begin,     cf_visit_select_condition, cf_visit_select_state, cf_visit_select_advance,
        cf_visit_select_separator, cf_visit_select_line,      cf_visit_select_skip,  cf_visit_select_body,
        cf_visit_select_otherwise, cf_visit_select_end,
    };
    crystal_format_select_layout(node->exps.len, node->else_ != NULL, &ops, &context);
    return false;
}
bool cf_visit_annotation(CrFormatter *self, CrNode *node) {
    cf_write_token(self, CRYSTAL_TOK_OP_AT_LSQUARE);
    cf_skip_space_or_newline(self, false, false, false);

    cf_accept(self, node->name_node);
    cf_skip_space_or_newline(self, false, false, false);

    if (self->tok_->type == CRYSTAL_TOK_OP_LPAREN) {
        const bool has_args = !(!node->args.len) || node->has_named_args;
        if (has_args) {
            cf_format_parenthesized_args(self, node->args, node->has_named_args ? &node->named_args : NULL);
        } else {
            cf_next_token_skip_space_or_newline(self);
            cf_check(self, CRYSTAL_TOK_OP_RPAREN);
            cf_next_token(self);
        }
    }

    cf_skip_space_or_newline(self, false, false, false);
    cf_write_token(self, CRYSTAL_TOK_OP_RSQUARE);

    return false;
}
bool cf_visit_multi_assign(CrFormatter *self, CrNode *node) {
    CrNodes targets = node->exps;
    for (size_t i = 0; i < targets.len; i++) {
        CrNode *target = targets.items[i];
        if (target->kind == CRYSTAL_NODE_Var)
            cf_declare_var(self, target->name);

        cf_accept(self, target);
        cf_skip_space_or_newline(self, false, false, false);
        if (self->tok_->type == CRYSTAL_TOK_OP_COMMA) {
            if (!(i + 1 == targets.len))
                cf_write(self, SV_LIT(", "));
            cf_next_token_skip_space_or_newline(self);
        }
    }

    cf_write_token_before(self, " ", CRYSTAL_TOK_OP_EQ);
    cf_skip_space(self, false, true);
    if (self->tok_->type == CRYSTAL_TOK_NEWLINE) {
        cf_next_token_skip_space_or_newline(self);
        cf_write_line(self);
        if (node->exps2.len == 1) {
            cf_write_indent_at(self, self->state.indent_ + 2, node->exps2.items[0]);
            return false;
        }
        cf_write_indent(self, self->state.indent_ + 2);
    } else {
        cf_write(self, SV_LIT(" "));
    }
    cf_format_multi_assign_values(self, node->exps2);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes values;
} CrFormatMultiAssignValuesContext;
static void cf_format_multi_assign_values_value(void *data, size_t index) {
    CrFormatMultiAssignValuesContext *state = ((CrFormatMultiAssignValuesContext *)data);
    cf_accept(state->formatter, state->values.items[index]);
}
static CrystalTokenKind cf_format_multi_assign_values_skip(void *data) {
    CrFormatter *formatter = ((CrFormatMultiAssignValuesContext *)data)->formatter;
    cf_skip_space_or_newline(formatter, false, false, false);
    return formatter->tok_->type;
}
static void cf_format_multi_assign_values_comma(void *data) {
    CrFormatter *formatter = ((CrFormatMultiAssignValuesContext *)data)->formatter;
    cf_write(formatter, SV_LIT(", "));
    cf_next_token_skip_space_or_newline(formatter);
}
void cf_format_multi_assign_values(CrFormatter *self, CrNodes values) {
    if (values.len == 1) {
        cf_accept_assign_value(self, values.items[0], false);
        return;
    }
    CrFormatMultiAssignValuesContext context = (CrFormatMultiAssignValuesContext){.formatter = self, .values = values};
    static const CrystalMultiValueOps ops = {
        cf_format_multi_assign_values_value,
        cf_format_multi_assign_values_skip,
        cf_format_multi_assign_values_comma,
    };
    {
        int saved_indent_ = self->state.indent_;
        self->state.indent_ = self->state.column_;
        crystal_format_multi_values(values.len, &ops, &context);
        crystal_format_leave_indent(&self->state, saved_indent_, true);
    };
}
typedef struct {
    CrFormatter *formatter;
    CrNode *handler;
} CrVisitExceptionHandlerContext;
static CrystalKeyword cf_visit_exception_handler_keyword(const void *data) {
    CrToken token = (*((const CrVisitExceptionHandlerContext *)data)->formatter->tok_);
    if (token.type == CRYSTAL_TOK_IDENT && token.vkind == CR_KEYWORD) {
        return token.kw;
    }
    return CRYSTAL_KW_None;
}
static bool cf_visit_exception_handler_continuation(const void *data) {
    return ((const CrVisitExceptionHandlerContext *)data)->formatter->tok_->passed_backslash_newline;
}
static int cf_visit_exception_handler_body(void *data, bool implicit, bool suffix) {
    CrVisitExceptionHandlerContext *state = ((CrVisitExceptionHandlerContext *)data);
    CrFormatter *formatter = state->formatter;
    const int column = formatter->state.indent_;
    if (implicit || suffix) {
        cf_accept(formatter, state->handler->body);
        if (implicit) {
            if (!cf_skip_space_or_newline(formatter, true, false, false))
                cf_write_line(formatter);
            return formatter->state.implicit_exception_handler_indent_;
        }
    } else {
        cf_write_keyword(formatter, CRYSTAL_KW_BEGIN);
        cf_format_nested(formatter, state->handler->body, column, true, true);
    }
    return column;
}
static void cf_visit_exception_handler_suffix_begin(void *data) {
    CrFormatter *formatter = ((CrVisitExceptionHandlerContext *)data)->formatter;
    cf_write_keyword(formatter, CRYSTAL_KW_BEGIN);
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_write(formatter, SV_LIT(" "));
}
static void cf_visit_exception_handler_suffix_space(void *data, bool continuation) {
    CrFormatter *formatter = ((CrVisitExceptionHandlerContext *)data)->formatter;
    cf_skip_space(formatter, false, true);
    if (!continuation)
        cf_write(formatter, SV_LIT(" "));
}
static void cf_visit_exception_handler_suffix_clause(void *data, CrystalKeyword keyword) {
    CrVisitExceptionHandlerContext *state = ((CrVisitExceptionHandlerContext *)data);
    CrFormatter *formatter = state->formatter;
    if (keyword != CRYSTAL_KW_RESCUE && keyword != CRYSTAL_KW_ENSURE) {
        cf_error(formatter, SV_LIT("expected 'rescue' or 'ensure'"));
    }
    cf_write_keyword(formatter, keyword);
    cf_write(formatter, SV_LIT(" "));
    cf_next_token_skip_space_or_newline(formatter);
    if (keyword == CRYSTAL_KW_RESCUE) {
        if (!state->handler->has_exps || !state->handler->exps.len) {
            cf_error(formatter, SV_LIT("Nil assertion failed"));
            return;
        }
        cf_accept(formatter, state->handler->exps.items[0]->body);
    } else {
        if (!state->handler->ensure_)
            cf_error(formatter, SV_LIT("Nil assertion failed"));
        cf_accept(formatter, state->handler->ensure_);
    }
}
static void cf_visit_exception_handler_suffix_end(void *data) {
    CrFormatter *formatter = ((CrVisitExceptionHandlerContext *)data)->formatter;
    cf_skip_space_or_newline(formatter, false, false, false);
    cf_write(formatter, SV_LIT(" "));
    cf_write_keyword(formatter, CRYSTAL_KW_END);
}
typedef struct {
    CrFormatter *formatter;
    CrNode rescue;
} CrVisitExceptionHandlerRescueContext;
static void cf_visit_exception_handler_callback(void *rescue_data) {
    CrVisitExceptionHandlerRescueContext *arm = ((CrVisitExceptionHandlerRescueContext *)rescue_data);
    cf_skip_space_or_newline(arm->formatter, false, false, false);
    cf_write(arm->formatter, SV_LIT(" "));
    cf_write(arm->formatter, arm->rescue.name);
    cf_next_token(arm->formatter);
}
static void cf_visit_exception_handler_callback_2(void *rescue_data, bool named) {
    CrFormatter *arm = ((CrVisitExceptionHandlerRescueContext *)rescue_data)->formatter;
    cf_skip_space_or_newline(arm, false, false, false);
    if (named) {
        cf_write_token_both(arm, " ", CRYSTAL_TOK_OP_COLON, " ");
        cf_skip_space_or_newline(arm, false, false, false);
    } else {
        cf_write(arm, SV_LIT(" "));
    }
}
static void cf_visit_exception_handler_callback_3(void *rescue_data, size_t type_index) {
    CrVisitExceptionHandlerRescueContext *arm = ((CrVisitExceptionHandlerRescueContext *)rescue_data);
    cf_accept(arm->formatter, arm->rescue.exps.items[type_index]);
}
static CrystalTokenKind cf_visit_exception_handler_callback_4(void *rescue_data) {
    CrFormatter *arm = ((CrVisitExceptionHandlerRescueContext *)rescue_data)->formatter;
    cf_skip_space_or_newline(arm, false, false, false);
    return arm->tok_->type;
}
static void cf_visit_exception_handler_callback_5(void *rescue_data) {
    CrFormatter *arm = ((CrVisitExceptionHandlerRescueContext *)rescue_data)->formatter;
    cf_write(arm, SV_LIT(" | "));
    cf_next_token_skip_space_or_newline(arm);
}
static void cf_visit_exception_handler_rescue(void *data, size_t index, int column) {
    CrVisitExceptionHandlerContext *state = ((CrVisitExceptionHandlerContext *)data);
    CrFormatter *formatter = state->formatter;
    CrNode rescue = (*state->handler->exps.items[index]);
    cf_skip_space_or_newline_at(formatter, column + 2, true, false, false);
    cf_write_indent(formatter, column);
    cf_write_keyword(formatter, CRYSTAL_KW_RESCUE);
    CrVisitExceptionHandlerRescueContext rescue_context =
        (CrVisitExceptionHandlerRescueContext){.formatter = formatter, .rescue = rescue};
    static const CrystalRescueLayoutOps rescue_ops = {
        cf_visit_exception_handler_callback,   cf_visit_exception_handler_callback_2,
        cf_visit_exception_handler_callback_3, cf_visit_exception_handler_callback_4,
        cf_visit_exception_handler_callback_5,
    };
    crystal_format_rescue_layout(rescue.has_name, rescue.has_exps, rescue.exps.len, &rescue_ops, &rescue_context);
    cf_format_nested(formatter, rescue.body, column, true, true);
}
static void cf_visit_exception_handler_clause(void *data, CrystalKeyword keyword, int column) {
    CrVisitExceptionHandlerContext *state = ((CrVisitExceptionHandlerContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_skip_space_or_newline_at(formatter, column + 2, true, false, false);
    cf_write_indent(formatter, column);
    cf_write_keyword(formatter, keyword);
    cf_format_nested(formatter, keyword == CRYSTAL_KW_ELSE ? state->handler->else_ : state->handler->ensure_, column,
                     true, true);
}
static void cf_visit_exception_handler_end(void *data, int column) {
    CrFormatter *formatter = ((CrVisitExceptionHandlerContext *)data)->formatter;
    cf_skip_space_or_newline_at(formatter, column + 2, true, false, false);
    cf_check_end(formatter);
    cf_write_indent(formatter, column);
    cf_write(formatter, SV_LIT("end"));
    cf_next_token(formatter);
}
bool cf_visit_exception_handler(CrFormatter *self, CrNode *node) {
    CrVisitExceptionHandlerContext context = (CrVisitExceptionHandlerContext){.formatter = self, .handler = node};
    static const CrystalExceptionLayoutOps ops = {
        cf_visit_exception_handler_keyword,      cf_visit_exception_handler_continuation,
        cf_visit_exception_handler_body,         cf_visit_exception_handler_suffix_begin,
        cf_visit_exception_handler_suffix_space, cf_visit_exception_handler_suffix_clause,
        cf_visit_exception_handler_suffix_end,   cf_visit_exception_handler_rescue,
        cf_visit_exception_handler_clause,       cf_visit_exception_handler_end,
    };
    crystal_format_exception_layout(node->implicit, node->suffix_, node->has_exps ? node->exps.len : 0,
                                    node->else_ != NULL, node->ensure_ != NULL, &ops, &context);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *binding;
    CrNode *value;
    bool uninitialized;
} CrFormatTypeBindingContext;
static void cf_format_type_binding_keyword(void *data, CrystalKeyword spelling) {
    cf_write_keyword_after(((CrFormatTypeBindingContext *)data)->formatter, spelling, " ", true);
}
static void cf_format_type_binding_name(void *data) {
    CrFormatTypeBindingContext *ctx = ((CrFormatTypeBindingContext *)data);
    if (ctx->uninitialized) {
        cf_accept(ctx->formatter, ctx->binding->var);
    } else if (ctx->binding->kind == CRYSTAL_NODE_Alias) {
        cf_accept(ctx->formatter, ctx->binding->name_node);
    } else {
        cf_write(ctx->formatter, ctx->binding->name);
        cf_next_token(ctx->formatter);
    }
}
static void cf_format_type_binding_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatTypeBindingContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_format_type_binding_equals(void *data) {
    cf_write_token_both(((CrFormatTypeBindingContext *)data)->formatter, " ", CRYSTAL_TOK_OP_EQ, " ");
}
static void cf_format_type_binding_type(void *data) {
    CrFormatTypeBindingContext *ctx = ((CrFormatTypeBindingContext *)data);
    cf_accept(ctx->formatter, ctx->value);
}
bool cf_format_type_binding(CrFormatter *self, CrNode *node, CrystalKeyword keyword, CrNode *value) {
    CrFormatTypeBindingContext context = (CrFormatTypeBindingContext){
        .formatter = self, .binding = node, .value = value, .uninitialized = keyword == CRYSTAL_KW_UNINITIALIZED};
    const CrystalTypeBindingOps ops = {
        cf_format_type_binding_keyword, cf_format_type_binding_name, cf_format_type_binding_skip,
        cf_format_type_binding_equals,  cf_format_type_binding_type,
    };
    crystal_format_type_binding(keyword, &ops, &context);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNodes args;
} CrFormatProcArgsContext;
static CrystalTokenKind cf_format_proc_args_token(const void *data) {
    return ((const CrFormatProcArgsContext *)data)->formatter->tok_->type;
}
static void cf_format_proc_args_write(void *data, const char *text) {
    cf_write(((CrFormatProcArgsContext *)data)->formatter, sv_from_cstr(text));
}
static void cf_format_proc_args_advance(void *data, bool newline) {
    CrFormatter *formatter = ((CrFormatProcArgsContext *)data)->formatter;
    if (newline)
        cf_next_token_skip_space_or_newline(formatter);
    else
        cf_next_token_skip_space(formatter);
}
static void cf_format_proc_args_argument(void *data, size_t index) {
    CrFormatProcArgsContext *state = ((CrFormatProcArgsContext *)data);
    cf_accept(state->formatter, state->args.items[index]);
}
static void cf_format_proc_args_skip(void *data) {
    cf_skip_space_or_newline(((CrFormatProcArgsContext *)data)->formatter, false, false, false);
}
static void cf_format_proc_args_check_close(void *data) {
    cf_check(((CrFormatProcArgsContext *)data)->formatter, CRYSTAL_TOK_OP_RPAREN);
}
void cf_format_proc_args(CrFormatter *self, CrNodes args, bool literal) {
    CrFormatProcArgsContext context = (CrFormatProcArgsContext){.formatter = self, .args = args};
    static const CrystalProcArgsOps ops = {
        cf_format_proc_args_token,    cf_format_proc_args_write, cf_format_proc_args_advance,
        cf_format_proc_args_argument, cf_format_proc_args_skip,  cf_format_proc_args_check_close,
    };
    crystal_format_proc_args(args.len, literal, &ops, &context);
}
typedef struct {
    CrFormatter *formatter;
    CrNode *pointer;
} CrVisitProcPointerContext;
static void cf_visit_proc_pointer_token(void *data, CrystalTokenKind token) {
    cf_write_token(((CrVisitProcPointerContext *)data)->formatter, token);
}
static void cf_visit_proc_pointer_skip(void *data, bool newline) {
    CrFormatter *formatter = ((CrVisitProcPointerContext *)data)->formatter;
    if (newline)
        cf_skip_space_or_newline(formatter, false, false, false);
    else
        cf_skip_space(formatter, false, true);
}
static void cf_visit_proc_pointer_receiver(void *data) {
    CrVisitProcPointerContext *ctx = ((CrVisitProcPointerContext *)data);
    cf_accept(ctx->formatter, ctx->pointer->obj);
}
static CrystalTokenKind cf_visit_proc_pointer_name(void *data) {
    CrVisitProcPointerContext *ctx = ((CrVisitProcPointerContext *)data);
    cf_write(ctx->formatter, ctx->pointer->name);
    cf_next_token_skip_space(ctx->formatter);
    return ctx->formatter->tok_->type;
}
static void cf_visit_proc_pointer_advance(void *data) {
    cf_next_token_skip_space(((CrVisitProcPointerContext *)data)->formatter);
}
static void cf_visit_proc_pointer_arguments(void *data) {
    CrVisitProcPointerContext *ctx = ((CrVisitProcPointerContext *)data);
    cf_format_proc_args(ctx->formatter, ctx->pointer->args, false);
}
bool cf_visit_proc_pointer(CrFormatter *self, CrNode *node) {
    CrVisitProcPointerContext context = (CrVisitProcPointerContext){.formatter = self, .pointer = node};
    const CrystalProcPointerOps ops = {
        cf_visit_proc_pointer_token, cf_visit_proc_pointer_skip,    cf_visit_proc_pointer_receiver,
        cf_visit_proc_pointer_name,  cf_visit_proc_pointer_advance, cf_visit_proc_pointer_arguments,
    };
    crystal_format_proc_pointer(node->global, node->obj != NULL, &ops, &context);
    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *definition;
} CrVisitProcLiteralContext;
static void cf_visit_proc_literal_return_type(void *data) {
    CrVisitProcLiteralContext *state = ((CrVisitProcLiteralContext *)data);
    CrFormatter *formatter = state->formatter;
    cf_check(formatter, CRYSTAL_TOK_OP_COLON);
    cf_write(formatter, SV_LIT(" : "));
    cf_next_token_skip_space_or_newline(formatter);
    cf_accept(formatter, state->definition->return_type);
    cf_skip_space_or_newline(formatter, false, false, false);
}
static bool cf_visit_proc_literal_do_block(const void *data) {
    return cr_is_keyword((*((const CrVisitProcLiteralContext *)data)->formatter->tok_), CRYSTAL_KW_DO);
}
static void cf_visit_proc_literal_open(void *data, bool do_block, bool empty) {
    CrFormatter *formatter = ((CrVisitProcLiteralContext *)data)->formatter;
    cf_write(formatter, SV_LIT(" "));
    if (do_block)
        cf_write_keyword(formatter, CRYSTAL_KW_DO);
    else {
        cf_write_token(formatter, CRYSTAL_TOK_OP_LCURLY);
        if (empty)
            cf_write(formatter, SV_LIT(" "));
    }
    cf_skip_space(formatter, false, true);
}
static CrystalTokenKind cf_visit_proc_literal_token(const void *data) {
    return ((const CrVisitProcLiteralContext *)data)->formatter->tok_->type;
}
static void cf_visit_proc_literal_skip_inline(void *data) {
    cf_skip_space_or_newline(((CrVisitProcLiteralContext *)data)->formatter, false, false, false);
}
static void cf_visit_proc_literal_body(void *data, bool nested) {
    CrVisitProcLiteralContext *state = ((CrVisitProcLiteralContext *)data);
    CrFormatter *formatter = state->formatter;
    if (nested)
        cf_format_nested_here(formatter, state->definition->body);
    else {
        cf_write(formatter, SV_LIT(" "));
        cf_accept(formatter, state->definition->body);
        cf_write(formatter, SV_LIT(" "));
    }
}
static void cf_visit_proc_literal_close(void *data, bool do_block) {
    CrFormatter *formatter = ((CrVisitProcLiteralContext *)data)->formatter;
    {
        int saved_indent_ = formatter->state.indent_;
        formatter->state.indent_ = formatter->state.indent_ + 2;
        cf_skip_space_or_newline(formatter, false, false, false);
        formatter->state.indent_ = saved_indent_;
    };
    if (do_block) {
        cf_check_end(formatter);
        cf_write_indent_here(formatter);
        cf_write(formatter, SV_LIT("end"));
        cf_next_token(formatter);
    } else {
        if (formatter->state.wrote_newline_)
            cf_write_indent_here(formatter);
        cf_write_token(formatter, CRYSTAL_TOK_OP_RCURLY);
    }
}
bool cf_visit_proc_literal(CrFormatter *self, CrNode *node) {
    cf_write_token(self, CRYSTAL_TOK_OP_MINUS_GT);
    cf_skip_space_or_newline(self, false, false, false);

    CrNode *a_def = node->def_;

    cf_format_proc_args(self, a_def->args, true);

    CrVisitProcLiteralContext context = (CrVisitProcLiteralContext){.formatter = self, .definition = a_def};
    static const CrystalProcBodyOps ops = {
        cf_visit_proc_literal_return_type, cf_visit_proc_literal_do_block,    cf_visit_proc_literal_open,
        cf_visit_proc_literal_token,       cf_visit_proc_literal_skip_inline, cf_visit_proc_literal_body,
        cf_visit_proc_literal_close,
    };
    crystal_format_proc_body(a_def->return_type != NULL, (a_def->body->kind == CRYSTAL_NODE_Nop), &ops, &context);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *restriction;
} CrVisitExternalVarContext;
static void cf_visit_external_var_check_global(void *data) {
    cf_check(((CrVisitExternalVarContext *)data)->formatter, CRYSTAL_TOK_GLOBAL);
}
static CrystalTokenKind cf_visit_external_var_value(void *data) {
    CrFormatter *formatter = ((CrVisitExternalVarContext *)data)->formatter;
    cf_write(formatter, cr_value(formatter->lexer_.arena, (*formatter->tok_)));
    cf_next_token_skip_space_or_newline(formatter);
    return formatter->tok_->type;
}
static void cf_visit_external_var_equals(void *data) {
    CrFormatter *formatter = ((CrVisitExternalVarContext *)data)->formatter;
    cf_write(formatter, SV_LIT(" = "));
    cf_next_token_skip_space_or_newline(formatter);
}
static void cf_visit_external_var_type(void *data) {
    CrVisitExternalVarContext *ctx = ((CrVisitExternalVarContext *)data);
    cf_write_token_both(ctx->formatter, " ", CRYSTAL_TOK_OP_COLON, " ");
    cf_skip_space_or_newline(ctx->formatter, false, false, false);
    cf_accept(ctx->formatter, ctx->restriction);
}
bool cf_visit_external_var(CrFormatter *self, CrNode *node) {
    CrVisitExternalVarContext context =
        (CrVisitExternalVarContext){.formatter = self, .restriction = node->restriction};
    const CrystalExternalVarOps ops = {
        cf_visit_external_var_check_global,
        cf_visit_external_var_value,
        cf_visit_external_var_equals,
        cf_visit_external_var_type,
    };
    crystal_format_external_var(&ops, &context);
    return false;
}
bool cf_visit_metaclass(CrFormatter *self, CrNode *node) {
    cf_accept(self, node->name_node);
    cf_skip_space(self, false, true);

    cf_write_token(self, CRYSTAL_TOK_OP_PERIOD);
    cf_skip_space_or_newline(self, false, false, false);
    cf_write_keyword(self, CRYSTAL_KW_CLASS);

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *node;
} CrVisitAsmContext;
static CrystalTokenKind cf_visit_asm_token(const void *data) {
    return ((const CrVisitAsmContext *)data)->formatter->tok_->type;
}
static int cf_visit_asm_column(const void *data) { return ((const CrVisitAsmContext *)data)->formatter->state.column_; }
static bool cf_visit_asm_wrote_newline(const void *data) {
    return ((const CrVisitAsmContext *)data)->formatter->state.wrote_newline_;
}
static void cf_visit_asm_write_token(void *data, CrystalTokenKind token) {
    cf_write_token(((CrVisitAsmContext *)data)->formatter, token);
}
static void cf_visit_asm_action(void *data, CrystalAsmPartAction action, int column) {
    CrFormatter *formatter = ((CrVisitAsmContext *)data)->formatter;
    switch (action) {
    case CRYSTAL_ASM_SKIP_SPACE:
        cf_skip_space(formatter, false, true);
        break;
    case CRYSTAL_ASM_SKIP_LAYOUT:
        cf_skip_space_or_newline(formatter, false, false, false);
        break;
    case CRYSTAL_ASM_ADVANCE_LAYOUT:
        cf_next_token_skip_space_or_newline(formatter);
        break;
    case CRYSTAL_ASM_CONSUME_NEWLINES:
        cf_consume_newlines(formatter, false);
        break;
    case CRYSTAL_ASM_LINE:
        cf_write_line(formatter);
        break;
    case CRYSTAL_ASM_INDENT:
        if (column < 0)
            cf_write_indent_here(formatter);
        else
            cf_write_indent(formatter, column);
        break;
    case CRYSTAL_ASM_SPACE:
        cf_write(formatter, SV_LIT(" "));
        break;
    case CRYSTAL_ASM_ADVANCE_SPACE:
    case CRYSTAL_ASM_COMMA:
        break;
    }
}
static void cf_visit_asm_template_string(void *data, bool multiline) {
    CrVisitAsmContext *ctx = ((CrVisitAsmContext *)data);
    CrFormatter *formatter = ctx->formatter;
    CrNode *string = cf_string_literal(formatter, ctx->node->value);
    if (multiline)
        cf_write_indent_at(formatter, formatter->state.indent_, string);
    else
        cf_indent_node_at(formatter, formatter->state.column_, string);
}
typedef struct {
    CrFormatter *f;
    CrNode *node;
    int part;
} AsmPart;
static CrystalTokenKind asm_token(const void *data) { return ((const AsmPart *)data)->f->tok_->type; }
static int asm_column(const void *data) { return ((const AsmPart *)data)->f->state.column_; }
static void asm_visit(void *data, size_t i) {
    AsmPart *part = data;
    CrNode *node = part->node;
    cf_accept(part->f, part->part == 1 ? node->exps.items[i]
                       : part->part == 2
                           ? node->exps2.items[i]
                           : cf_string_literal(part->f, part->part == 3 ? node->names.items[i] : SV_LIT("")));
}
static void asm_action(void *data, CrystalAsmPartAction action, int column) {
    CrFormatter *f = ((AsmPart *)data)->f;
    switch (action) {
    case CRYSTAL_ASM_SKIP_SPACE:
        cf_skip_space(f, false, true);
        break;
    case CRYSTAL_ASM_SKIP_LAYOUT:
        cf_skip_space_or_newline(f, false, false, false);
        break;
    case CRYSTAL_ASM_ADVANCE_SPACE:
        cf_next_token_skip_space(f);
        break;
    case CRYSTAL_ASM_ADVANCE_LAYOUT:
        cf_next_token_skip_space_or_newline(f);
        break;
    case CRYSTAL_ASM_CONSUME_NEWLINES:
        cf_consume_newlines(f, false);
        break;
    case CRYSTAL_ASM_LINE:
        cf_write_line(f);
        break;
    case CRYSTAL_ASM_INDENT:
        cf_write_indent(f, column < 0 ? f->state.indent_ : column);
        break;
    case CRYSTAL_ASM_SPACE:
        cf_write(f, SV_LIT(" "));
        break;
    case CRYSTAL_ASM_COMMA:
        cf_write(f, SV_LIT(","));
        break;
    }
}
static void cf_visit_asm_part(void *data, int index, int column) {
    CrVisitAsmContext *ctx = data;
    CrNode *n = ctx->node;
    AsmPart part = {ctx->formatter, n, index};
    size_t count = index == 1   ? n->exps.len
                   : index == 2 ? n->exps2.len
                   : index == 3 ? n->names.len
                                : (size_t)(n->volatile_ + n->alignstack + n->intel + n->can_throw);
    static const CrystalAsmPartOps ops = {asm_token, asm_column, asm_visit, asm_action};
    crystal_format_asm_parts(count, column, part.f->state.wrote_newline_, &ops, &part);
}

bool cf_visit_asm(CrFormatter *self, CrNode *node) {
    cf_write_keyword(self, CRYSTAL_KW_ASM);
    cf_skip_space_or_newline(self, false, false, false);

    CrVisitAsmContext context = (CrVisitAsmContext){.formatter = self, .node = node};
    const CrystalAsmLayoutOps ops = {
        cf_visit_asm_token,  cf_visit_asm_column,          cf_visit_asm_wrote_newline, cf_visit_asm_write_token,
        cf_visit_asm_action, cf_visit_asm_template_string, cf_visit_asm_part,
    };
    const bool options = node->volatile_ || node->alignstack || node->intel || node->can_throw;
    if (!crystal_format_asm_layout(node->has_exps, node->has_exps2, node->has_names, options, &self->state.indent_,
                                   &ops, &context))
        cf_error(self, SV_LIT("BUG: expected ':' in asm"));

    return false;
}
typedef struct {
    CrFormatter *formatter;
    CrNode *operand;
} CrVisitAsmOperandContext;
static void cf_visit_asm_operand_expression(void *data, bool constraint) {
    CrVisitAsmOperandContext *ctx = ((CrVisitAsmOperandContext *)data);
    cf_accept(ctx->formatter, constraint ? cf_string_literal(ctx->formatter, ctx->operand->value) : ctx->operand->exp);
}
static void cf_visit_asm_operand_skip(void *data) {
    cf_skip_space_or_newline(((CrVisitAsmOperandContext *)data)->formatter, false, false, false);
}
static void cf_visit_asm_operand_token(void *data, CrystalTokenKind token) {
    cf_write_token(((CrVisitAsmOperandContext *)data)->formatter, token);
}
bool cf_visit_asm_operand(CrFormatter *self, CrNode *node) {
    CrVisitAsmOperandContext context = (CrVisitAsmOperandContext){.formatter = self, .operand = node};
    const CrystalAsmOperandOps ops = {
        cf_visit_asm_operand_expression,
        cf_visit_asm_operand_skip,
        cf_visit_asm_operand_token,
    };
    crystal_format_asm_operand(&ops, &context);
    return false;
}
