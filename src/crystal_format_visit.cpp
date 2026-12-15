// mep's Crystal formatter: the visitors for literals, expressions, types,
// conditionals and loops, definitions and macros -- formatter.cr's
// `visit` methods from Expressions to ProcNotation, in its order. See
// crystal_format_internal.h.

#include <algorithm>

#include "crystal_format_internal.h"
#include "crystal_format_layout.h"
#include "crystal_format_text.h"

namespace crfmt {

using crystal::DelimiterKind;

namespace {

uint64_t Id(const Node *n) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(n)); }

bool StartsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

}  // namespace

void Formatter::accept(Node *node) {
    if (!node) throw FormatBug("BUG: nil node");
    visit(node);
    // end_visit_any
    if (!node->is(NodeKind::StringInterpolation)) last_is_heredoc_ = false;
}

bool Formatter::visit(Node *node) {
    const auto kind = static_cast<CrystalNodeKind>(node->kind);
    auto keyword = [kind] { return static_cast<Keyword>(crystal_format_node_keyword(kind)); };
    switch (node->kind) {
        case NodeKind::Nop:
            return false;
        case NodeKind::Expressions:
            return visit_expressions(node);
        case NodeKind::NilLiteral:
        case NodeKind::BoolLiteral:
        case NodeKind::CharLiteral:
        case NodeKind::SymbolLiteral:
        case NodeKind::NumberLiteral:
        case NodeKind::Var:
        case NodeKind::InstanceVar:
        case NodeKind::ClassVar:
        case NodeKind::Global:
        case NodeKind::MagicConstant:
        case NodeKind::Underscore:
            return visit_simple_node(node);
        case NodeKind::StringLiteral:
            return visit_string_literal(node);
        case NodeKind::StringInterpolation:
            if (tok_->delimiter_state.kind() == DelimiterKind::HEREDOC) {
                // For heredoc, only write the start: on a newline will print it
                auto* info = crystal_format_queue_heredoc(this, node, new Token(*tok_));
                lexer_.heredocs.push(tok_->delimiter_state, info);
                write(tok_->raw_view());
                next_token();
                return false;
            }
            check(Tok::DELIMITER_START);
            return visit_string_interpolation(node, tok_, line_, column_, indent_, string_continuation_);
        case NodeKind::RegexLiteral:
            return visit_regex_literal(node);
        case NodeKind::ArrayLiteral:
            return visit_array_literal(node);
        case NodeKind::TupleLiteral:
            format_literal_elements(node->exps, Tok::OP_LCURLY, Tok::OP_RCURLY);
            return false;
        case NodeKind::HashLiteral:
            return visit_hash_literal(node);
        case NodeKind::NamedTupleLiteral:
            return visit_named_tuple_literal(node);
        case NodeKind::RangeLiteral:
            return visit_joined_expression(node, node->left, node->right);
        case NodeKind::Path:
            return visit_path(node);
        case NodeKind::Generic:
            return visit_generic(node);
        case NodeKind::Union:
            return visit_union(node);
        case NodeKind::If:
            if (node->ternary) return visit_joined_expression(node, node->cond, node->then_, node->else_);
            return visit_if_or_unless(node, keyword());
        case NodeKind::Unless:
            return visit_if_or_unless(node, keyword());
        case NodeKind::While:
        case NodeKind::Until:
            return format_while_or_until(node, keyword());
        case NodeKind::Def:
            return visit_def(node);
        case NodeKind::FunDef:
            return visit_fun_def(node);
        case NodeKind::Macro:
            return visit_macro(node);
        case NodeKind::MacroLiteral:
            return visit_macro_literal(node);
        case NodeKind::MacroVerbatim:
            return visit_macro_verbatim(node);
        case NodeKind::MacroExpression:
            return visit_macro_expression(node);
        case NodeKind::MacroIf:
            return visit_macro_if(node);
        case NodeKind::MacroFor:
            return visit_macro_for(node);
        case NodeKind::MacroVar:
            return visit_macro_var(node);
        case NodeKind::Arg:
            return visit_arg(node);
        case NodeKind::Splat:
        case NodeKind::DoubleSplat:
            return visit_splat(node, static_cast<Tok>(crystal_format_node_operator(kind).token));
        case NodeKind::ProcNotation:
            return visit_proc_notation(node);
        case NodeKind::Self:
            check_open_paren();
            write_keyword(Keyword::SELF);
            check_close_paren();
            return false;
        case NodeKind::ReadInstanceVar:
            return visit_joined_expression(node, node->obj, nullptr);
        case NodeKind::Call:
            return visit_call(node);
        case NodeKind::NamedArgument:
            return visit_named_argument(node);
        case NodeKind::Or:
        case NodeKind::And: {
            const auto op = crystal_format_node_operator(kind);
            return format_binary(node, static_cast<Tok>(op.token), static_cast<Tok>(op.assignment));
        }
        case NodeKind::Not:
            return visit_not(node);
        case NodeKind::Assign:
            return visit_assign(node);
        case NodeKind::OpAssign:
            return visit_op_assign(node);
        case NodeKind::Require:
            write_keyword(keyword(), " ");
            accept(string_literal(node->value));
            return false;
        case NodeKind::VisibilityModifier:
            return visit_visibility_modifier(node);
        case NodeKind::ModuleDef:
            return visit_module_def(node);
        case NodeKind::AnnotationDef:
            return visit_annotation_def(node);
        case NodeKind::ClassDef:
            return visit_class_def(node);
        case NodeKind::CStructOrUnionDef:
            return visit_c_struct_or_union_def(node);
        case NodeKind::Include:
        case NodeKind::Extend:
            write_keyword(keyword(), " ");
            accept(node->name_node);
            return false;
        case NodeKind::LibDef:
            return visit_lib_def(node);
        case NodeKind::EnumDef:
            return visit_enum_def(node);
        case NodeKind::TypeDeclaration:
            return visit_type_declaration(node);
        case NodeKind::UninitializedVar:
            return visit_uninitialized_var(node);
        case NodeKind::Return:
        case NodeKind::Break:
        case NodeKind::Next:
            return format_control_expression(node, keyword());
        case NodeKind::Yield:
            return visit_yield(node);
        case NodeKind::Case:
            return visit_case(node);
        case NodeKind::ImplicitObj:
            return false;
        case NodeKind::Select:
            return visit_select(node);
        case NodeKind::Annotation:
            return visit_annotation(node);
        case NodeKind::IsA:
        case NodeKind::RespondsTo:
        case NodeKind::Cast:
        case NodeKind::NilableCast:
        case NodeKind::TypeOf:
        case NodeKind::SizeOf:
        case NodeKind::InstanceSizeOf:
        case NodeKind::AlignOf:
        case NodeKind::InstanceAlignOf:
        case NodeKind::OffsetOf:
        case NodeKind::PointerOf:
            return visit_builtin_call(node);
        case NodeKind::MultiAssign:
            return visit_multi_assign(node);
        case NodeKind::ExceptionHandler:
            return visit_exception_handler(node);
        case NodeKind::Alias:
            return format_type_binding(node, keyword(), node->value_node);
        case NodeKind::TypeDef:
            return format_type_binding(node, keyword(), node->restriction);
        case NodeKind::ProcPointer:
            return visit_proc_pointer(node);
        case NodeKind::ProcLiteral:
            return visit_proc_literal(node);
        case NodeKind::ExternalVar:
            return visit_external_var(node);
        case NodeKind::Out:
            write_keyword(keyword(), " ");
            accept(node->exp);
            return false;
        case NodeKind::Metaclass:
            return visit_metaclass(node);
        case NodeKind::Block:   // Handled in format_block
        case NodeKind::When:    // Handled in format_when
        case NodeKind::Rescue:  // Handled in visit(node : ExceptionHandler)
            return false;
        case NodeKind::Asm:
            return visit_asm(node);
        case NodeKind::AsmOperand:
            return visit_asm_operand(node);
    }
    throw FormatBug(std::string("BUG: unexpected node: ") + crystal::NodeKindName(node->kind));
}

bool Formatter::visit_builtin_call(Node* node) {
    const auto call = crystal_format_builtin_call(static_cast<CrystalNodeKind>(node->kind), node->nil_check);
    switch (call.arguments) {
        case CRYSTAL_BUILTIN_RECEIVER:
            return visit(new_call(node->obj, call.name));
        case CRYSTAL_BUILTIN_RECEIVER_RIGHT:
            return visit(new_call(node->obj, call.name, {node->right}));
        case CRYSTAL_BUILTIN_SYMBOL: {
            Node* symbol = make(NodeKind::SymbolLiteral);
            symbol->value = node->name;
            return visit(new_call(node->obj, call.name, {symbol}));
        }
        case CRYSTAL_BUILTIN_EXPRESSIONS:
            return visit(new_call(nullptr, call.name, node->exps));
        case CRYSTAL_BUILTIN_EXPRESSION:
            return visit(new_call(nullptr, call.name, {node->exp}));
        case CRYSTAL_BUILTIN_PAIR:
            return visit(new_call(nullptr, call.name, {node->left, node->right}));
    }
    throw FormatBug("BUG: unexpected builtin call arguments");
}

bool Formatter::visit_simple_node(Node* node) {
    struct Context {
        Formatter& formatter;
        Node& node;
    } context{*this, *node};
    const CrystalSimpleNodeOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data, CrystalKeyword keyword) {
            static_cast<Context*>(data)->formatter.write_keyword(static_cast<Keyword>(keyword));
        },
        [](void* data, bool value) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.check_keyword(Keyword::FALSE, Keyword::TRUE);
            formatter.write(value ? "true" : "false");
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(formatter.tok_->raw_view());
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write(ctx.node.name);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (ctx.node.is(NodeKind::MagicConstant)) {
                formatter.check(ctx.node.magic);
                formatter.write(ctx.node.magic);
            } else {
                formatter.write(formatter.tok_->type);
            }
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token(); },
    };
    crystal_format_simple_node(static_cast<CrystalNodeKind>(node->kind), node->bool_value, &ops, &context);
    return false;
}

// --- Expressions -----------------------------------------------------------------------

bool Formatter::visit_expressions(Node *node) {
    const std::vector<Node *> &exps = node->exps;
    const int old_indent = indent_;
    const bool empty_expressions = exps.size() == 1 && exps[0]->is(NodeKind::Nop);
    const CrystalExpressionDelimOps delim_ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type);
        },
        [](void* data) { return static_cast<Formatter*>(data)->next_token_skip_space_b(); },
        [](void* data, bool newline) {
            auto& formatter = *static_cast<Formatter*>(data);
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token();
        },
        [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
        [](void* data) { static_cast<Formatter*>(data)->write_line(); },
        [](void* data) { static_cast<Formatter*>(data)->skip_space_or_newline(); },
        [](void* data) { static_cast<Formatter*>(data)->write_indent(); },
        [](void* data) { static_cast<Formatter*>(data)->write_token(Tok::OP_RPAREN); },
        [](void* data) { static_cast<Formatter*>(data)->check_end(); },
    };
    if (exps.size() == 1 && tok_->type == Tok::OP_LPAREN) {
        struct Context {
            Formatter& formatter;
            Node* expression;
        } context{*this, exps.front()};
        const CrystalSingleExpressionOps single_ops{
            {
                [](const void* data) {
                    return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
                },
                nullptr,
                [](void* data, bool newline) {
                    auto& formatter = static_cast<Context*>(data)->formatter;
                    if (newline) formatter.next_token_skip_space_or_newline();
                    else formatter.next_token();
                },
                [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
                [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
                [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
                [](void* data) { static_cast<Context*>(data)->formatter.write_indent(); },
                [](void* data) { static_cast<Context*>(data)->formatter.write_token(Tok::OP_RPAREN); },
                nullptr,
            },
            [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space(); },
            [](void* data, bool indented) {
                auto& ctx = *static_cast<Context*>(data);
                if (indented) ctx.formatter.write_indent(ctx.formatter.indent_ + 2, ctx.expression);
                else ctx.formatter.accept(ctx.expression);
            },
            [](void* data) { static_cast<Context*>(data)->formatter.skip_space(); },
            [](void* data) { static_cast<Context*>(data)->formatter.skip_space_write_line(); },
            [](void* data) {
                auto& formatter = static_cast<Context*>(data)->formatter;
                formatter.write_indent(formatter.indent_ + 2);
            },
        };
        crystal_format_single_expression(&single_ops, &context);
        return false;
    }
    const auto delimiters = crystal_format_expression_open(node->keyword == crystal::ExpressionsKeyword::Paren,
        node->keyword == crystal::ExpressionsKeyword::Begin && tok_->keyword(Keyword::BEGIN),
        empty_expressions, &indent_, &delim_ops, this);
    bool next_needs_indent = delimiters.newline;

    Node *last_aligned_assign = nullptr;
    bool last_found_comment = false;
    std::optional<int> max_length;
    skip_space();

    const CrystalExpressionSeparatorOps separator_ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type);
        },
        [](void* data, CrystalExpressionAction action) {
            auto& formatter = *static_cast<Formatter*>(data);
            switch (action) {
                case CRYSTAL_EXPR_SKIP_SPACE: return formatter.skip_space();
                case CRYSTAL_EXPR_SKIP_SEMICOLON: return formatter.skip_semicolon_or_space();
                case CRYSTAL_EXPR_SKIP_SEMICOLON_LAYOUT: formatter.skip_semicolon_or_space_or_newline(); break;
                case CRYSTAL_EXPR_SKIP_LAYOUT: return formatter.skip_space_or_newline();
                case CRYSTAL_EXPR_SKIP_LAST: return formatter.skip_space_or_newline(true, false, true);
                case CRYSTAL_EXPR_ADVANCE_SPACE: formatter.next_token_skip_space(); break;
                case CRYSTAL_EXPR_LINE: formatter.write_line(); break;
                case CRYSTAL_EXPR_SEPARATOR: formatter.write("; "); break;
                case CRYSTAL_EXPR_CONSUME_LINES: formatter.consume_newlines(); break;
            }
            return false;
        },
    };
    for (size_t i = 0; i < exps.size(); i++) {
        Node *exp = exps[i];
        const bool is_assign = assign_p(exp);
        if (is_assign && !last_aligned_assign) {
            auto chunk = find_assign_chunk(exps, i);
            last_aligned_assign = chunk.first;
            max_length = chunk.second;
        } else if (!is_assign) {
            max_length.reset();
        }

        bool needs_two_lines;
        if (last_p(i, exps)) {
            needs_two_lines = false;
        } else {
            needs_two_lines = needs_two_lines_p(exp, exps[i + 1]);
        }

        has_assign_length_ = max_length.has_value();
        assign_length_ = max_length.value_or(0);
        if (next_needs_indent) {
            write_indent(indent_, exp);
        } else {
            indent_node(indent_, exp);
        }

        const bool last = last_p(i, exps);
        const auto separator = crystal_format_expression_separator(last, needs_two_lines, next_needs_indent,
            &exp_needs_indent_, &wrote_newline_, &wrote_double_newlines_, &separator_ops, this);
        next_needs_indent = separator.indent_next;
        if (last) last_found_comment = separator.last_comment;

        if (last_aligned_assign == exp) last_aligned_assign = nullptr;
    }

    indent_ = old_indent;

    crystal_format_expression_close(delimiters, empty_expressions, last_found_comment, wrote_newline_, &delim_ops,
                                    this);
    return false;
}

bool Formatter::assign_p(Node *exp) {
    switch (exp->kind) {
        case NodeKind::Assign:
            return exp->target->is(NodeKind::Path);
        case NodeKind::VisibilityModifier:
            return assign_p(exp->exp);
        case NodeKind::Arg:
            return true;
        default:
            return false;
    }
}

int Formatter::assign_length(Node *exp) {
    switch (exp->kind) {
        case NodeKind::Assign:
            return assign_length(exp->target);
        case NodeKind::Arg:
            return static_cast<int>(crystal::Utf8Length(exp->name));
        case NodeKind::VisibilityModifier:
            return assign_length(exp->exp);
        case NodeKind::Path:
            if (exp->names.empty()) throw FormatBug("Index out of bounds");
            return static_cast<int>(crystal::Utf8Length(exp->names.front()));
        default:
            return 0;
    }
}

std::pair<Node *, int> Formatter::find_assign_chunk(const std::vector<Node *> &expressions, size_t i) {
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& expressions;
    } context{*this, expressions};
    const CrystalAssignmentGroupOps ops{
        [](const void* data, size_t index, int* line) {
            const auto location = crystal::Loc(static_cast<const Context*>(data)->expressions[index]);
            if (!location.known()) return false;
            *line = location.line;
            return true;
        },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            return ctx.formatter.assign_length(ctx.expressions[index]);
        },
    };
    const auto group = crystal_format_assignment_group(i, expressions.size(), &ops, &context);
    return {expressions[group.last], group.width};
}

bool Formatter::needs_two_lines_p(Node *node, Node *next_node) {
    const auto kind = static_cast<CrystalNodeKind>(node->kind);
    while (node->is(NodeKind::VisibilityModifier)) node = node->exp;
    while (next_node->is(NodeKind::VisibilityModifier)) next_node = next_node->exp;
    return crystal_format_blank_between(kind, static_cast<CrystalNodeKind>(node->kind), node->is_abstract,
                                        static_cast<CrystalNodeKind>(next_node->kind), next_node->is_abstract);
}

// --- strings -------------------------------------------------------------------------------

bool Formatter::visit_string_literal(Node *node) {
    const int column = column_;

    if (tok_->type == Tok::MAGIC_FILE || tok_->type == Tok::MAGIC_DIR) {
        write(tok_->type);
        next_token();
        return false;
    }

    check(Tok::DELIMITER_START);
    const bool is_regex = tok_->delimiter_state.kind() == DelimiterKind::REGEX;

    write(tok_->raw_view());
    next_string_token();
    const int start_line = line_;

    struct Context {
        Formatter& formatter;
        Node* expression;
        bool regex;
    } context{*this, node, is_regex};
    const CrystalStringPartsOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write_sanitized_string_body(ctx.formatter.tok_->delimiter_state.allow_escapes && !ctx.regex);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.write("#{");
            formatter.next_token_skip_space_or_newline();
            formatter.indent_node(formatter.column_, ctx.expression);
            formatter.skip_space_or_newline();
            formatter.check(Tok::OP_RCURLY);
            formatter.write("}");
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_string_token(); },
    };
    if (!crystal_format_string_parts(&ops, &context))
        throw FormatBug(std::string("Bug: unexpected token: ") + crystal::TokName(tok_->type));

    // A multi-line literal's line ends are part of its value. Crystal's
    // formatter strips them anyway (changing the string); mep keeps them.
    crystal_format_preserve_lines(this, start_line, line_);
    write(tok_->raw_view());
    if (is_regex) format_regex_modifiers();

    if (space_slash_newline_p()) {
        const int old_indent = indent_;
        if (string_continuation_ == 0) indent_ = column;
        string_continuation_++;
        write(" \\");
        write_line();
        write_indent();
        next_token_skip_space_or_newline();
        visit(node);
        indent_ = old_indent;
        string_continuation_--;
    } else {
        next_token();
    }

    return false;
}

void Formatter::write_sanitized_string_body(bool escape) {
    const std::string body = tok_->invalid_escape ? tok_->value_s() : std::string(tok_->raw_view());
    if (!escape) {
        write(body);
        return;
    }
    std::string escaped;
    escaped.reserve(body.size());
    crystal_format_escape_bidi({body.data(), body.size()}, [](void* data, const char* text, size_t size) {
        static_cast<std::string*>(data)->append(text, size);
    }, &escaped);
    write(escaped);
}

bool Formatter::visit_string_interpolation(Node *node, Token *token, int line, int column, int old_indent,
                                           int old_string_continuation, bool wrote_token) {
    (void)line;
    tok_ = token;

    const bool is_regex = token->delimiter_state.kind() == DelimiterKind::REGEX;
    const int indent_difference = token->column_number - (column + 1);

    if (!wrote_token) write(token->raw_view());
    next_string_token();

    crystal::DelimiterState delimiter_state = token->delimiter_state;
    const bool is_heredoc = token->delimiter_state.kind() == DelimiterKind::HEREDOC;
    last_is_heredoc_ = is_heredoc;

    const int heredoc_line = line_;

    // To detect the first content of interpolation of string literal correctly,
    // we should consume the first string token if this token contains only removed indentation of heredoc.
    if (is_heredoc && tok_->type == Tok::STRING) {
        const std::string_view raw = tok_->raw_view();
        const bool token_is_indent =
            static_cast<int>(raw.size()) == node->heredoc_indent &&
            std::all_of(raw.begin(), raw.end(), [](char c) { return AsciiWhitespace(static_cast<unsigned char>(c)); });
        if (token_is_indent) {
            write(tok_->raw_view());
            next_string_token();
        }
    }

    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& expressions;
        crystal::DelimiterState& delimiter;
        int initial_column;
        bool regex;
    } context{*this, node->exps, delimiter_state, column, is_regex};
    const CrystalInterpolatedStringOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data, size_t index) {
            return static_cast<const Context*>(data)->expressions[index]->is(NodeKind::StringLiteral);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (formatter.string_continuation_ == 0) formatter.indent_ = ctx.initial_column;
            ++formatter.string_continuation_;
            formatter.write(formatter.tok_->raw_view());
            formatter.write(" \\");
            formatter.write_line();
            formatter.next_token_skip_space_or_newline();
            formatter.check(Tok::DELIMITER_START);
            formatter.write_indent();
            formatter.write(formatter.tok_->raw_view());
            formatter.next_string_token();
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.check(Tok::STRING);
            formatter.write_sanitized_string_body(ctx.delimiter.allow_escapes && !ctx.regex);
            formatter.next_string_token();
        },
        [](void* data, size_t index, bool literal) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            Node* exp = ctx.expressions[index];
            if (!literal) formatter.check(Tok::INTERPOLATION_START);
            formatter.write("#{");
            ctx.delimiter = formatter.tok_->delimiter_state;
            if (literal) {
                formatter.next_token_skip_space_or_newline();
                formatter.indent_node(formatter.column_, exp);
            } else {
                const bool comment = formatter.next_token_skip_space_b();
                const bool newline = comment || formatter.tok_->type == Tok::NEWLINE;
                formatter.skip_space_or_newline();
                if (newline) {
                    if (!comment) formatter.write_line();
                    formatter.write_indent(formatter.column_ + 2);
                    formatter.indent_node(formatter.column_ + 2, exp);
                    if (!formatter.skip_space_or_newline()) formatter.write_line();
                } else {
                    formatter.indent_node(formatter.column_, exp);
                }
            }
            formatter.skip_space_or_newline();
            formatter.check(Tok::OP_RCURLY);
            formatter.write("}");
            formatter.tok_->delimiter_state = ctx.delimiter;
            formatter.next_string_token();
        },
    };
    crystal_format_interpolated_parts(node->exps.size(), is_heredoc, &ops, &context);

    const int heredoc_end = line_;

    check(Tok::DELIMITER_END);
    write(tok_->raw_view());

    if (is_heredoc) {
        if (indent_difference > 0) {
            const HeredocFix fix{heredoc_line, line_, indent_difference};
            crystal_format_add_heredoc(this, &fix);
        }
        crystal_format_preserve_lines(this, heredoc_line, heredoc_end);
        write_line();
    } else {
        // A multi-line literal's line ends are part of its value. Crystal's
        // formatter strips them anyway (changing the string); mep keeps them.
        crystal_format_preserve_lines(this, heredoc_line, heredoc_end);
    }

    if (is_regex) format_regex_modifiers();
    next_token();

    string_continuation_ = old_string_continuation;
    if (!is_heredoc) indent_ = old_indent;

    return false;
}

void Formatter::consume_heredocs() {
    consuming_heredocs_ = true;
    lexer_.heredocs.reverse();
    crystal::DelimiterState delimiter;
    void* item;
    while (lexer_.heredocs.take(delimiter, item)) {
        auto* info = static_cast<CrystalFormatHeredoc*>(item);
        visit_string_interpolation(static_cast<Node*>(info->node), static_cast<Token*>(info->token), info->line,
                                   info->column, info->indent, info->continuation, true);
    }
    consuming_heredocs_ = false;
}

bool Formatter::visit_regex_literal(Node *node) {
    // Go back and tokenize again if slash is recognized as divide operator.
    // In this case, slash is tokenized on comment skipping (#4626).
    // However this slash must be a start delimiter of regex because
    // this is parsed as regex literal once before.
    if (tok_->type == Tok::OP_SLASH) {
        lexer_.previous_char();
        lexer_.column_number -= 1;
        slash_is_regex();
        next_token();
    }

    accept(node->value_node);
    return false;
}

void Formatter::format_regex_modifiers() {
    crystal_format_regex_modifiers(
        [](const void* data) -> uint32_t { return static_cast<const Formatter*>(data)->lexer_.current_char(); },
        [](void* data) { static_cast<Formatter*>(data)->lexer_.next_char(); },
        [](void* data, const char* text, size_t size) {
            static_cast<Formatter*>(data)->write(std::string_view(text, size));
        }, this);
}

bool Formatter::space_then(uint32_t expected) {
    const int pos = lexer_.current_pos(), line = lexer_.line_number, col = lexer_.column_number;
    const bool found = crystal_format_space_then(expected,
        [](const void* data) -> uint32_t { return static_cast<const crystal::Lexer*>(data)->current_char(); },
        [](void* data) { static_cast<crystal::Lexer*>(data)->next_char(); }, &lexer_);
    lexer_.set_current_pos(pos);
    if (!found) {
        lexer_.line_number = line;
        lexer_.column_number = col;
    }
    return found;
}

bool Formatter::space_slash_newline_p() { return space_then('\\'); }

bool Formatter::space_newline_p() { return space_then('\n'); }

// --- collections ---------------------------------------------------------------------------

bool Formatter::visit_array_literal(Node *node) {
    if (tok_->type == Tok::OP_LSQUARE) {
        format_literal_elements(node->exps, Tok::OP_LSQUARE, Tok::OP_RSQUARE);
    } else if (tok_->type == Tok::OP_LSQUARE_RSQUARE) {
        write("[]");
        next_token();
    } else if (tok_->type == Tok::STRING_ARRAY_START || tok_->type == Tok::SYMBOL_ARRAY_START) {
        const CrystalPercentArrayOps ops{
            [](void* data) { return static_cast<Formatter*>(data)->space_newline_p(); },
            [](void* data, bool closing) {
                auto& formatter = *static_cast<Formatter*>(data);
                formatter.write_line();
                if (closing) formatter.write_indent();
                else formatter.write_indent(formatter.indent_ + 2);
            },
            [](void* data) {
                auto& formatter = *static_cast<Formatter*>(data);
                formatter.next_string_array_token();
                return static_cast<CrystalTokenKind>(formatter.tok_->type);
            },
            [](void* data, bool space) {
                auto& formatter = *static_cast<Formatter*>(data);
                if (space) formatter.write(" ");
                formatter.write(formatter.tok_->raw_view());
            },
            [](void* data) { static_cast<Formatter*>(data)->next_token(); },
        };
        if (!crystal_format_percent_array(node->exps.size(), &ops, this))
            throw FormatBug(std::string("Bug: unexpected token ") + crystal::TokName(tok_->type));
        return false;
    } else {
        Node *name = node->name_node;
        if (!name) throw FormatBug("Nil assertion failed");
        accept(name);
        skip_space();
        format_literal_elements(node->exps, Tok::OP_LCURLY, Tok::OP_RCURLY);
    }

    if (node->of) {
        write_keyword(" ", Keyword::OF, " ");
        accept(node->of);
    }

    return false;
}

template <typename E>
void Formatter::indent_element(int indent, const E &entry) {
    indent_at(indent, [&] { accept_element(entry); });
}

template <typename E>
void Formatter::write_indent_element(int indent, const E &element) {
    if (!element_is_nop(element)) write_indent(indent);
    indent_element(indent, element);
}

template <typename T>
void Formatter::format_literal_elements(const std::vector<T> &elements, Tok prefix, Tok suffix) {
    struct Context {
        Formatter& formatter;
        const std::vector<T>& elements;
    } context{*this, elements};
    const CrystalListOps ops{
        [](const void* data) {
            const auto& formatter = static_cast<const Context*>(data)->formatter;
            return CrystalListState{static_cast<CrystalTokenKind>(formatter.tok_->type), formatter.indent_,
                                    formatter.column_, StartsWith(formatter.tok_->raw_view(), "%"),
                                    !formatter.lexer_.heredocs.empty()};
        },
        [](void* data, CrystalTokenKind token) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.slash_is_regex();
            formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data) { return static_cast<Context*>(data)->formatter.skip_space(); },
        [](void* data, int indent) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.indent_at(indent, [&] { formatter.consume_newlines(); });
            formatter.skip_space_or_newline();
        },
        [](void* data, int indent, CrystalTokenKind token) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline_at(indent, true, true);
            formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, size_t i, int indent, bool line) {
            auto& ctx = *static_cast<Context*>(data);
            if (line) ctx.formatter.write_indent_element(indent, ctx.elements[i]);
            else ctx.formatter.indent_element(indent, ctx.elements[i]);
        },
        [](void* data, int indent, bool comma) {
            return static_cast<Context*>(data)->formatter.skip_space_at(indent, comma);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.slash_is_regex();
            formatter.next_token();
        },
        [](void* data, CrystalTokenKind token, bool newlines, bool comment, bool first_line, bool space) {
            static_cast<Context*>(data)->formatter.finish_list(static_cast<Tok>(token), newlines, comment,
                                                               first_line, space);
        },
    };
    crystal_format_list(elements.size(), static_cast<CrystalTokenKind>(prefix), static_cast<CrystalTokenKind>(suffix),
                        &ops, &context);
}

bool Formatter::visit_hash_literal(Node *node) {
    if (node->name_node) {
        accept(node->name_node);
        skip_space();
    }

    void* old_hash = current_hash_;
    current_hash_ = node;
    format_literal_elements(node->entries, Tok::OP_LCURLY, Tok::OP_RCURLY);
    current_hash_ = old_hash;

    if (node->has_of) {
        write_keyword(" ", Keyword::OF, " ");
        format_hash_entry(nullptr, HashEntry{node->of_key, node->of_value});
    }

    crystal_format_finish_hash(this, Id(node));

    return false;
}

void Formatter::format_hash_entry(Node *hash, const HashEntry &entry) {
    format_collection_entry(hash, entry.first, nullptr, entry.second);
}

bool Formatter::visit_named_tuple_literal(Node *node) {
    void* old_hash = current_hash_;
    current_hash_ = node;
    format_literal_elements(node->named_entries, Tok::OP_LCURLY, Tok::OP_RCURLY);
    current_hash_ = old_hash;

    crystal_format_finish_hash(this, Id(node));

    return false;
}

void Formatter::format_named_tuple_entry(Node *hash, const NamedEntry &entry) {
    format_collection_entry(hash, nullptr, &entry.first, entry.second);
}

void Formatter::format_collection_entry(Node* hash, Node* key, const std::string* name, Node* value) {
    struct Context {
        Formatter& formatter;
        Node* hash;
        Node* key;
        const std::string* name;
        Node* value;
        int start_line;
        int start_column;
    } context{*this, hash, key, name, value, line_, column_};
    const CrystalHashEntryOps ops{
        [](const void* data) { return static_cast<const Context*>(data)->formatter.column_; },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            if (ctx.name) ctx.formatter.format_named_argument_name(*ctx.name);
            else ctx.formatter.accept(ctx.key);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, CrystalTokenKind token, bool literal) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (literal) formatter.write(": ");
            formatter.slash_is_regex();
            if (literal) formatter.next_token();
            else if (token == CRYSTAL_TOK_OP_COLON) formatter.write_token(Tok::OP_COLON, " ");
            else formatter.write_token(" ", Tok::OP_EQ_GT, " ");
        },
        [](void* data, int middle) {
            auto& ctx = *static_cast<Context*>(data);
            return ctx.formatter.check_hash_info(ctx.hash, ctx.key, ctx.start_line, ctx.start_column, middle);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.value);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            if (ctx.hash || ctx.name) crystal_format_mark_hash(&ctx.formatter, Id(ctx.hash));
        },
    };
    crystal_format_hash_entry(name != nullptr, key && key->is(NodeKind::StringLiteral), &ops, &context);
}

void Formatter::format_named_argument_name(const std::string &name) {
    if (tok_->type == Tok::DELIMITER_START) {
        accept(string_literal(name));
    } else {
        write(tok_->to_s());
        lexer_.wants_symbol = false;
        next_token();
        lexer_.wants_symbol = true;
    }
}

void Formatter::finish_list(Tok suffix, bool has_newlines, bool found_comment, bool found_first_newline,
                            bool write_space_at_end) {
    const CrystalCloseListOps ops{
        [](void* data) { return static_cast<Formatter*>(data)->skip_space_or_newline(); },
        [](const void* data) { return static_cast<const Formatter*>(data)->wrote_newline_; },
        [](void* data, CrystalTokenKind token) { static_cast<Formatter*>(data)->check(static_cast<Tok>(token)); },
        [](void* data) { static_cast<Formatter*>(data)->write_indent(); },
        [](void* data) { static_cast<Formatter*>(data)->write_line(); },
        [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
        [](void* data, CrystalTokenKind token) { static_cast<Formatter*>(data)->write_token(static_cast<Tok>(token)); },
    };
    crystal_format_close_list(static_cast<CrystalTokenKind>(tok_->type), static_cast<CrystalTokenKind>(suffix),
                              has_newlines, found_comment, found_first_newline, write_space_at_end, &ops, this);
}

bool Formatter::check_hash_info(Node *hash, const Node *key, int start_line, int start_column, int middle_column) {
    const int end_column = column_;
    bool found_in_same_line = false;
    if (line_ == start_line) {
        if (hash_infos_.len && hash_infos_.items[hash_infos_.len - 1].line == line_) {
            found_in_same_line = true;
        } else if (hash) {
            const bool number = key && key->is(NodeKind::NumberLiteral);
            add_align(hash_infos_, AlignInfo{Id(hash), line_, start_column, middle_column, end_column, number});
        }
    }
    return found_in_same_line;
}

bool Formatter::visit_joined_expression(Node* node, Node* left, Node* right, Node* tail) {
    struct Context {
        Formatter& formatter;
        const Node& node;
        Node* expressions[3];
    } context{*this, *node, {left, right, tail}};
    const CrystalJoinedExpressionOps ops{
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.expressions[index]);
        },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data, CrystalTokenKind token, bool spaces) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (spaces) formatter.write_token(" ", static_cast<Tok>(token), " ");
            else formatter.write_token(static_cast<Tok>(token));
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.write(ctx.node.name);
            ctx.formatter.next_token();
        },
    };
    crystal_format_joined_expression(static_cast<CrystalNodeKind>(node->kind), node->exclusive, &ops, &context);
    return false;
}

// --- types ---------------------------------------------------------------------------------

const CrystalTypeTokenOps Formatter::type_token_ops_{
    [](const void* data) { return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type); },
    [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
    [](void* data, CrystalTokenKind token) { static_cast<Formatter*>(data)->write_token(static_cast<Tok>(token)); },
    [](void* data, bool space, bool newline) {
        auto& formatter = *static_cast<Formatter*>(data);
        if (newline) formatter.next_token_skip_space_or_newline();
        else if (space) formatter.next_token_skip_space();
        else formatter.next_token();
    },
    [](void* data, bool newline) {
        auto& formatter = *static_cast<Formatter*>(data);
        if (newline) formatter.skip_space_or_newline();
        else formatter.skip_space();
    },
    [](void* data) {
        auto& formatter = *static_cast<Formatter*>(data);
        formatter.check(Tok::CONST);
        formatter.write(formatter.tok_->value_s());
    },
};

bool Formatter::check_open_paren() {
    return crystal_format_type_open(&paren_count_, &type_token_ops_, this);
}

void Formatter::check_close_paren() {
    crystal_format_type_close(&paren_count_, &type_token_ops_, this);
}

bool Formatter::visit_path(Node *node) {
    check_open_paren();
    crystal_format_type_path(node->names.size(), node->global, &type_token_ops_, this);
    check_close_paren();
    return false;
}

bool Formatter::visit_generic(Node *node) {
    const bool r = visit_generic_inner(node);
    check_close_paren();  // the original's `ensure`
    return r;
}

bool Formatter::visit_generic_inner(Node *node) {
    check_open_paren();

    Node *name = node->name_node;
    crystal_format_type_global(name->global, &type_token_ops_, this);

    if (node->suffix != crystal::GenericSuffix::None) {
        struct Context {
            Formatter& formatter;
            Node* generic;
        } context{*this, node};
        const CrystalTypeSuffixOps ops{
            &type_token_ops_,
            [](void* data, size_t index) {
                auto& ctx = *static_cast<Context*>(data);
                ctx.formatter.accept(ctx.generic->exps.at(index));
            },
            [](void* data) {
                auto& ctx = *static_cast<Context*>(data);
                if (ctx.generic->exps.empty()) throw FormatBug("Index out of bounds");
                Node* type = ctx.generic->exps.front();
                if (!type->is(NodeKind::Generic) || type->suffix != crystal::GenericSuffix::Asterisk) return false;
                ctx.generic = type;
                return true;
            },
        };
        const auto suffix = node->suffix == crystal::GenericSuffix::Question ? CRYSTAL_TOK_OP_QUESTION
            : node->suffix == crystal::GenericSuffix::Asterisk ? CRYSTAL_TOK_OP_STAR : CRYSTAL_TOK_OP_LSQUARE;
        crystal_format_type_suffix(static_cast<CrystalTokenKind>(suffix), &ops, &context, this);
        return false;
    }

    // NOTE: not `name.single_name?` as this is only for the expanded tuple literals
    std::string first_name;
    if (name->global && name->names.size() == 1) first_name = name->names.front();

    const bool named_tuple = first_name == "NamedTuple";
    if ((first_name == "Tuple" || named_tuple) &&
        !(tok_->vkind != crystal::TokValue::None && tok_->value_s() == first_name)) {
        struct Context {
            Formatter& formatter;
            const std::vector<Node*>& elements;
            bool missing;
        } context{*this, named_tuple ? node->named_args : node->exps, named_tuple && !node->has_named_args};
        const CrystalTupleTypeOps ops{
            [](void* data) {
                auto& ctx = *static_cast<Context*>(data);
                const bool comment = ctx.formatter.skip_space_or_newline();
                if (ctx.missing) throw FormatBug("Nil assertion failed");
                return comment;
            },
            [](void* data, CrystalTokenKind token) {
                static_cast<Context*>(data)->formatter.write_token(static_cast<Tok>(token));
            },
            [](const void* data) {
                const auto& formatter = static_cast<const Context*>(data)->formatter;
                return CrystalListState{static_cast<CrystalTokenKind>(formatter.tok_->type), formatter.indent_,
                                        formatter.column_, StartsWith(formatter.tok_->raw_view(), "%"), false};
            },
            [](void* data, size_t i) {
                auto& ctx = *static_cast<Context*>(data);
                ctx.formatter.accept(ctx.elements[i]);
            },
            [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
            [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space_or_newline(); },
        };
        crystal_format_tuple_type(context.elements.size(), named_tuple, &ops, &context);
        return false;
    }

    accept(name);
    skip_space_or_newline();

    struct Context {
        Formatter& formatter;
        Node& generic;
    } context{*this, *node};
    const CrystalGenericArgsOps ops{
        &type_token_ops_,
        [](void* data, bool named) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (named) return std::get<0>(formatter.format_named_args({}, ctx.generic.named_args, formatter.indent_ + 2));
            formatter.format_literal_elements(ctx.generic.exps, Tok::OP_LPAREN, Tok::OP_RPAREN);
            return false;
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_line();
            formatter.write_indent();
        },
    };
    crystal_format_generic_args(node->has_named_args, &paren_count_, &ops, &context, this);

    return false;
}

namespace {

// ASTNode#to_s for the one comparison the formatter makes (`== "::Nil"`): a Path's text.
std::string PathToS(const Node *n) {
    if (!n->is(NodeKind::Path)) return std::string("<") + crystal::NodeKindName(n->kind) + ">";
    std::string s = n->global ? "::" : "";
    for (size_t i = 0; i < n->names.size(); i++) {
        if (i) s += "::";
        s += n->names[i];
    }
    return s;
}

}  // namespace

bool Formatter::visit_union(Node *node) {
    check_open_paren();

    const bool nilable_self = tok_->type == Tok::IDENT && tok_->value_s() == "self?" && node->exps.size() == 2 &&
        node->exps[0]->is(NodeKind::Self) && PathToS(node->exps[1]) == "::Nil";
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& operands;
    } context{*this, node->exps};
    const CrystalUnionTypeOps ops{
        &type_token_ops_,
        [](void* data, size_t i) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.operands[i]);
        },
        [](void* data, int column) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_line();
            formatter.write_indent(column);
        },
    };
    crystal_format_union_type(node->exps.size(), column_, &paren_count_, nilable_self, &ops, &context, this);
    return false;
}

// --- conditionals and loops -------------------------------------------------------------

bool Formatter::visit_if_or_unless(Node *node, Keyword keyword) {
    if (!tok_->keyword(keyword) && node->else_->is(NodeKind::Nop)) {
        // Suffix if/unless
        accept(node->then_);
        write_keyword(" ", keyword, " ");
        inside_cond([&] { indent_node(column_, node->cond); });
        return false;
    }

    write_keyword(keyword, " ");
    format_if_at_cond(node, keyword);
    return false;
}

void Formatter::format_if_at_cond(Node *node, Keyword keyword, bool check_end_) {
    struct Context {
        Formatter& formatter;
        Node& conditional;
        Keyword keyword;
    } context{*this, *node, keyword};
    const CrystalIfOps ops{
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.inside_cond([&] { formatter.indent_node(formatter.column_, ctx.conditional.cond); });
        },
        [](void* data, bool otherwise) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.skip_space_at(formatter.indent_ + 2);
            formatter.skip_semicolon();
            formatter.format_nested(otherwise ? ctx.conditional.else_ : ctx.conditional.then_);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_or_newline_at(formatter.indent_ + 2, true);
            formatter.jump_semicolon();
        },
        [](const void* data) -> CrystalKeyword {
            const auto& token = *static_cast<const Context*>(data)->formatter.tok_;
            if (token.keyword(Keyword::ELSE)) return CRYSTAL_KW_ELSE;
            if (token.keyword(Keyword::ELSIF)) return CRYSTAL_KW_ELSIF;
            return CRYSTAL_KW_None;
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_indent();
            formatter.write("else");
            formatter.next_token();
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_elsif(ctx.conditional.else_, ctx.keyword);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.format_end(formatter.indent_);
        },
    };
    crystal_format_if(node->else_->is(NodeKind::If), check_end_, &ops, &context);
}

void Formatter::format_elsif(Node *node_else, Keyword keyword) {
    write_indent();
    write("elsif ");
    next_token_skip_space_or_newline();
    format_if_at_cond(node_else, keyword, false);
}

bool Formatter::format_while_or_until(Node *node, Keyword keyword) {
    write_keyword(keyword, " ");
    inside_cond([&] { indent_node(column_, node->cond); });

    format_nested_with_end(node->body);
    return false;
}

void Formatter::format_nested(Node *node, int indent, bool write_end_line, bool write_indent_) {
    struct Context {
        Formatter& formatter;
        Node* body;
    } context{*this, node};
    const CrystalNestedBodyOps ops{
        [](void* data) { static_cast<Context*>(data)->formatter.slash_is_regex(); },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_write_line(); },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, bool indented, int column) {
            auto& ctx = *static_cast<Context*>(data);
            if (indented) ctx.formatter.write_indent(column, ctx.body);
            else ctx.formatter.accept(ctx.body);
        },
    };
    crystal_format_nested_body(node->is(NodeKind::Nop), write_end_line, write_indent_, indent,
                               &indent_, &passed_backslash_newline_, &ops, &context);
}

bool Formatter::format_nested_with_end(Node *node, int column, bool write_end_line) {
    struct Context {
        Formatter& formatter;
        Node* body;
    } context{*this, node};
    const CrystalNestedEndOps ops{
        [](void* data, int indent) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_space_at(indent);
            return static_cast<CrystalTokenKind>(formatter.tok_->type);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.skip_semicolon_or_space_or_newline();
            formatter.check_end();
            formatter.write("; end");
            formatter.next_token();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space(); },
        [](void* data, int body_column, bool end_line) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_nested(ctx.body, body_column, end_line);
        },
        [](void* data, int end_column) { static_cast<Context*>(data)->formatter.format_end(end_column); },
    };
    return crystal_format_nested_end(node->is(NodeKind::Nop), column, write_end_line, &ops, &context);
}

void Formatter::format_end(int column) {
    skip_space_or_newline_at(column + 2, true);
    check_end();
    write_indent(column);
    write("end");
    next_token();
}

// --- definitions ---------------------------------------------------------------------------

bool Formatter::visit_def(Node *node) {
    implicit_exception_handler_indent_ = indent_;
    inside_def_++;
    crystal_format_push_scope(this);

    if (node->is_abstract) write_keyword(Keyword::ABSTRACT, " ");

    write_keyword(Keyword::DEF, " ", false);

    if (node->receiver) {
        skip_space_or_newline();
        accept(node->receiver);
        skip_space_or_newline();
        write_token(Tok::OP_PERIOD);
    }

    lexer_.wants_def_or_macro_name_ = true;
    skip_space_or_newline();
    lexer_.wants_def_or_macro_name_ = false;

    write(node->name);

    indent2([&] {
        next_token();

        // this formats `def foo # ...` to `def foo(&) # ...` for yielding
        // methods before consuming the comment line
        if (node->block_arity >= 0 && node->args.empty() && !node->block_arg && !node->double_splat) write("(&)");

        skip_space(false, false);
        if (tok_->type == Tok::OP_EQ) next_token_skip_space();
    });

    struct Context {
        Formatter& formatter;
        Node* definition;
    } context{*this, node};
    const CrystalDefTailOps ops{
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            return ctx.formatter.format_def_args(ctx.definition);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.skip_space();
            formatter.write_token(" ", Tok::OP_COLON, " ");
            formatter.skip_space_or_newline();
            formatter.accept(ctx.definition->return_type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token();
        },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.check(Tok::CONST);
            ctx.formatter.write(ctx.definition->names[index]);
        },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data, int skip, bool emit) {
            auto& ctx = *static_cast<Context*>(data);
            Node* body = ctx.formatter.remove_to_skip(ctx.definition, skip);
            if (emit) ctx.formatter.format_nested_with_end(body);
        },
    };
    crystal_format_def_tail(node->return_type != nullptr, node->has_names, node->names.size(), node->is_abstract,
                            &ops, &context);

    crystal_format_pop_scope(this);
    inside_def_--;

    return false;
}

int Formatter::format_def_args(Node *node) {
    const bool yields = node->is(NodeKind::Def) && node->block_arity >= 0;
    return format_def_args(node->args, node->block_arg, node->splat_index, false, node->double_splat, yields);
}

int Formatter::format_def_args(const std::vector<Node *> &args, Node *block_arg, int splat_index, bool variadic,
                               Node *double_splat, bool yields) {
    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& args;
        Node* block;
        Node* double_splat;
        int old_indent;
        int to_skip = 0;
    } context{*this, args, block_arg, double_splat, indent_};
    const CrystalDefParamsOps ops{
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (formatter.tok_->type == Tok::OP_LPAREN) {
                formatter.next_token_skip_space_or_newline();
                formatter.check(Tok::OP_RPAREN);
                formatter.next_token();
            }
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.indent_ = formatter.column_ + 1;
            formatter.write_token(Tok::OP_LPAREN);
            formatter.skip_space();
            if (formatter.tok_->type != Tok::NEWLINE) return false;
            formatter.indent_ = ctx.old_indent + 2;
            formatter.write_line();
            formatter.next_token_skip_space_or_newline();
            return true;
        },
        [](void* data, CrystalDefParam kind, size_t index, bool newline, bool more, bool trailing) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            return formatter.format_def_arg(newline, more, trailing, [&] {
                switch (kind) {
                    case CRYSTAL_PARAM_SPLAT:
                        formatter.write_token(Tok::OP_STAR);
                        formatter.skip_space_or_newline();
                        if (ctx.args[index]->external_name.empty()) return;
                        [[fallthrough]];
                    case CRYSTAL_PARAM_POSITIONAL:
                        formatter.format_parameter_annotations(ctx.args[index]);
                        formatter.accept(ctx.args[index]);
                        if (formatter.last_arg_is_skip_) ++ctx.to_skip;
                        break;
                    case CRYSTAL_PARAM_DOUBLE_SPLAT:
                        formatter.write_token(Tok::OP_STAR_STAR);
                        formatter.skip_space_or_newline();
                        if (formatter.at_skip_p()) ++ctx.to_skip;
                        formatter.accept(ctx.double_splat);
                        break;
                    case CRYSTAL_PARAM_BLOCK:
                        formatter.format_parameter_annotations(ctx.block);
                        formatter.write_token(Tok::OP_AMP);
                        formatter.skip_space_or_newline();
                        if (formatter.at_skip_p()) ++ctx.to_skip;
                        formatter.accept(ctx.block);
                        break;
                    case CRYSTAL_PARAM_YIELDS:
                        formatter.write("&");
                        formatter.skip_space_or_newline();
                        break;
                    case CRYSTAL_PARAM_VARIADIC:
                        formatter.write_token(Tok::OP_PERIOD_PERIOD_PERIOD);
                        break;
                }
            });
        },
        [](void* data, bool first_newline, bool newline) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (first_newline && !newline) formatter.write_line();
            if (first_newline || newline)
                formatter.write_indent(first_newline ? ctx.old_indent : formatter.indent_);
            formatter.write_token(Tok::OP_RPAREN);
            formatter.indent_ = ctx.old_indent;
        },
    };
    crystal_format_def_params(args.size(), splat_index, double_splat != nullptr, block_arg != nullptr, yields,
                              variadic, &ops, &context);
    return context.to_skip;
}

void Formatter::format_parameter_annotations(Node *node) {
    if (!node->has_annotations) return;

    struct Context {
        Formatter& formatter;
        const std::vector<Node*>& annotations;
    } context{*this, node->annotations};
    const CrystalParameterAnnotationOps ops{
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->type == Tok::NEWLINE; },
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.annotations[index]);
        },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) {
                formatter.write_line();
                formatter.write_indent();
            } else {
                formatter.write(" ");
            }
        },
    };
    crystal_format_parameter_annotations(node->annotations.size(), &ops, &context);
}

template <typename F>
bool Formatter::format_def_arg(bool wrote_newline, bool has_more, bool write_trailing_comma, F &&body) {
    struct Context {
        Formatter& formatter;
        F& body;
    } context{*this, body};
    const CrystalDefArgOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_indent(); },
        [](void* data) { static_cast<Context*>(data)->body(); },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool last) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            return last ? formatter.skip_space_or_newline(true) : formatter.skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.consume_newlines(); },
        [](void* data) { return static_cast<Context*>(data)->formatter.next_token_skip_space_b(); },
    };
    return crystal_format_def_arg(wrote_newline, has_more, write_trailing_comma, &ops, &context);
}

bool Formatter::at_skip_p() { return tok_->type == Tok::INSTANCE_VAR || tok_->type == Tok::CLASS_VAR; }

bool Formatter::visit_fun_def(Node *node) {
    write_keyword(Keyword::FUN, " ");

    struct Context {
        Formatter& formatter;
        Node& definition;
    } context{*this, *node};
    const CrystalForeignDefOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.check(Tok::IDENT, Tok::CONST);
            ctx.formatter.write(ctx.definition.name);
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token_skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write_indent(formatter.indent_ + 2);
        },
        [](void* data, bool quoted) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (quoted) formatter.indent_node(formatter.column_, formatter.string_literal(ctx.definition.value));
            else formatter.write(ctx.definition.value);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_def_args(ctx.definition.args, nullptr, -1, ctx.definition.varargs, nullptr, false);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.skip_space();
            formatter.write_token(" ", Tok::OP_COLON, " ");
            formatter.skip_space_or_newline();
            formatter.accept(ctx.definition.return_type);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.format_nested_with_end(ctx.definition.body);
        },
    };
    crystal_format_foreign_def(node->return_type != nullptr, node->body != nullptr, &ops, &context);

    return false;
}

// --- macros --------------------------------------------------------------------------------

bool Formatter::visit_macro(Node *node) {
    reset_macro_state();

    const int macro_node_line = line_;

    write_keyword(Keyword::MACRO, " ");

    write(node->name);
    next_token();

    if (tok_->type == Tok::OP_EQ && !node->name.empty() && node->name.back() == '=') next_token();

    skip_space(false, false);

    format_def_args(node);

    if (std::optional<std::string> macro_literal_source = macro_literal_contents(node->body)) {
        format_macro_literal_only(node, *macro_literal_source, macro_node_line);
    } else {
        format_macro_body(node);
    }

    return false;
}

void Formatter::format_macro_literal_only(Node *node, const std::string &source, int macro_node_line) {
    try {
        // Only format the macro contents if it's valid Crystal code
        {
            crystal::Ast ast;
            crystal::Parser parser(source, ast);
            parser.parse();
        }

        const std::string value = subformat(source, macro_node_line + 1);

        write_line();
        write(value);

        next_macro_token();

        while (tok_->type != Tok::MACRO_END) next_macro_token();

        skip_space_or_newline();
        check(Tok::MACRO_END);
        write_indent();
        write("end");
        next_token();
    } catch (const crystal::SyntaxError &) {
        format_macro_body(node);
    }
}

bool Formatter::format_macro_body(Node *node) {
    Node* body = node->body;
    struct Context {
        Formatter& formatter;
        Node* body;
    } context{*this, body};
    const CrystalMacroBodyOps ops{
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->keyword(Keyword::END); },
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_macro_token(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.inside_macro([&] {
                formatter.no_indent_do([&] { formatter.format_nested(ctx.body, formatter.indent_, false, false); });
            });
        },
        [](void* data, bool empty) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (empty) {
                formatter.format_macro_end();
            } else {
                formatter.skip_space_or_newline();
                formatter.check(Tok::MACRO_END);
                formatter.write("end");
                formatter.next_token();
            }
        },
    };
    crystal_format_macro_body(body && body->is(NodeKind::Expressions) && body->exps.empty(), &ops, &context);
    return false;
}

bool Formatter::format_macro_end() {
    write_line();
    write_indent();
    write("end");
    next_token();
    return false;
}

bool Formatter::visit_macro_literal(Node *node) {
    (void)node;
    const std::string raw(tok_->raw_view());
    const CrystalFormatView view{raw.data(), raw.size()};
    const size_t nesting = subformat_nesting > 0 ? static_cast<size_t>(subformat_nesting) : 0;
    const size_t size = crystal_format_macro_literal_size(view, line_, nesting, [](void* data, int line) {
        crystal_format_preserve_line(static_cast<Formatter*>(data), line);
    }, this);
    if (size == raw.size()) {
        write(raw);
    } else {
        std::string escaped(size, '\0');
        crystal_format_macro_literal_escape(view, nesting, escaped.data());
        write(escaped);
    }
    next_macro_token();
    return false;
}

bool Formatter::visit_macro_verbatim(Node *node) {
    reset_macro_state();

    struct Context {
        Formatter& formatter;
        Node* expression;
    } context{*this, node->exp};
    const CrystalMacroVerbatimOps ops{
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data, CrystalKeyword keyword) {
            static_cast<Context*>(data)->formatter.check_keyword(static_cast<Keyword>(keyword));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.next_token_skip_space_or_newline();
            else formatter.next_token_skip_space();
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            ++formatter.macro_state_.control_nest;
            formatter.check_macro_whitespace();
            formatter.next_macro_token();
            formatter.inside_macro([&] { formatter.no_indent(ctx.expression); });
            --formatter.macro_state_.control_nest;
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (formatter.inside_macro_p()) {
                formatter.check_macro_whitespace();
                formatter.next_macro_token();
            } else {
                formatter.next_token();
            }
        },
    };
    crystal_format_macro_verbatim(inside_macro_p(), &ops, &context);
    return false;
}

bool Formatter::visit_macro_expression(Node *node) {
    reset_macro_state();

    struct Context {
        Formatter& formatter;
        Node* expression;
        crystal::MacroState saved;
    } context{*this, node->exp, {}};
    const CrystalMacroExpressionOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.column_; },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.wrote_newline_; },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data) { static_cast<Context*>(data)->formatter.write_macro_slashes(); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token(); },
        [](void* data, bool newline) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (newline) formatter.skip_space_or_newline();
            else formatter.skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data, int column) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (column < 0) formatter.write_indent();
            else formatter.write_indent(column);
        },
        [](void* data, bool multiline, int column) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (multiline && formatter.line_output_.len == 0) formatter.write_indent(column, ctx.expression);
            else formatter.indent_node(column, ctx.expression);
        },
        [](void* data, bool save) {
            auto& ctx = *static_cast<Context*>(data);
            if (save) ctx.saved = ctx.formatter.macro_state_;
            else ctx.formatter.macro_state_ = ctx.saved;
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (formatter.inside_macro_p()) {
                formatter.check_macro_whitespace();
                formatter.next_macro_token();
            } else {
                formatter.next_token();
            }
        },
    };
    crystal_format_macro_expression(node->output, inside_macro_p(), &indent_, &ops, &context);
    return false;
}

bool Formatter::visit_macro_if(Node *node) {
    reset_macro_state();

    if (inside_macro_p()) {
        check(Tok::MACRO_CONTROL_START);
    } else {
        check(Tok::OP_LCURLY_PERCENT);
    }

    write_macro_slashes();
    write("{% ");

    next_token_skip_space_or_newline();

    if (tok_->keyword(Keyword::BEGIN)) {
        // This is rewritten to `if true`
        write("begin");
        next_token();
    } else if (tok_->keyword(Keyword::UNLESS)) {
        // This is rewritten to `if !...`
        std::swap(node->then_, node->else_);
        write("unless ");
        next_token_skip_space_or_newline();

        outside_macro([&] { indent_node(column_, node->cond); });
    } else {
        write_keyword(Keyword::IF, " ");
        outside_macro([&] { indent_node(column_, node->cond); });
    }

    return format_macro_if_epilogue(node, macro_state_);
}

bool Formatter::format_macro_if_epilogue(Node *node, crystal::MacroState macro_state, bool check_end_) {
    struct Context {
        Formatter& formatter;
        Node* conditional;
        crystal::MacroState saved;
    } context{*this, node, macro_state};
    const CrystalMacroIfOps ops{
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space_or_newline(); },
        [](void* data) { static_cast<Context*>(data)->formatter.write_macro_slashes(); },
        [](void* data, bool otherwise) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.macro_state_ = ctx.saved;
            ++formatter.macro_state_.control_nest;
            formatter.check_macro_whitespace();
            const int body_line = formatter.line_;
            formatter.next_macro_token();
            formatter.format_macro_contents(otherwise ? ctx.conditional->else_ : ctx.conditional->then_, body_line);
        },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->keyword(Keyword::ELSIF); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            Node* branch = ctx.conditional->else_;
            if (!branch->is(NodeKind::MacroIf)) throw FormatBug("Cast failed: expected MacroIf");
            formatter.next_token_skip_space_or_newline();
            formatter.write_macro_slashes();
            formatter.write("{% elsif ");
            formatter.outside_macro([&] { formatter.indent_node(formatter.column_, branch->cond); });
            formatter.format_macro_if_epilogue(branch, ctx.saved, false);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.check_keyword(Keyword::ELSE); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.macro_state_ = ctx.saved;
        },
        [](void* data) { static_cast<Context*>(data)->formatter.check_end(); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (formatter.inside_macro_p()) {
                formatter.check_macro_whitespace();
                formatter.next_macro_token();
            } else {
                formatter.next_token();
            }
        },
    };
    crystal_format_macro_if(!node->else_->is(NodeKind::Nop), check_end_, &ops, &context);
    return false;
}

bool Formatter::visit_macro_for(Node *node) {
    reset_macro_state();
    struct Context {
        Formatter& formatter;
        Node* loop;
        crystal::MacroState saved;
    } context{*this, node, macro_state_};
    const CrystalMacroForOps ops{
        [](void* data, CrystalTokenKind token) {
            static_cast<Context*>(data)->formatter.check(static_cast<Tok>(token));
        },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
        [](void* data) { static_cast<Context*>(data)->formatter.write_macro_slashes(); },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space_or_newline(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.write_keyword(Keyword::FOR, " ");
            formatter.outside_macro([&] {
                const auto& variables = ctx.loop->exps;
                for (size_t i = 0; i < variables.size(); ++i) {
                    formatter.no_indent(variables[i]);
                    if (i + 1 == variables.size()) break;
                    formatter.skip_space_or_newline();
                    if (formatter.tok_->type == Tok::OP_COMMA) {
                        formatter.write(", ");
                        formatter.next_token_skip_space_or_newline();
                    }
                }
            });
            formatter.write_keyword(" ", Keyword::IN, " ");
            formatter.outside_macro([&] { formatter.indent_node(formatter.column_, ctx.loop->exp); });
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            ++formatter.macro_state_.control_nest;
            formatter.check_macro_whitespace();
            const int body_line = formatter.line_;
            formatter.next_macro_token();
            formatter.format_macro_contents(ctx.loop->body, body_line);
            formatter.macro_state_ = ctx.saved;
        },
        [](void* data) { static_cast<Context*>(data)->formatter.check_end(); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            if (formatter.inside_macro_p()) {
                formatter.check_macro_whitespace();
                formatter.next_macro_token();
            } else {
                formatter.next_token();
            }
        },
    };
    crystal_format_macro_for(inside_macro_p(), &ops, &context);
    return false;
}

bool Formatter::visit_macro_var(Node *node) {
    check(Tok::MACRO_VAR);
    write("%");
    write(node->name);

    if (node->has_exps) {
        next_token();
        write_token(Tok::OP_LCURLY);
        skip_space_or_newline();
        struct Context {
            Formatter& formatter;
            const std::vector<Node*>& expressions;
        } context{*this, node->exps};
        const CrystalTupleTypeOps ops{
            [](void* data) { return static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
            nullptr,
            [](const void* data) {
                const auto& formatter = static_cast<const Context*>(data)->formatter;
                return CrystalListState{static_cast<CrystalTokenKind>(formatter.tok_->type), 0, 0, false, false};
            },
            [](void* data, size_t i) {
                auto& ctx = *static_cast<Context*>(data);
                ctx.formatter.indent_node(ctx.formatter.column_, ctx.expressions[i]);
            },
            [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
            [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space_or_newline(); },
        };
        crystal_format_tuple_items(node->exps.size(), &ops, &context);
        check(Tok::OP_RCURLY);
        write("}");
    }

    next_macro_token();
    return false;
}

void Formatter::write_macro_slashes() {
    for (int i = 0; i < subformat_nesting; i++) write("\\");
}

void Formatter::format_macro_contents(Node *node, int macro_node_line) {
    // If macro contents don't have interpolations nor newlines, and we
    // are at the top-level (not already inside a macro) then the content
    // must be a valid Crystal expression and we can format it.
    std::optional<std::string> value;
    if (!inside_macro_p() && (value = macro_literal_contents(node)) && value->find('\n') != std::string::npos) {
        // Format the value and append 2 more spaces of indentation
        std::string formatted;
        try {
            formatted = subformat(*value, macro_node_line + 1);
        } catch (const crystal::SyntaxError &ex) {
            throw crystal::SyntaxError(ex.what(), ex.line + macro_node_line, ex.column, ex.size);
        }

        write_line();
        write(formatted);
        // No need to append a newline because the formatter value
        // will already have it.
        write_indent();

        int line_count = 0;
        for (size_t start = 0; start < formatted.size();) {
            const size_t nl = formatted.find('\n', start);
            line_count++;
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        increment_lines(macro_node_line + line_count + 1 - line_);

        const int line = line_;

        // We have to potentially skip multiple macro literal tokens
        while (tok_->type == Tok::MACRO_LITERAL) next_macro_token();

        // Skipping the macro literal tokens might have altered `@line`:
        // restore it to what it was before the macro tokens (we are
        // already accounting for the lines in a different way).
        if (line_ != line) increment_lines(line - line_);
    } else {
        inside_macro([&] { no_indent(node); });
    }
}

std::optional<std::string> Formatter::macro_literal_contents(Node *node) {
    if (!only_macro_literal_p(node)) return std::nullopt;
    std::string io;
    extract_macro_literal_contents(node, io);
    return io;
}

bool Formatter::only_macro_literal_p(Node *node) {
    switch (node->kind) {
        case NodeKind::MacroLiteral:
            return true;
        case NodeKind::Expressions:
            return std::all_of(node->exps.begin(), node->exps.end(), [&](Node *exp) { return only_macro_literal_p(exp); });
        default:
            return false;
    }
}

void Formatter::extract_macro_literal_contents(Node *node, std::string &io) {
    if (node->is(NodeKind::MacroLiteral)) {
        io += node->value;
    } else {
        for (Node *exp : node->exps) extract_macro_literal_contents(exp, io);
    }
}

std::string Formatter::subformat(const std::string &source, int preserve_offset) {
    using Mode = crystal::Parser::ParseMode;
    Mode mode;
    if (inside_struct_or_union > 0) {
        mode = Mode::LibStructOrUnion;
    } else if (inside_enum < 0) {
        mode = Mode::Enum;
    } else if (inside_lib > 0) {
        mode = Mode::Lib;
    } else {
        mode = Mode::Normal;
    }

    crystal::Ast ast;
    crystal::Parser parser(source, ast);
    std::vector<std::unordered_set<std::string>> scopes;
    scopes.reserve(scopes_.len);
    for (size_t i = 0; i < scopes_.len; ++i) {
        const auto& scope = scopes_.items[i];
        auto& names = scopes.emplace_back();
        names.reserve(strmap_len(&scope));
        for (size_t j = 0; j < strmap_len(&scope); ++j) {
            const auto name = strmap_key_at(&scope, j);
            names.emplace(name.ptr, name.len);
        }
    }
    parser.set_var_scopes(std::move(scopes));
    Node *nodes = parser.parse(mode);

    Formatter formatter(source);
    formatter.inside_lib = inside_lib;
    formatter.inside_enum = inside_enum;
    formatter.inside_struct_or_union = inside_struct_or_union;
    formatter.indent_ = indent_ + 2;
    formatter.skip_space_or_newline();
    formatter.write_indent();
    formatter.subformat_nesting = subformat_nesting + 1;
    formatter.accept(nodes);
    std::string result = formatter.finish();
    crystal_format_merge_preserved(this, &formatter, preserve_offset);
    return result;
}

// --- parameters and type notation ----------------------------------------------------------

bool Formatter::visit_arg(Node *node) {
    struct Context {
        Formatter& formatter;
        Node* argument;
    } context{*this, node};
    const CrystalParameterOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Context*>(data)->formatter.tok_->type);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.declare_var(ctx.argument->name);
        },
        [](void* data, CrystalTokenKind token) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (ctx.argument->external_name.empty()) formatter.write("_");
            else if (token == CRYSTAL_TOK_DELIMITER_START)
                formatter.accept(formatter.string_literal(ctx.argument->external_name));
            else formatter.write(formatter.tok_->value_s());
            formatter.write(" ");
            formatter.next_token_skip_space_or_newline();
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.write(formatter.tok_->value_s());
            formatter.next_token();
        },
        [](void* data, bool bare) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            if (!bare) {
                formatter.skip_space_or_newline();
                formatter.write_token(" ", Tok::OP_COLON, " ");
                formatter.skip_space_or_newline();
            }
            formatter.accept(ctx.argument->restriction);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            formatter.skip_space_or_newline();
            const bool align = formatter.check_assign_length(ctx.argument);
            formatter.write_token(" ", Tok::OP_EQ, " ");
            const int before_column = formatter.column_;
            formatter.skip_space_or_newline();
            formatter.accept(ctx.argument->default_value);
            if (align) formatter.check_assign_align(before_column, ctx.argument->default_value);
        },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.next_token();
            formatter.lexer_.skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write_comment(); },
        [](void* data, const char* text) { static_cast<Context*>(data)->formatter.write(text); },
    };
    crystal_format_parameter(inside_lib > 0, !node->name.empty(), node->external_name != node->name,
                             node->restriction != nullptr, node->default_value != nullptr,
                             &last_arg_is_skip_, &exp_needs_indent_, &ops, &context);
    return false;
}

void Formatter::reset_macro_state() {
    if (!inside_macro_p()) macro_state_ = crystal::MacroState{};
}

bool Formatter::visit_splat(Node *node, Tok token) {
    write_token(token);
    skip_space_or_newline();
    accept(node->exp);
    return false;
}

bool Formatter::visit_proc_notation(Node *node) {
    struct Context {
        Formatter& formatter;
        Node& notation;
    } context{*this, *node};
    const CrystalProcTypeOps ops{
        &type_token_ops_,
        [](void* data, size_t index) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.notation.exps[index]);
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.formatter.accept(ctx.notation.right);
        },
    };
    crystal_format_proc_type(node->has_exps, node->exps.size(), node->right != nullptr, &paren_count_,
                             &ops, &context, this);
    return false;
}

}  // namespace crfmt
