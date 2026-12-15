// mep's Crystal formatter: the visitors for calls and their arguments,
// blocks, operators, assignments, type definitions, control expressions,
// case/select, exception handlers, procs and asm -- formatter.cr's `visit`
// methods from Call to AsmOperand, in its order. See
// crystal_format_internal.h.

#include <algorithm>

#include "crystal_format_internal.h"
#include "crystal_format_layout.h"

namespace crfmt {

namespace {

uint64_t Id(const Node *n) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(n)); }


Node *Last(const std::vector<Node *> &v) {
    if (v.empty()) throw FormatBug("Index out of bounds");
    return v.back();
}

}  // namespace

// --- calls ---------------------------------------------------------------------------------

bool Formatter::visit_call(Node *node) {
    // This is the case of `...`
    if (node->name == "`") {
        accept(node->args.at(0));
        return false;
    }

    const bool special_call = crystal_format_special_call(node->name.data(), node->name.size());

    Node *obj = node->obj;

    if (obj && crystal_format_implicit_receiver(special_call, obj->is(NodeKind::Nop),
                                                obj->is(NodeKind::Var) && obj->name == "self",
                                                tok_->keyword(Keyword::SELF)))
        obj = nullptr;

    const int column = column_;
    // The indent for arguments and block belonging to this node.
    int base_indent = indent_;

    // Special case: $1, $2, ...
    if (tok_->type == Tok::GLOBAL_MATCH_DATA_INDEX && obj && obj->is(NodeKind::Global) &&
        crystal_format_index_call(node->name.data(), node->name.size(), CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX) !=
            CRYSTAL_INDEX_NONE) {
        write("$");
        write(tok_->value_s());
        next_token();
        return false;
    }

    if (node->global) write_token(Tok::OP_COLON_COLON);

    if (obj) {
        // This handles unary operators written in prefix notation.
        // The relevant distinction is that the call has a receiver and the
        // current token is not that object but a unary operator.
        if (crystal::IsUnaryOperator(tok_->type) && node->name == crystal::TokName(tok_->type) &&
            !node->has_any_args()) {
            write(tok_->type);
            next_token_skip_space_or_newline();
            accept(obj);
            return false;
        }

        accept(obj);

        const bool passed_backslash_newline = tok_->passed_backslash_newline;
        const bool needs_space = crystal_format_operator_space(static_cast<CrystalTokenKind>(tok_->type),
                                                               node->name.data(), node->name.size());
        const CrystalReceiverOps receiver_ops{
            [](const void* data) {
                const auto& formatter = *static_cast<const Formatter*>(data);
                return formatter.tok_->type == Tok::NEWLINE || formatter.wrote_newline_;
            },
            [](void* data, int indent) {
                auto& formatter = *static_cast<Formatter*>(data);
                formatter.indent_at(indent, [&] { formatter.consume_newlines(); });
            },
            [](void* data, int indent) { static_cast<Formatter*>(data)->write_indent(indent); },
            [](void* data) { static_cast<Formatter*>(data)->slash_is_not_regex(); },
            [](void* data) {
                auto& formatter = *static_cast<Formatter*>(data);
                formatter.lexer_.wants_def_or_macro_name_ = true;
                formatter.next_token();
                formatter.lexer_.wants_def_or_macro_name_ = false;
            },
            [](void* data, bool newline) {
                auto& formatter = *static_cast<Formatter*>(data);
                if (newline) formatter.skip_space_or_newline();
                else formatter.skip_space();
            },
            [](void* data) { static_cast<Formatter*>(data)->write("."); },
        };
        base_indent = crystal_format_receiver(false, base_indent, &indent_, &receiver_ops, this);

        if (tok_->type != Tok::OP_PERIOD) {
            // It's an operator
            if (tok_->type == Tok::OP_LSQUARE) {
                write("[");
                next_token_skip_space();

                std::vector<Node *> &args = node->args;

                Node *last_arg = nullptr;
                if (node->name == "[]=") {
                    last_arg = Last(args);
                    args.pop_back();
                }

                auto [has_newlines, comment, unused] =
                    format_args(args, true, node->has_named_args ? &node->named_args : nullptr, nullptr, indent_ + 2);
                (void)comment;
                (void)unused;
                struct IndexContext {
                    Formatter& formatter;
                    Node* block;
                    Node* value;
                } index_context{*this, node->block, last_arg};
                const CrystalIndexCloseOps index_ops{
                    [](const void* data) {
                        const auto& formatter = static_cast<const IndexContext*>(data)->formatter;
                        return static_cast<CrystalTokenKind>(formatter.tok_->type);
                    },
                    [](void* data, const char* text) { static_cast<IndexContext*>(data)->formatter.write(text); },
                    [](void* data) { static_cast<IndexContext*>(data)->formatter.write_token(Tok::OP_RSQUARE); },
                    [](void* data, bool newline) {
                        auto& formatter = static_cast<IndexContext*>(data)->formatter;
                        return newline ? formatter.skip_space_or_newline() : formatter.skip_space();
                    },
                    [](void* data, bool spaces, bool newline) {
                        auto& formatter = static_cast<IndexContext*>(data)->formatter;
                        if (newline) formatter.next_token_skip_space_or_newline();
                        else if (spaces) return formatter.next_token_skip_space_b();
                        else formatter.next_token();
                        return false;
                    },
                    [](void* data) { static_cast<IndexContext*>(data)->formatter.write_line(); },
                    [](void* data) { static_cast<IndexContext*>(data)->formatter.write_indent(); },
                    [](void* data, bool has_args) {
                        auto& ctx = *static_cast<IndexContext*>(data);
                        ctx.formatter.format_block(ctx.block, has_args);
                    },
                    [](void* data) {
                        auto& ctx = *static_cast<IndexContext*>(data);
                        ctx.formatter.next_token_skip_space();
                        ctx.formatter.accept_assign_value_after_equals(ctx.value);
                    },
                };
                crystal_format_index_close(has_newlines, node->block != nullptr, !args.empty() || node->has_named_args,
                                           node->name == "[]?", last_arg != nullptr, &index_ops, &index_context);

                return false;
            } else if (tok_->type == Tok::OP_LSQUARE_RSQUARE) {
                write("[]");
                next_token();

                if (node->name == "[]=") {
                    skip_space_or_newline();
                    write_token(" ", Tok::OP_EQ, " ");
                    skip_space_or_newline();
                    inside_call_or_assign([&] { accept(Last(node->args)); });
                }

                return false;
            }

            struct InfixContext {
                Formatter& formatter;
                Node* call;
            } infix_context{*this, node};
            const CrystalInfixCallOps infix_ops{
                [](void* data) { static_cast<InfixContext*>(data)->formatter.write(" "); },
                [](void* data) {
                    auto& ctx = *static_cast<InfixContext*>(data);
                    auto& formatter = ctx.formatter;
                    formatter.write(ctx.call->name);
                    // Signed numeric tokens also represent operators in expressions such as a-1.
                    if (formatter.tok_->type == Tok::NUMBER)
                        formatter.lexer_.set_current_pos(formatter.tok_->start + 1);
                    formatter.slash_is_regex();
                    formatter.next_token();
                    return formatter.tok_->passed_backslash_newline;
                },
                [](void* data) {
                    auto& formatter = static_cast<InfixContext*>(data)->formatter;
                    return formatter.skip_space() || formatter.tok_->type == Tok::NEWLINE;
                },
                [](void* data, bool wrapped, int column) {
                    auto& ctx = *static_cast<InfixContext*>(data);
                    auto& formatter = ctx.formatter;
                    if (wrapped) {
                        formatter.indent_at(column, [&] {
                            formatter.skip_space_write_line();
                            formatter.skip_space_or_newline();
                        });
                        formatter.write_indent(column, Last(ctx.call->args));
                    } else {
                        formatter.inside_call_or_assign([&] { formatter.accept(Last(ctx.call->args)); });
                    }
                },
            };
            crystal_format_infix_call(needs_space, passed_backslash_newline, column, &indent_,
                                      &inside_call_or_assign_, &infix_ops, &infix_context);

            return false;
        }

        base_indent = crystal_format_receiver(true, base_indent, &indent_, &receiver_ops, this);
    }

    const auto index = crystal_format_index_call(node->name.data(), node->name.size(),
                                                 static_cast<CrystalTokenKind>(tok_->type));
    if (tok_->type == Tok::OP_LSQUARE && (index == CRYSTAL_INDEX_READ || index == CRYSTAL_INDEX_OPTIONAL)) {
        write("[");
        next_token_skip_space_or_newline();
        format_call_args(node, false, base_indent);
        skip_space_or_newline();
        write_token(Tok::OP_RSQUARE);
        if (index == CRYSTAL_INDEX_OPTIONAL) write_token(Tok::OP_QUESTION);
        return false;
    }
    if (index == CRYSTAL_INDEX_ASSIGN) return format_setter(node, base_indent, tok_->type);

    const bool assignment = crystal::Lexer::is_setter(node->name);

    if (assignment) {
        write(std::string_view(node->name).substr(0, node->name.size() - 1));
    } else {
        write(node->name);
    }
    next_token();

    const bool passed_backslash_newline = tok_->passed_backslash_newline;

    if (assignment) return format_setter(node, base_indent, Tok::OP_EQ);

    const bool has_args = node->has_any_args();

    // For special calls we want to format `.as (Int32)` into `.as(Int32)`
    // so we remove the space between "as" and "(".
    if (special_call) skip_space();

    Node* argument = node->args.size() == 1 ? node->args[0] : nullptr;
    const bool parenthesized_expression = argument && argument->is(NodeKind::Expressions) &&
        argument->keyword == crystal::ExpressionsKeyword::Paren && argument->exps.size() == 1;
    const bool empty_expression = parenthesized_expression && argument->exps[0]->is(NodeKind::Nop);
    if (crystal_format_unwrap_call_arg(node->args.size(), static_cast<CrystalTokenKind>(tok_->type),
                                      node->has_named_args, node->block_arg || node->block,
                                      parenthesized_expression, empty_expression)) {
        skip_space();
        node->args[0] = argument->exps[0];
    }

    struct Context {
        Formatter& formatter;
        Node* node;
        int indent;
    } context{*this, node, base_indent};
    const CrystalCallArgsLayoutOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.slash_is_regex();
            formatter.next_token();
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline();
            formatter.check(Tok::OP_RPAREN);
            formatter.next_token();
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data) { return static_cast<Context*>(data)->formatter.skip_space(); },
        [](void* data, bool parenthesized) {
            auto& ctx = *static_cast<Context*>(data);
            const auto [newline, comment, unused] = ctx.formatter.format_call_args(ctx.node, parenthesized, ctx.indent);
            (void)unused;
            return CrystalFormatArgsResult{newline, comment};
        },
        [](void* data, bool newline) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.indent_at(ctx.indent + 2, [&] { formatter.skip_space_or_newline(true, newline); });
        },
    };
    const bool remove_empty = (obj || special_call) && !has_args && !node->block_arg && !node->block;
    auto layout = crystal_format_call_args_layout(remove_empty, has_args || node->block_arg,
                                                  passed_backslash_newline, &ops, &context);
    if (layout.ended) return false;
    if (Node* block = node->block) {
        context.node = block;
        const CrystalCallBlockOps block_ops{
            ops.token,
            [](const void* data) { return static_cast<const Context*>(data)->formatter.wrote_newline_; },
            [](void* data, bool newline) {
                auto& formatter = static_cast<Context*>(data)->formatter;
                if (newline) formatter.next_token_skip_space_or_newline();
                else formatter.next_token();
            },
            [](void* data, bool newline) {
                auto& formatter = static_cast<Context*>(data)->formatter;
                if (newline) formatter.skip_space_or_newline();
                else formatter.skip_space();
            },
            [](void* data, int indent) { return static_cast<Context*>(data)->formatter.skip_space_at(indent, true); },
            ops.write,
            [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
            [](void* data, int column) {
                auto& formatter = static_cast<Context*>(data)->formatter;
                if (column < 0) formatter.write_indent();
                else formatter.write_indent(column);
            },
            [](void* data, int column, bool needs_space) {
                auto& ctx = *static_cast<Context*>(data);
                ctx.formatter.indent_at(column, [&] { ctx.formatter.format_block(ctx.node, needs_space); });
            },
        };
        if (crystal_format_call_block(&layout, has_args, base_indent, &block_ops, &context)) return false;
    }
    finish_args(layout.parenthesized, layout.newlines, layout.ends_with_newline, layout.comment, base_indent);
    return false;
}

bool Formatter::format_setter(Node* node, int indent, Tok index) {
    struct Context {
        Formatter& formatter;
        Node* call;
        int indent;
        Node* value;
    } context{*this, node, indent, nullptr};
    const CrystalSetterOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data, bool skip_space, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.next_token_skip_space_or_newline();
            else if (skip_space) formatter.next_token_skip_space();
            else formatter.next_token();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.slash_is_regex(); },
        [](void* data, bool indexed) {
            auto& ctx = *static_cast<Context*>(data);
            if (indexed) {
                ctx.value = Last(ctx.call->args);
                ctx.call->args.pop_back();
            }
            ctx.formatter.format_call_args(ctx.call, true, ctx.indent);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept_assign_value_after_equals(ctx.value ? ctx.value : Last(ctx.call->args));
        },
    };
    crystal_format_setter(static_cast<CrystalTokenKind>(index), &ops, &context);
    return false;
}

std::tuple<bool, bool, int> Formatter::format_call_args(Node *node, bool has_parentheses, int base_indent) {
    return indent_at(base_indent, [&] {
        return format_args(node->args, has_parentheses, node->has_named_args ? &node->named_args : nullptr,
                           node->block_arg, indent_ + 2);
    });
}

std::tuple<bool, bool, int> Formatter::format_args(const std::vector<Node *> &args, bool has_parentheses,
                                                   const std::vector<Node *> *named_args, Node *block_arg,
                                                   int needed_indent, bool do_consume_newlines) {
    (void)has_parentheses;
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& args;
        const std::vector<Node*>* named;
        Node* block;
    } context{*this, args, named_args, block_arg};
    static constexpr CrystalCallArgsOps ops{
        [](void* data, int indent, bool consume) {
            auto& state = *static_cast<Context*>(data);
            const auto [newlines, comment, final_indent] = state.formatter.format_args_simple(state.args, indent, consume);
            return CrystalCallArgsResult{newlines, comment, final_indent};
        },
        [](void* data, int indent) {
            auto& state = *static_cast<Context*>(data);
            const auto [newlines, comment, final_indent] = state.formatter.format_named_args(state.args, *state.named, indent);
            return CrystalCallArgsResult{newlines, comment, final_indent};
        },
        [](void* data, int indent) {
            auto& state = *static_cast<Context*>(data);
            return state.formatter.format_block_arg(state.block, indent);
        },
    };
    ++inside_call_or_assign_;
    const auto result = crystal_format_call_arguments(!args.empty(), named_args != nullptr, block_arg != nullptr,
                                                      needed_indent, do_consume_newlines, &ops, &context);
    --inside_call_or_assign_;
    return {result.newlines, result.comment, result.indent};
}

std::tuple<bool, bool, int> Formatter::format_args_simple(const std::vector<Node *> &args, int needed_indent,
                                                          bool do_consume_newlines) {
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& args;
    } context{*this, args};
    static constexpr CrystalFormatArgsOps ops{
        [](const void* data) {
            const auto& formatter = static_cast<const Context*>(data)->formatter;
            return CrystalFormatArgsState{static_cast<CrystalTokenKind>(formatter.tok_->type),
                formatter.tok_->passed_backslash_newline, formatter.last_is_heredoc_};
        },
        [](void* data, CrystalFormatArgsAction action, int indent) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            switch (action) {
            case CRYSTAL_ARGS_CONSUME_NEWLINES:
                formatter.indent_at(indent, [&] { formatter.consume_newlines(); });
                break;
            case CRYSTAL_ARGS_ADVANCE_LINE:
                formatter.indent_at(indent, [&] { formatter.next_token_skip_space_or_newline(); });
                break;
            case CRYSTAL_ARGS_SKIP_NEWLINES: formatter.skip_space_or_newline(); break;
            case CRYSTAL_ARGS_WRITE_LINE: formatter.write_line(); break;
            case CRYSTAL_ARGS_WRITE_INDENT: formatter.write_indent(); break;
            case CRYSTAL_ARGS_SKIP_SPACE: formatter.skip_space(); break;
            case CRYSTAL_ARGS_WRITE_COMMA:
                formatter.slash_is_regex();
                formatter.write_token(Tok::OP_COMMA);
                break;
            case CRYSTAL_ARGS_WRITE_SPACE: formatter.write(" "); break;
            }
        },
        [](void* data, size_t index, bool new_line, int indent) {
            auto& state = *static_cast<Context*>(data);
            if (new_line) state.formatter.write_indent(indent, state.args[index]);
            else state.formatter.indent_node(state.formatter.indent_, state.args[index]);
        },
        [](void* data, int indent) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            const bool comment = formatter.skip_space_at(indent);
            if (comment) formatter.write_indent(indent);
            return comment;
        },
    };
    const auto result = crystal_format_positional_args(args.size(), needed_indent, do_consume_newlines, &ops, &context);
    return {result.newlines, result.comment, needed_indent};
}

std::tuple<bool, bool, int> Formatter::format_named_args(const std::vector<Node *> &args,
                                                         const std::vector<Node *> &named_args, int needed_indent) {
    format_argument_separator(true, !args.empty(), needed_indent);
    return format_args(named_args, false, nullptr, nullptr, needed_indent, true);
}

bool Formatter::format_argument_separator(bool named, bool positional, int indent) {
    static constexpr CrystalExtraArgOps ops{
        [](const void* data) {
            const auto& formatter = *static_cast<const Formatter*>(data);
            return CrystalFormatArgsState{static_cast<CrystalTokenKind>(formatter.tok_->type),
                formatter.tok_->passed_backslash_newline, formatter.last_is_heredoc_};
        },
        [](void* data, CrystalExtraArgAction action, int column) {
            auto& formatter = *static_cast<Formatter*>(data);
            switch (action) {
            case CRYSTAL_ARG_TOKEN_COMMA: formatter.write_token(Tok::OP_COMMA); break;
            case CRYSTAL_ARG_RAW_COMMA: formatter.write(","); break;
            case CRYSTAL_ARG_TOKEN_AMP: formatter.write_token(Tok::OP_AMP); break;
            case CRYSTAL_ARG_LINE: formatter.write_line(); break;
            case CRYSTAL_ARG_INDENT: formatter.write_indent(column); break;
            case CRYSTAL_ARG_SPACE: formatter.write(" "); break;
            case CRYSTAL_ARG_SKIP_NEWLINES: formatter.skip_space_or_newline(); break;
            case CRYSTAL_ARG_ADVANCE_SPACE: formatter.next_token_skip_space(); break;
            }
        },
        [](void* data, int column) { return static_cast<Formatter*>(data)->skip_space_at(column); },
    };
    if (!named) return crystal_format_block_separator(indent, &ops, this);
    crystal_format_named_separator(positional, indent, &ops, this);
    return false;
}

bool Formatter::format_block_arg(Node* block_arg, int needed_indent) {
    const bool has_newlines = format_argument_separator(false, false, needed_indent);
    accept(block_arg);
    return has_newlines;
}

void Formatter::finish_args(bool has_parentheses, bool has_newlines, bool ends_with_newline, bool found_comment,
                            int column) {
    if (!has_parentheses) return;
    static constexpr CrystalCloseArgsOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type);
        },
        [](const void* data) { return static_cast<const Formatter*>(data)->wrote_newline_; },
        [](void* data, CrystalCloseArgsAction action, int indent) {
            auto& formatter = *static_cast<Formatter*>(data);
            switch (action) {
            case CRYSTAL_CLOSE_ADVANCE: formatter.next_token(); break;
            case CRYSTAL_CLOSE_COMMA: formatter.write(","); break;
            case CRYSTAL_CLOSE_LINE: formatter.write_line(); break;
            case CRYSTAL_CLOSE_INDENT: formatter.write_indent(indent); break;
            case CRYSTAL_CLOSE_CHECK: formatter.check(Tok::OP_RPAREN); break;
            case CRYSTAL_CLOSE_PAREN: formatter.write(")"); break;
            }
        },
        [](void* data, int indent, bool comma) {
            auto& formatter = *static_cast<Formatter*>(data);
            return comma ? formatter.skip_space_at(indent, true) : formatter.skip_space_or_newline_at(indent);
        },
    };
    crystal_format_close_arguments(column, has_newlines, ends_with_newline, found_comment, &ops, this);
}

void Formatter::format_parenthesized_args(const std::vector<Node *> &args, const std::vector<Node *> *named_args) {
    write("(");
    next_token_skip_space();
    auto [has_newlines, found_comment, unused] = format_args(args, true, named_args, nullptr, indent_ + 2);
    (void)unused;
    skip_space();
    bool ends_with_newline = false;
    if (tok_->type == Tok::NEWLINE) {
        ends_with_newline = true;
        next_token();
    }
    skip_space_or_newline();
    finish_args(true, has_newlines, ends_with_newline, found_comment, indent_);
}

bool Formatter::visit_named_argument(Node *node) {
    format_named_argument_name(node->name);
    skip_space_or_newline();
    write_token(Tok::OP_COLON, " ");

    slash_is_regex();

    skip_space_or_newline();
    accept(node->value_node);

    return false;
}

// --- blocks --------------------------------------------------------------------------------

void Formatter::format_block(Node *node, bool needs_space) {
    const int old_inside_call_or_assign = inside_call_or_assign_;
    inside_call_or_assign_ = 0;
    struct Context {
        Formatter& formatter;
        Node* node;
        Node* body = nullptr;
    } context{*this, node};
    const CrystalBlockLayoutOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->keyword(Keyword::DO); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token(); },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool after_comment) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (after_comment) {
                formatter.indent_ += 2;
                formatter.write_indent();
            } else {
                formatter.write(" ");
            }
            formatter.write("do");
            formatter.next_token();
            formatter.skip_space_at(formatter.indent_ + 2);
            Node* body = formatter.format_block_args(ctx.node->exps, ctx.node);
            const int old_indent = formatter.implicit_exception_handler_indent_;
            formatter.implicit_exception_handler_indent_ = formatter.indent_;
            formatter.format_nested_with_end(body);
            formatter.implicit_exception_handler_indent_ = old_indent;
            formatter.indent_ -= 2;
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.write(" {");
            formatter.next_token_skip_space();
            ctx.body = formatter.format_block_args(ctx.node->exps, ctx.node);
            if (formatter.tok_->type == Tok::OP_SEMICOLON) formatter.next_token_skip_space_or_newline();
            return ctx.body->is(NodeKind::Nop);
        },
        [](void* data, bool nested) {
            auto& ctx = *static_cast<Context*>(data);
            if (nested) ctx.formatter.format_nested(ctx.body);
            else ctx.formatter.accept(ctx.body);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_token(Tok::OP_RCURLY); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.write_token(Tok::OP_AMP);
            formatter.skip_space_or_newline();
            formatter.write(".");
            formatter.lexer_.wants_def_or_macro_name_ = true;
            formatter.next_token_skip_space_or_newline();
            formatter.lexer_.wants_def_or_macro_name_ = false;

            Node *body = ctx.node->body;
            switch (body->kind) {
                case NodeKind::Call:
                    formatter.clear_object(body);
                    formatter.indent_node(formatter.indent_, body);
                    break;
                case NodeKind::IsA:
                    if (body->obj->is(NodeKind::Var)) {
                        Node *call = body->nil_check ? formatter.new_call(nullptr, "nil?")
                                                     : formatter.new_call(nullptr, "is_a?", {body->right});
                        formatter.accept(call);
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                case NodeKind::RespondsTo:
                    if (body->obj->is(NodeKind::Var)) {
                        Node *sym = formatter.make(NodeKind::SymbolLiteral);
                        sym->value = body->name;
                        formatter.accept(formatter.new_call(nullptr, "responds_to?", {sym}));
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                case NodeKind::Cast:
                    if (body->obj->is(NodeKind::Var)) {
                        formatter.accept(formatter.new_call(nullptr, "as", {body->right}));
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                case NodeKind::NilableCast:
                    if (body->obj->is(NodeKind::Var)) {
                        formatter.accept(formatter.new_call(nullptr, "as?", {body->right}));
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                case NodeKind::ReadInstanceVar:
                    if (body->obj->is(NodeKind::Var)) {
                        formatter.accept(formatter.new_call(nullptr, body->name));
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                case NodeKind::Not:
                    if (body->exp->is(NodeKind::Var)) {
                        formatter.accept(formatter.new_call(nullptr, "!"));
                    } else {
                        formatter.clear_object(body);
                        formatter.accept(body);
                    }
                    break;
                default:
                    throw FormatBug(std::string("BUG: unexpected node for &. argument, not ") +
                                    crystal::NodeKindName(body->kind));
            }
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_indent(); },
    };
    crystal_format_block_layout(needs_space, &indent_, &ops, &context);

    inside_call_or_assign_ = old_inside_call_or_assign;
}

void Formatter::clear_object(Node *node) {
    if (!node) return;
    switch (node->kind) {
        case NodeKind::Call:
            if (node->obj && node->obj->is(NodeKind::Var)) {
                node->obj = nullptr;
            } else {
                clear_object(node->obj);
            }
            break;
        case NodeKind::IsA:
        case NodeKind::RespondsTo:
        case NodeKind::Cast:
        case NodeKind::NilableCast:
            if (node->obj && node->obj->is(NodeKind::Var)) {
                node->obj = nop();
            } else {
                clear_object(node->obj);
            }
            break;
        case NodeKind::Not:
            if (node->exp && node->exp->is(NodeKind::Var)) {
                node->exp = nop();
            } else {
                clear_object(node->exp);
            }
            break;
        default:
            break;
    }
}

Node *Formatter::format_block_args(const std::vector<Node *> &args, Node *node) {
    const CrystalBlockArgsOps ops{
        [](const void* data) { return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type); },
        [](void* data, CrystalTokenKind token, bool leading_space) {
            auto& formatter = *static_cast<Formatter*>(data);
            if (leading_space) formatter.write_token(" ", static_cast<Tok>(token));
            else formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
        [](void* data) {
            auto& formatter = *static_cast<Formatter*>(data);
            formatter.write(formatter.tok_->value_s());
        },
        [](void* data, bool newline) {
            auto& formatter = *static_cast<Formatter*>(data);
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token();
        },
        [](void* data, bool newline) {
            auto& formatter = *static_cast<Formatter*>(data);
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
    };
    if (!crystal_format_block_args(args.size(), &ops, this))
        throw FormatBug(std::string("BUG: unexpected token ") + crystal::TokName(tok_->type));
    return node->body;
}

Node *Formatter::remove_to_skip(Node *node, int to_skip) {
    if (to_skip <= 0) return node->body;
    Node *body = node->body;
    if (body->is(NodeKind::ExceptionHandler) && body->implicit) {
        Node *sub_body = remove_to_skip(body, to_skip);
        body->body = sub_body;
        return body;
    }

    if (body->is(NodeKind::Expressions)) {
        if (static_cast<size_t>(to_skip) > body->exps.size()) throw FormatBug("Index out of bounds");
        body->exps.erase(body->exps.begin(), body->exps.begin() + to_skip);
        switch (body->exps.size()) {
            case 0:
                return nop();
            case 1:
                return body->exps.front();
            default:
                return body;
        }
    }
    return nop();
}

// --- operators and assignments -------------------------------------------------------------

bool Formatter::format_binary(Node *node, Tok token, Tok alternative) {
    struct Context {
        Formatter& formatter;
        Node& binary;
    } context{*this, *node};
    static constexpr CrystalBinaryLayoutOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data) {
            const auto& formatter = static_cast<const Context*>(data)->formatter;
            return CrystalBinaryIndent{formatter.indent_, formatter.inside_call_or_assign_ != 0,
                                       formatter.inside_cond_ != 0};
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.accept(state.binary.left);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, CrystalTokenKind alternative_token) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.write(" ");
            formatter.write(static_cast<Tok>(alternative_token));
            formatter.write(" ");
            formatter.next_token_skip_space();
            Node* right = state.binary.right;
            if (right->is(NodeKind::Assign)) {
                formatter.accept_assign_value(right->value_node);
            } else if (right->is(NodeKind::Call)) {
                formatter.accept_assign_value(Last(right->args));
            } else {
                throw FormatBug("BUG: expected Assign or Call after op assign");
            }
        },
        [](void* data, CrystalTokenKind operator_token) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_token(" ", static_cast<Tok>(operator_token));
            return formatter.skip_space();
        },
        [](void* data, bool multiline, int indent) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            if (multiline) {
                formatter.indent_at(indent, [&] {
                    formatter.skip_space_write_line();
                    formatter.skip_space_or_newline();
                });
                formatter.write_indent(indent, state.binary.right);
            } else {
                formatter.write(" ");
                formatter.accept(state.binary.right);
            }
        },
    };
    crystal_format_binary_layout(static_cast<CrystalTokenKind>(token), static_cast<CrystalTokenKind>(alternative),
                                 column_, &ops, &context);
    return false;
}

bool Formatter::visit_not(Node *node) {
    if (tok_->type == Tok::OP_BANG) {
        write_token(Tok::OP_BANG);
        skip_space_or_newline();
        accept(node->exp);
    } else {
        // Can be `exp.!`
        accept(node->exp);
        skip_space_or_newline();
        write_token(Tok::OP_PERIOD);
        skip_space_or_newline();
        write_token(Tok::OP_BANG);
    }
    return false;
}

bool Formatter::visit_assign(Node *node) {
    Node *target = node->target;
    if (target->is(NodeKind::Var)) declare_var(target->name);

    accept(target);
    skip_space_or_newline();

    const bool check_align = check_assign_length(node->target);
    slash_is_regex();
    write_token(" ", Tok::OP_EQ);
    skip_space(false, false);
    accept_assign_value_after_equals(node->value_node, check_align);

    return false;
}

bool Formatter::visit_op_assign(Node *node) {
    accept(node->target);
    skip_space_or_newline();

    slash_is_regex();
    write(" ");
    write(node->value);
    write("=");
    next_token_skip_space();
    accept_assign_value_after_equals(node->value_node);

    return false;
}

void Formatter::accept_assign_value_after_equals(Node* value, bool check_align) {
    format_assignment_value(value, true, check_align);
}

void Formatter::accept_assign_value(Node* value, bool check_align) {
    format_assignment_value(value, false, check_align);
}

void Formatter::format_assignment_value(Node* value, bool after_equals, bool check_align) {
    struct Context {
        Formatter& formatter;
        Node* value;
    } context{*this, value};
    static constexpr CrystalAssignLayoutOps ops{
        [](const void* data) {
            const auto& formatter = static_cast<const Context*>(data)->formatter;
            const auto& token = *formatter.tok_;
            CrystalKeyword keyword = CRYSTAL_KW_None;
            if (token.keyword(Keyword::IF)) keyword = CRYSTAL_KW_IF;
            else if (token.keyword(Keyword::CASE)) keyword = CRYSTAL_KW_CASE;
            return CrystalAssignLayoutState{static_cast<CrystalTokenKind>(token.type), keyword, formatter.column_};
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write(" "); },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.next_token_skip_space_or_newline();
            formatter.write_line();
            formatter.write_indent(formatter.indent_ + 2, state.value);
        },
        [](void* data, bool align_to_column) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            if (align_to_column) formatter.indent_node(formatter.column_, state.value);
            else formatter.inside_call_or_assign([&] { formatter.accept(state.value); });
        },
        [](void* data, int column) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.check_assign_align(column, state.value);
        },
    };
    crystal_format_assignment_value(static_cast<CrystalNodeKind>(value->kind), after_equals, check_align, &ops, &context);
}

bool Formatter::check_assign_length(Node *exp) {
    int gap;
    if (!has_assign_length_ || !crystal_format_assignment_gap(this, assign_length(exp), &gap)) return false;
    for (int i = 0; i < gap; ++i) write(" ");
    return true;
}

void Formatter::check_assign_align(int before_column, Node *exp) {
    if (exp->is(NodeKind::NumberLiteral)) add_align(assign_infos_, AlignInfo{0, line_, before_column, column_, column_, true});
}

// --- type definitions ----------------------------------------------------------------------

bool Formatter::visit_visibility_modifier(Node *node) {
    switch (node->modifier) {
        case crystal::Visibility::Private:
            write_keyword(Keyword::PRIVATE, " ");
            break;
        case crystal::Visibility::Protected:
            write_keyword(Keyword::PROTECTED, " ");
            break;
        case crystal::Visibility::Public:
            // no keyword needed
            break;
    }
    accept(node->exp);
    return false;
}

bool Formatter::visit_module_def(Node *node) {
    return format_declaration(node, Keyword::MODULE, nullptr, nullptr);
}

bool Formatter::visit_annotation_def(Node *node) {
    write_keyword(Keyword::ANNOTATION, " ");

    accept(node->name_node);

    skip_space_at(indent_ + 2);

    const CrystalAnnotationEndOps ops{
        [](void* data, bool semicolon) {
            auto& formatter = *static_cast<Formatter*>(data);
            if (semicolon) formatter.skip_semicolon_or_space_or_newline();
            else formatter.skip_space_or_newline();
        },
        [](void* data) { static_cast<Formatter*>(data)->check_end(); },
        [](void* data) {
            auto& formatter = *static_cast<Formatter*>(data);
            formatter.write_line();
            formatter.write_indent();
        },
        [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
    };
    crystal_format_annotation_end(static_cast<CrystalTokenKind>(tok_->type), &ops, this);

    next_token();
    return false;
}

bool Formatter::visit_class_def(Node *node) {
    return format_declaration(node, Keyword::CLASS, node->superclass, nullptr);
}

void Formatter::format_type_vars(Node *node) {
    if (!node->has_names) return;
    struct Context {
        Formatter& formatter;
        const Node& node;
    } context{*this, *node};
    const CrystalTypeVarsOps ops{
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write(ctx.node.names[index]);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write(", "); },
    };
    crystal_format_type_vars(node->names.size(), node->splat_index, &ops, &context);
}

bool Formatter::visit_c_struct_or_union_def(Node *node) {
    return format_declaration(node, Keyword::STRUCT, nullptr, &inside_struct_or_union);
}

bool Formatter::visit_lib_def(Node *node) {
    return format_declaration(node, Keyword::LIB, nullptr, &inside_lib);
}

bool Formatter::visit_enum_def(Node *node) {
    return format_declaration(node, Keyword::ENUM, node->restriction, &inside_enum);
}

bool Formatter::format_declaration(Node *node, Keyword keyword, Node *base, int *depth) {
    struct Context {
        Formatter& formatter;
        Node* node;
        Node* base;
        bool is_enum;
    } context{*this, node, base, keyword == Keyword::ENUM};
    const CrystalDeclarationOps ops{
        [](void* data, CrystalKeyword spelling) {
            static_cast<Context*>(data)->formatter.write_keyword(static_cast<Keyword>(spelling), " ");
        },
        [](void* data, bool foreign) {
            auto& ctx = *static_cast<Context*>(data);
            if (foreign) {
                ctx.formatter.write(ctx.node->name);
                ctx.formatter.next_token();
            } else {
                ctx.formatter.accept(ctx.node->name_node);
            }
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_type_vars(ctx.node);
        },
        [](void* data, CrystalTokenKind separator) {
            auto& ctx = *static_cast<Context*>(data);
            if (separator == CRYSTAL_TOK_OP_COLON) ctx.formatter.skip_space();
            else ctx.formatter.skip_space_or_newline();
            ctx.formatter.write_token(" ", static_cast<Tok>(separator), " ");
            ctx.formatter.skip_space_or_newline();
            ctx.formatter.accept(ctx.base);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.format_nested_with_end(ctx.is_enum ? formatter.expressions_from(ctx.node->exps)
                                                         : ctx.node->body);
        },
    };
    const bool special = keyword == Keyword::STRUCT ? node->is_union : node->is_struct;
    crystal_format_declaration(static_cast<CrystalKeyword>(keyword), node->is_abstract, special, base != nullptr,
                               depth, &ops, &context);
    return false;
}

bool Formatter::visit_type_declaration(Node *node) {
    accept(node->var);
    skip_space_or_newline();

    struct Context {
        Formatter& formatter;
        Node& node;
    } context{*this, *node};
    const CrystalTypeDeclarationOps ops{
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space_or_newline(); },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool value) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(value ? ctx.node.value_node : ctx.node.declared_type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space(); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token(); },
    };
    crystal_format_type_declaration(static_cast<CrystalTokenKind>(tok_->type), node->value_node != nullptr,
                                    &exp_needs_indent_, &ops, &context);
    return false;
}

bool Formatter::visit_uninitialized_var(Node *node) {
    Node *var = node->var;

    if (var->is(NodeKind::Var)) declare_var(var->name);

    return format_type_binding(node, Keyword::UNINITIALIZED, node->declared_type);
}

// --- control expressions -----------------------------------------------------------------

bool Formatter::format_control_expression(Node *node, Keyword keyword) {
    write_keyword(keyword);

    struct Context {
        Formatter& formatter;
        Node* expression;
    } context{*this, node->exp};
    static constexpr CrystalControlLayoutOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write("(");
            formatter.next_token_skip_space_or_newline();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write(" "); },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space(); },
        [](void* data) { return static_cast<Context*>(data)->formatter.opening_curly_brace_count(); },
        [](const void* data, const void** first) {
            const auto& expression = *static_cast<const Node*>(data);
            if (!expression.is(NodeKind::TupleLiteral)) return false;
            *first = expression.exps.empty() ? nullptr : expression.exps.front();
            return true;
        },
        [](void* data, bool argument_list, bool parenthesized) {
            auto& state = *static_cast<Context*>(data);
            if (argument_list) state.formatter.format_args(state.expression->exps, parenthesized);
            else state.formatter.indent_node(state.formatter.indent_, state.expression);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_token(Tok::OP_RPAREN); },
    };
    crystal_format_control_layout(node->exp, &ops, &context);
    return false;
}

int Formatter::opening_curly_brace_count() {
    int count = 0;
    lexer_.lookahead(
        [&] {
            while (lexer_.token().type == Tok::OP_LCURLY) {
                count++;
                lexer_.next_token_skip_space_or_newline();
            }
            return false;
        },
        true);
    return count;
}

bool Formatter::visit_yield(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& node;
    } context{*this, *node};
    static constexpr CrystalYieldLayoutOps ops{
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.write_keyword(Keyword::WITH, " ");
            state.formatter.accept(state.node.scope);
            state.formatter.skip_space_or_newline();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_keyword(Keyword::YIELD); },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.format_parenthesized_args(state.node.exps);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write(" "); },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.skip_space();
            state.formatter.format_args(state.node.exps, false);
        },
    };
    crystal_format_yield_layout(node->scope != nullptr, !node->exps.empty(), &ops, &context);
    return false;
}

bool Formatter::visit_case(Node *node) {
    struct Context {
        Formatter& formatter;
        Node* node;
    } context{*this, node};
    static constexpr CrystalCaseLayoutOps ops{
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.slash_is_regex();
            formatter.write_keyword(Keyword::CASE);
            formatter.skip_space();
            if (state.node->cond) {
                formatter.write(" ");
                formatter.accept(state.node->cond);
            }
            formatter.skip_space_write_line();
        },
        [](const void* data, size_t index) {
            const auto* arm = static_cast<const Context*>(data)->node->exps[index];
            return arm->exps.size() == 1 && arm->exps.front()->is(NodeKind::NumberLiteral);
        },
        [](void* data, size_t index, bool numeric) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.format_when(state.node, state.node->exps[index], numeric);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline_at(formatter.indent_ + 2);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_indent();
            formatter.write_keyword(Keyword::ELSE);
            return formatter.skip_space_at(formatter.indent_ + 2);
        },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.format_nested(state.node->else_);
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            while (formatter.tok_->type == Tok::OP_SEMICOLON) formatter.next_token_skip_space();
            const int column = formatter.column_;
            add_align(formatter.when_infos_, AlignInfo{Id(state.node), formatter.line_, column, column, column, false});
            formatter.write(" ");
            formatter.accept(state.node->else_);
            const bool newline = formatter.wrote_newline_;
            if (!formatter.skip_space_or_newline() && !newline) formatter.write_line();
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.check_end();
            formatter.write_indent();
            formatter.write("end");
            formatter.next_token();
        },
    };
    crystal_format_case_layout(node->exps.size(), node->else_ != nullptr, &ops, &context);
    return false;
}

bool Formatter::format_when(Node *case_node, Node *node, bool align_number) {
    skip_space_or_newline();

    slash_is_regex();
    write_indent();
    write_keyword(node->exhaustive ? Keyword::IN : Keyword::WHEN, " ");
    const int base_indent = column_;
    const int when_start_line = line_;
    const int when_start_column = column_;
    struct Context {
        Formatter& formatter;
        Node& arm;
        int column;
    } context{*this, *node, base_indent};
    static constexpr CrystalWhenConditionsOps ops{
        [](void* data, size_t index, bool indent) {
            auto& state = *static_cast<Context*>(data);
            if (indent) state.formatter.write_indent(state.column);
            state.formatter.accept(state.arm.exps[index]);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline();
            return static_cast<CrystalTokenKind>(formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(",");
            formatter.slash_is_regex();
            formatter.next_token();
        },
        [](void* data) { return static_cast<Context*>(data)->formatter.skip_space(); },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data) { static_cast<Context*>(data)->formatter.write(" "); },
    };
    crystal_format_when_conditions(node->exps.size(), &ops, &context);
    const int when_column_middle = column_;
    indent2([&] { skip_space(); });
    struct BodyContext {
        Formatter& formatter;
        Node* case_node;
        Node* arm;
        int start_column, middle_column;
        bool numeric;
        std::string separator;
    } body{*this, case_node, node, when_start_column, when_column_middle, align_number, {}};
    static constexpr CrystalWhenBodyOps body_ops{
        [](const void* data) {
            const auto& formatter = static_cast<const BodyContext*>(data)->formatter;
            const auto& token = *formatter.tok_;
            const CrystalKeyword keyword = token.keyword(Keyword::THEN) ? CRYSTAL_KW_THEN : CRYSTAL_KW_None;
            return CrystalWhenBodyState{static_cast<CrystalTokenKind>(token.type), keyword, formatter.line_,
                                        formatter.column_, formatter.wrote_newline_};
        },
        [](void* data, bool semicolon) {
            auto& state = *static_cast<BodyContext*>(data);
            state.separator = state.formatter.tok_->to_s();
            state.formatter.slash_is_regex();
            if (semicolon) state.formatter.skip_semicolon_or_space();
            else state.formatter.next_token_skip_space();
        },
        [](void* data) {
            auto& state = *static_cast<BodyContext*>(data);
            if (state.separator == "then") state.formatter.write(" ");
            state.formatter.write(state.separator);
            state.formatter.write(" ");
        },
        [](void* data, bool nested) {
            auto& state = *static_cast<BodyContext*>(data);
            if (nested) state.formatter.format_nested(state.arm->body, state.formatter.indent_);
            else state.formatter.accept(state.arm->body);
        },
        [](void* data, int column) {
            auto& state = *static_cast<BodyContext*>(data);
            add_align(state.formatter.when_infos_, AlignInfo{Id(state.case_node), state.formatter.line_,
                state.start_column, state.middle_column, column, state.numeric});
        },
        [](void* data) { return static_cast<BodyContext*>(data)->formatter.skip_space(); },
        [](void* data) { static_cast<BodyContext*>(data)->formatter.write_line(); },
    };
    crystal_format_when_body(when_start_line, &body_ops, &body);

    return false;
}

bool Formatter::visit_select(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& node;
    } context{*this, *node};
    static constexpr CrystalSelectLayoutOps ops{
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.slash_is_regex();
            formatter.write_keyword(Keyword::SELECT);
            formatter.skip_space_write_line();
            formatter.skip_space_or_newline();
        },
        [](void* data, size_t index) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.write_indent();
            formatter.write_keyword(Keyword::WHEN);
            formatter.skip_space_or_newline_at(formatter.indent_ + 2);
            formatter.write(" ");
            formatter.accept(state.node.exps[index]->exps.at(0));
            return formatter.skip_space_at(formatter.indent_ + 2);
        },
        [](const void* data) {
            const auto& formatter = static_cast<const Context*>(data)->formatter;
            const auto& token = *formatter.tok_;
            const CrystalKeyword keyword = token.keyword(Keyword::THEN) ? CRYSTAL_KW_THEN : CRYSTAL_KW_None;
            return CrystalAssignLayoutState{static_cast<CrystalTokenKind>(token.type), keyword, formatter.column_};
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.next_token();
            formatter.skip_space_at(formatter.indent_ + 2);
        },
        [](void* data, bool then_keyword) {
            static_cast<Context*>(data)->formatter.write(then_keyword ? " then " : "; ");
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline_at(formatter.indent_ + 2);
        },
        [](void* data, size_t index, bool nested) {
            auto& state = *static_cast<Context*>(data);
            auto* body = state.node.exps[index]->body;
            if (nested) state.formatter.format_nested(body);
            else state.formatter.accept(body);
        },
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.write_indent();
            formatter.write_keyword(Keyword::ELSE);
            if (!formatter.skip_space_at(formatter.indent_ + 2)) formatter.write_line();
            formatter.skip_space_or_newline_at(formatter.indent_ + 2);
            formatter.format_nested(state.node.else_);
            formatter.skip_space_or_newline_at(formatter.indent_ + 2);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_indent();
            formatter.write_keyword(Keyword::END);
        },
    };
    crystal_format_select_layout(node->exps.size(), node->else_ != nullptr, &ops, &context);
    return false;
}

bool Formatter::visit_annotation(Node *node) {
    write_token(Tok::OP_AT_LSQUARE);
    skip_space_or_newline();

    accept(node->name_node);
    skip_space_or_newline();

    if (tok_->type == Tok::OP_LPAREN) {
        const bool has_args = !node->args.empty() || node->has_named_args;
        if (has_args) {
            format_parenthesized_args(node->args, node->has_named_args ? &node->named_args : nullptr);
        } else {
            next_token_skip_space_or_newline();
            check(Tok::OP_RPAREN);
            next_token();
        }
    }

    skip_space_or_newline();
    write_token(Tok::OP_RSQUARE);

    return false;
}

bool Formatter::visit_multi_assign(Node *node) {
    const std::vector<Node *> &targets = node->exps;
    for (size_t i = 0; i < targets.size(); i++) {
        Node *target = targets[i];
        if (target->is(NodeKind::Var)) declare_var(target->name);

        accept(target);
        skip_space_or_newline();
        if (tok_->type == Tok::OP_COMMA) {
            if (!last_p(i, targets)) write(", ");
            next_token_skip_space_or_newline();
        }
    }

    write_token(" ", Tok::OP_EQ);
    skip_space();
    if (tok_->type == Tok::NEWLINE) {
        next_token_skip_space_or_newline();
        write_line();
        if (node->exps2.size() == 1) {
            write_indent(indent_ + 2, node->exps2.front());
            return false;
        }
        write_indent(indent_ + 2);
    } else {
        write(" ");
    }
    format_multi_assign_values(node->exps2);

    return false;
}

void Formatter::format_multi_assign_values(const std::vector<Node *> &values) {
    if (values.size() == 1) {
        accept_assign_value(values.front());
        return;
    }
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& values;
    } context{*this, values};
    static constexpr CrystalMultiValueOps ops{
        [](void* data, size_t index) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.accept(state.values[index]);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline();
            return static_cast<CrystalTokenKind>(formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(", ");
            formatter.next_token_skip_space_or_newline();
        },
    };
    indent_at(column_, [&] { crystal_format_multi_values(values.size(), &ops, &context); });
}

bool Formatter::visit_exception_handler(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& handler;
    } context{*this, *node};
    static constexpr CrystalExceptionLayoutOps ops{
        [](const void* data) -> CrystalKeyword {
            const auto& token = *static_cast<const Context*>(data)->formatter.tok_;
            if (token.type == Tok::IDENT && token.vkind == crystal::TokValue::Keyword) {
                return static_cast<CrystalKeyword>(token.kw);
            }
            return CRYSTAL_KW_None;
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->passed_backslash_newline; },
        [](void* data, bool implicit, bool suffix) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            const int column = formatter.indent_;
            if (implicit || suffix) {
                formatter.accept(state.handler.body);
                if (implicit) {
                    if (!formatter.skip_space_or_newline(true)) formatter.write_line();
                    return formatter.implicit_exception_handler_indent_;
                }
            } else {
                formatter.write_keyword(Keyword::BEGIN);
                formatter.format_nested(state.handler.body, column);
            }
            return column;
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_keyword(Keyword::BEGIN);
            formatter.skip_space_or_newline();
            formatter.write(" ");
        },
        [](void* data, bool continuation) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space();
            if (!continuation) formatter.write(" ");
        },
        [](void* data, CrystalKeyword keyword) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            if (keyword != CRYSTAL_KW_RESCUE && keyword != CRYSTAL_KW_ENSURE) {
                throw FormatBug("expected 'rescue' or 'ensure'");
            }
            formatter.write_keyword(static_cast<Keyword>(keyword));
            formatter.write(" ");
            formatter.next_token_skip_space_or_newline();
            if (keyword == CRYSTAL_KW_RESCUE) {
                if (!state.handler.has_exps || state.handler.exps.empty()) throw FormatBug("Nil assertion failed");
                formatter.accept(state.handler.exps.front()->body);
            } else {
                if (!state.handler.ensure_) throw FormatBug("Nil assertion failed");
                formatter.accept(state.handler.ensure_);
            }
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline();
            formatter.write(" ");
            formatter.write_keyword(Keyword::END);
        },
        [](void* data, size_t index, int column) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            const auto& rescue = *state.handler.exps[index];
            formatter.skip_space_or_newline_at(column + 2, true);
            formatter.write_indent(column);
            formatter.write_keyword(Keyword::RESCUE);
            struct RescueContext {
                Formatter& formatter;
                const Node& rescue;
            } rescue_context{formatter, rescue};
            static constexpr CrystalRescueLayoutOps rescue_ops{
                [](void* rescue_data) {
                    auto& arm = *static_cast<RescueContext*>(rescue_data);
                    arm.formatter.skip_space_or_newline();
                    arm.formatter.write(" ");
                    arm.formatter.write(arm.rescue.name);
                    arm.formatter.next_token();
                },
                [](void* rescue_data, bool named) {
                    auto& arm = static_cast<RescueContext*>(rescue_data)->formatter;
                    arm.skip_space_or_newline();
                    if (named) {
                        arm.write_token(" ", Tok::OP_COLON, " ");
                        arm.skip_space_or_newline();
                    } else {
                        arm.write(" ");
                    }
                },
                [](void* rescue_data, size_t type_index) {
                    auto& arm = *static_cast<RescueContext*>(rescue_data);
                    arm.formatter.accept(arm.rescue.exps[type_index]);
                },
                [](void* rescue_data) {
                    auto& arm = static_cast<RescueContext*>(rescue_data)->formatter;
                    arm.skip_space_or_newline();
                    return static_cast<CrystalTokenKind>(arm.tok_->type);
                },
                [](void* rescue_data) {
                    auto& arm = static_cast<RescueContext*>(rescue_data)->formatter;
                    arm.write(" | ");
                    arm.next_token_skip_space_or_newline();
                },
            };
            crystal_format_rescue_layout(rescue.has_name, rescue.has_exps, rescue.exps.size(),
                                         &rescue_ops, &rescue_context);
            formatter.format_nested(rescue.body, column);
        },
        [](void* data, CrystalKeyword keyword, int column) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.skip_space_or_newline_at(column + 2, true);
            formatter.write_indent(column);
            formatter.write_keyword(static_cast<Keyword>(keyword));
            formatter.format_nested(keyword == CRYSTAL_KW_ELSE ? state.handler.else_ : state.handler.ensure_, column);
        },
        [](void* data, int column) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline_at(column + 2, true);
            formatter.check_end();
            formatter.write_indent(column);
            formatter.write("end");
            formatter.next_token();
        },
    };
    crystal_format_exception_layout(node->implicit, node->suffix_, node->has_exps ? node->exps.size() : 0,
                                    node->else_ != nullptr, node->ensure_ != nullptr, &ops, &context);

    return false;
}

bool Formatter::format_type_binding(Node *node, Keyword keyword, Node *value) {
    struct Context {
        Formatter& formatter;
        Node& binding;
        Node* value;
        bool uninitialized;
    } context{*this, *node, value, keyword == Keyword::UNINITIALIZED};
    const CrystalTypeBindingOps ops{
        [](void* data, CrystalKeyword spelling) {
            static_cast<Context*>(data)->formatter.write_keyword(static_cast<Keyword>(spelling), " ");
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            if (ctx.uninitialized) {
                ctx.formatter.accept(ctx.binding.var);
            } else if (ctx.binding.is(NodeKind::Alias)) {
                ctx.formatter.accept(ctx.binding.name_node);
            } else {
                ctx.formatter.write(ctx.binding.name);
                ctx.formatter.next_token();
            }
        },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_token(" ", Tok::OP_EQ, " "); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.value);
        },
    };
    crystal_format_type_binding(static_cast<CrystalKeyword>(keyword), &ops, &context);

    return false;
}

// --- procs ---------------------------------------------------------------------------------

void Formatter::format_proc_args(const std::vector<Node*>& args, bool literal) {
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& args;
    } context{*this, args};
    static constexpr CrystalProcArgsOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token_skip_space();
        },
        [](void* data, size_t index) {
            auto& state = *static_cast<Context*>(data);
            state.formatter.accept(state.args[index]);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data) { static_cast<Context*>(data)->formatter.check(Tok::OP_RPAREN); },
    };
    crystal_format_proc_args(args.size(), literal, &ops, &context);
}

bool Formatter::visit_proc_pointer(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& pointer;
    } context{*this, *node};
    const CrystalProcPointerOps ops{
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.pointer.obj);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write(ctx.pointer.name);
            ctx.formatter.next_token_skip_space();
            return static_cast<CrystalTokenKind>(ctx.formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_proc_args(ctx.pointer.args, false);
        },
    };
    crystal_format_proc_pointer(node->global, node->obj != nullptr, &ops, &context);
    return false;
}

bool Formatter::visit_proc_literal(Node *node) {
    write_token(Tok::OP_MINUS_GT);
    skip_space_or_newline();

    Node *a_def = node->def_;

    format_proc_args(a_def->args, true);

    struct Context {
        Formatter& formatter;
        Node& definition;
    } context{*this, *a_def};
    static constexpr CrystalProcBodyOps ops{
        [](void* data) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            formatter.check(Tok::OP_COLON);
            formatter.write(" : ");
            formatter.next_token_skip_space_or_newline();
            formatter.accept(state.definition.return_type);
            formatter.skip_space_or_newline();
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->keyword(Keyword::DO); },
        [](void* data, bool do_block, bool empty) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(" ");
            if (do_block) formatter.write_keyword(Keyword::DO);
            else {
                formatter.write_token(Tok::OP_LCURLY);
                if (empty) formatter.write(" ");
            }
            formatter.skip_space();
        },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, bool nested) {
            auto& state = *static_cast<Context*>(data);
            auto& formatter = state.formatter;
            if (nested) formatter.format_nested(state.definition.body);
            else {
                formatter.write(" ");
                formatter.accept(state.definition.body);
                formatter.write(" ");
            }
        },
        [](void* data, bool do_block) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.indent2([&] { formatter.skip_space_or_newline(); });
            if (do_block) {
                formatter.check_end();
                formatter.write_indent();
                formatter.write("end");
                formatter.next_token();
            } else {
                if (formatter.wrote_newline_) formatter.write_indent();
                formatter.write_token(Tok::OP_RCURLY);
            }
        },
    };
    crystal_format_proc_body(a_def->return_type != nullptr, a_def->body->is(NodeKind::Nop), &ops, &context);

    return false;
}

bool Formatter::visit_external_var(Node *node) {
    struct Context {
        Formatter& formatter;
        Node* restriction;
    } context{*this, node->restriction};
    const CrystalExternalVarOps ops{
        [](void* data) { static_cast<Context*>(data)->formatter.check(Tok::GLOBAL); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(formatter.tok_->value_s());
            formatter.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(" = ");
            formatter.next_token_skip_space_or_newline();
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write_token(" ", Tok::OP_COLON, " ");
            ctx.formatter.skip_space_or_newline();
            ctx.formatter.accept(ctx.restriction);
        },
    };
    crystal_format_external_var(&ops, &context);
    return false;
}

bool Formatter::visit_metaclass(Node *node) {
    accept(node->name_node);
    skip_space();

    write_token(Tok::OP_PERIOD);
    skip_space_or_newline();
    write_keyword(Keyword::CLASS);

    return false;
}

// --- asm -----------------------------------------------------------------------------------

bool Formatter::visit_asm(Node *node) {
    write_keyword(Keyword::ASM);
    skip_space_or_newline();

    struct Context {
        Formatter& formatter;
        Node& node;
    } context{*this, *node};
    const CrystalAsmLayoutOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.column_; },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.wrote_newline_; },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, CrystalAsmPartAction action, int column) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            switch (action) {
                case CRYSTAL_ASM_SKIP_SPACE: formatter.skip_space(); break;
                case CRYSTAL_ASM_SKIP_LAYOUT: formatter.skip_space_or_newline(); break;
                case CRYSTAL_ASM_ADVANCE_LAYOUT: formatter.next_token_skip_space_or_newline(); break;
                case CRYSTAL_ASM_CONSUME_NEWLINES: formatter.consume_newlines(); break;
                case CRYSTAL_ASM_LINE: formatter.write_line(); break;
                case CRYSTAL_ASM_INDENT:
                    if (column < 0) formatter.write_indent();
                    else formatter.write_indent(column);
                    break;
                case CRYSTAL_ASM_SPACE: formatter.write(" "); break;
                case CRYSTAL_ASM_ADVANCE_SPACE:
                case CRYSTAL_ASM_COMMA: break;
            }
        },
        [](void* data, bool multiline) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            Node* string = formatter.string_literal(ctx.node.value);
            if (multiline) formatter.write_indent(formatter.indent_, string);
            else formatter.indent_node(formatter.column_, string);
        },
        [](void* data, int index, int column) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            auto& assembly = ctx.node;
            switch (index) {
                case 1:
                    formatter.visit_asm_parts(assembly.exps, column, [&](Node* operand) { formatter.accept(operand); });
                    break;
                case 2:
                    formatter.visit_asm_parts(assembly.exps2, column, [&](Node* operand) { formatter.accept(operand); });
                    break;
                case 3:
                    formatter.visit_asm_parts(assembly.names, column, [&](const std::string& clobber) {
                        formatter.accept(formatter.string_literal(clobber));
                    });
                    break;
                case 4: {
                    std::vector<bool> parts;
                    for (bool enabled : {assembly.volatile_, assembly.alignstack, assembly.intel, assembly.can_throw})
                        if (enabled) parts.push_back(enabled);
                    formatter.visit_asm_parts(parts, column, [&](bool) {
                        formatter.accept(formatter.string_literal(""));
                    });
                    break;
                }
            }
        },
    };
    const bool options = node->volatile_ || node->alignstack || node->intel || node->can_throw;
    if (!crystal_format_asm_layout(node->has_exps, node->has_exps2, node->has_names, options, &indent_, &ops, &context))
        throw FormatBug("BUG: expected ':' in asm");

    return false;
}

bool Formatter::visit_asm_operand(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& operand;
    } context{*this, *node};
    const CrystalAsmOperandOps ops{
        [](void* data, bool constraint) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(constraint ? ctx.formatter.string_literal(ctx.operand.value) : ctx.operand.exp);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
        },
    };
    crystal_format_asm_operand(&ops, &context);
    return false;
}

template <typename T, typename F>
void Formatter::visit_asm_parts(const std::vector<T> &parts, int colon_column, F &&f) {
    struct Context {
        Formatter& formatter;
        const std::vector<T>& parts;
        F& visit;
    } context{*this, parts, f};
    const CrystalAsmPartOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.column_; },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.visit(ctx.parts[index]);
        },
        [](void* data, CrystalAsmPartAction action, int column) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            switch (action) {
                case CRYSTAL_ASM_SKIP_SPACE: formatter.skip_space(); break;
                case CRYSTAL_ASM_SKIP_LAYOUT: formatter.skip_space_or_newline(); break;
                case CRYSTAL_ASM_ADVANCE_SPACE: formatter.next_token_skip_space(); break;
                case CRYSTAL_ASM_ADVANCE_LAYOUT: formatter.next_token_skip_space_or_newline(); break;
                case CRYSTAL_ASM_CONSUME_NEWLINES: formatter.consume_newlines(); break;
                case CRYSTAL_ASM_LINE: formatter.write_line(); break;
                case CRYSTAL_ASM_INDENT:
                    if (column < 0) formatter.write_indent();
                    else formatter.write_indent(column);
                    break;
                case CRYSTAL_ASM_SPACE: formatter.write(" "); break;
                case CRYSTAL_ASM_COMMA: formatter.write(","); break;
            }
        },
    };
    crystal_format_asm_parts(parts.size(), colon_column, wrote_newline_, &ops, &context);
}

}  // namespace crfmt
