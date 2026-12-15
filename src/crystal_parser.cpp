// The Crystal parser: a port of src/compiler/crystal/syntax/parser.cr
// (Crystal 1.19). See crystal_parser.h. The functions follow the
// original's order; a comment marks each group.

#include "crystal_parser.h"

#include <algorithm>
#include <functional>
#include <memory>

namespace crystal {

// --- scoped helpers (the original's block-taking methods) ------------------------------

template <typename F>
auto Parser::with_isolated_var_scope(bool create_scope, F &&f) -> decltype(f()) {
    if (!create_scope) return f();
    var_scopes_.emplace_back();
    struct Pop {
        Parser *p;
        ~Pop() { p->var_scopes_.pop_back(); }
    } pop{this};
    return f();
}

template <typename F>
auto Parser::with_lexical_var_scope(F &&f) -> decltype(f()) {
    std::unordered_set<std::string> current = var_scopes_.back();
    var_scopes_.push_back(std::move(current));
    struct Pop {
        Parser *p;
        ~Pop() { p->var_scopes_.pop_back(); }
    } pop{this};
    return f();
}

template <typename F>
auto Parser::preserve_stop_on_do(bool new_value, F &&f) -> decltype(f()) {
    const bool old = stop_on_do_;
    stop_on_do_ = new_value;
    auto value = f();
    stop_on_do_ = old;
    return value;
}

template <typename F>
auto Parser::push_visibility(F &&f) -> decltype(f()) {
    const bool old_has = has_visibility_;
    const Visibility old = visibility_;
    has_visibility_ = false;
    auto value = f();
    has_visibility_ = old_has;
    visibility_ = old;
    return value;
}

template <typename F>
auto Parser::open(const std::string &symbol, Location location, F &&f) -> decltype(f()) {
    unclosed_stack_.push_back(Unclosed{symbol, location});
    struct Pop {
        Parser *p;
        ~Pop() { p->unclosed_stack_.pop_back(); }
    } pop{this};
    return f();
}

template <typename F>
Node *Parser::check_type_declaration(F &&f) {
    if (next_comes_colon_space()) {
        const std::string name = value_s();
        Node *var = at_end(at(var_node(name), token_.location()), token_end_location());
        next_token();
        if (token_.type != Tok::SPACE) {
            warn(token_.location(),
                 "space required before colon in type declaration (run `crystal tool format` to fix this)");
        }
        skip_space();
        check(Tok::OP_COLON);
        Node *type_declaration = parse_type_declaration(var);
        return set_visibility(type_declaration);
    }
    return f();
}

template <typename F>
Node *Parser::check_not_inside_def(const std::string &message, F &&f) {
    if (def_nest_ == 0 && fun_nest_ == 0) return f();
    const std::string suffix = def_nest_ > 0 ? " inside def" : " inside fun";
    raise(message + suffix, token_.line_number, token_.column_number);
}

template <typename F>
Node *Parser::parse_type_splat(F &&f) {
    const Location location = token_.location();
    bool splat = false;
    if (token_.type == Tok::OP_STAR) {
        next_token_skip_space_or_newline();
        splat = true;
    }
    Node *type = f();
    if (splat) type = at(unary(NodeKind::Splat, type), location);
    return type;
}

// --- entry points -------------------------------------------------------------------

Parser::Parser(std::string_view src, Ast &ast) : Lexer(src), ast_(ast) { var_scopes_.emplace_back(); }

ParseResult Parse(std::string_view src, Ast &ast, const std::string &filename) {
    ParseResult r;
    std::unique_ptr<Parser> p;
    try {
        // The lexer decodes the first character on construction, and
        // reports malformed UTF-8 there, as the original does.
        p = std::make_unique<Parser>(src, ast);
        p->filename = filename;
        r.root = p->parse();
        r.ok = true;
    } catch (const SyntaxError &e) {
        r.ok = false;
        r.error = e.what();
        r.error_line = e.line;
        r.error_column = e.column;
    }
    if (p) r.warnings = p->warnings;
    return r;
}

Node *Parser::parse() {
    next_token_skip_statement_end();
    Node *n = parse_expressions();
    check(Tok::EOF_);
    return n;
}

Node *Parser::parse(ParseMode mode) {
    switch (mode) {
        case ParseMode::Normal:
            return parse();
        case ParseMode::Lib:
            return parse_lib_body();
        case ParseMode::LibStructOrUnion:
            next_token_skip_statement_end();
            return expressions_from(parse_c_struct_or_union_body_expressions());
        case ParseMode::Enum:
            break;
    }
    next_token_skip_statement_end();
    return expressions_from(parse_enum_body_expressions());
}

Token &Parser::next_token() {
    Token &t = Lexer::next_token();
    if (t.type == Tok::NEWLINE && !consuming_heredocs_ && !heredocs.empty()) consume_heredocs();
    return token_;
}

// --- node helpers -------------------------------------------------------------------

Node *Parser::expressions_from(std::vector<Node *> v) {
    if (v.empty()) return nop();
    if (v.size() == 1) return v[0];
    Node *e = make(NodeKind::Expressions);
    e->exps = std::move(v);
    return e;
}

Node *Parser::new_expressions(std::vector<Node *> v) {
    Node *e = make(NodeKind::Expressions);
    e->exps = std::move(v);
    return e;
}

Node *Parser::var_node(const std::string &name) {
    Node *n = make(NodeKind::Var);
    n->name = name;
    return n;
}

Node *Parser::call_node(Node *obj, const std::string &name, std::vector<Node *> args, Node *block, Node *block_arg,
                        const std::vector<Node *> *named_args, bool global) {
    Node *n = make(NodeKind::Call);
    n->obj = obj;
    n->name = name;
    n->args = std::move(args);
    n->block = block;
    n->block_arg = block_arg;
    if (named_args) {
        n->named_args = *named_args;
        n->has_named_args = true;
    }
    n->global = global;
    return n;
}

Node *Parser::path_global(const std::string &name) {
    Node *n = make(NodeKind::Path);
    n->names = {name};
    n->global = true;
    return n;
}

Node *Parser::string_literal(const std::string &s) {
    Node *n = make(NodeKind::StringLiteral);
    n->value = s;
    return n;
}

Node *Parser::number_literal(long long v) {
    Node *n = make(NodeKind::NumberLiteral);
    n->value = std::to_string(v);
    n->number_kind = NumberKind::I32;
    return n;
}

Node *Parser::unary(NodeKind k, Node *exp) {
    Node *n = make(k);
    n->exp = exp;
    return n;
}

Node *Parser::concat_expressions(Node *x, Node *y) {
    if (y->is(NodeKind::Nop)) return x;
    if (x->is(NodeKind::Nop)) return y;
    if (x->is(NodeKind::Expressions) && x->keyword == ExpressionsKeyword::None) {
        if (y->is(NodeKind::Expressions) && y->keyword == ExpressionsKeyword::None) {
            x->exps.insert(x->exps.end(), y->exps.begin(), y->exps.end());
        } else {
            x->exps.push_back(y);
        }
        return at_end(x, EndLoc(y));
    } else if (y->is(NodeKind::Expressions) && y->keyword == ExpressionsKeyword::None) {
        y->exps.insert(y->exps.begin(), x);
        return at(y, Loc(x));
    }
    Node *e = new_expressions({x, y});
    return at_end(at(e, Loc(x)), EndLoc(y));
}

// --- expressions ----------------------------------------------------------------------

Node *Parser::parse_expressions() {
    return preserve_stop_on_do(false, [&] { return parse_expressions_internal(); });
}

Node *Parser::parse_expressions_internal() {
    struct List {
        Parser& parser;
        std::vector<Node*> nodes;
    };
    List list{*this, {}};
    static constexpr CrystalParseExpressionListOps ops{
        [](void* data) { return static_cast<List*>(data)->parser.end_token(); },
        [](void* data) -> void* { return static_cast<List*>(data)->parser.nop(); },
        [](void* data) -> void* { return static_cast<List*>(data)->parser.parse_multi_assign(); },
        [](void* data, bool first) {
            auto& parser = static_cast<List*>(data)->parser;
            if (first) parser.slash_is_regex_on();
            parser.skip_statement_end();
        },
        [](void* data, void* expression) {
            static_cast<List*>(data)->nodes.push_back(static_cast<Node*>(expression));
        },
        [](void* data) -> void* {
            auto& state = *static_cast<List*>(data);
            return state.parser.expressions_from(std::move(state.nodes));
        },
    };
    return static_cast<Node*>(crystal_parse_expression_list(&ops, &list));
}

Node *Parser::parse_multi_assign() {
    const Location location = token_.location();
    bool has_lhs_splat = false;
    int lhs_splat_index = 0;
    Location lhs_splat_location;
    if (token_.type == Tok::OP_STAR) {
        has_lhs_splat = true;
        lhs_splat_index = 0;
        lhs_splat_location = token_.location();
        next_token_skip_space();
    }

    Node *last = parse_expression();
    skip_space();

    const bool last_is_target = multi_assign_target(last) || multi_assign_middle(last);

    switch (token_.type) {
        case Tok::OP_COMMA:
            if (!last_is_target) {
                if (has_lhs_splat) unexpected_token();
                if (last->is(NodeKind::Path)) raise("Multiple assignment is not allowed for constants");
                unexpected_token();
            }
            break;
        case Tok::NEWLINE:
        case Tok::OP_SEMICOLON:
            if (has_lhs_splat && !multi_assign_middle(last)) unexpected_token();
            if (!has_lhs_splat) return last;
            break;
        default:
            if (end_token()) {
                if (has_lhs_splat && !multi_assign_middle(last)) unexpected_token();
                if (!has_lhs_splat) return last;
            } else {
                unexpected_token();
            }
    }

    std::vector<Node *> exps;
    exps.push_back(last);
    int i = 0;
    int assign_index = -1;

    while (token_.type == Tok::OP_COMMA) {
        if (assign_index == -1 && multi_assign_middle(last)) assign_index = i;
        i++;
        next_token_skip_space_or_newline();
        if (token_.type == Tok::OP_STAR) {
            if (assign_index == -1) {
                if (has_lhs_splat) raise("splat assignment already specified");
                has_lhs_splat = true;
                lhs_splat_index = i;
                lhs_splat_location = token_.location();
            } else {
                unexpected_token();
            }
            next_token_skip_space();
        }
        last = parse_op_assign(false);
        if (assign_index == -1 && !multi_assign_target(last) && !multi_assign_middle(last)) unexpected_token();
        exps.push_back(last);
        skip_space();
    }

    if (assign_index == -1 && multi_assign_middle(last)) assign_index = i;
    if (assign_index == -1) unexpected_token();

    std::vector<Node *> targets;
    for (int k = 0; k < assign_index; k++) targets.push_back(multi_assign_left_hand(exps[static_cast<size_t>(k)]));

    Node *assign = exps[static_cast<size_t>(assign_index)];
    std::vector<Node *> values;
    if (assign->is(NodeKind::Assign)) {
        targets.push_back(multi_assign_left_hand(assign->target));
        values.push_back(assign->value_node);
    } else if (assign->is(NodeKind::Call)) {
        assign->name = assign->name.substr(0, assign->name.size() - 1);
        targets.push_back(assign);
        values.push_back(assign->args.back());
        assign->args.pop_back();
    } else {
        raise("BUG: multi_assign index expression can only be Assign or Call");
    }

    if (has_lhs_splat) {
        Node *t = targets[static_cast<size_t>(lhs_splat_index)];
        targets[static_cast<size_t>(lhs_splat_index)] = at(unary(NodeKind::Splat, t), lhs_splat_location);
    }

    for (size_t k = static_cast<size_t>(assign_index) + 1; k < exps.size(); k++) values.push_back(exps[k]);
    if (values.size() != 1) {
        if (has_lhs_splat) {
            if (targets.size() - 1 > values.size()) raise("Multiple assignment count mismatch", location);
        } else {
            if (targets.size() != values.size()) raise("Multiple assignment count mismatch", location);
        }
    }

    Node *multi = make(NodeKind::MultiAssign);
    multi->exps = std::move(targets);
    multi->exps2 = std::move(values);
    at(multi, location);
    return parse_expression_suffix(multi, location);
}

bool Parser::multi_assign_target(Node *exp) {
    switch (exp->kind) {
        case NodeKind::Underscore: case NodeKind::Var: case NodeKind::InstanceVar: case NodeKind::ClassVar:
        case NodeKind::Global:
            return true;
        case NodeKind::Call:
            return !exp->has_parentheses && !exp->block && (!exp->has_any_args() || exp->name == "[]");
        default:
            return false;
    }
}

bool Parser::multi_assign_middle(Node *exp) {
    if (exp->is(NodeKind::Assign)) return true;
    if (exp->is(NodeKind::Call)) return Lexer::is_setter(exp->name) || exp->name == "[]=";
    return false;
}

Node *Parser::multi_assign_left_hand(Node *exp) {
    if (exp->is(NodeKind::Path)) raise("can't assign to constant in multiple assignment", Loc(exp));
    if (exp->is(NodeKind::Call)) {
        Node *obj = exp->obj;
        if (!obj) {
            if (exp->args.empty()) exp = at(var_node(exp->name), exp);
        } else if (obj->is(NodeKind::Global)) {
            if (obj->name == "$~" && exp->name == "[]") raise("global match data cannot be assigned to", Loc(obj));
        }
    }
    if (exp->is(NodeKind::Var)) {
        if (exp->name == "self") raise("can't change the value of self", Loc(exp));
        push_var(exp);
    }
    return exp;
}

Node *Parser::parse_expression() {
    const Location location = token_.location();
    Node *atomic = parse_op_assign();
    return parse_expression_suffix(atomic, location);
}

Node *Parser::parse_expression_suffix(Node *atomic, Location location) {
    auto suffix = [&](auto make_node) {
        slash_is_regex_on();
        next_token_skip_statement_end();
        Node *exp = parse_op_assign_no_control();
        Node *n = make_node(exp);
        return at_end(at(n, location), exp);
    };
    while (true) {
        const CrystalKeyword keyword = token_.vkind == TokValue::Keyword
            ? static_cast<CrystalKeyword>(token_.kw) : CRYSTAL_KW_None;
        switch (crystal_parse_suffix(static_cast<CrystalTokenKind>(token_.type), keyword)) {
            case CRYSTAL_SUFFIX_SPACE:
                next_token();
                break;
            case CRYSTAL_SUFFIX_IF:
                atomic = suffix([&](Node *exp) {
                    Node *n = make(NodeKind::If);
                    n->cond = exp;
                    n->then_ = atomic;
                    n->else_ = nop();
                    return n;
                });
                break;
            case CRYSTAL_SUFFIX_UNLESS:
                atomic = suffix([&](Node *exp) {
                    Node *n = make(NodeKind::Unless);
                    n->cond = exp;
                    n->then_ = atomic;
                    n->else_ = nop();
                    return n;
                });
                break;
            case CRYSTAL_SUFFIX_WHILE:
                raise_at_token("trailing `while` is not supported", token_);
                break;
            case CRYSTAL_SUFFIX_UNTIL:
                raise_at_token("trailing `until` is not supported", token_);
                break;
            case CRYSTAL_SUFFIX_RESCUE: {
                const Location rescue_location = token_.location();
                next_token_skip_space();
                Node *rescue_body = parse_op_assign();
                Node *r = make(NodeKind::Rescue);
                r->body = rescue_body;
                at_end(at(r, rescue_location), rescue_body);
                Node *ex = make(NodeKind::ExceptionHandler);
                ex->exps = {r};
                ex->has_exps = true;
                if (atomic->is(NodeKind::Assign)) {
                    ex->body = atomic->value_node;
                    atomic->value_node = ex;
                } else {
                    ex->body = atomic;
                    atomic = ex;
                }
                at_end(at(ex, location), rescue_body);
                ex->suffix_ = true;
                break;
            }
            case CRYSTAL_SUFFIX_ENSURE: {
                const Location ensure_location = token_.location();
                next_token_skip_space();
                Node *ensure_body = parse_op_assign();
                Node *ex = make(NodeKind::ExceptionHandler);
                ex->ensure_ = ensure_body;
                if (atomic->is(NodeKind::Assign)) {
                    ex->body = atomic->value_node;
                    atomic->value_node = ex;
                } else {
                    ex->body = atomic;
                    atomic = ex;
                }
                at_end(at(ex, location), ensure_body);
                ex->ensure_location = ensure_location;
                ex->suffix_ = true;
                break;
            }
            case CRYSTAL_SUFFIX_STOP:
                return atomic;
            case CRYSTAL_SUFFIX_CHECK_END:
                if (end_token()) return atomic;
                unexpected_token();
        }
    }
}

Node *Parser::parse_op_assign_no_control(bool allow_ops, bool allow_suffix) {
    check_void_expression_keyword();
    return parse_op_assign(allow_ops, allow_suffix);
}

Node *Parser::parse_op_assign(bool allow_ops, bool allow_suffix) {
    const bool has_doc = token_.has_doc;
    const std::string doc = token_.doc_string();
    const Location location = token_.location();

    Node *atomic = parse_question_colon();

    while (true) {
        const Location name_location = token_.location();
        const auto action = crystal_parse_assignment(static_cast<CrystalTokenKind>(token_.type),
                                                     allow_ops, allow_suffix);
        if (action == CRYSTAL_ASSIGN_STOP) break;
        if (action == CRYSTAL_ASSIGN_UNEXPECTED) unexpected_token();
        if (action == CRYSTAL_ASSIGN_SPACE) {
            next_token();
            continue;
        }
        if (action == CRYSTAL_ASSIGN_SIMPLE) {
            slash_is_regex_on();
            if (!can_be_assigned(atomic)) break;

            if (atomic->is(NodeKind::Call) && atomic->name == "[]") {
                next_token_skip_space_or_newline();
                atomic->name = "[]=";
                atomic->name_size_ = 0;
                Node *arg = parse_op_assign_no_control();
                atomic->args.push_back(arg);
                atomic->end_location = EndLoc(arg);
            } else {
                if (atomic->is(NodeKind::Path) && (inside_def() || inside_fun() || is_constant_assignment_)) {
                    raise("dynamic constant assignment. Constants can only be declared at the top level or inside "
                          "other types.");
                }
                if (atomic->is(NodeKind::Path)) is_constant_assignment_ = true;
                if (atomic->is(NodeKind::Var) && atomic->name == "self") raise("can't change the value of self", location);
                if (atomic->is(NodeKind::Call) && !atomic->name.empty() &&
                    (atomic->name.back() == '?' || atomic->name.back() == '!')) {
                    // `start_token` aliases the live token in the original.
                    unexpected_token();
                }
                if (atomic->is(NodeKind::Call)) atomic = at(var_node(atomic->name), atomic);

                next_token_skip_space_or_newline();

                const bool needs_new_scope =
                    crystal_parse_assignment_scope(static_cast<CrystalNodeKind>(atomic->kind), def_nest_ != 0);
                if (atomic->is(NodeKind::Var) && atomic->special_var()) assigns_special_var_ = true;

                bool returned_uninitialized = false;
                Node *atomic_value = with_isolated_var_scope(needs_new_scope, [&]() -> Node * {
                    if (tok_kw(Keyword::UNINITIALIZED) &&
                        (atomic->is(NodeKind::Var) || atomic->is(NodeKind::InstanceVar) ||
                         atomic->is(NodeKind::ClassVar) || atomic->is(NodeKind::Global))) {
                        push_var(atomic);
                        next_token_skip_space();
                        Node *type = parse_bare_proc_type();
                        Node *u = make(NodeKind::UninitializedVar);
                        u->var = atomic;
                        u->declared_type = type;
                        atomic = at_end(at(u, location), type);
                        returned_uninitialized = true;
                        return atomic;
                    }
                    if (atomic->is(NodeKind::Var) && !is_var(atomic->name)) {
                        assigned_vars_.push_back(atomic->name);
                        Node *value = parse_op_assign_no_control();
                        assigned_vars_.pop_back();
                        return value;
                    }
                    return parse_op_assign_no_control();
                });
                if (returned_uninitialized) return atomic;

                if (atomic->is(NodeKind::Path)) is_constant_assignment_ = false;
                push_var(atomic);

                Node *a = make(NodeKind::Assign);
                a->target = atomic;
                a->value_node = atomic_value;
                at(a, location);
                a->assign_doc(has_doc, doc);
                atomic = a;
            }
        } else {
            if (!can_be_assigned(atomic)) break;
            if (atomic->is(NodeKind::Path)) raise("can't reassign to constant");
            if (atomic->is(NodeKind::Var) && atomic->name == "self") raise("can't change the value of self", location);
            if (atomic->is(NodeKind::Call) && atomic->name != "[]" && !var_in_scope(atomic->name)) {
                raise(std::string("'") + TokName(token_.type) + "' before definition of '" + atomic->name + "'");
            }
            push_var(atomic);
            std::string method = TokName(token_.type);
            const std::string tos = token_.to_s();
            method = method.substr(0, tos.size() - 1);
            next_token_skip_space_or_newline();
            Node *value = parse_op_assign_no_control();
            Node *op = make(NodeKind::OpAssign);
            op->target = atomic;
            op->value = method;
            op->value_node = value;
            at(op, location);
            op->name_location = name_location;
            atomic = op;
        }
        allow_ops = true;
    }
    return atomic;
}

Node *Parser::parse_question_colon() {
    static constexpr CrystalParseTernaryOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Parser*>(data)->token_.type);
        },
        [](void* data) -> void* { return static_cast<Parser*>(data)->parse_range(); },
        [](void* data, void* condition) {
            auto& parser = *static_cast<Parser*>(data);
            parser.check_void_value(static_cast<Node*>(condition), parser.token_.location());
            parser.next_token_skip_space_or_newline();
            ++parser.no_type_declaration_;
        },
        [](void* data) {
            auto& parser = *static_cast<Parser*>(data);
            parser.skip_space_or_newline();
            parser.check(Tok::OP_COLON);
            parser.next_token_skip_space_or_newline();
        },
        [](void* data, void* condition, void* true_value, void* false_value) -> void* {
            auto& parser = *static_cast<Parser*>(data);
            --parser.no_type_declaration_;
            Node* n = parser.make(NodeKind::If);
            n->cond = static_cast<Node*>(condition);
            n->then_ = static_cast<Node*>(true_value);
            n->else_ = static_cast<Node*>(false_value);
            n->ternary = true;
            return parser.at_end(parser.at(n, n->cond), n->else_);
        },
    };
    return static_cast<Node*>(crystal_parse_ternary(&ops, this));
}

Node *Parser::parse_range() {
    struct Range {
        Parser& parser;
        Location location;
    };
    Range range{*this, token_.location()};
    static constexpr CrystalParseRangeOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Range*>(data)->parser.token_.type);
        },
        [](void* data, bool omitted) -> void* {
            auto& parser = static_cast<Range*>(data)->parser;
            return omitted ? parser.nop() : parser.parse_or();
        },
        [](void* data, void* lhs, bool exclusive) -> void* {
            auto& state = *static_cast<Range*>(data);
            return state.parser.new_range(static_cast<Node*>(lhs), state.location, exclusive);
        },
    };
    return static_cast<Node*>(crystal_parse_range(&ops, &range));
}

Node *Parser::new_range(Node *exp, Location location, bool exclusive) {
    Location end_location = token_end_location();
    check_void_value(exp, location);
    next_token_skip_space();
    check_void_expression_keyword();
    Node *right;
    const bool at_end_token = end_token();
    if (crystal_parse_omits_range_end(static_cast<CrystalTokenKind>(token_.type), at_end_token)) {
        right = nop();
    } else {
        right = parse_or();
        end_location = EndLoc(right);
    }
    Node *r = make(NodeKind::RangeLiteral);
    r->left = exp;
    r->right = right;
    r->exclusive = exclusive;
    return at_end(at(r, location), end_location);
}

Node* Parser::parse_binary(CrystalPrecedence precedence, ParseOperand operand) {
    struct Binary {
        Parser& parser;
        ParseOperand operand;
        Location location;
        CrystalPrecedence precedence;
    };
    Binary context{*this, operand, token_.location(), precedence};
    static constexpr CrystalParseBinaryOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Binary*>(data)->parser.token_.type);
        },
        [](void* data) { static_cast<Binary*>(data)->parser.next_token(); },
        [](void* data) -> void* {
            auto& state = *static_cast<Binary*>(data);
            return (state.parser.*state.operand)();
        },
        [](const void* data) -> char {
            const std::string value = static_cast<const Binary*>(data)->parser.token_.value_s();
            return value.empty() ? '\0' : value.front();
        },
        [](void* data, void* lhs, CrystalNodeKind kind, bool right_associative, char signed_prefix) -> void* {
            auto& state = *static_cast<Binary*>(data);
            auto& parser = state.parser;
            auto* left = static_cast<Node*>(lhs);
            if (!signed_prefix) parser.check_void_value(left, state.location);
            const std::string method = signed_prefix ? std::string(1, signed_prefix) : TokName(parser.token_.type);
            const Location name_location = parser.token_.location();
            if (signed_prefix) {
                // Resume immediately after the sign so the right operand sees an unsigned token.
                parser.set_current_pos(parser.token_.start + 1);
                parser.next_token();
            } else {
                if (state.precedence != CRYSTAL_PREC_ADD) parser.slash_is_regex_on();
                parser.next_token_skip_space_or_newline();
            }
            Node* right = right_associative ? parser.parse_pow() : (parser.*state.operand)();
            Node* n;
            if (kind == CRYSTAL_NODE_Call) {
                n = parser.call_node(left, method, {right});
            } else {
                n = parser.make(static_cast<NodeKind>(kind));
                n->left = left;
                n->right = right;
            }
            n = parser.at_end(parser.at(n, state.location), right);
            if (n->is(NodeKind::Call)) n->name_location = name_location;
            return n;
        },
    };
    return static_cast<Node*>(crystal_parse_binary(precedence, &ops, &context));
}

Node* Parser::parse_or() { return parse_binary(CRYSTAL_PREC_OR, &Parser::parse_and); }
Node* Parser::parse_and() { return parse_binary(CRYSTAL_PREC_AND, &Parser::parse_equality); }
Node* Parser::parse_equality() { return parse_binary(CRYSTAL_PREC_ORDER, &Parser::parse_cmp); }
Node* Parser::parse_cmp() { return parse_binary(CRYSTAL_PREC_COMPARE, &Parser::parse_logical_or); }
Node* Parser::parse_logical_or() { return parse_binary(CRYSTAL_PREC_BIT_OR, &Parser::parse_logical_and); }
Node* Parser::parse_logical_and() { return parse_binary(CRYSTAL_PREC_BIT_AND, &Parser::parse_shift); }
Node* Parser::parse_shift() { return parse_binary(CRYSTAL_PREC_SHIFT, &Parser::parse_add_or_sub); }
Node* Parser::parse_mul_or_div() { return parse_binary(CRYSTAL_PREC_MULTIPLY, &Parser::parse_pow); }
Node* Parser::parse_pow() { return parse_binary(CRYSTAL_PREC_POWER, &Parser::parse_prefix); }

Node* Parser::parse_add_or_sub() { return parse_binary(CRYSTAL_PREC_ADD, &Parser::parse_mul_or_div); }

Node *Parser::parse_prefix() {
    static constexpr CrystalParsePrefixOps ops{
        [](const void* data) {
            const auto& token = static_cast<const Parser*>(data)->token_;
            const Location loc = token.location();
            return CrystalParseToken{static_cast<CrystalTokenKind>(token.type), {loc.line, loc.column}};
        },
        [](void* data) {
            auto& parser = *static_cast<Parser*>(data);
            parser.next_token_skip_space_or_newline();
            parser.check_void_expression_keyword();
        },
        [](void* data) -> void* { return static_cast<Parser*>(data)->parse_atomic_with_method(); },
        [](void* data, CrystalParseToken token, CrystalNodeKind kind, void* operand) -> void* {
            auto& parser = *static_cast<Parser*>(data);
            Location location{token.location.line, token.location.column};
            auto* arg = static_cast<Node*>(operand);
            if (kind == CRYSTAL_NODE_Not)
                return parser.at_end(parser.at(parser.unary(NodeKind::Not, arg), location), arg);
            Node* call = parser.at_end(parser.at(parser.call_node(arg, crystal_token_name(token.kind)), location), arg);
            call->name_location = location;
            return call;
        },
    };
    return static_cast<Node*>(crystal_parse_prefix(&ops, this));
}

namespace {
const std::initializer_list<Tok> kAtomicWithMethodCheck = {
    Tok::IDENT, Tok::CONST, Tok::OP_PLUS, Tok::OP_MINUS, Tok::OP_STAR, Tok::OP_SLASH, Tok::OP_SLASH_SLASH,
    Tok::OP_PERCENT, Tok::OP_BAR, Tok::OP_AMP, Tok::OP_CARET, Tok::OP_TILDE, Tok::OP_BANG, Tok::OP_STAR_STAR,
    Tok::OP_LT_LT, Tok::OP_LT, Tok::OP_LT_EQ, Tok::OP_EQ_EQ, Tok::OP_BANG_EQ, Tok::OP_EQ_TILDE, Tok::OP_BANG_TILDE,
    Tok::OP_GT_GT, Tok::OP_GT, Tok::OP_GT_EQ, Tok::OP_LT_EQ_GT, Tok::OP_EQ_EQ_EQ, Tok::OP_LSQUARE_RSQUARE,
    Tok::OP_LSQUARE_RSQUARE_EQ, Tok::OP_LSQUARE_RSQUARE_QUESTION, Tok::OP_LSQUARE, Tok::OP_AMP_PLUS,
    Tok::OP_AMP_MINUS, Tok::OP_AMP_STAR, Tok::OP_AMP_STAR_STAR,
};
}  // namespace

Node *Parser::parse_atomic_with_method() {
    const Location location = token_.location();
    Node *atomic = parse_atomic();
    return parse_atomic_method_suffix(atomic, location);
}

Node *Parser::parse_atomic_method_suffix(Node *atomic, Location location) {
    while (true) {
        switch (crystal_receiver_suffix(static_cast<CrystalTokenKind>(token_.type),
                                        static_cast<CrystalNodeKind>(atomic->kind), false)) {
            case CRYSTAL_RECEIVER_SPACE:
                next_token();
                break;
            case CRYSTAL_RECEIVER_NEWLINE: {
                // Allow '.' after newline for chaining calls.
                const bool ok = lookahead(
                    [&] {
                        next_token_skip_space_or_newline();
                        return token_.type == Tok::OP_PERIOD;
                    },
                    true);
                if (!ok) return atomic;
                break;
            }
            case CRYSTAL_RECEIVER_DOT: {
                check_void_value(atomic, location);
                wants_regex_ = false;
                wants_def_or_macro_name_begin();
                try {
                    next_token_skip_space_or_newline();
                } catch (...) {
                    wants_def_or_macro_name_end();
                    throw;
                }
                wants_def_or_macro_name_end();

                if (token_.type == Tok::INSTANCE_VAR) {
                    atomic = at(parse_read_instance_var(atomic), location);
                    break;
                }

                check(kAtomicWithMethodCheck);

                if (Node* special = parse_special_receiver_method(atomic, special_receiver_method())) {
                    atomic = at(special, location);
                } else if (token_.type == Tok::OP_BANG) {
                    atomic = at(parse_negation_suffix(atomic), location);
                    atomic = parse_atomic_method_suffix_special(atomic, location);
                } else if (token_.type == Tok::OP_LSQUARE) {
                    return parse_atomic_method_suffix(atomic, location);
                } else {
                    std::string name =
                        (token_.type == Tok::IDENT || token_.type == Tok::CONST) ? value_s() : TokName(token_.type);
                    const Location name_location = token_.location();
                    Location end_location = token_end_location();

                    wants_regex_ = false;
                    next_token();

                    bool space_consumed = false;
                    if (token_.type == Tok::SPACE) {
                        wants_regex_ = true;
                        next_token();
                        space_consumed = true;
                    }

                    const auto assignment = crystal_method_assignment(static_cast<CrystalTokenKind>(token_.type));
                    if (assignment == CRYSTAL_METHOD_SETTER) {
                        Node *call = call_node(atomic, name);
                        if (!can_be_assigned(call)) unexpected_token();
                        Node* arg = parse_setter_argument(end_location);
                        at_end(at(call, location), end_location);
                        call->name = name + "=";
                        call->args = {arg};
                        call->name_location = name_location;
                        atomic = call;
                        break;
                    } else if (assignment == CRYSTAL_METHOD_COMPOUND_ASSIGN) {
                        Node *call = call_node(atomic, name);
                        if (!can_be_assigned(call)) unexpected_token();
                        const Location op_name_location = token_.location();
                        std::string method = TokName(token_.type);
                        method = method.substr(0, method.size() - 1);
                        next_token_skip_space_or_newline();
                        Node *value = parse_op_assign();
                        at(call, location);
                        call->name_location = name_location;
                        Node *op = make(NodeKind::OpAssign);
                        op->target = call;
                        op->value = method;
                        op->value_node = value;
                        at(op, location);
                        op->name_location = op_name_location;
                        atomic = op;
                        break;
                    }

                    std::optional<CallArgs> call_args = preserve_stop_on_do(false, [&] {
                        return space_consumed ? parse_call_args_space_consumed() : parse_call_args();
                    });
                    std::vector<Node *> args;
                    Node *block = nullptr;
                    Node *block_arg = nullptr;
                    std::vector<Node *> named_args;
                    bool has_named = false;
                    bool has_parentheses = false;
                    if (call_args) {
                        args = call_args->args;
                        block = call_args->block;
                        block_arg = call_args->block_arg;
                        named_args = call_args->named_args;
                        has_named = call_args->has_named_args;
                        has_parentheses = call_args->has_parentheses;
                    }
                    block = parse_block(block, stop_on_do_);
                    Node *call = call_node(atomic, name, args, block, block_arg, has_named ? &named_args : nullptr);
                    call->has_parentheses = has_parentheses;
                    call->name_location = name_location;
                    if (block && EndLoc(block).known()) {
                        call->end_location = EndLoc(block);
                    } else if (call_args && call_args->end_location.known()) {
                        call->end_location = call_args->end_location;
                    } else {
                        call->end_location = end_location;
                    }
                    at(call, location);
                    atomic = call;
                }
                break;
            }
            case CRYSTAL_RECEIVER_EMPTY_INDEX:
                atomic = parse_index_suffix(atomic, location, true);
                break;
            case CRYSTAL_RECEIVER_INDEX:
                atomic = parse_index_suffix(atomic, location, false);
                break;
            default:
                return atomic;
        }
    }
}

Node *Parser::parse_index_suffix(Node* receiver, Location location, bool empty) {
    check_void_value(receiver, location);
    const Location name_location = token_.location();
    struct Context {
        Parser* parser;
        std::optional<CallArgs> args{};
        Location end{};
    } context{this};
    static const CrystalIndexSuffixParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.end = p.token_end_location();
            p.wants_regex_ = false;
            p.next_token_skip_space();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space_or_newline();
            c.args = p.preserve_stop_on_do(false, [&] {
                return p.parse_call_args_space_consumed(false, true, true, Tok::OP_RSQUARE, true);
            });
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.skip_space_or_newline();
            p.check(Tok::OP_RSQUARE);
            c.end = p.token_end_location();
            p.wants_regex_ = false;
            p.next_token();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data, bool question) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (question) {
                c.end = p.token_end_location();
                p.next_token_skip_space();
            } else {
                p.skip_space();
            }
        },
    };
    const bool question = crystal_parse_index_suffix(&ops, &context, empty);
    const CallArgs args = context.args ? std::move(*context.args) : CallArgs{};
    Node* call = at(call_node(receiver, question ? "[]?" : "[]", args.args, args.block, args.block_arg,
                              args.has_named_args ? &args.named_args : nullptr), location);
    call->name_location = name_location;
    call->end_location = context.end;
    call->name_size_ = 0;
    if (!empty) call->args_in_brackets = true;
    return call;
}

Node *Parser::parse_atomic_method_suffix_special(Node *call, Location location) {
    if (crystal_receiver_suffix(static_cast<CrystalTokenKind>(token_.type),
                                static_cast<CrystalNodeKind>(call->kind), true) != CRYSTAL_RECEIVER_STOP) {
        return parse_atomic_method_suffix(call, location);
    }
    return call;
}

Node *Parser::parse_setter_argument(Location& end) {
    struct Context {
        Parser* parser;
        Location& end;
    } context{this, end};
    static const CrystalSetterArgParseOps ops{
        [](void* data, bool skip_space) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (skip_space) p.next_token_skip_space();
            else p.next_token();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) -> uint32_t { return static_cast<Context*>(data)->parser->current_char(); },
        [](void* data) { static_cast<Context*>(data)->parser->skip_space_or_newline(); },
        [](void* data, bool allow_splat) -> void* {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* argument = allow_splat ? p.parse_single_arg() : p.parse_op_assign_no_control();
            c.end = EndLoc(argument);
            return argument;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.check(Tok::OP_RPAREN);
            c.end = p.token_end_location();
            p.next_token();
        },
    };
    return static_cast<Node*>(crystal_parse_setter_argument(&ops, &context));
}

Node *Parser::parse_single_arg() {
    if (token_.type == Tok::OP_STAR) {
        const Location location = token_.location();
        next_token_skip_space();
        Node *arg = parse_op_assign_no_control();
        return at_end(at(unary(NodeKind::Splat, arg), location), arg);
    }
    return parse_op_assign_no_control();
}

Node *Parser::parse_is_a(Node *atomic) {
    next_token_skip_space();
    Node *type;
    Location end_location;
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        type = parse_bare_proc_type();
        skip_space_or_newline();
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    } else {
        type = parse_union_type();
        end_location = EndLoc(type);
    }
    Node *n = make(NodeKind::IsA);
    n->obj = atomic;
    n->right = type;
    return at_end(n, end_location);
}

Node *Parser::parse_as(Node *atomic, NodeKind klass) {
    next_token_skip_space();
    Node *type;
    Location end_location;
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        type = parse_bare_proc_type();
        skip_space_or_newline();
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    } else {
        type = parse_union_type();
        end_location = token_end_location();
    }
    Node *n = make(klass);
    n->obj = atomic;
    n->right = type;
    return at_end(n, end_location);
}

Node *Parser::parse_responds_to(Node *atomic) {
    next_token();
    std::string name;
    Location end_location;
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        name = parse_responds_to_name();
        next_token_skip_space_or_newline();
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    } else if (token_.type == Tok::SPACE) {
        next_token();
        name = parse_responds_to_name();
        end_location = token_end_location();
        next_token_skip_space();
    } else {
        unexpected_token("expected space or '('");
    }
    Node *n = make(NodeKind::RespondsTo);
    n->obj = atomic;
    n->name = name;
    return at_end(n, end_location);
}

std::string Parser::parse_responds_to_name() {
    if (token_.type != Tok::SYMBOL) unexpected_token("expected symbol");
    return value_s();
}

Node *Parser::parse_nil_q(Node *atomic) {
    Location end_location = token_end_location();
    next_token();
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    }
    Node *n = make(NodeKind::IsA);
    n->obj = atomic;
    n->right = path_global("Nil");
    n->nil_check = true;
    return at_end(n, end_location);
}

Node *Parser::parse_negation_suffix(Node *atomic) {
    Location end_location = token_end_location();
    next_token();
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    }
    return at_end(unary(NodeKind::Not, atomic), end_location);
}

Node *Parser::parse_read_instance_var(Node *atomic) {
    const std::string ivar_name = value_s();
    const Location end_location = token_end_location();
    next_token_skip_space();
    Node *n = make(NodeKind::ReadInstanceVar);
    n->obj = atomic;
    n->name = ivar_name;
    n->end_location = end_location;
    return n;
}

Node *Parser::parse_atomic() {
    const Location location = token_.location();
    Node *atomic = parse_atomic_without_location();
    if (!Loc(atomic).known()) atomic->location = location;
    return atomic;
}

Node *Parser::parse_atomic_without_location() {
    switch (token_.type) {
        case Tok::OP_LPAREN: return parse_parenthesized_expression();
        case Tok::OP_LSQUARE_RSQUARE: return parse_empty_array_literal();
        case Tok::OP_LSQUARE: return parse_array_literal();
        case Tok::OP_LCURLY: return parse_hash_or_tuple_literal();
        case Tok::OP_LCURLY_LCURLY: return parse_percent_macro_expression();
        case Tok::OP_LCURLY_PERCENT: return parse_percent_macro_control();
        case Tok::OP_COLON_COLON: return parse_generic_or_global_call();
        case Tok::OP_MINUS_GT: return parse_fun_literal();
        case Tok::OP_AT_LSQUARE: return parse_annotation();
        case Tok::NUMBER: {
            wants_regex_ = false;
            Node *n = make(NodeKind::NumberLiteral);
            n->value = value_s();
            n->number_kind = token_.number_kind;
            return node_and_next_token(n);
        }
        case Tok::CHAR: {
            Node *n = make(NodeKind::CharLiteral);
            n->ch = token_.ch;
            return node_and_next_token(n);
        }
        case Tok::STRING:
        case Tok::DELIMITER_START:
            return parse_delimiter();
        case Tok::STRING_ARRAY_START: return parse_string_or_symbol_array(NodeKind::StringLiteral, "String");
        case Tok::SYMBOL_ARRAY_START: return parse_string_or_symbol_array(NodeKind::SymbolLiteral, "Symbol");
        case Tok::SYMBOL: {
            Node *n = make(NodeKind::SymbolLiteral);
            n->value = value_s();
            return node_and_next_token(n);
        }
        case Tok::GLOBAL:
            raise("$global_variables are not supported, use @@class_variables instead");
        case Tok::OP_DOLLAR_TILDE:
        case Tok::OP_DOLLAR_QUESTION: {
            const Location location = token_.location();
            Node *var = at(var_node(token_.to_s()), location);
            bool eq = false;
            lookahead(
                [&] {
                    next_token_skip_space();
                    eq = token_.type == Tok::OP_EQ;
                    return false;
                },
                true);
            if (eq) {
                push_var(var);
                return node_and_next_token(var);
            }
            Node *g = make(NodeKind::Global);
            g->name = var->name;
            return node_and_next_token(at(g, location));
        }
        case Tok::GLOBAL_MATCH_DATA_INDEX: {
            bool eq = false;
            lookahead(
                [&] {
                    next_token_skip_space();
                    eq = token_.type == Tok::OP_EQ;
                    return false;
                },
                true);
            if (eq) raise("global match data cannot be assigned to");
            const std::string value = value_s();
            const CrystalMatchIndex index = crystal_parse_match_index(sv_make(value.data(), value.size()));
            if (!index.valid) {
                raise("Index $" + std::string(index.digits.ptr, index.digits.len) + " doesn't fit in an Int32");
            }
            const Location location = token_.location();
            Node *g = make(NodeKind::Global);
            g->name = "$~";
            at(g, location);
            return node_and_next_token(call_node(g, index.question ? "[]?" : "[]", {number_literal(index.value)}));
        }
        case Tok::MAGIC_LINE:
            return node_and_next_token(number_literal(token_.location().line));
        case Tok::MAGIC_END_LINE:
            raise_at_token("__END_LINE__ can only be used in default parameter value", token_);
        case Tok::MAGIC_FILE:
            return node_and_next_token(string_literal(filename.empty() ? "?" : filename));
        case Tok::MAGIC_DIR: {
            const StrView dir = crystal_magic_directory(sv_make(filename.data(), filename.size()));
            return node_and_next_token(string_literal(std::string(dir.ptr, dir.len)));
        }
        case Tok::IDENT:
            if (token_.vkind == TokValue::Keyword) {
                switch (token_.kw) {
                    case Keyword::BEGIN: return check_type_declaration([&] { return parse_begin(); });
                    case Keyword::NIL:
                        return check_type_declaration([&] { return node_and_next_token(make(NodeKind::NilLiteral)); });
                    case Keyword::TRUE:
                        return check_type_declaration([&] {
                            Node *n = make(NodeKind::BoolLiteral);
                            n->bool_value = true;
                            return node_and_next_token(n);
                        });
                    case Keyword::FALSE:
                        return check_type_declaration([&] {
                            Node *n = make(NodeKind::BoolLiteral);
                            n->bool_value = false;
                            return node_and_next_token(n);
                        });
                    case Keyword::YIELD: return check_type_declaration([&] { return parse_yield(); });
                    case Keyword::WITH: return check_type_declaration([&] { return parse_yield_with_scope(); });
                    case Keyword::ABSTRACT:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't use abstract", [&]() -> Node * {
                                const Token doc_token = token_;
                                next_token_skip_space_or_newline();
                                if (value_is(Keyword::DEF)) return parse_def(true, &doc_token);
                                if (value_is(Keyword::CLASS)) return parse_class_def(true, false, &doc_token);
                                if (value_is(Keyword::STRUCT)) return parse_class_def(true, true, &doc_token);
                                unexpected_token();
                            });
                        });
                    case Keyword::DEF:
                        return check_type_declaration(
                            [&] { return check_not_inside_def("can't define def", [&] { return parse_def(); }); });
                    case Keyword::MACRO:
                        return check_type_declaration(
                            [&] { return check_not_inside_def("can't define macro", [&] { return parse_macro(); }); });
                    case Keyword::REQUIRE:
                        return check_type_declaration(
                            [&] { return check_not_inside_def("can't require", [&] { return parse_require(); }); });
                    case Keyword::CASE: return check_type_declaration([&] { return parse_case(); });
                    case Keyword::SELECT: return check_type_declaration([&] { return parse_select(); });
                    case Keyword::IF: return check_type_declaration([&] { return parse_if(); });
                    case Keyword::UNLESS: return check_type_declaration([&] { return parse_unless(); });
                    case Keyword::INCLUDE:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't include",
                                                        [&] { return parse_include_or_extend(NodeKind::Include); });
                        });
                    case Keyword::EXTEND:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't extend",
                                                        [&] { return parse_include_or_extend(NodeKind::Extend); });
                        });
                    case Keyword::CLASS:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define class", [&] { return parse_class_def(); });
                        });
                    case Keyword::STRUCT:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define struct",
                                                        [&] { return parse_class_def(false, true); });
                        });
                    case Keyword::MODULE:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define module", [&] { return parse_module_def(); });
                        });
                    case Keyword::ENUM:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define enum", [&] { return parse_enum_def(); });
                        });
                    case Keyword::WHILE:
                        return check_type_declaration([&] { return parse_while_or_until(NodeKind::While); });
                    case Keyword::UNTIL:
                        return check_type_declaration([&] { return parse_while_or_until(NodeKind::Until); });
                    case Keyword::RETURN:
                        return check_type_declaration([&] { return parse_control_expression(NodeKind::Return); });
                    case Keyword::NEXT:
                        return check_type_declaration([&] { return parse_control_expression(NodeKind::Next); });
                    case Keyword::BREAK:
                        return check_type_declaration([&] { return parse_control_expression(NodeKind::Break); });
                    case Keyword::LIB:
                        return check_type_declaration(
                            [&] { return check_not_inside_def("can't define lib", [&] { return parse_lib(); }); });
                    case Keyword::FUN:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define fun", [&] { return parse_fun_def(true, true); });
                        });
                    case Keyword::ALIAS:
                        return check_type_declaration(
                            [&] { return check_not_inside_def("can't define alias", [&] { return parse_alias(); }); });
                    case Keyword::POINTEROF: return check_type_declaration([&] { return parse_pointerof(); });
                    case Keyword::SIZEOF:
                        return check_type_declaration([&] { return parse_sizeof(NodeKind::SizeOf); });
                    case Keyword::INSTANCE_SIZEOF:
                        return check_type_declaration([&] { return parse_sizeof(NodeKind::InstanceSizeOf); });
                    case Keyword::ALIGNOF:
                        return check_type_declaration([&] { return parse_sizeof(NodeKind::AlignOf); });
                    case Keyword::INSTANCE_ALIGNOF:
                        return check_type_declaration([&] { return parse_sizeof(NodeKind::InstanceAlignOf); });
                    case Keyword::OFFSETOF: return check_type_declaration([&] { return parse_offsetof(); });
                    case Keyword::TYPEOF: return check_type_declaration([&] { return parse_typeof(); });
                    case Keyword::PRIVATE:
                        return check_type_declaration([&] { return parse_visibility_modifier(Visibility::Private); });
                    case Keyword::PROTECTED:
                        return check_type_declaration([&] { return parse_visibility_modifier(Visibility::Protected); });
                    case Keyword::ASM: return check_type_declaration([&] { return parse_asm(); });
                    case Keyword::ANNOTATION:
                        return check_type_declaration([&] {
                            return check_not_inside_def("can't define annotation",
                                                        [&] { return parse_annotation_def(); });
                        });
                    default:
                        return set_visibility(parse_var_or_call());
                }
            }
            return set_visibility(parse_var_or_call());
        case Tok::CONST: return parse_generic_or_custom_literal();
        case Tok::INSTANCE_VAR:
            if (in_macro_expression_ && value_is_str("@type")) is_macro_def_ = true;
            return new_node_check_type_declaration(NodeKind::InstanceVar);
        case Tok::CLASS_VAR: return new_node_check_type_declaration(NodeKind::ClassVar);
        case Tok::UNDERSCORE: return node_and_next_token(make(NodeKind::Underscore));
        default: unexpected_token_in_atomic();
    }
}

Node *Parser::parse_type_declaration(Node *var) {
    struct Context {
        Parser* parser;
        Node* type = nullptr;
        Node* value = nullptr;
    } context{this};
    static const CrystalVariableDeclarationParseOps ops{
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.type = p.parse_bare_proc_type();
            p.skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.value = c.parser->parse_op_assign_no_control();
        },
    };
    crystal_parse_variable_declaration(&ops, &context);
    Node* node = make(NodeKind::TypeDeclaration);
    node->var = var;
    node->declared_type = context.type;
    node->value_node = context.value;
    at(node, var);
    return at_end(node, context.value ? context.value : context.type);
}

bool Parser::next_comes_colon_space() {
    if (no_type_declaration_ != 0) return false;
    const int position = current_pos();
    const bool matches = crystal_lookahead_colon_space(current_char(), [](void* data) -> uint32_t {
        return static_cast<Parser*>(data)->next_char_no_column_increment();
    }, this);
    set_current_pos(position);
    return matches;
}

Node *Parser::new_node_check_type_declaration(NodeKind klass) {
    const std::string name = value_s();
    Node *var = make(klass);
    var->name = name;
    at(var, token_.location());
    var->end_location = token_end_location();
    wants_regex_ = false;
    next_token();
    const bool space_after_name = token_.type == Tok::SPACE;
    skip_space();
    if (no_type_declaration_ == 0 && token_.type == Tok::OP_COLON) {
        if (!space_after_name) {
            warn(token_.location(),
                 "space required before colon in type declaration (run `crystal tool format` to fix this)");
        }
        return parse_type_declaration(var);
    }
    return var;
}

Node *Parser::parse_generic_or_custom_literal() {
    Node *type = parse_generic(true);
    skip_space();
    return parse_custom_literal(type);
}

Node *Parser::parse_custom_literal(Node *type) {
    struct Context {
        Parser* parser;
        Node* body = nullptr;
    } context{this};
    static const CrystalTypedLiteralParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.body = c.parser->parse_hash_or_tuple_literal(false);
            return static_cast<CrystalNodeKind>(c.body->kind);
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.skip_space();
            return p.tok_kw(Keyword::OF);
        },
        [](void* data, bool has_of) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (has_of) p.unexpected_token();
            p.raise("BUG: tuple_or_hash should be tuple or hash");
        },
    };
    const auto kind = static_cast<NodeKind>(crystal_typed_literal(&ops, &context,
                                                                  static_cast<CrystalTokenKind>(token_.type)));
    if (kind == NodeKind::Nop) return type;
    Node* literal = context.body;
    if (kind == NodeKind::ArrayLiteral) {
        literal = make(kind);
        literal->exps = context.body->exps;
        at(literal, context.body);
    }
    literal->name_node = type;
    return literal;
}

Node *Parser::parse_annotation() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    const Location location = token_.location();
    next_token_skip_space();
    Node *name = parse_path();
    skip_space();

    std::vector<Node *> args;
    std::vector<Node *> named_args;
    bool has_named = false;

    if (token_.type == Tok::OP_LPAREN) {
        open("annotation", token_.location(), [&] {
            next_token_skip_space_or_newline();
            while (token_.type != Tok::OP_RPAREN) {
                if (token_.type == Tok::IDENT && current_char() == ':') {
                    named_args = parse_named_args(token_.location(), nullptr, true);
                    has_named = true;
                    check(Tok::OP_RPAREN);
                    break;
                } else {
                    args.push_back(parse_call_arg());
                }
                skip_space_or_newline();
                if (token_.type == Tok::OP_COMMA) next_token_skip_space_or_newline();
            }
            next_token_skip_space();
            return 0;
        });
    }
    check(Tok::OP_RSQUARE);
    const Location end_location = token_end_location();
    wants_regex_ = false;
    next_token_skip_space();

    Node *ann = make(NodeKind::Annotation);
    ann->name_node = name;
    ann->args = std::move(args);
    if (has_named) {
        ann->named_args = std::move(named_args);
        ann->has_named_args = true;
    }
    at_end(at(ann, location), end_location);
    ann->assign_doc(has_doc, doc);
    return ann;
}

Node *Parser::parse_begin() {
    const Location begin_location = token_.location();
    slash_is_regex_on();
    next_token_skip_statement_end();
    Node *exps = parse_expressions();
    auto [node, end_location] = parse_exception_handler(exps, false, begin_location);
    if (!node->is(NodeKind::ExceptionHandler) &&
        (!node->is(NodeKind::Expressions) || node->keyword != ExpressionsKeyword::None)) {
        node = new_expressions({node});
    }
    at_end(at(node, begin_location), end_location);
    if (node->is(NodeKind::Expressions)) node->keyword = ExpressionsKeyword::Begin;
    return node;
}

std::pair<Node *, Location> Parser::parse_exception_handler(Node *exp, bool implicit, Location begin_location) {
    struct Context {
        Parser* parser;
        Location begin;
        Location rescue_location{};
        Location else_location{};
        Location ensure_location{};
        Location end_location{};
        std::vector<Node*> rescues{};
        Node* else_body = nullptr;
        Node* ensure_body = nullptr;
    } context{this, begin_location.known() ? begin_location : Loc(exp)};
    static const CrystalExceptionParseOps ops{
        [](void* data) -> CrystalKeyword {
            const auto& token = static_cast<Context*>(data)->parser->token_;
            return token.type == Tok::IDENT && token.vkind == TokValue::Keyword
                ? static_cast<CrystalKeyword>(token.kw) : CRYSTAL_KW_None;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.rescue_location = p.token_.location();
            if (!c.begin.known()) c.begin = c.rescue_location;
            Node* rescue = p.parse_rescue();
            c.rescues.push_back(rescue);
            return rescue->has_exps;
        },
        [](void* data, CrystalKeyword keyword) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const bool is_else = keyword == CRYSTAL_KW_ELSE;
            Location& location = is_else ? c.else_location : c.ensure_location;
            Node*& body = is_else ? c.else_body : c.ensure_body;
            location = p.token_.location();
            if (!c.begin.known()) c.begin = location;
            p.next_token_skip_statement_end();
            body = p.parse_expressions();
            p.skip_statement_end();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.end_location = p.token_end_location();
            p.check_ident(Keyword::END);
            p.slash_is_not_regex();
            p.next_token_skip_space();
        },
        [](void* data, const char* message, bool at_else) {
            auto& c = *static_cast<Context*>(data);
            if (at_else) c.parser->raise_at_token(message, c.parser->token_, 4);
            c.parser->raise(message, c.rescue_location);
        },
    };
    const bool has_rescues = crystal_parse_exception_clauses(&ops, &context);
    if (!has_rescues && !context.ensure_body) return {exp, context.end_location};

    Node* handler = make(NodeKind::ExceptionHandler);
    handler->body = exp;
    if (has_rescues) {
        handler->exps = std::move(context.rescues);
        handler->has_exps = true;
    }
    handler->else_ = context.else_body;
    handler->ensure_ = context.ensure_body;
    at_end(at(handler, context.begin), context.end_location);
    if (implicit) handler->implicit = true;
    handler->else_location = context.else_location;
    handler->ensure_location = context.ensure_location;
    return {handler, context.end_location};
}

Node *Parser::parse_rescue() {
    const Location location = token_.location();
    Location end_location = token_end_location();
    next_token_skip_space();

    struct Context {
        Parser* parser;
        Location& end;
        bool has_name = false;
        std::string name{};
        std::vector<Node*> types{};
    } context{this, end_location};
    static const CrystalRescueHeaderOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.name = p.value_s();
            c.has_name = true;
            p.push_var_name(c.name);
            c.end = p.token_end_location();
            p.next_token_skip_space();
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space_or_newline();
            p.check({Tok::CONST, Tok::OP_COLON_COLON});
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.types.push_back(c.parser->parse_generic());
            c.parser->skip_space();
        },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->skip_space();
            c.end = EndLoc(c.types.back());
        },
    };
    crystal_parse_rescue_header(&ops, &context);

    check({Tok::OP_SEMICOLON, Tok::NEWLINE});
    next_token_skip_space_or_newline();

    Node *body = nullptr;
    if (!tok_kw(Keyword::END)) {
        body = parse_expressions();
        end_location = EndLoc(body);
        skip_statement_end();
    }

    Node *r = make(NodeKind::Rescue);
    r->body = body ? body : nop();
    if (!context.types.empty()) {
        r->exps = std::move(context.types);
        r->has_exps = true;
    }
    if (context.has_name) {
        r->name = context.name;
        r->has_name = true;
    }
    return at_end(at(r, location), end_location);
}

Node *Parser::parse_while_or_until(NodeKind klass) {
    Node* cond = parse_control_condition();
    return parse_conditional_body(klass, cond, Location(), true);
}

bool Parser::call_block_arg_follows() {
    return crystal_call_block_arg_follows(static_cast<CrystalTokenKind>(token_.type), current_char());
}

Parser::CallArgs Parser::parse_call_block_arg(std::vector<Node *> args, bool check_paren,
                                              const std::vector<Node *> *named_args) {
    struct Context {
        Parser* parser;
        Location location;
        Location end{};
        Node* block = nullptr;
        Node* block_arg = nullptr;
    } context{this, token_.location()};
    static const CrystalBlockArgParseOps ops{
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) -> uint32_t { return static_cast<Context*>(data)->parser->current_char(); },
        [](void* data, bool percent) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const std::string name = p.temp_arg_name();
            Node* obj = p.var_node(name);
            p.wants_regex_ = false;
            if (percent) {
                p.next_char();
                p.token_.type = Tok::OP_PERCENT;
                p.token_.column_number += 1;
                p.skip_space();
            } else {
                p.next_token_skip_space();
            }
            Node* call = p.parse_call_block_arg_after_dot(obj);
            c.block = p.make(NodeKind::Block);
            c.block->exps = {p.var_node(name)};
            c.block->body = call;
            p.at(c.block, c.location);
            c.end = EndLoc(call);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.block_arg = c.parser->parse_op_assign();
            c.end = EndLoc(c.block_arg);
        },
        [](void* data, bool parenthesized) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (parenthesized) {
                p.skip_space_or_newline();
                p.check(Tok::OP_RPAREN);
                c.end = p.token_end_location();
                p.next_token_skip_space();
            } else {
                p.skip_space();
            }
        },
    };
    crystal_parse_block_arg(&ops, &context, check_paren);

    CallArgs ca;
    ca.args = std::move(args);
    ca.has_args = true;
    ca.block = context.block;
    ca.block_arg = context.block_arg;
    if (named_args) {
        ca.named_args = *named_args;
        ca.has_named_args = true;
    }
    ca.end_location = context.end;
    ca.has_parentheses = check_paren;
    return ca;
}

CrystalSpecialMethod Parser::special_receiver_method(bool honor_macro_context) const {
    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    return crystal_special_method(keyword, honor_macro_context && in_macro_expression_);
}

Node *Parser::parse_special_receiver_method(Node* obj, CrystalSpecialMethod method) {
    switch (method) {
        case CRYSTAL_SPECIAL_METHOD_IS_A: return parse_is_a(obj);
        case CRYSTAL_SPECIAL_METHOD_AS: return parse_as(obj);
        case CRYSTAL_SPECIAL_METHOD_NILABLE_AS: return parse_as(obj, NodeKind::NilableCast);
        case CRYSTAL_SPECIAL_METHOD_RESPONDS_TO: return parse_responds_to(obj);
        case CRYSTAL_SPECIAL_METHOD_NIL: return parse_nil_q(obj);
        default: return nullptr;
    }
}

Node *Parser::parse_call_block_arg_after_dot(Node *obj) {
    const Location location = token_.location();

    if (token_.type == Tok::INSTANCE_VAR) {
        Node *call = at(parse_read_instance_var(obj), location);
        return parse_atomic_method_suffix_special(call, location);
    }

    check(kAtomicWithMethodCheck);

    if (Node* special = parse_special_receiver_method(obj, special_receiver_method())) {
        return parse_atomic_method_suffix_special(at(special, location), location);
    }
    if (token_.type == Tok::OP_BANG) {
        return parse_atomic_method_suffix_special(at(parse_negation_suffix(obj), location), location);
    }
    Node* call;
    if (token_.type == Tok::OP_LSQUARE) {
        call = parse_atomic_method_suffix(obj, location);
        if (token_.type == Tok::OP_EQ && call->is(NodeKind::Call) && can_be_assigned(call)) {
            next_token_skip_space();
            Node *exp = parse_op_assign();
            call->name = call->name + "=";
            call->args.push_back(exp);
        }
    } else {
        // At this point we want to attach the "do" to the next call.
        const bool old_stop_on_do = stop_on_do_;
        stop_on_do_ = false;
        call = at(parse_var_or_call(false, true), location);
        if (call->is(NodeKind::Call)) {
            call->obj = obj;
        } else {
            raise("BUG: should be a call");
        }
        if (token_.type == Tok::OP_EQ) {
            if (!can_be_assigned(call)) unexpected_token();
            next_token_skip_space();
            if (token_.type == Tok::OP_LPAREN) {
                next_token_skip_space();
                Node *exp = parse_op_assign();
                check(Tok::OP_RPAREN);
                next_token_skip_space();
                call->name = call->name + "=";
                call->args = {exp};
                call = parse_atomic_method_suffix(call, location);
            } else {
                Node *exp = parse_op_assign();
                call->name = call->name + "=";
                call->args = {exp};
            }
        } else {
            call = parse_atomic_method_suffix(call, location);
            if (token_.type == Tok::OP_EQ && call->is(NodeKind::Call) && can_be_assigned(call)) {
                next_token_skip_space();
                Node *exp = parse_op_assign();
                call->name = call->name + "=";
                call->args.push_back(exp);
            }
        }
        stop_on_do_ = old_stop_on_do;
    }
    return call;
}

}  // namespace crystal

// =====================================================================================
// Part 2: definitions, literals, case/select, macros, calls, types, lib, enum.
// =====================================================================================

namespace crystal {

namespace {
const std::initializer_list<Tok> kStatementEnd = {Tok::OP_SEMICOLON, Tok::NEWLINE, Tok::SPACE};
}  // namespace

Node *Parser::parse_class_def(bool is_abstract, bool is_struct, const Token *doc_token) {
    type_nest_++;
    bool has_doc = doc_token ? doc_token->has_doc : false;
    std::string doc = doc_token ? doc_token->doc_string() : std::string();
    if (!has_doc) {
        has_doc = token_.has_doc;
        doc = token_.doc_string();
    }

    Node* node = parse_type_declaration(NodeKind::ClassDef, has_doc, doc);
    node->is_abstract = is_abstract;
    node->is_struct = is_struct;
    return node;
}

void Parser::parse_type_vars(bool *has, std::vector<std::string> *type_vars, int *splat_index) {
    struct Context {
        Parser* parser;
        std::string name{};
        StrList names = STRLIST_INIT;
        ~Context() { strlist_free(&names); }
    } context{this};
    static const CrystalTypeVarsParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.name = c.parser->check_const();
            return sv_make(c.name.data(), c.name.size());
        },
        [](void* data) { static_cast<Context*>(data)->parser->next_token(); },
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.next_token_skip_space_or_newline();
            else p.next_token_skip_space();
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.skip_space_or_newline();
            p.check(Tok::OP_RPAREN);
        },
    };
    const auto result = crystal_parse_type_vars(&ops, &context, &context.names, splat_index);
    switch (result) {
        case CRYSTAL_TYPE_VARS_DUPLICATE_SPLAT: raise_at_token("splat type parameter already specified", token_);
        case CRYSTAL_TYPE_VARS_DUPLICATE_NAME: raise_at_token("duplicated type parameter name: " + context.name, token_);
        case CRYSTAL_TYPE_VARS_EMPTY: raise("must specify at least one type var");
        case CRYSTAL_TYPE_VARS_ABSENT:
        case CRYSTAL_TYPE_VARS_PRESENT:
            break;
    }
    *has = result == CRYSTAL_TYPE_VARS_PRESENT;
    for (size_t i = 0; i < context.names.len; ++i) {
        const Str& name = context.names.items[i];
        type_vars->emplace_back(str_cstr(&name), name.len);
    }
}

Node *Parser::parse_module_def() {
    type_nest_++;
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    return parse_type_declaration(NodeKind::ModuleDef, has_doc, doc);
}

Node *Parser::parse_annotation_def() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    return parse_type_declaration(NodeKind::AnnotationDef, has_doc, doc);
}

Node *Parser::parse_type_declaration(NodeKind kind, bool has_doc, const std::string& doc) {
    struct Context {
        Parser* parser;
        Node* name = nullptr;
        Node* superclass = nullptr;
        Node* body = nullptr;
        Location name_location{};
        Location end_location{};
        bool has_type_vars = false;
        int splat_index = -1;
        std::vector<std::string> type_vars{};
    } context{this};
    static const CrystalTypeDeclarationParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space_or_newline();
            c.name_location = p.token_.location();
            c.name = p.parse_path();
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            const bool found_space = p.token_.type == Tok::SPACE;
            p.skip_space();
            return found_space;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->parse_type_vars(&c.has_type_vars, &c.type_vars, &c.splat_index);
            return c.has_type_vars;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (p.token_.type != Tok::OP_LT) return false;
            p.next_token_skip_space_or_newline();
            if (p.tok_kw(Keyword::SELF)) {
                c.superclass = p.at(p.make(NodeKind::Self), p.token_.location());
                p.next_token();
            } else {
                c.superclass = p.parse_generic();
            }
            return c.superclass != nullptr;
        },
        [](void* data, bool required) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (required) p.check(kStatementEnd);
            p.skip_statement_end();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.body = p.push_visibility([&] { return p.parse_expressions(); });
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.end_location = p.token_end_location();
            p.check_ident(Keyword::END);
            p.next_token_skip_space();
        },
    };
    crystal_parse_type_declaration(&ops, &context, static_cast<CrystalNodeKind>(kind));
    if (kind != NodeKind::AnnotationDef) type_nest_--;

    Node* node = make(kind);
    node->name_node = context.name;
    node->assign_doc(has_doc, doc);
    node->name_location = context.name_location;
    node->end_location = context.end_location;
    if (kind != NodeKind::AnnotationDef) {
        node->body = context.body ? context.body : nop();
        if (kind == NodeKind::ClassDef) node->superclass = context.superclass;
        if (context.has_type_vars) {
            node->names = std::move(context.type_vars);
            node->has_names = true;
        }
        node->splat_index = context.splat_index;
        set_visibility(node);
    }
    return node;
}

Node *Parser::parse_parenthesized_expression() {
    struct Context {
        Parser* parser;
        Location start;
        std::vector<Node*> expressions{};
        Node* result = nullptr;
    } context{this, token_.location()};
    static const CrystalParenExpressionParseOps ops{
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.slash_is_regex_on();
            p.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) { static_cast<Context*>(data)->parser->stop_on_do_ = false; },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.expressions.push_back(c.parser->parse_expression());
            return static_cast<CrystalTokenKind>(c.parser->token_.type);
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_statement_end();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data, bool empty) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (empty) {
                const Location end = p.token_end_location();
                Node* node = p.at_end(p.at(p.new_expressions({p.nop()}), c.start), end);
                node->keyword = ExpressionsKeyword::Paren;
                c.result = p.node_and_next_token(node);
                return;
            }
            p.wants_regex_ = false;
            const Location end = p.token_end_location();
            p.next_token_skip_space();
            if (p.token_.type == Tok::OP_LPAREN) p.unexpected_token();
            c.result = p.at_end(p.at(p.new_expressions(std::move(c.expressions)), c.start), end);
            c.result->keyword = ExpressionsKeyword::Paren;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->raise("unterminated parenthesized expression", c.start);
        },
    };
    crystal_parse_paren_expression(&ops, &context);
    return context.result;
}

Node *Parser::parse_fun_literal() {
    const Location location = token_.location();
    next_token_skip_space_or_newline();

    if (token_.type == Tok::SYMBOL) {
        raise_at_token("a space is mandatory between ':' and return type", token_);
    } else if (token_.type == Tok::OP_LPAREN || token_.type == Tok::OP_LCURLY || token_.type == Tok::OP_COLON) {
        // do nothing
    } else {
        if (!tok_kw(Keyword::DO)) return parse_fun_pointer();
    }

    std::vector<Node *> params;
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        while (token_.type != Tok::OP_RPAREN) {
            Node *param = parse_fun_literal_param();
            for (Node *p : params) {
                if (p->name == param->name) {
                    raise("duplicated proc literal parameter name: " + param->name, Loc(param));
                }
            }
            params.push_back(param);
        }
        next_token_skip_space_or_newline();
    }

    Node *return_type = nullptr;
    if (token_.type == Tok::SYMBOL) {
        raise_at_token("a space is mandatory between ':' and return type", token_);
    } else if (token_.type == Tok::OP_COLON) {
        next_token_skip_space_or_newline();
        return_type = parse_bare_proc_type();
        skip_space_or_newline();
    }

    return with_lexical_var_scope([&]() -> Node * {
        for (Node *p : params) push_var(p);
        Location end_location;
        Node *body = nullptr;
        if (tok_kw(Keyword::DO)) {
            next_token_skip_statement_end();
            check_not_pipe_before_proc_literal_body();
            body = parse_expressions();
            auto r = parse_exception_handler(body, true);
            body = r.first;
            end_location = r.second;
        } else if (token_.type == Tok::OP_LCURLY) {
            next_token_skip_statement_end();
            check_not_pipe_before_proc_literal_body();
            body = preserve_stop_on_do(false, [&] { return parse_expressions(); });
            end_location = token_end_location();
            check(Tok::OP_RCURLY);
            next_token_skip_space();
        } else {
            unexpected_token();
        }
        Node *a_def = make(NodeKind::Def);
        a_def->name = "->";
        a_def->args = params;
        a_def->body = body ? body : nop();
        a_def->return_type = return_type;
        at_end(at(a_def, location), end_location);
        Node *proc = make(NodeKind::ProcLiteral);
        proc->def_ = a_def;
        return at_end(at(proc, location), end_location);
    });
}

void Parser::check_not_pipe_before_proc_literal_body() {
    if (token_.type == Tok::OP_BAR) {
        const Location location = token_.location();
        next_token_skip_space();
        std::string msg = "unexpected token: \"|\", proc literals specify their parameters like this: ->(";
        if (token_.type == Tok::IDENT) {
            msg += value_s() + " : Type";
            next_token_skip_space_or_newline();
            if (token_.type == Tok::OP_COMMA) msg += ", ...";
        } else {
            msg += "param : Type";
        }
        msg += ") { ... }";
        raise(msg, location);
    }
}

Node *Parser::parse_fun_literal_param() {
    const std::string name = check_ident();
    const Location location = token_.location();
    Location end_location = token_end_location();
    next_token_skip_space_or_newline();

    Node *type = nullptr;
    if (token_.type == Tok::OP_COLON) {
        next_token_skip_space_or_newline();
        type = parse_bare_proc_type();
        end_location = EndLoc(type);
    }

    if (token_.type == Tok::OP_COMMA) {
        next_token_skip_space_or_newline();
    } else {
        skip_space_or_newline();
        check(Tok::OP_RPAREN);
    }

    Node *arg = make(NodeKind::Arg);
    arg->name = name;
    arg->external_name = name;
    arg->restriction = type;
    return at_end(at(arg, location), end_location);
}

Node *Parser::parse_fun_pointer() {
    const Location location = token_.location();
    bool global = false;
    if (token_.type == Tok::OP_COLON_COLON) {
        next_token_skip_space_or_newline();
        global = true;
    }

    Node *obj = nullptr;
    std::string name;
    Location end_location;
    bool global_call = false;

    switch (token_.type) {
        case Tok::IDENT: {
            name = value_s();
            const Location var_location = token_.location();
            const Location var_end_location = token_end_location();
            global_call = global;
            auto [equals_sign, el] = consume_def_equals_sign_skip_space();
            end_location = el;
            if (equals_sign) {
                name += "=";
            } else if (token_.type == Tok::OP_PERIOD) {
                if (global) raise("ProcPointer of local variable cannot be global", location);
                if (name != "self" && !var_in_scope(name)) raise("undefined variable '" + name + "'", location);
                obj = at_end(at(var_node(name), var_location), var_end_location);
                name = consume_def_or_macro_name();
                auto [eq2, el2] = consume_def_equals_sign_skip_space();
                end_location = el2;
                if (eq2) name += "=";
            }
            break;
        }
        case Tok::CONST: {
            obj = parse_generic(global, location, false);
            skip_space();
            check(Tok::OP_PERIOD);
            name = consume_def_or_macro_name();
            auto [eq, el] = consume_def_equals_sign_skip_space();
            end_location = el;
            if (eq) name += "=";
            break;
        }
        case Tok::INSTANCE_VAR: {
            if (global) raise("ProcPointer of instance variable cannot be global", location);
            obj = make(NodeKind::InstanceVar);
            obj->name = value_s();
            at_end(at(obj, location), token_end_location());
            next_token_skip_space();
            check(Tok::OP_PERIOD);
            name = consume_def_or_macro_name();
            auto [eq, el] = consume_def_equals_sign_skip_space();
            end_location = el;
            if (eq) name += "=";
            break;
        }
        case Tok::CLASS_VAR: {
            if (global) raise("ProcPointer of class variable cannot be global", location);
            obj = make(NodeKind::ClassVar);
            obj->name = value_s();
            at_end(at(obj, location), token_end_location());
            next_token_skip_space();
            check(Tok::OP_PERIOD);
            name = consume_def_or_macro_name();
            auto [eq, el] = consume_def_equals_sign_skip_space();
            end_location = el;
            if (eq) name += "=";
            break;
        }
        default:
            unexpected_token();
    }

    if (token_.type == Tok::OP_PERIOD) unexpected_token();

    std::vector<Node *> types;
    if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space();
        types = parse_union_types(Tok::OP_RPAREN);
        check(Tok::OP_RPAREN);
        end_location = token_end_location();
        next_token_skip_space();
    }

    Node *pp = make(NodeKind::ProcPointer);
    pp->obj = obj;
    pp->name = name;
    pp->args = std::move(types);
    pp->global = global_call;
    return at_end(pp, end_location);
}

Node *Parser::parse_delimiter(bool want_skip_space) {
    if (token_.type == Tok::STRING) {
        return node_and_next_token(at(string_literal(value_s()), token_.location()));
    }

    const Location location = token_.location();
    DelimiterState delimiter_state = token_.delimiter_state;

    check(Tok::DELIMITER_START);

    if (delimiter_state.is_heredoc()) {
        if (inside_interpolation_) raise("heredoc cannot be used inside interpolation", location);
        Node *node = at(make(NodeKind::StringInterpolation), location);
        heredocs.push(delimiter_state, node);
        next_token();
        return node;
    }

    next_string_token(delimiter_state);
    delimiter_state = token_.delimiter_state;

    std::vector<Piece> pieces;
    bool has_interpolation = false;
    unsigned options = 0;
    Location end_location;

    consume_delimiter(pieces, delimiter_state, has_interpolation, options, end_location);

    if (want_skip_space && delimiter_state.kind() == DelimiterKind::STRING) {
        while (true) {
            const bool passed_backslash_newline = token_.passed_backslash_newline;
            skip_space();
            if (passed_backslash_newline && token_.type == Tok::DELIMITER_START &&
                token_.delimiter_state.kind() == DelimiterKind::STRING) {
                next_string_token(delimiter_state);
                delimiter_state = token_.delimiter_state;
                consume_delimiter(pieces, delimiter_state, has_interpolation, options, end_location);
            } else {
                break;
            }
        }
    }

    Node *result;
    if (has_interpolation) {
        std::vector<Node *> combined = combine_interpolation_pieces(pieces, delimiter_state);
        result = at(make(NodeKind::StringInterpolation), location);
        result->exps = std::move(combined);
    } else {
        result = string_literal(combine_pieces(pieces, delimiter_state));
    }

    if (delimiter_state.kind() == DelimiterKind::COMMAND) {
        result = at(call_node(nullptr, "`", {result}), location);
    } else if (delimiter_state.kind() == DelimiterKind::REGEX) {
        // The compiler compiles the regex here to report "invalid regex";
        // mep does not check regex syntax.
        Node *r = make(NodeKind::RegexLiteral);
        r->value_node = result;
        r->regex_options = options;
        result = at(r, location);
    }

    result->end_location = end_location;
    return result;
}

namespace {

struct AssembledHeredoc {
    CrystalHeredocPieces pieces{};
    ~AssembledHeredoc() { crystal_free_heredoc_pieces(&pieces); }
};

}  // namespace

CrystalHeredocInput Parser::read_literal_piece(void* data, size_t index) {
    const auto& piece = (*static_cast<const std::vector<Piece>*>(data))[index];
    return {sv_make(piece.str.data(), piece.str.size()), piece.node, piece.line_number, piece.is_string};
}

void Parser::assemble_heredoc(std::vector<Piece>& pieces, int indent, CrystalHeredocPieces& out) {
    int error_line;
    if (!crystal_assemble_heredoc(pieces.size(), static_cast<size_t>(indent), read_literal_piece, &pieces,
                                  &out, &error_line)) {
        raise("heredoc line must have an indent greater than or equal to " + std::to_string(indent), error_line, 1);
    }
}

std::vector<Node *> Parser::combine_interpolation_pieces(std::vector<Piece> &pieces, const DelimiterState &ds) {
    std::vector<Node*> out;
    if (needs_heredoc_indent_removed(ds)) {
        AssembledHeredoc assembled;
        assemble_heredoc(pieces, ds.heredoc_indent, assembled.pieces);
        out.reserve(assembled.pieces.len);
        for (size_t i = 0; i < assembled.pieces.len; ++i) {
            const auto& piece = assembled.pieces.items[i];
            if (piece.is_string) out.push_back(string_literal(std::string(str_cstr(&piece.text), piece.text.len)));
            else out.push_back(static_cast<Node*>(piece.node));
        }
    } else {
        out.reserve(pieces.size());
        for (const Piece& piece : pieces) out.push_back(piece.is_string ? string_literal(piece.str) : piece.node);
    }
    return out;
}

std::string Parser::combine_pieces(std::vector<Piece> &pieces, const DelimiterState &ds) {
    struct Text {
        Str value = STR_INIT;
        ~Text() { str_free(&value); }
    } text;
    if (needs_heredoc_indent_removed(ds)) {
        AssembledHeredoc assembled;
        assemble_heredoc(pieces, ds.heredoc_indent, assembled.pieces);
        crystal_collect_heredoc_text(&text.value, &assembled.pieces);
    } else {
        crystal_collect_literal_text(&text.value, pieces.size(), read_literal_piece, &pieces);
    }
    return std::string(str_cstr(&text.value), text.value.len);
}

void Parser::consume_delimiter(std::vector<Piece> &pieces, DelimiterState &delimiter_state, bool &has_interpolation,
                               unsigned &options, Location &end_location) {
    options = 0;
    end_location = Location();
    struct Context {
        Parser* parser;
        std::vector<Piece>& pieces;
        DelimiterState& delimiter;
        bool& has_interpolation;
        unsigned& options;
        Location& end;
    } context{this, pieces, delimiter_state, has_interpolation, options, end_location};
    static const CrystalDelimiterParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.pieces.push_back(Piece{true, p.value_s(), nullptr, p.token_.line_number});
            p.next_string_token(c.delimiter);
            c.delimiter = p.token_.delimiter_state;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const int line_number = p.token_.line_number;
            c.delimiter = p.token_.delimiter_state;
            p.next_token_skip_space_or_newline();
            const bool old_inside_interpolation = p.inside_interpolation_;
            p.inside_interpolation_ = true;
            Node* exp = p.preserve_stop_on_do(false, [&] { return p.parse_expression(); });

            if (exp->is(NodeKind::StringLiteral) && !c.delimiter.is_heredoc()) {
                c.pieces.push_back(Piece{true, exp->value, nullptr, line_number});
            } else {
                c.pieces.push_back(Piece{false, std::string(), exp, line_number});
                c.has_interpolation = true;
            }

            p.skip_space_or_newline();
            if (p.token_.type != Tok::OP_RCURLY) p.raise("Unterminated string interpolation");

            p.token_.delimiter_state = c.delimiter;
            p.next_string_token(c.delimiter);
            p.inside_interpolation_ = old_inside_interpolation;
            c.delimiter = p.token_.delimiter_state;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (c.delimiter.kind() == DelimiterKind::REGEX) c.options = p.consume_regex_options();
            c.end = p.token_end_location();
            p.next_token();
        },
    };
    if (!crystal_parse_delimiter_parts(&ops, &context))
        raise(crystal_unterminated_delimiter(delimiter_state.delimiter_kind));
}

unsigned Parser::consume_regex_options() {
    uint32_t bad_option = 0;
    unsigned options = crystal_regex_options(current_char(),
        [](void* context) -> uint32_t { return static_cast<Parser*>(context)->next_char(); }, this, &bad_option);
    if (bad_option) raise("unknown regex option: " + Utf8Encode(bad_option));
    return options;
}

void Parser::consume_heredocs() {
    consuming_heredocs_ = true;
    heredocs.reverse();
    DelimiterState delimiter;
    void* item;
    while (heredocs.take(delimiter, item)) consume_heredoc(delimiter, static_cast<Node*>(item));
    consuming_heredocs_ = false;
}

void Parser::consume_heredoc(const DelimiterState &ds_in, Node *node) {
    next_string_token(ds_in);
    DelimiterState delimiter_state = token_.delimiter_state;
    std::vector<Piece> pieces;
    bool has_interpolation = false;
    unsigned options = 0;
    Location end_location;
    consume_delimiter(pieces, delimiter_state, has_interpolation, options, end_location);

    if (has_interpolation) {
        std::vector<Node *> combined = combine_interpolation_pieces(pieces, delimiter_state);
        node->exps.insert(node->exps.end(), combined.begin(), combined.end());
    } else {
        Node *s = string_literal(combine_pieces(pieces, delimiter_state));
        at(s, node);
        at_end(s, end_location);
        node->exps.push_back(s);
    }
    node->heredoc_indent = delimiter_state.heredoc_indent;
    node->end_location = end_location;
}

std::string Parser::parse_string_without_interpolation(const std::string &context, bool want_skip_space) {
    return parse_string_literal_without_interpolation(context, want_skip_space)->value;
}

Node *Parser::parse_string_literal_without_interpolation(const std::string &context, bool want_skip_space) {
    const Location location = token_.location();
    if (!string_literal_start()) raise("expected string literal for " + context + ", not " + token_.to_s());
    Node *string = parse_delimiter(want_skip_space);
    if (string->is(NodeKind::StringLiteral)) return string;
    raise("interpolation not allowed in " + context, location);
}

Node *Parser::parse_string_or_symbol_array(NodeKind klass, const char *elements_type) {
    std::vector<Node *> strings;
    struct Context {
        Parser* parser;
        std::vector<Node*>& elements;
        NodeKind kind;
    } context{this, strings, klass};
    static const CrystalPercentArrayParseOps ops{
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_string_array_token();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* element = p.make(c.kind);
            element->value = p.value_s();
            c.elements.push_back(p.at_end(p.at(element, p.token_.location()), p.token_end_location()));
        },
    };
    if (!crystal_parse_percent_array(&ops, &context)) {
        raise(klass == NodeKind::StringLiteral ? "Unterminated string array literal" : "Unterminated symbol array literal");
    }
    const Location end_location = token_end_location();
    next_token();
    Node *a = make(NodeKind::ArrayLiteral);
    a->exps = std::move(strings);
    a->of = path_global(elements_type);
    return at_end(a, end_location);
}

Node *Parser::parse_empty_array_literal() {
    const int line = line_number;
    const int column = token_.column_number;
    next_token_skip_space();
    Node* of = parse_collection_types(false, true, true, line, column).first;
    Node* array = make(NodeKind::ArrayLiteral);
    array->of = of;
    return at_end(array, of);
}

std::pair<Node*, Node*> Parser::parse_collection_types(bool hash, bool allow_types, bool empty, int line, int column) {
    struct Context {
        Parser* parser;
        Node* element = nullptr;
        Node* value = nullptr;
    } context{this};
    static const CrystalCollectionTypesParseOps ops{
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
        [](void* data, bool value) {
            auto& c = *static_cast<Context*>(data);
            Node*& type = value ? c.value : c.element;
            type = c.parser->parse_bare_proc_type();
        },
        [](void* data) { static_cast<Context*>(data)->parser->check(Tok::OP_EQ_GT); },
    };
    if (const char* error = crystal_parse_collection_types(&ops, &context, hash, allow_types,
                                                           tok_kw(Keyword::OF), empty)) {
        raise(error, line, column);
    }
    return {context.element, context.value};
}

template <typename F>
void Parser::parse_collection_tail(Tok closing, bool regex_after_comma, F&& element) {
    struct Context {
        Parser* parser;
        F& element;
        bool regex_after_comma;
    } context{this, element, regex_after_comma};
    static const CrystalCollectionParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            if (c.regex_after_comma) c.parser->slash_is_regex_on();
            c.parser->next_token_skip_space_or_newline();
        },
        [](void* data, bool splat) { static_cast<Context*>(data)->element(splat); },
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.skip_space_or_newline();
            else p.skip_space();
        },
    };
    if (!crystal_parse_collection_tail(static_cast<CrystalTokenKind>(closing), &ops, &context)) check(closing);
}

Node *Parser::parse_collection_expression(bool splat) {
    const Location location = token_.location();
    if (splat) next_token_skip_space_or_newline();
    Node* element = parse_op_assign_no_control();
    return splat ? at(unary(NodeKind::Splat, element), location) : element;
}

Node *Parser::parse_array_literal() {
    const int line = line_number;
    const int column = token_.column_number;
    slash_is_regex_on();
    std::vector<Node *> exps;
    Location end_location;

    open("array literal", token_.location(), [&] {
        next_token_skip_space_or_newline();
        parse_collection_tail(Tok::OP_RSQUARE, true, [&](bool splat) {
            exps.push_back(parse_collection_expression(splat));
        });
        wants_regex_ = false;
        end_location = token_end_location();
        next_token_skip_space();
        return 0;
    });

    Node* of = parse_collection_types(false, true, exps.empty(), line, column).first;
    if (of) end_location = EndLoc(of);

    Node *a = make(NodeKind::ArrayLiteral);
    a->exps = std::move(exps);
    a->of = of;
    return at_end(a, end_location);
}

Node *Parser::parse_hash_or_tuple_literal(bool allow_of) {
    const Location location = token_.location();
    const int line = line_number;
    const int column = token_.column_number;

    slash_is_regex_on();
    next_token_skip_space_or_newline();

    if (token_.type == Tok::OP_RCURLY) {
        const Location end_location = token_end_location();
        next_token_skip_space();
        return new_hash_literal({}, line, column, end_location);
    }

    if (named_tuple_start()) {
        if (!allow_of) raise_at_token("can't use named tuple syntax for Hash-like literal, use '=>'", token_);
        return parse_named_tuple(location, value_s());
    }

    bool first_is_splat = false;
    if (token_.type == Tok::OP_STAR) {
        first_is_splat = true;
        next_token_skip_space_or_newline();
    }

    const Location key_location = token_.location();
    Node *first_key = parse_op_assign_no_control();
    if (first_is_splat) first_key = at(unary(NodeKind::Splat, first_key), location);

    const auto form = crystal_brace_literal(static_cast<CrystalTokenKind>(token_.type), first_is_splat,
        token_.column_number == EndLoc(first_key).column + 1, first_key->is(NodeKind::StringLiteral),
        first_key->value.empty(), allow_of);
    switch (form) {
        case CRYSTAL_BRACE_INVALID_SPLAT:
            unexpected_token();
        case CRYSTAL_BRACE_INVALID_SPACE:
            raise("space not allowed between named argument name and ':'");
        case CRYSTAL_BRACE_INVALID_NAMED:
            raise_at_token("can't use named tuple syntax for Hash-like literal, use '=>'", token_);
        case CRYSTAL_BRACE_EMPTY_KEY:
            raise("named tuple name cannot be empty", key_location);
        case CRYSTAL_BRACE_NAMED_TUPLE:
            return parse_named_tuple(location, first_key->value);
        case CRYSTAL_BRACE_TUPLE_COMMA:
            slash_is_regex_on();
            next_token_skip_space_or_newline();
            return parse_tuple(first_key, location);
        case CRYSTAL_BRACE_TUPLE:
            return parse_tuple(first_key, location);
        case CRYSTAL_BRACE_TUPLE_NEWLINE:
            next_token_skip_space();
            check(Tok::OP_RCURLY);
            return parse_tuple(first_key, location);
        case CRYSTAL_BRACE_HASH:
            check(Tok::OP_EQ_GT);
            break;
    }
    slash_is_regex_on();
    next_token_skip_space_or_newline();
    return parse_hash_literal(first_key, location, allow_of);
}

Node *Parser::parse_hash_literal(Node *first_key, Location location, bool allow_of) {
    const int line = line_number;
    const int column = token_.column_number;
    Location end_location;

    std::vector<std::pair<Node *, Node *>> entries;
    entries.push_back({first_key, parse_op_assign()});

    if (token_.type == Tok::NEWLINE) {
        next_token_skip_space_or_newline();
        check(Tok::OP_RCURLY);
        next_token_skip_space();
    } else {
        open("hash literal", location, [&] {
            skip_space_or_newline();
            if (token_.type == Tok::OP_COMMA) {
                slash_is_regex_on();
                next_token_skip_space_or_newline();
            } else {
                skip_space_or_newline();
                check(Tok::OP_RCURLY);
            }
            parse_collection_tail(Tok::OP_RCURLY, true, [&](bool) {
                const Location key_loc = token_.location();
                Node *key = parse_op_assign_no_control();
                skip_space_or_newline();
                if (token_.type == Tok::OP_COLON && key->is(NodeKind::StringLiteral)) {
                    raise("can't use 'key: value' syntax in a hash literal", key_loc);
                } else {
                    check(Tok::OP_EQ_GT);
                }
                slash_is_regex_on();
                next_token_skip_space_or_newline();
                entries.push_back({key, parse_op_assign()});
            });
            end_location = token_end_location();
            next_token_skip_space();
            return 0;
        });
    }
    return new_hash_literal(std::move(entries), line, column, end_location, allow_of);
}

bool Parser::named_tuple_start() {
    return (token_.type == Tok::IDENT || token_.type == Tok::CONST) && current_char() == ':' && peek_next_char() != ':';
}

Node *Parser::parse_tuple(Node *first_exp, Location location) {
    std::vector<Node *> exps;
    Location end_location;
    open("tuple literal", location, [&] {
        exps.push_back(first_exp);
        parse_collection_tail(Tok::OP_RCURLY, false, [&](bool splat) {
            exps.push_back(parse_collection_expression(splat));
        });
        end_location = token_end_location();
        next_token_skip_space();
        return 0;
    });
    Node *t = make(NodeKind::TupleLiteral);
    t->exps = std::move(exps);
    return at_end(t, end_location);
}

Node *Parser::new_hash_literal(std::vector<std::pair<Node *, Node *>> entries, int line, int column,
                               Location end_location, bool allow_of) {
    Node *h = make(NodeKind::HashLiteral);
    const auto [key, value] = parse_collection_types(true, allow_of, entries.empty(), line, column);
    if (key) {
        h->of_key = key;
        h->of_value = value;
        h->has_of = true;
        end_location = EndLoc(value);
    }
    h->entries = std::move(entries);
    return at_end(h, end_location);
}

Node *Parser::parse_named_tuple(Location location, const std::string &first_key) {
    next_token_never_a_symbol();
    slash_is_regex_on();
    next_token_skip_space();

    Node *first_value = parse_op_assign();
    skip_space_or_newline();

    std::vector<std::pair<std::string, Node *>> entries;
    entries.push_back({first_key, first_value});

    if (token_.type == Tok::OP_COMMA) {
        next_token_skip_space_or_newline();
        parse_collection_tail(Tok::OP_RCURLY, false, [&](bool) {
            const Location key_location = token_.location();
            std::string key = value_s();
            if (named_tuple_start()) {
                next_token_never_a_symbol();
            } else if (string_literal_start()) {
                key = parse_string_without_interpolation("named tuple name", false);
            } else {
                raise_at_token("expected '}' or named tuple name, not " + token_.to_s(), token_);
            }
            if (key.empty()) raise("named tuple name cannot be empty", key_location);
            if (token_.type == Tok::SPACE) raise("space not allowed between named argument name and ':'");
            check(Tok::OP_COLON);
            const auto name_at = [](void* data, size_t index) {
                const auto& name = (*static_cast<const std::vector<std::pair<std::string, Node*>>*>(data))[index].first;
                return sv_make(name.data(), name.size());
            };
            if (crystal_check_argument_name(sv_make(key.data(), key.size()), entries.size(), name_at,
                                            &entries, false) == CRYSTAL_ARGUMENT_NAME_DUPLICATE) {
                raise_at_token("duplicated key: " + key, token_);
            }
            slash_is_regex_on();
            next_token_skip_space();
            Node *value = parse_op_assign_no_control();
            entries.push_back({key, value});
        });
    }

    skip_space_or_newline();
    check(Tok::OP_RCURLY);
    const Location end_location = token_end_location();
    next_token_skip_space();

    Node *n = make(NodeKind::NamedTupleLiteral);
    n->named_entries = std::move(entries);
    return at_end(at(n, location), end_location);
}

Node *Parser::parse_require() {
    if (type_nest_ > 0) raise_at_token("can't require inside type declarations", token_);
    next_token_skip_space();
    Node *string_literal_node = parse_string_literal_without_interpolation("require");
    skip_space();
    Node *r = make(NodeKind::Require);
    r->value = string_literal_node->value;
    return at_end(r, string_literal_node);
}

template <typename Clause, typename Otherwise, typename Finish>
bool Parser::parse_branches(bool select, bool has_condition, Clause&& clause, Otherwise&& otherwise, Finish&& finish) {
    struct Context {
        Parser* parser;
        Clause& clause;
        Otherwise& otherwise;
        Finish& finish;
    } context{this, clause, otherwise, finish};
    static const CrystalBranchParseOps ops{
        [](void* data) -> CrystalKeyword {
            const auto& token = static_cast<Context*>(data)->parser->token_;
            return token.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token.kw) : CRYSTAL_KW_None;
        },
        [](void* data, bool exhaustive) { static_cast<Context*>(data)->clause(exhaustive); },
        [](void* data) { static_cast<Context*>(data)->otherwise(); },
        [](void* data) { static_cast<Context*>(data)->finish(); },
        [](void* data, const char* message, bool unexpected) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (unexpected) p.unexpected_token(message);
            p.raise(message);
        },
    };
    return crystal_parse_branches(&ops, &context, select, has_condition);
}

Node *Parser::parse_case() {
    slash_is_regex_on();
    next_token_skip_space_or_newline();
    while (token_.type == Tok::OP_SEMICOLON) next_token_skip_space();

    Node *cond = nullptr;
    if (!(value_is(Keyword::WHEN) || value_is(Keyword::ELSE) || value_is(Keyword::END))) {
        cond = parse_op_assign_no_control();
        skip_statement_end();
    }

    std::vector<Node *> whens;
    Node *a_else = nullptr;
    std::vector<Node *> when_exps;
    Location end_location;

    const bool is_exhaustive = parse_branches(false, cond != nullptr,
        [&](bool exhaustive) {
            const Location location = token_.location();
            slash_is_regex_on();
            next_token_skip_space_or_newline();
            std::vector<Node *> when_conds;

            const bool tuple_case = cond && cond->is(NodeKind::TupleLiteral);
            if (tuple_case) {
                for (Node* element : cond->exps) {
                    if (element->is(NodeKind::Splat)) raise("splat is not allowed inside case expression");
                }
            }
            struct Context {
                Parser* parser;
                Node* cond;
                bool exhaustive;
                std::vector<Node*>& conditions;
                std::vector<Node*>& seen;
            } context{this, cond, exhaustive, when_conds, when_exps};
            static const CrystalWhenParseOps ops{
                [](void* data) { return static_cast<Context*>(data)->parser->token_.type == Tok::OP_LCURLY; },
                [](void* data) {
                    auto& c = *static_cast<Context*>(data);
                    Parser& p = *c.parser;
                    const Location curly_location = p.token_.location();
                    p.next_token_skip_space_or_newline();
                    std::vector<Node *> tuple_elements;
                    struct TupleContext {
                        Context& branch;
                        std::vector<Node*>& elements;
                    } tuple_context{c, tuple_elements};
                    static const CrystalWhenTupleOps tuple_ops{
                        [](void* data) {
                            auto& tuple = *static_cast<TupleContext*>(data);
                            auto& branch = tuple.branch;
                            Parser& parser = *branch.parser;
                            Node* exp = parser.parse_when_expression(branch.cond, false, branch.exhaustive);
                            if (branch.exhaustive) parser.check_valid_exhaustive_expression(exp);
                            tuple.elements.push_back(exp);
                            parser.skip_space();
                        },
                        [](void* data) {
                            return static_cast<TupleContext*>(data)->branch.parser->token_.type == Tok::OP_COMMA;
                        },
                        [](void* data) {
                            static_cast<TupleContext*>(data)->branch.parser->next_token_skip_space_or_newline();
                        },
                    };
                    crystal_parse_when_tuple(&tuple_ops, &tuple_context);
                    if (tuple_elements.size() != c.cond->exps.size()) {
                        p.raise("wrong number of tuple elements (given " + std::to_string(tuple_elements.size()) +
                                  ", expected " + std::to_string(c.cond->exps.size()) + ")",
                              curly_location);
                    }
                    Node *tuple = p.make(NodeKind::TupleLiteral);
                    tuple->exps = std::move(tuple_elements);
                    p.at(tuple, curly_location);
                    c.conditions.push_back(tuple);
                    p.add_when_exp(c.seen, tuple);
                    p.check(Tok::OP_RCURLY);
                    p.next_token_skip_space();
                },
                [](void* data, bool validate) {
                    auto& c = *static_cast<Context*>(data);
                    Parser& p = *c.parser;
                    Node* exp = p.parse_when_expression(c.cond, true, c.exhaustive);
                    if (validate) p.check_valid_exhaustive_expression(exp);
                    c.conditions.push_back(exp);
                    p.add_when_exp(c.seen, exp);
                    p.skip_space();
                },
                [](void* data) { return static_cast<Context*>(data)->parser->when_expression_end(); },
            };
            crystal_parse_when_conditions(&ops, &context, tuple_case, exhaustive);

            Node *when_body = parse_expressions();
            skip_space_or_newline();
            Node *w = make(NodeKind::When);
            w->exps = when_conds;
            w->body = when_body ? when_body : nop();
            at_end(at(w, location), EndLoc(when_conds.back()));
            whens.push_back(w);
        },
        [&] {
            next_token_skip_statement_end();
            a_else = parse_expressions();
            skip_statement_end();
            check_ident(Keyword::END);
        },
        [&] {
            end_location = token_end_location();
            next_token();
        });

    Node *c = make(NodeKind::Case);
    c->cond = cond;
    c->exps = std::move(whens);
    c->else_ = a_else;
    c->exhaustive = is_exhaustive;
    for (Node *w : c->exps) w->exhaustive = c->exhaustive;
    return at_end(c, end_location);
}

void Parser::check_valid_exhaustive_expression(Node *exp) {
    const auto receiver = exp->obj ? exp->obj->kind : NodeKind::Nop;
    if (crystal_valid_exhaustive_expression(static_cast<CrystalNodeKind>(exp->kind),
            static_cast<CrystalNodeKind>(receiver), sv_make(exp->name.data(), exp->name.size()),
            !exp->args.empty() || exp->has_named_args || exp->block)) return;
    raise("expression of exhaustive case (case ... in) must be a constant (like `IO::Memory`), a generic (like "
          "`Array(Int32)`), a bool literal (true or false), a nil literal (nil) or a question method (like `.red?`)",
          Loc(exp));
}

namespace {
const CrystalWhenNodeOps when_node_ops{
    [](const void* data) {
        const Node& node = *static_cast<const Node*>(data);
        CrystalWhenNode view{};
        view.kind = static_cast<CrystalNodeKind>(node.kind);
        switch (node.kind) {
            case NodeKind::BoolLiteral: view.flag = node.bool_value; break;
            case NodeKind::CharLiteral: view.detail = node.ch; break;
            case NodeKind::NumberLiteral:
                view.detail = static_cast<unsigned>(node.number_kind);
                [[fallthrough]];
            case NodeKind::StringLiteral:
            case NodeKind::SymbolLiteral:
                view.text = sv_make(node.value.data(), node.value.size());
                break;
            case NodeKind::Path:
                view.count = node.names.size();
                view.flag = node.global;
                break;
            case NodeKind::ArrayLiteral:
                view.left = node.of;
                view.right = node.name_node;
                [[fallthrough]];
            case NodeKind::TupleLiteral:
                view.count = node.exps.size();
                break;
            case NodeKind::RegexLiteral:
                view.left = node.value_node;
                view.detail = node.regex_options;
                break;
            case NodeKind::RangeLiteral:
                view.left = node.left;
                view.right = node.right;
                view.flag = node.exclusive;
                break;
            default: break;
        }
        return view;
    },
    [](const void* data, size_t index) -> const void* {
        return static_cast<const Node*>(data)->exps[index];
    },
    [](const void* data, size_t index) {
        const auto& name = static_cast<const Node*>(data)->names[index];
        return sv_make(name.data(), name.size());
    },
};

}  // namespace

void Parser::add_when_exp(std::vector<Node *> &when_exps, Node *exp) {
    if (!crystal_when_constant(&when_node_ops, exp)) return;
    for (Node *w : when_exps) {
        if (!crystal_when_equal(&when_node_ops, w, exp)) continue;
        struct Message {
            Str text = STR_INIT;
            ~Message() { str_free(&text); }
        } message;
        crystal_render_duplicate_when(&message.text, &when_node_ops, exp);
        raise(std::string(str_cstr(&message.text), message.text.len), Loc(exp));
    }
    when_exps.push_back(exp);
}

bool Parser::when_expression_end() {
    slash_is_regex_on();
    switch (crystal_when_separator(static_cast<CrystalTokenKind>(token_.type), tok_kw(Keyword::THEN))) {
        case CRYSTAL_WHEN_THEN: next_token_skip_space_or_newline(); return true;
        case CRYSTAL_WHEN_COMMA: next_token_skip_space_or_newline(); return false;
        case CRYSTAL_WHEN_NEWLINE: skip_space_or_newline(); return true;
        case CRYSTAL_WHEN_SEMICOLON: skip_statement_end(); return true;
        default: unexpected_token("expecting ',', ';' or '\\n'");
    }
}

Node *Parser::parse_when_expression(Node *cond, bool single, bool exhaustive) {
    if (cond && token_.type == Tok::OP_PERIOD) {
        const Location location = token_.location();
        next_token();
        Node *call = at(parse_var_or_call(false, true), location);
        switch (call->kind) {
            case NodeKind::Call: case NodeKind::RespondsTo: case NodeKind::IsA: case NodeKind::Cast:
            case NodeKind::NilableCast:
                call->obj = make(NodeKind::ImplicitObj);
                break;
            case NodeKind::Not: call->exp = make(NodeKind::ImplicitObj); break;
            default: raise("BUG: expected Call, RespondsTo, IsA, Cast or NilableCast");
        }
        return call;
    }
    if (const char* error = crystal_when_underscore_error(static_cast<CrystalTokenKind>(token_.type),
                                                           single, exhaustive)) {
        raise(error);
    }
    return parse_op_assign_no_control();
}

Node *Parser::parse_select() {
    slash_is_regex_on();
    next_token_skip_space();
    skip_statement_end();

    std::vector<Node *> whens;
    Node *a_else = nullptr;
    Location end_location;

    parse_branches(true, false,
        [&](bool) {
            slash_is_regex_on();
            next_token_skip_space_or_newline();
            const Location location = token_.location();
            Node *condition = parse_op_assign_no_control();
            if (!valid_select_when(condition)) {
                raise("invalid select when expression: must be an assignment or call", location);
            }
            skip_space();
            if (!when_expression_end()) unexpected_token("expecting then, ';' or newline");
            skip_statement_end();
            Node *body = parse_expressions();
            skip_space_or_newline();
            Node *w = make(NodeKind::When);
            w->exps = {condition};
            w->body = body ? body : nop();
            at_end(at(w, location), EndLoc(condition));
            whens.push_back(w);
        },
        [&] {
            slash_is_regex_on();
            next_token_skip_statement_end();
            a_else = parse_expressions();
            skip_statement_end();
            check_ident(Keyword::END);
        },
        [&] {
            end_location = token_end_location();
            next_token();
        });

    Node *s = make(NodeKind::Select);
    s->exps = std::move(whens);
    s->else_ = a_else;
    return at_end(s, end_location);
}

bool Parser::valid_select_when(Node *node) {
    const auto value = node->is(NodeKind::Assign) ? node->value_node->kind : NodeKind::Nop;
    return crystal_valid_select_when(static_cast<CrystalNodeKind>(node->kind), static_cast<CrystalNodeKind>(value));
}

Node *Parser::parse_include_or_extend(NodeKind klass) {
    next_token_skip_space_or_newline();
    Node *name;
    if (tok_kw(Keyword::SELF)) {
        name = at(make(NodeKind::Self), token_.location());
        name->end_location = token_end_location();
        next_token_skip_space();
    } else {
        name = parse_generic();
        skip_space();
    }
    Node *n = make(klass);
    n->name_node = name;
    return n;
}

Node *Parser::parse_def(bool is_abstract, const Token *doc_token) {
    bool has_doc = doc_token ? doc_token->has_doc : false;
    std::string doc = doc_token ? doc_token->doc_string() : std::string();
    if (!has_doc) {
        has_doc = token_.has_doc;
        doc = token_.doc_string();
    }

    prepare_parse_def();
    Node *a_def = with_isolated_var_scope(true, [&] { return parse_def_helper(is_abstract); });

    a_def->calls_super = calls_super_;
    a_def->calls_initialize = calls_initialize_;
    a_def->calls_previous_def = calls_previous_def_;
    a_def->uses_block_arg = uses_block_arg_;
    a_def->assigns_special_var = assigns_special_var_;
    a_def->assign_doc(has_doc, doc);
    calls_super_ = false;
    calls_initialize_ = false;
    calls_previous_def_ = false;
    uses_block_arg_ = false;
    assigns_special_var_ = false;
    has_block_arg_name_ = false;
    is_macro_def_ = false;
    return a_def;
}

void Parser::prepare_parse_def() {
    calls_super_ = false;
    calls_initialize_ = false;
    calls_previous_def_ = false;
    uses_block_arg_ = false;
    has_block_arg_name_ = false;
    assigns_special_var_ = false;
    is_macro_def_ = false;
}

Node *Parser::parse_macro() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);

    std::string name = consume_def_or_macro_name();

    return with_isolated_var_scope(true, [&]() -> Node * {
        const Location name_location = token_.location();

        if (token_.type == Tok::CONST) {
            raise("macro can't have a receiver");
        } else if (token_.type == Tok::IDENT) {
            check_valid_def_name();
            auto [equals_sign, el] = consume_def_equals_sign_skip_space();
            (void)el;
            if (equals_sign) name += "=";
        } else {
            check_valid_def_op_name();
            next_token_skip_space();
        }

        std::vector<Node *> params;
        int splat_index = -1;
        Node* double_splat = nullptr;
        Node* block_param = nullptr;

        switch (token_.type) {
            case Tok::OP_LPAREN:
                splat_index = parse_declared_parameters(params, nullptr, double_splat, block_param);
                check_declared_parameters(name, params, splat_index, double_splat, block_param, false);
                next_token();
                break;
            case Tok::IDENT:
            case Tok::OP_STAR:
                if (tok_kw(Keyword::END)) unexpected_token("expected ';' or newline");
                unexpected_token("parentheses are mandatory for macro parameters");
            case Tok::OP_SEMICOLON:
            case Tok::NEWLINE:
                break;
            case Tok::OP_PERIOD:
                raise("macro can't have a receiver");
            default:
                unexpected_token();
        }

        Location end_location;
        Node *body;
        if (tok_kw(Keyword::END)) {
            end_location = token_end_location();
            body = new_expressions({});
            next_token_skip_space();
        } else {
            auto r = parse_macro_body(name_location);
            body = r.first;
            end_location = r.second;
        }

        Node *node = make(NodeKind::Macro);
        node->name = name;
        node->args = std::move(params);
        node->body = body;
        node->block_arg = block_param;
        node->splat_index = splat_index;
        node->double_splat = double_splat;
        node->name_location = name_location;
        node->assign_doc(has_doc, doc);
        node->end_location = end_location;
        set_visibility(node);
        return node;
    });
}

std::pair<Node *, Location> Parser::parse_macro_body(Location start_location, MacroState macro_state) {
    struct Context {
        Parser* parser;
        Location start;
        MacroState state;
        std::vector<Node*> pieces{};
    } context{this, start_location, macro_state};
    static const CrystalMacroBodyParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const bool trim = p.check_macro_skip_whitespace();
            p.slash_is_regex_on();
            return trim;
        },
        [](void* data, bool trim) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_macro_token(c.state, trim);
            c.state = p.token_.macro_state;
            if (c.state.yields && p.block_arity_ < 0) p.block_arity_ = 0;
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* literal = p.make(NodeKind::MacroLiteral);
            literal->value = p.value_s();
            c.pieces.push_back(p.at_end(p.at(literal, p.token_.location()), p.token_end_location()));
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const Location location = p.token_.location();
            Node* expression = p.make(NodeKind::MacroExpression);
            expression->exp = p.parse_macro_expression();
            p.at(expression, location);
            p.check_macro_expression_end();
            const bool trim = p.check_macro_skip_whitespace();
            c.pieces.push_back(p.at_end(expression, p.token_end_location()));
            return trim;
        },
        [](void* data, bool* trim) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* control = p.parse_macro_control(c.start, c.state);
            if (!control) return false;
            p.skip_space_or_newline();
            p.check(Tok::OP_PERCENT_RCURLY);
            c.pieces.push_back(control);
            *trim = p.check_macro_skip_whitespace();
            return true;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const std::string name = p.value_s();
            const Location location = p.token_.location();
            if (!name.empty() && name[0] >= 'A' && name[0] <= 'Z') {
                p.warn(location, "macro fresh variables with constant names are deprecated");
            }
            Node* variable = p.make(NodeKind::MacroVar);
            variable->name = name;
            if (p.current_char() == '{') {
                if (Utf8Length(name) == 1) {
                    p.warn(location, "single-letter macro fresh variables with indices are deprecated");
                }
                variable->exps = p.parse_macro_var_exps();
                variable->has_exps = true;
            }
            c.pieces.push_back(p.at_end(p.at(variable, location), p.token_end_location()));
        },
        [](void* data, bool eof) {
            auto& c = *static_cast<Context*>(data);
            if (eof) c.parser->raise("unterminated macro", c.start);
            c.parser->unexpected_token();
        },
    };
    const bool closed = crystal_parse_macro_body(&ops, &context);
    Location end_location;
    if (closed) {
        end_location = token_end_location();
        next_token();
    }
    Node* body = context.pieces.empty() ? new_expressions({}) : expressions_from(std::move(context.pieces));
    return {body, end_location};
}

std::vector<Node *> Parser::parse_macro_var_exps() {
    next_token();  // '{'
    next_token();
    struct Context {
        Parser* parser;
        std::vector<Node*> expressions{};
    } context{this};
    static const CrystalCommaListParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.expressions.push_back(c.parser->parse_expression_inside_macro());
            c.parser->skip_space();
        },
    };
    crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_OP_RCURLY, true);
    if (token_.type != Tok::OP_RCURLY) unexpected_token("expecting \",\" or \"}\"");
    return std::move(context.expressions);
}

bool Parser::check_macro_skip_whitespace() {
    const char32_t p = peek_next_char();
    if (crystal_macro_trim_marker(current_char(), p)) {
        next_char();
        return true;
    }
    return false;
}

Node *Parser::parse_percent_macro_expression() {
    if (in_macro_expression_) raise_at_token("can't nest macro expressions", token_);
    slash_is_regex_on();
    const Location location = token_.location();
    Node *macro_exp = parse_macro_expression();
    check_macro_expression_end();
    const Location end_location = token_end_location();
    next_token();
    Node *e = make(NodeKind::MacroExpression);
    e->exp = macro_exp;
    return at_end(at(e, location), end_location);
}

Node *Parser::parse_macro_expression() {
    next_token_skip_space_or_newline();
    return parse_expression_inside_macro();
}

void Parser::check_macro_expression_end() {
    if (token_.type == Tok::OP_COMMA) {
        raise("expecting token ',', not '}'\n\nIf you are nesting tuples or hashes you must write them like this:\n\n"
              "    { {x, y}, {z, w} } # Note the space after the first curly brace\n\nbecause {{...}} is parsed as a "
              "macro expression.");
    }
    check(Tok::OP_RCURLY);
    next_token();
    check(Tok::OP_RCURLY);
}

Node *Parser::parse_percent_macro_control() {
    if (in_macro_expression_) raise_at_token("can't nest macro expressions", token_);
    Node *macro_control = parse_macro_control(token_.location());
    if (macro_control) {
        skip_space_or_newline();
        check(Tok::OP_PERCENT_RCURLY);
        next_token_skip_space();
        return macro_control;
    }
    unexpected_token_in_atomic();
}

Node *Parser::parse_macro_control(Location start_location, MacroState macro_state) {
    const Location location = token_.location();
    next_token_skip_space_or_newline();

    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    switch (crystal_macro_control(keyword)) {
    case CRYSTAL_MACRO_CONTROL_FOR: {
        next_token_skip_space();
        struct Context {
            Parser* parser;
            std::vector<Node*> vars{};
        } context{this};
        static const CrystalCommaListParseOps ops{
            [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
            [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space(); },
            [](void* data) {
                auto& c = *static_cast<Context*>(data);
                Parser& p = *c.parser;
                std::string var;
                if (p.token_.type == Tok::UNDERSCORE) var = "_";
                else if (p.token_.type == Tok::IDENT) var = p.value_s();
                else p.unexpected_token("expecting ident or underscore");
                c.vars.push_back(p.at_end(p.at(p.var_node(var), p.token_.location()), p.token_end_location()));
                p.next_token_skip_space();
            },
        };
        crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_IDENT, false);
        check_ident(Keyword::IN);
        next_token_skip_space();
        Node *exp = parse_expression_inside_macro();
        Node* body = parse_nested_macro_body(start_location, macro_state);
        Node *f = make(NodeKind::MacroFor);
        f->exps = std::move(context.vars);
        f->exp = exp;
        f->body = body;
        return at_end(f, token_end_location());
    }
    case CRYSTAL_MACRO_CONTROL_IF:
        return at(parse_macro_if(start_location, macro_state), location);
    case CRYSTAL_MACRO_CONTROL_UNLESS:
        return at(parse_macro_if(start_location, macro_state, true, true), location);
    case CRYSTAL_MACRO_CONTROL_BEGIN: {
        next_token_skip_space();
        Node* body = parse_nested_macro_body(start_location, macro_state);
        Node *mi = make(NodeKind::MacroIf);
        Node *t = make(NodeKind::BoolLiteral);
        t->bool_value = true;
        mi->cond = t;
        mi->then_ = body ? body : nop();
        mi->else_ = nop();
        return at_end(at(mi, location), token_end_location());
    }
    case CRYSTAL_MACRO_CONTROL_STOP:
        return nullptr;
    case CRYSTAL_MACRO_CONTROL_VERBATIM: {
        next_token_skip_space();
        if (!tok_kw(Keyword::DO)) unexpected_token("expecting 'do'");
        next_token_skip_space();
        Node* body = parse_nested_macro_body(start_location, macro_state);
        return at_end(unary(NodeKind::MacroVerbatim, body), token_end_location());
    }
    case CRYSTAL_MACRO_CONTROL_EXPRESSION:
        break;
    }

    in_macro_expression_ = true;
    Node *exps = parse_expressions();
    in_macro_expression_ = false;
    Node *e = make(NodeKind::MacroExpression);
    e->exp = exps;
    e->output = false;
    return at_end(at(e, location), token_end_location());
}

Node *Parser::parse_nested_macro_body(Location start_location, MacroState state) {
    check(Tok::OP_PERCENT_RCURLY);
    ++state.control_nest;
    Node* body = parse_macro_body(start_location, state).first;
    check_ident(Keyword::END);
    next_token_skip_space();
    check(Tok::OP_PERCENT_RCURLY);
    return body;
}

Node *Parser::parse_macro_if(Location start_location, MacroState macro_state, bool check_end, bool is_unless) {
    struct Context {
        Parser* parser;
        Location start;
        Location location;
        MacroState state;
        bool is_unless;
        Node* condition = nullptr;
        Node* then_body = nullptr;
        Node* else_body = nullptr;
    } context{this, start_location, token_.location(), macro_state, is_unless};
    static const CrystalMacroIfParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space();
            p.in_macro_expression_ = true;
            c.condition = p.parse_op_assign();
            p.in_macro_expression_ = false;
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) -> void* {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.in_macro_expression_ = true;
            Node* branch = c.is_unless ? p.parse_unless_after_condition(c.condition, c.location)
                                       : p.parse_if_after_condition(c.condition, c.location, true);
            p.skip_statement_end();
            Node* expressions = p.parse_expressions();
            p.in_macro_expression_ = false;
            p.check(Tok::OP_PERCENT_RCURLY);
            Node* expression = p.make(NodeKind::MacroExpression);
            expression->exp = p.concat_expressions(branch, expressions);
            expression->output = false;
            return p.at_end(expression, p.token_end_location());
        },
        [](void* data) -> CrystalKeyword {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.check(Tok::OP_PERCENT_RCURLY);
            MacroState nested = c.state;
            ++nested.control_nest;
            c.then_body = p.parse_macro_body(c.start, nested).first;
            return p.token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(p.token_.kw) : CRYSTAL_KW_None;
        },
        [](void* data, bool elsif) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (elsif) {
                const Location location = p.token_.location();
                c.else_body = p.at(p.parse_macro_if(c.start, c.state, false), location);
            } else {
                p.next_token_skip_space();
                p.check(Tok::OP_PERCENT_RCURLY);
                MacroState nested = c.state;
                ++nested.control_nest;
                c.else_body = p.parse_macro_body(c.start, nested).first;
            }
        },
        [](void* data, bool check_keyword) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (check_keyword) p.check_ident(Keyword::END);
            p.next_token_skip_space();
            p.check(Tok::OP_PERCENT_RCURLY);
        },
        [](void* data) -> void* {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (c.is_unless) std::swap(c.then_body, c.else_body);
            Node* branch = p.make(NodeKind::MacroIf);
            branch->cond = c.condition;
            branch->then_ = c.then_body ? c.then_body : p.nop();
            branch->else_ = c.else_body ? c.else_body : p.nop();
            branch->is_unless = c.is_unless;
            return p.at_end(branch, p.token_end_location());
        },
        [](void* data) { static_cast<Context*>(data)->parser->unexpected_token(); },
    };
    return static_cast<Node*>(crystal_parse_macro_if(&ops, &context, check_end, is_unless));
}

Node *Parser::parse_expression_inside_macro() {
    in_macro_expression_ = true;
    const auto splat = crystal_macro_splat(static_cast<CrystalTokenKind>(token_.type));
    if (splat != CRYSTAL_NODE_Nop) next_token_skip_space();
    Node* exp = parse_expression();
    if (splat != CRYSTAL_NODE_Nop) exp = at(unary(static_cast<NodeKind>(splat), exp), exp);
    skip_space_or_newline();
    in_macro_expression_ = false;
    return exp;
}

namespace {
const std::initializer_list<Tok> kDefOrMacroCheck2 = {
    Tok::OP_LT_LT, Tok::OP_LT, Tok::OP_LT_EQ, Tok::OP_EQ_EQ, Tok::OP_EQ_EQ_EQ, Tok::OP_BANG_EQ, Tok::OP_EQ_TILDE,
    Tok::OP_BANG_TILDE, Tok::OP_GT_GT, Tok::OP_GT, Tok::OP_GT_EQ, Tok::OP_PLUS, Tok::OP_MINUS, Tok::OP_STAR,
    Tok::OP_SLASH, Tok::OP_SLASH_SLASH, Tok::OP_BANG, Tok::OP_TILDE, Tok::OP_PERCENT, Tok::OP_AMP, Tok::OP_BAR,
    Tok::OP_CARET, Tok::OP_STAR_STAR, Tok::OP_LSQUARE_RSQUARE, Tok::OP_LSQUARE_RSQUARE_EQ,
    Tok::OP_LSQUARE_RSQUARE_QUESTION, Tok::OP_LT_EQ_GT, Tok::OP_AMP_PLUS, Tok::OP_AMP_MINUS, Tok::OP_AMP_STAR,
    Tok::OP_AMP_STAR_STAR,
};
const std::initializer_list<Tok> kDefOrMacroCheck1 = {
    Tok::IDENT, Tok::CONST, Tok::OP_GRAVE, Tok::OP_LT_LT, Tok::OP_LT, Tok::OP_LT_EQ, Tok::OP_EQ_EQ,
    Tok::OP_EQ_EQ_EQ, Tok::OP_BANG_EQ, Tok::OP_EQ_TILDE, Tok::OP_BANG_TILDE, Tok::OP_GT_GT, Tok::OP_GT,
    Tok::OP_GT_EQ, Tok::OP_PLUS, Tok::OP_MINUS, Tok::OP_STAR, Tok::OP_SLASH, Tok::OP_SLASH_SLASH, Tok::OP_BANG,
    Tok::OP_TILDE, Tok::OP_PERCENT, Tok::OP_AMP, Tok::OP_BAR, Tok::OP_CARET, Tok::OP_STAR_STAR,
    Tok::OP_LSQUARE_RSQUARE, Tok::OP_LSQUARE_RSQUARE_EQ, Tok::OP_LSQUARE_RSQUARE_QUESTION, Tok::OP_LT_EQ_GT,
    Tok::OP_AMP_PLUS, Tok::OP_AMP_MINUS, Tok::OP_AMP_STAR, Tok::OP_AMP_STAR_STAR,
};
}  // namespace

Node *Parser::parse_def_helper(bool is_abstract) {
    doc_enabled = false;
    def_nest_++;
    stop_on_do_ = false;

    next_token();
    consume_def_or_macro_name();

    Node *receiver = nullptr;
    block_arity_ = -1;
    Location name_location = token_.location();
    const Location receiver_location = token_.location();
    Location end_location = token_end_location();
    std::string name;
    bool has_name = false;
    bool last_was_space = false;

    if (token_.type == Tok::CONST) {
        receiver = parse_path();
        skip_space();
        last_was_space = false;
    } else if (token_.type == Tok::IDENT) {
        check_valid_def_name();
        name = value_s();
        has_name = true;
        auto [equals_sign, el] = consume_def_equals_sign();
        (void)el;
        if (equals_sign) name += "=";
        last_was_space = token_.type == Tok::SPACE;
        skip_space();
    } else {
        check_valid_def_op_name();
        name = TokName(token_.type);
        has_name = true;
        next_token();
        last_was_space = token_.type == Tok::SPACE;
        skip_space();
    }

    std::vector<Node *> params;
    std::vector<Node *> extra_assigns;

    if (token_.type == Tok::OP_PERIOD) {
        if (!receiver) {
            if (has_name) {
                receiver = at_end(at(var_node(name), receiver_location), end_location);
            } else {
                raise("shouldn't reach this line");
            }
        }
        consume_def_or_macro_name();
        if (token_.type == Tok::IDENT) {
            check_valid_def_name();
            name = value_s();
            name_location = token_.location();
            auto [equals_sign, el] = consume_def_equals_sign();
            (void)el;
            if (equals_sign) name += "=";
            last_was_space = token_.type == Tok::SPACE;
            skip_space();
        } else {
            check(kDefOrMacroCheck2);
            check_valid_def_op_name();
            name = TokName(token_.type);
            name_location = token_.location();
            next_token();
            last_was_space = token_.type == Tok::SPACE;
            skip_space();
        }
    } else {
        if (receiver) {
            unexpected_token();
        } else if (!has_name) {
            raise("shouldn't reach this line");
        }
    }

    int splat_index = -1;
    Node* double_splat = nullptr;
    Node* block_param = nullptr;

    switch (token_.type) {
        case Tok::OP_LPAREN: {
            splat_index = parse_declared_parameters(params, &extra_assigns, double_splat, block_param);

            end_location = token_end_location();

            check_declared_parameters(name, params, splat_index, double_splat, block_param, true);

            next_token();
            last_was_space = token_.type == Tok::SPACE;
            skip_space();
            if (token_.type == Tok::SYMBOL) raise_at_token("a space is mandatory between ':' and return type", token_);
            break;
        }
        case Tok::IDENT: case Tok::INSTANCE_VAR: case Tok::CLASS_VAR: case Tok::OP_STAR: case Tok::OP_STAR_STAR:
            if (tok_kw(Keyword::END)) unexpected_token("expected \";\" or newline");
            unexpected_token("parentheses are mandatory for def parameters");
        case Tok::OP_SEMICOLON: case Tok::NEWLINE: case Tok::OP_COLON:
            break;
        case Tok::OP_AMP:
            unexpected_token("parentheses are mandatory for def parameters");
        case Tok::SYMBOL:
            raise_at_token("a space is mandatory between ':' and return type", token_);
        default:
            if (!(is_abstract && token_.type == Tok::EOF_)) unexpected_token();
    }

    struct Tail {
        Parser* parser;
        bool last_was_space;
        Location& end;
        const std::vector<Node*>& extra_assigns;
        Node* return_type = nullptr;
        Node* body = nullptr;
        bool has_free_vars = false;
        std::vector<std::string> free_vars{};
    } tail{this, last_was_space, end_location, extra_assigns};
    static const CrystalMethodTailParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Tail*>(data)->parser->token_.type); },
        [](void* data) {
            auto& c = *static_cast<Tail*>(data);
            Parser& p = *c.parser;
            if (!c.last_was_space) {
                p.warn(p.token_.location(),
                       "space required before colon in return type restriction (run `crystal tool format` to fix this)");
            }
            p.next_token_skip_space();
            c.return_type = p.parse_bare_proc_type();
            c.end = EndLoc(c.return_type);
        },
        [](void* data) {
            Parser& p = *static_cast<Tail*>(data)->parser;
            p.skip_space();
            return p.token_.type == Tok::IDENT && p.value_is_str("forall");
        },
        [](void* data) {
            auto& c = *static_cast<Tail*>(data);
            c.parser->next_token_skip_space();
            c.free_vars = c.parser->parse_def_free_vars();
            c.has_free_vars = true;
        },
        [](void* data) {
            auto& c = *static_cast<Tail*>(data);
            Parser& p = *c.parser;
            p.slash_is_regex_on();
            p.skip_statement_end();
            c.end = p.token_end_location();
            return p.tok_kw(Keyword::END);
        },
        [](void* data, bool empty) {
            auto& c = *static_cast<Tail*>(data);
            Parser& p = *c.parser;
            if (empty) {
                c.body = p.at(p.expressions_from(c.extra_assigns), p.token_.location());
                p.next_token_skip_space();
                return;
            }
            Node* body = p.parse_expressions();
            if (!c.extra_assigns.empty()) {
                std::vector<Node*> exps = c.extra_assigns;
                if (body->is(NodeKind::Expressions)) {
                    exps.insert(exps.end(), body->exps.begin(), body->exps.end());
                } else {
                    exps.push_back(body);
                }
                body = p.at(p.expressions_from(exps), body);
            }
            const auto handled = p.parse_exception_handler(body, true);
            c.body = handled.first;
            c.end = handled.second;
        },
    };
    crystal_parse_method_tail(&ops, &tail, is_abstract);
    if (is_abstract) tail.body = nop();

    def_nest_--;
    doc_enabled = wants_doc_;

    Node *node = make(NodeKind::Def);
    node->name = name;
    node->args = std::move(params);
    node->body = tail.body ? tail.body : nop();
    node->receiver = receiver;
    node->block_arg = block_param;
    node->return_type = tail.return_type;
    node->macro_def = is_macro_def_;
    node->block_arity = block_arity_;
    node->is_abstract = is_abstract;
    node->splat_index = splat_index;
    node->double_splat = double_splat;
    if (tail.has_free_vars) {
        node->names = std::move(tail.free_vars);
        node->has_names = true;
    }
    node->name_location = name_location;
    set_visibility(node);
    node->end_location = end_location;
    return node;
}

void Parser::check_valid_def_name() {
    if (special_receiver_method(false) != CRYSTAL_SPECIAL_METHOD_NONE) {
        raise_at_token("'" + value_s() + "' is a pseudo-method and can't be redefined", token_);
    }
}

void Parser::check_valid_def_op_name() {
    if (token_.type == Tok::OP_BANG) raise_at_token("'!' is a pseudo-method and can't be redefined", token_);
}

std::vector<std::string> Parser::parse_def_free_vars() {
    struct Context {
        Parser* parser;
        std::string current{};
        StrList names = STRLIST_INIT;
        ~Context() { strlist_free(&names); }
    } context{this};
    static const CrystalFreeVarsParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.current = c.parser->check_const();
            return sv_make(c.current.data(), c.current.size());
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->raise_at_token("duplicated free variable name: " + c.current, c.parser->token_);
        },
    };
    crystal_parse_free_vars(&ops, &context, &context.names);
    std::vector<std::string> free_vars;
    free_vars.reserve(context.names.len);
    for (size_t i = 0; i < context.names.len; ++i) {
        const Str& name = context.names.items[i];
        free_vars.emplace_back(str_cstr(&name), name.len);
    }
    return free_vars;
}

void Parser::compute_block_arg_yields(Node *block_arg) {
    Node *r = block_arg->restriction;
    if (r && r->is(NodeKind::ProcNotation)) {
        block_arity_ = r->has_exps ? static_cast<int>(r->exps.size()) : 0;
    } else {
        block_arity_ = 0;
    }
}

int Parser::parse_declared_parameters(std::vector<Node*>& params, std::vector<Node*>* extra_assigns,
                                      Node*& double_splat, Node*& block_param) {
    struct Context {
        Parser* parser;
        std::vector<Node*>& params;
        std::vector<Node*>* extra_assigns;
        Node*& double_splat;
        Node*& block_param;
    } context{this, params, extra_assigns, double_splat, block_param};
    static const CrystalDeclaredParamsParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
        [](void* data, bool found_default, bool found_splat) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const bool method = c.extra_assigns != nullptr;
            const ArgExtras extras = p.parse_param(c.params, c.extra_assigns, true, found_default, found_splat,
                                                   c.double_splat, method);
            if (extras.double_splat) {
                c.double_splat = c.params.back();
                c.params.pop_back();
            }
            if (extras.block_arg) {
                c.block_param = extras.block_arg;
                if (method) p.compute_block_arg_yields(c.block_param);
            }
            return CrystalDeclaredParam{extras.default_value, extras.splat, extras.block_arg != nullptr};
        },
        [](void* data, bool skip_space) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (skip_space) p.skip_space_or_newline();
            p.check(Tok::OP_RPAREN);
        },
    };
    return crystal_parse_declared_parameters(&ops, &context);
}

void Parser::check_declared_parameters(const std::string& name, const std::vector<Node*>& params, int splat_index,
                                       const Node* double_splat, const Node* block_param, bool method) {
    const auto result = crystal_check_declared_parameters(sv_make(name.data(), name.size()), params.size(), splat_index,
        !params.empty() && params.back()->name.empty(), double_splat != nullptr, block_param != nullptr, method);
    switch (result) {
        case CRYSTAL_DECLARED_PARAMS_SETTER_ARITY:
            raise("setter method '" + name + "' cannot have more than one parameter");
        case CRYSTAL_DECLARED_PARAMS_SETTER_BLOCK:
            raise("setter method '" + name + "' cannot have a block");
        case CRYSTAL_DECLARED_PARAMS_BARE_SPLAT:
            raise("named parameters must follow bare *", Loc(params.back()));
        case CRYSTAL_DECLARED_PARAMS_OK:
            break;
    }
}

Parser::ArgExtras Parser::parse_param(std::vector<Node *> &params, std::vector<Node *> *extra_assigns, bool,
                                      bool found_default_value, bool found_splat, Node *found_double_splat,
                                      bool allow_restrictions) {
    bool has_annotations = false;
    std::vector<Node *> annotations;

    while (token_.type == Tok::OP_AT_LSQUARE) {
        has_annotations = true;
        annotations.push_back(parse_annotation());
        skip_space_or_newline();
    }

    const auto prefix = crystal_parameter_prefix(static_cast<CrystalTokenKind>(token_.type), found_splat,
                                                 found_double_splat != nullptr);
    if (prefix == CRYSTAL_PARAM_PREFIX_BLOCK) {
        next_token();
        const bool space_after_amp = token_.type == Tok::SPACE;
        skip_space_or_newline();
        if (token_.type == Tok::OP_COLON && !space_after_amp) {
            warn(token_.location(), "space required before colon in type restriction (run `crystal tool format` to fix this)");
        }
        Node *block_param = parse_def_block_param(extra_assigns, has_annotations, annotations);
        skip_space_or_newline();
        if (!block_param->name.empty()) {
            bool conflict = false;
            for (Node *p : params) {
                if (p->name == block_param->name) conflict = true;
            }
            if (found_double_splat && found_double_splat->name == block_param->name) conflict = true;
            if (conflict) raise("duplicated def parameter name: " + block_param->name, Loc(block_param));
        }
        ArgExtras e;
        e.block_arg = block_param;
        return e;
    }

    if (prefix == CRYSTAL_PARAM_PREFIX_AFTER_DOUBLE_SPLAT) raise("only block parameter is allowed after double splat");
    if (prefix == CRYSTAL_PARAM_PREFIX_DUPLICATE_SPLAT) unexpected_token();

    const bool splat = prefix == CRYSTAL_PARAM_PREFIX_SPLAT;
    const bool double_splat = prefix == CRYSTAL_PARAM_PREFIX_DOUBLE_SPLAT;
    Location param_location = token_.location();
    const bool allow_external_name = !splat && !double_splat;
    if (!allow_external_name) next_token_skip_space();

    bool found_space = false;
    std::string param_name;
    bool has_external_name = false;
    std::string external_name;

    if (splat && (token_.type == Tok::OP_COMMA || token_.type == Tok::OP_RPAREN)) {
        param_name = "";
        allow_restrictions = false;
    } else {
        param_location = token_.location();
        ParamName pn = parse_param_name(param_location, extra_assigns, allow_external_name);
        param_name = pn.param_name;
        has_external_name = pn.has_external_name;
        external_name = pn.external_name;
        found_space = pn.found_space;

        const CrystalParameterNames names{sv_make(param_name.data(), param_name.size()),
                                           sv_make(external_name.data(), external_name.size())};
        const auto previous_names = [](void* data, size_t index) {
            const Node& param = *(*static_cast<const std::vector<Node*>*>(data))[index];
            return CrystalParameterNames{sv_make(param.name.data(), param.name.size()),
                                         sv_make(param.external_name.data(), param.external_name.size())};
        };
        switch (crystal_check_parameter_names(names, has_external_name, params.size(), previous_names, &params)) {
            case CRYSTAL_PARAM_DUPLICATE_INTERNAL:
                raise("duplicated def parameter name: " + param_name, param_location);
            case CRYSTAL_PARAM_DUPLICATE_EXTERNAL:
                raise("duplicated def parameter external name: " + external_name, param_location);
            case CRYSTAL_PARAM_NAMES_OK:
                break;
        }

        if (token_.type == Tok::SYMBOL) raise_at_token("space required after colon in type restriction", token_);
    }

    Node *default_value = nullptr;
    Node *restriction = nullptr;
    bool found_colon = false;

    if (allow_restrictions && token_.type == Tok::OP_COLON) {
        if (!default_value && !found_space) raise_at_token("space required before colon in type restriction", token_);
        next_token_skip_space_or_newline();
        const Location location = token_.location();
        bool splat_restriction = false;
        if ((splat && token_.type == Tok::OP_STAR) || (double_splat && token_.type == Tok::OP_STAR_STAR)) {
            splat_restriction = true;
            next_token();
        }
        restriction = parse_bare_proc_type();
        if (splat_restriction) {
            restriction = unary(splat ? NodeKind::Splat : NodeKind::DoubleSplat, restriction);
            at(restriction, location);
        }
        found_colon = true;
    }

    const bool has_default = token_.type == Tok::OP_EQ;
    if (const char* error = crystal_parameter_default_error(prefix, has_default, found_default_value, found_splat)) {
        if (has_default) raise_at_token(error, token_);
        raise(error, param_location);
    }
    if (has_default) {
        slash_is_regex_on();
        next_token_skip_space_or_newline();
        if (IsMagic(token_.type)) {
            Node *m = make(NodeKind::MagicConstant);
            m->magic = token_.type;
            default_value = at(m, token_.location());
            next_token();
        } else {
            no_type_declaration_++;
            default_value = parse_op_assign();
            no_type_declaration_--;
        }
        skip_space();
    }

    if (!found_colon) {
        if (token_.type == Tok::SYMBOL) {
            raise_at_token("the syntax for a parameter with a default value V and type T is `param : T = V`", token_);
        }
        if (allow_restrictions && token_.type == Tok::OP_COLON) {
            raise_at_token("the syntax for a parameter with a default value V and type T is `param : T = V`", token_);
        }
    }

    Node *param = make(NodeKind::Arg);
    param->name = param_name;
    param->external_name = has_external_name ? external_name : param_name;
    param->default_value = default_value;
    param->restriction = restriction;
    if (has_annotations) {
        param->annotations = annotations;
        param->has_annotations = true;
    }
    at(param, param_location);
    params.push_back(param);
    push_var(param);

    ArgExtras e;
    e.default_value = default_value != nullptr;
    e.splat = splat;
    e.double_splat = double_splat;
    return e;
}

Node *Parser::parse_def_block_param(std::vector<Node *> *extra_assigns, bool has_annotations,
                                    std::vector<Node *> annotations) {
    const Location name_location = token_.location();
    std::string param_name;
    bool found_space = false;
    if (token_.type == Tok::OP_RPAREN || token_.type == Tok::NEWLINE || token_.type == Tok::OP_COLON) {
        param_name = "";
    } else {
        ParamName pn = parse_param_name(name_location, extra_assigns, false);
        param_name = pn.param_name;
        found_space = pn.found_space;
        if (pn.uses_param) uses_block_arg_ = true;
    }

    Node *type_spec = nullptr;
    if (token_.type == Tok::OP_COLON) {
        if (!(param_name.empty() || found_space)) {
            warn(token_.location(), "space required before colon in type restriction (run `crystal tool format` to fix this)");
        }
        next_token_skip_space_or_newline();
        type_spec = parse_bare_proc_type();
    }

    Node *block_param = make(NodeKind::Arg);
    block_param->name = param_name;
    block_param->external_name = param_name;
    block_param->restriction = type_spec;
    if (has_annotations) {
        block_param->annotations = std::move(annotations);
        block_param->has_annotations = true;
    }
    at(block_param, name_location);
    push_var(block_param);
    has_block_arg_name_ = true;
    block_arg_name_ = block_param->name;
    return block_param;
}

Parser::ParamName Parser::parse_param_name(Location location, std::vector<Node *> *extra_assigns,
                                           bool allow_external_name) {
    bool do_next_token = true;
    bool found_string_literal = false;
    bool has_invalid_internal_name = false;
    Token invalid_internal_name;
    bool has_external_name_token = false;
    Token external_name_token;
    ParamName r;

    if (allow_external_name && (token_.type == Tok::IDENT || string_literal_start())) {
        const Location name_location = token_.location();
        external_name_token = token_;
        has_external_name_token = true;
        if (token_.type == Tok::IDENT) {
            if (token_.keyword() && invalid_internal_name_kw(token_.kw)) {
                invalid_internal_name = token_;
                has_invalid_internal_name = true;
            }
            r.external_name = value_s();
            r.has_external_name = true;
            next_token();
        } else {
            r.external_name = parse_string_without_interpolation("external name");
            r.has_external_name = true;
            found_string_literal = true;
        }
        if (r.external_name.empty()) raise("external parameter name cannot be empty", name_location);
        r.found_space = token_.type == Tok::SPACE || token_.type == Tok::NEWLINE;
        skip_space();
        do_next_token = false;
    }

    switch (token_.type) {
        case Tok::IDENT: {
            if (token_.keyword() && invalid_internal_name_kw(token_.kw)) {
                raise_at_token("cannot use '" + token_.to_s() + "' as a parameter name", token_);
            }
            r.param_name = value_s();
            if (r.has_external_name && r.param_name == r.external_name) {
                raise_at_token("when specified, external name must be different than internal name", token_);
            }
            check_valid_param_name(token_);
            r.uses_param = false;
            do_next_token = true;
            break;
        }
        case Tok::INSTANCE_VAR: {
            r.param_name = value_s().substr(1);
            if (r.has_external_name && r.param_name == r.external_name) {
                raise_at_token("when specified, external name must be different than internal name", token_);
            }
            if (invalid_internal_name_str(r.param_name)) {
                if (!r.has_external_name) {
                    r.external_name = r.param_name;
                    r.has_external_name = true;
                }
                r.param_name = temp_arg_name();
            }
            Node *ivar = make(NodeKind::InstanceVar);
            ivar->name = value_s();
            at(ivar, location);
            Node *var = at(var_node(r.param_name), location);
            Node *assign = make(NodeKind::Assign);
            assign->target = ivar;
            assign->value_node = var;
            at(assign, location);
            if (extra_assigns) {
                extra_assigns->push_back(assign);
            } else {
                raise("can't use @instance_variable here");
            }
            r.uses_param = true;
            do_next_token = true;
            break;
        }
        case Tok::CLASS_VAR: {
            r.param_name = value_s().substr(2);
            if (r.has_external_name && r.param_name == r.external_name) {
                raise_at_token("when specified, external name must be different than internal name", token_);
            }
            if (invalid_internal_name_str(r.param_name)) {
                if (!r.has_external_name) {
                    r.external_name = r.param_name;
                    r.has_external_name = true;
                }
                r.param_name = temp_arg_name();
            }
            Node *cvar = make(NodeKind::ClassVar);
            cvar->name = value_s();
            at(cvar, location);
            Node *var = at(var_node(r.param_name), location);
            Node *assign = make(NodeKind::Assign);
            assign->target = cvar;
            assign->value_node = var;
            at(assign, location);
            if (extra_assigns) {
                extra_assigns->push_back(assign);
            } else {
                raise("can't use @@class_var here");
            }
            r.uses_param = true;
            do_next_token = true;
            break;
        }
        default:
            if (r.has_external_name) {
                if (found_string_literal) unexpected_token("expected parameter internal name");
                if (has_invalid_internal_name) {
                    raise_at_token("cannot use '" + invalid_internal_name.to_s() + "' as a parameter name",
                                   invalid_internal_name);
                }
                r.param_name = r.external_name;
                if (!has_external_name_token) raise("missing external name token");
                check_valid_param_name(external_name_token);
            } else {
                unexpected_token();
            }
    }

    if (do_next_token) {
        next_token();
        r.found_space = token_.type == Tok::SPACE || token_.type == Tok::NEWLINE;
    }
    skip_space();
    return r;
}

bool Parser::invalid_internal_name_kw(Keyword keyword) {
    return crystal_invalid_parameter_keyword(static_cast<CrystalKeyword>(keyword));
}

bool Parser::invalid_internal_name_str(const std::string& name) {
    return crystal_invalid_parameter_keyword(crystal_keyword_lookup(name.data(), name.size()));
}

void Parser::check_valid_param_name(const Token &token) {
    const std::string param_name = token.value_s();
    if (!param_name.empty() && (param_name.back() == '?' || param_name.back() == '!')) {
        warn(token.location(), "invalid parameter name: " + param_name);
    }
}

Node *Parser::parse_control_condition() {
    slash_is_regex_on();
    next_token_skip_space_or_newline();
    return parse_op_assign_no_control(true, false);
}

Node *Parser::parse_if(bool check_end) {
    const Location location = token_.location();
    Node* cond = parse_control_condition();
    return parse_if_after_condition(cond, location, check_end);
}

Node *Parser::parse_if_after_condition(Node *cond, Location location, bool check_end) {
    return parse_conditional_body(NodeKind::If, cond, location, check_end);
}

Node *Parser::parse_unless() {
    const Location location = token_.location();
    Node* cond = parse_control_condition();
    return parse_unless_after_condition(cond, location);
}

Node *Parser::parse_unless_after_condition(Node *cond, Location location) {
    return parse_conditional_body(NodeKind::Unless, cond, location, true);
}

Node *Parser::parse_conditional_body(NodeKind kind, Node* cond, Location location, bool check_end) {
    struct Context {
        Parser* parser;
        Node* then_body = nullptr;
        Node* else_body = nullptr;
        Location else_location{};
        Location end_location{};
    } context{this};
    static const CrystalConditionalParseOps ops{
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.slash_is_regex_on();
            p.skip_statement_end();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.then_body = c.parser->parse_expressions();
            c.parser->skip_statement_end();
        },
        [](void* data) -> CrystalKeyword {
            const auto& token = static_cast<Context*>(data)->parser->token_;
            return token.type == Tok::IDENT && token.vkind == TokValue::Keyword
                ? static_cast<CrystalKeyword>(token.kw) : CRYSTAL_KW_None;
        },
        [](void* data, bool elsif) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.else_location = p.token_.location();
            if (elsif) {
                c.else_body = p.parse_if(false);
            } else {
                p.next_token_skip_statement_end();
                c.else_body = p.parse_expressions();
            }
        },
        [](void* data) { static_cast<Context*>(data)->parser->check_ident(Keyword::END); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.end_location = c.parser->token_end_location();
        },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space(); },
    };
    crystal_parse_conditional(&ops, &context, static_cast<CrystalNodeKind>(kind), check_end);
    Node* node = make(kind);
    node->cond = cond;
    if (kind == NodeKind::While || kind == NodeKind::Until) {
        node->body = context.then_body;
        return at_end(node, context.end_location);
    }
    node->then_ = context.then_body ? context.then_body : nop();
    node->else_ = context.else_body ? context.else_body : nop();
    at_end(at(node, location), context.end_location);
    node->else_location = context.else_location;
    return node;
}

Node *Parser::set_visibility(Node *node) {
    if (has_visibility_) node->set_visibility(visibility_);
    return node;
}

Node *Parser::parse_var_or_call(bool global, bool force_call, std::optional<Location> location_opt) {
    const Location location = location_opt ? *location_opt : token_.location();
    Location end_location = token_end_location();
    const bool has_doc = token_.has_doc;
    const std::string doc = token_.doc_string();

    check(kAtomicWithMethodCheck);

    if (token_.type == Tok::OP_BANG) {
        Node *obj = at(var_node("self"), location);
        return parse_negation_suffix(obj);
    }

    if (const auto special = special_receiver_method(); special != CRYSTAL_SPECIAL_METHOD_NONE) {
        return parse_special_receiver_method(at(var_node("self"), location), special);
    }

    std::string name = value_s();
    const Location name_location = token_.location();

    if (force_call && token_.vkind == TokValue::None) name = TokName(token_.type);

    const bool is_var_name = is_var(name);

    // If the name is a var and '+' or '-' follow, never treat the name as a call.
    if (is_var_name && next_comes_plus_or_minus()) {
        Node *var = var_node(name);
        var->assign_doc(has_doc, doc);
        var->location = name_location;
        var->end_location = end_location;
        next_token();
        return var;
    }

    wants_regex_ = false;
    next_token();

    const bool name_followed_by_space = token_.type == Tok::SPACE;
    if (name_followed_by_space) wants_regex_ = !is_var_name;

    if (name == "super") {
        calls_super_ = true;
    } else if (name == "initialize") {
        calls_initialize_ = true;
    } else if (name == "previous_def") {
        calls_previous_def_ = true;
    }

    std::optional<CallArgs> call_args =
        preserve_stop_on_do(stop_on_do_, [&] { return parse_call_args(stop_on_do_); });

    std::vector<Node *> args;
    bool has_args = false;
    Node *block = nullptr;
    Node *block_arg = nullptr;
    std::vector<Node *> named_args;
    bool has_named = false;
    bool has_parentheses = false;
    if (call_args) {
        args = call_args->args;
        has_args = call_args->has_args;
        block = call_args->block;
        block_arg = call_args->block_arg;
        named_args = call_args->named_args;
        has_named = call_args->has_named_args;
        has_parentheses = call_args->has_parentheses;
        force_call = force_call || has_parentheses || (has_args && !args.empty()) || (has_named && !named_args.empty());
    }

    if (call_args && call_args->stopped_on_do_after_space) {
        block = parse_curly_block(block);
    } else if (stop_on_do_ && call_args && call_args->has_parentheses) {
        block = parse_curly_block(block);
    } else {
        block = parse_block(block);
    }

    if (block && block_arg) raise("can't use captured and non-captured blocks together", location);

    Node *node;
    if (block || block_arg || global) {
        node = call_node(nullptr, name, args, block, block_arg, has_named ? &named_args : nullptr, global);
        node->name_location = name_location;
        node->has_parentheses = has_parentheses;
    } else if (has_args) {
        const bool maybe_var = !force_call && is_var_name;
        if (maybe_var) {
            node = var_node(name);
        } else {
            node = call_node(nullptr, name, args, nullptr, nullptr, has_named ? &named_args : nullptr, global);
            node->name_location = name_location;
            node->has_parentheses = has_parentheses;
        }
    } else {
        if (no_type_declaration_ == 0 && token_.type == Tok::OP_COLON) {
            if (!name_followed_by_space) {
                warn(token_.location(),
                     "space required before colon in type declaration (run `crystal tool format` to fix this)");
            }
            Node *declare_var = parse_type_declaration(at_end(at(var_node(name), location), end_location));
            end_location = EndLoc(declare_var);
            if (std::find(call_args_start_locations_.begin(), call_args_start_locations_.end(), location) ==
                call_args_start_locations_.end()) {
                push_var(declare_var);
            }
            node = declare_var;
        } else if (!force_call && is_var_name) {
            if (has_block_arg_name_ && !uses_block_arg_ && name == block_arg_name_) uses_block_arg_ = true;
            node = var_node(name);
        } else {
            if (!force_call && !has_named && !global &&
                std::find(assigned_vars_.begin(), assigned_vars_.end(), name) != assigned_vars_.end()) {
                raise("can't use variable name '" + name + "' inside assignment to variable '" + name + "'", location);
            }
            node = call_node(nullptr, name, {}, nullptr, nullptr, has_named ? &named_args : nullptr, global);
            node->name_location = name_location;
            node->has_parentheses = has_parentheses;
        }
    }
    node->assign_doc(has_doc, doc);
    node->location = location;
    if (block && EndLoc(block).known()) {
        node->end_location = EndLoc(block);
    } else if (call_args && call_args->end_location.known()) {
        node->end_location = call_args->end_location;
    } else {
        node->end_location = end_location;
    }
    return node;
}

bool Parser::next_comes_plus_or_minus() {
    const int position = current_pos();
    const bool matches = crystal_lookahead_sign(current_char(), [](void* data) -> uint32_t {
        return static_cast<Parser*>(data)->next_char_no_column_increment();
    }, this);
    set_current_pos(position);
    return matches;
}

Node *Parser::parse_block(Node *block, bool stop_on_do) {
    const auto start = crystal_block_start(static_cast<CrystalTokenKind>(token_.type), tok_kw(Keyword::DO),
                                           stop_on_do, block != nullptr);
    return parse_block_start(block, start);
}

Node *Parser::parse_curly_block(Node *block) {
    const auto start = crystal_block_start(static_cast<CrystalTokenKind>(token_.type), false, false, block != nullptr);
    return parse_block_start(block, start);
}

Node *Parser::parse_block_start(Node* block, CrystalBlockStart start) {
    switch (start) {
        case CRYSTAL_BLOCK_DUPLICATE:
            raise("block already specified with &");
        case CRYSTAL_BLOCK_DO:
            return parse_block2([&](Node* body) { return parse_exception_handler(body, true); });
        case CRYSTAL_BLOCK_CURLY:
            return parse_block2([&](Node* body) {
                check(Tok::OP_RCURLY);
                const Location end_location = token_end_location();
                slash_is_not_regex();
                next_token_skip_space();
                return std::pair<Node*, Location>{body, end_location};
            });
        default:
            return block;
    }
}

template <typename F>
Node *Parser::parse_block2(F &&f) {
    const Location location = token_.location();
    std::vector<Node *> block_params;
    int splat_index = -1;
    std::map<int, Node *> unpacks;
    bool has_unpacks = false;
    parse_block_params(location, block_params, splat_index, unpacks, has_unpacks);

    return with_lexical_var_scope([&]() -> Node * {
        for (Node *p : block_params) push_var(p);
        for (auto &kv : unpacks) push_block_vars(kv.second);
        Node *block_body = parse_expressions();
        auto [body, end_location] = f(block_body);
        Node *b = make(NodeKind::Block);
        b->exps = block_params;
        b->body = body ? body : nop();
        b->splat_index = splat_index;
        b->unpacks = unpacks;
        b->has_unpacks = has_unpacks;
        return at_end(at(b, location), end_location);
    });
}

template <typename F>
void Parser::parse_block_parameter_list(Tok closing, F&& parameter) {
    struct Context {
        Parser* parser;
        F& parameter;
        Tok closing;
    } context{this, parameter, closing};
    static const CrystalBlockParamsParseOps ops{
        [](void* data, bool found_splat, int index) {
            return static_cast<Context*>(data)->parameter(found_splat, index);
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.raise_at_token(std::string("expecting ',' or '") + TokName(c.closing) + "', not " + p.token_.to_s(),
                             p.token_);
        },
    };
    crystal_parse_block_parameters(&ops, &context, static_cast<CrystalTokenKind>(closing));
}

void Parser::parse_block_params(Location, std::vector<Node *> &block_params, int &splat_index,
                                std::map<int, Node *> &unpacks, bool &has_unpacks) {
    struct Names {
        StrList list = STRLIST_INIT;
        ~Names() { strlist_free(&list); }
    } all_names;
    slash_is_regex_on();
    next_token_skip_space();
    if (token_.type == Tok::OP_BAR) {
        next_token_skip_space_or_newline();
        parse_block_parameter_list(Tok::OP_BAR, [&](bool found_splat, int index) {
            BlockParam bp = parse_block_param(found_splat, all_names.list);
            if (!found_splat && bp.found_splat) splat_index = index;
            block_params.push_back(bp.var);
            if (bp.has_unpack) {
                has_unpacks = true;
                unpacks[index] = new_expressions(bp.unpack_expressions);
            }
            return bp.found_splat;
        });
        next_token_skip_statement_end();
    } else {
        skip_statement_end();
    }
}

Parser::BlockParam Parser::parse_block_param(bool found_splat, StrList& all_names) {
    if (token_.type == Tok::OP_STAR) {
        if (found_splat) raise_at_token("splat block parameter already specified", token_);
        found_splat = true;
        next_token();
    }

    const Location location = token_.location();
    BlockParam r;
    std::string param_name;

    if (token_.type == Tok::IDENT) {
        if (token_.keyword() && invalid_internal_name_kw(token_.kw)) {
            raise_at_token("cannot use '" + token_.to_s() + "' as a block parameter name", token_);
        }
        param_name = value_s();
        check_valid_param_name(token_);
        if (!crystal_record_unique_parameter_name(&all_names, sv_make(param_name.data(), param_name.size()))) {
            raise_at_token("duplicated block parameter name: " + param_name, token_);
        }
    } else if (token_.type == Tok::UNDERSCORE) {
        param_name = "_";
    } else if (token_.type == Tok::OP_LPAREN) {
        next_token_skip_space_or_newline();
        std::vector<Node *> unpack_expressions;
        parse_block_parameter_list(Tok::OP_RPAREN, [&](bool nested_splat, int) {
            const Location sub_location = token_.location();
            BlockParam sub = parse_block_param(nested_splat, all_names);
            Node *unpack_expression;
            if (sub.has_unpack) {
                unpack_expression = at(new_expressions(sub.unpack_expressions), sub_location);
            } else if (sub.var->name == "_") {
                unpack_expression = at(make(NodeKind::Underscore), sub_location);
            } else {
                unpack_expression = sub.var;
            }
            if (sub.found_splat && !nested_splat) {
                unpack_expression = at(unary(NodeKind::Splat, unpack_expression), sub_location);
            }
            unpack_expressions.push_back(unpack_expression);
            return sub.found_splat;
        });
        param_name = "";
        r.has_unpack = true;
        r.unpack_expressions = std::move(unpack_expressions);
    } else {
        raise_at_token(std::string("expecting block parameter name, not ") + TokName(token_.type), token_);
    }

    r.var = at(var_node(param_name), location);
    r.found_splat = found_splat;
    return r;
}

void Parser::push_block_vars(Node *node) {
    switch (node->kind) {
        case NodeKind::Expressions:
            for (Node *e : node->exps) push_block_vars(e);
            break;
        case NodeKind::Var: push_var(node); break;
        case NodeKind::Underscore: break;
        case NodeKind::Splat: push_block_vars(node->exp); break;
        default: raise("BUG: unexpected block var");
    }
}

std::optional<Parser::CallArgs> Parser::parse_call_args(bool stop_on_do_after_space, bool allow_curly, bool control) {
    struct Context {
        Parser* parser;
        Location end{};
    } context{this};
    const auto entry = crystal_call_entry(static_cast<CrystalTokenKind>(token_.type), stop_on_do_after_space, control,
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.slash_is_not_regex();
            c.end = p.token_end_location();
            p.next_token();
            return p.tok_kw(Keyword::DO);
        }, &context);
    switch (entry) {
        case CRYSTAL_CALL_ENTRY_PAREN:
            slash_is_regex_on();
            return parse_call_list(true, Tok::OP_RPAREN);
        case CRYSTAL_CALL_ENTRY_COMMAND:
            return parse_call_args_space_consumed(true, allow_curly, control);
        case CRYSTAL_CALL_ENTRY_STOPPED_DO: {
            CallArgs result;
            result.stopped_on_do_after_space = true;
            result.end_location = context.end;
            return result;
        }
        case CRYSTAL_CALL_ENTRY_INVALID_DO:
            unexpected_token();
        default:
            return std::nullopt;
    }
}

Parser::CallArgs Parser::parse_call_list(bool parenthesized, Tok end_token) {
    struct Context {
        Parser* parser;
        bool parenthesized;
        Tok end_token;
        std::vector<Node*> args{};
        Location end{};
        std::optional<CallArgs> early{};
    } context{this, parenthesized, end_token};
    static const CrystalCallListParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data, bool comma) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const Location location = comma && !c.parenthesized ? p.token_.location() : Location();
            if (comma) p.slash_is_regex_on();
            p.next_token_skip_space_or_newline();
            if (comma && !c.parenthesized &&
                ((p.tok_kw(Keyword::END) && !p.next_comes_colon_space()) || p.token_.type == Tok::EOF_)) {
                p.raise("invalid trailing comma in call", location);
            }
        },
        [](void* data, CrystalTokenKind token) {
            auto& c = *static_cast<Context*>(data);
            return token == CRYSTAL_TOK_NEWLINE || token == CRYSTAL_TOK_OP_SEMICOLON ||
                   token == CRYSTAL_TOK_EOF_ || token == static_cast<CrystalTokenKind>(c.end_token) ||
                   token == CRYSTAL_TOK_OP_COLON || c.parser->end_token();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            if (!c.parser->call_block_arg_follows()) return false;
            c.early = c.parser->parse_call_block_arg(c.args, c.parenthesized);
            return true;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const bool named = c.parenthesized ? p.named_tuple_start()
                                               : p.token_.type == Tok::IDENT && p.current_char() == ':';
            if (!named) return false;
            c.early = p.parse_call_args_named_args(p.token_.location(), c.args, nullptr, c.parenthesized);
            return true;
        },
        [](void* data, bool after_double_splat) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* arg = p.parse_call_arg(after_double_splat);
            if (p.token_.type == Tok::OP_COLON && arg->is(NodeKind::StringLiteral)) {
                c.early = p.parse_call_args_named_args(Loc(arg), c.args, &arg->value, c.parenthesized);
                return CRYSTAL_CALL_NAMED;
            }
            c.args.push_back(arg);
            if (!c.parenthesized) c.end = EndLoc(arg);
            return arg->is(NodeKind::DoubleSplat) ? CRYSTAL_CALL_DOUBLE_SPLAT : CRYSTAL_CALL_POSITIONAL;
        },
        [](void* data) { static_cast<Context*>(data)->parser->skip_space(); },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.skip_space_or_newline();
            p.check(Tok::OP_RPAREN);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.end = p.token_end_location();
            p.wants_regex_ = false;
            p.next_token_skip_space();
        },
    };
    if (parenthesized) {
        open("call", token_.location(), [&] {
            stop_on_do_ = false;
            crystal_parse_call_list(&ops, &context, true);
            return 0;
        });
    } else {
        crystal_parse_call_list(&ops, &context, false);
    }
    if (context.early) return std::move(*context.early);
    CallArgs result;
    result.args = std::move(context.args);
    result.has_args = true;
    result.end_location = context.end;
    result.has_parentheses = parenthesized;
    return result;
}

std::optional<Parser::CallArgs> Parser::parse_call_args_space_consumed(bool check_plus_and_minus, bool allow_curly,
                                                                       bool control, Tok end_tok,
                                                                       bool allow_beginless_range) {
    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    if (!crystal_command_argument_start(static_cast<CrystalTokenKind>(token_.type), keyword, current_char(),
            check_plus_and_minus, allow_curly, allow_beginless_range, stop_on_yield_ > 0,
            [](void* data) { return static_cast<Parser*>(data)->next_comes_colon_space(); }, this)) {
        return std::nullopt;
    }

    if (!control) stop_on_do_ = true;
    return parse_call_list(false, end_tok);
}

Parser::CallArgs Parser::parse_call_args_named_args(Location location, std::vector<Node *> args,
                                                    const std::string *first_name, bool allow_newline) {
    std::vector<Node *> named_args = parse_named_args(location, first_name, allow_newline);

    if (call_block_arg_follows()) return parse_call_block_arg(args, allow_newline, &named_args);

    if (allow_newline) check(Tok::OP_RPAREN);

    Location end_location;
    if (!allow_newline && !named_args.empty()) end_location = EndLoc(named_args.back());
    if (!end_location.known()) end_location = token_end_location();

    if (allow_newline) {
        next_token_skip_space();
    } else {
        skip_space();
    }
    CallArgs ca;
    ca.args = std::move(args);
    ca.has_args = true;
    ca.named_args = std::move(named_args);
    ca.has_named_args = true;
    ca.end_location = end_location;
    ca.has_parentheses = allow_newline;
    return ca;
}

static StrView argument_name_at(void* data, size_t index) {
    const auto& name = (*static_cast<const std::vector<Node*>*>(data))[index]->name;
    return sv_make(name.data(), name.size());
}

std::vector<Node *> Parser::parse_named_args(Location location, const std::string *first_name_in, bool allow_newline) {
    struct Context {
        Parser* parser;
        Location location;
        std::optional<std::string> first_name;
        std::vector<Node*> args{};
    } context{this, location, first_name_in ? std::optional<std::string>(*first_name_in) : std::nullopt};
    static const CrystalNamedCallParseOps ops{
        [](void* data, bool first) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (!first) c.location = p.token_.location();
            std::string name;
            if (first && c.first_name) {
                name = *c.first_name;
            } else if (p.named_tuple_start()) {
                name = p.value_s();
                p.next_token_never_a_symbol();
            } else if (p.string_literal_start()) {
                name = p.parse_string_without_interpolation("named argument");
            } else {
                p.raise("expected named argument, not " + p.token_.to_s(), c.location);
            }

            switch (crystal_check_argument_name(sv_make(name.data(), name.size()), c.args.size(),
                                                argument_name_at, &c.args, true)) {
                case CRYSTAL_ARGUMENT_NAME_EMPTY: p.raise("named argument cannot have an empty name", c.location);
                case CRYSTAL_ARGUMENT_NAME_DUPLICATE: p.raise("duplicated named argument: " + name, c.location);
                case CRYSTAL_ARGUMENT_NAME_OK: break;
            }

            p.check(Tok::OP_COLON);
            p.slash_is_regex_on();
            p.next_token_skip_space_or_newline();

            Node *value;
            if (p.tok_kw(Keyword::OUT)) {
                value = p.parse_out();
            } else {
                p.call_args_start_locations_.push_back(p.token_.location());
                try {
                    value = p.parse_op_assign();
                } catch (...) {
                    p.call_args_start_locations_.pop_back();
                    throw;
                }
                p.call_args_start_locations_.pop_back();
            }

            Node *na = p.make(NodeKind::NamedArgument);
            na->name = name;
            na->value_node = value;
            c.args.push_back(p.at(na, c.location));
            p.skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) { static_cast<Context*>(data)->parser->skip_space_or_newline(); },
    };
    crystal_parse_named_call_args(&ops, &context, allow_newline);
    return std::move(context.args);
}

Node *Parser::parse_call_arg(bool found_double_splat) {
    call_args_start_locations_.push_back(token_.location());
    struct Pop {
        Parser *p;
        ~Pop() { p->call_args_start_locations_.pop_back(); }
    } pop{this};

    struct Context {
        Parser* parser;
        Location location;
    } context{this, token_.location()};
    static const CrystalCallArgumentParseOps ops{
        [](void* data) { static_cast<Context*>(data)->parser->next_token(); },
        [](void* data) -> void* { return static_cast<Context*>(data)->parser->parse_out(); },
        [](void* data) -> void* { return static_cast<Context*>(data)->parser->parse_op_assign_no_control(); },
        [](void* data, void* node, CrystalNodeKind kind) -> void* {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            auto* argument = static_cast<Node*>(node);
            return p.at_end(p.at(p.unary(static_cast<NodeKind>(kind), argument), c.location), argument);
        },
        [](void* data, const char* message, void* node) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (node) p.raise(message, Loc(static_cast<Node*>(node)));
            p.raise(message);
        },
    };
    return static_cast<Node*>(crystal_parse_call_argument(&ops, &context, static_cast<CrystalTokenKind>(token_.type),
                                                         tok_kw(Keyword::OUT), current_char(), found_double_splat));
}

Node *Parser::parse_out() {
    const Location location = token_.location();
    next_token_skip_space_or_newline();
    const std::string name = value_s();
    Node *var;
    switch (token_.type) {
        case Tok::IDENT:
            var = var_node(name);
            push_var(var);
            break;
        case Tok::INSTANCE_VAR:
            var = make(NodeKind::InstanceVar);
            var->name = name;
            break;
        case Tok::UNDERSCORE:
            var = make(NodeKind::Underscore);
            break;
        default:
            raise("expecting variable or instance variable after out");
    }
    at_end(at(var, token_.location()), token_end_location());
    next_token();
    return at_end(at(unary(NodeKind::Out, var), location), var);
}

Node *Parser::parse_generic_or_global_call() {
    const Location location = token_.location();
    next_token_skip_space_or_newline();
    if (token_.type == Tok::IDENT) {
        return set_visibility(parse_var_or_call(true, false, location));
    } else if (token_.type == Tok::CONST) {
        Node *ident = parse_generic(true, location, true);
        skip_space();
        return parse_custom_literal(ident);
    }
    unexpected_token();
}

bool Parser::parse_type_list_tail(std::vector<Node*>& types, bool proc) {
    struct Context {
        Parser* parser;
        std::vector<Node*>& types;
        bool proc;
    } context{this, types, proc};
    static const CrystalTypeListParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) { return static_cast<Context*>(data)->parser->type_start(true); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space_or_newline();
            Node* type = c.proc ? p.parse_type_splat([&] { return p.parse_union_type(); })
                                : p.parse_atomic_type_with_suffix();
            c.types.push_back(type);
        },
    };
    return crystal_parse_type_list_tail(&ops, &context, proc);
}

Node *Parser::parse_bare_proc_type() {
    Node* type = parse_type_splat([&] { return parse_union_type(); });
    if (token_.type == Tok::OP_COMMA || token_.type == Tok::OP_MINUS_GT) {
        std::vector<Node*> input_types = {type};
        if (parse_type_list_tail(input_types, true)) return parse_proc_type_output(&input_types, Loc(type));
    }
    if (type->is(NodeKind::Splat)) raise("invalid type splat", Loc(type));
    return type;
}

Node *Parser::parse_union_type() {
    Node* type = parse_atomic_type_with_suffix();
    if (token_.type != Tok::OP_BAR) return type;
    std::vector<Node*> types = {type};
    parse_type_list_tail(types, false);
    Node* u = make(NodeKind::Union);
    Node* last = types.back();
    u->exps = std::move(types);
    at(u, type);
    return at_end(u, last);
}

Node *Parser::parse_atomic_type_with_suffix() {
    Node *type = parse_atomic_type();
    return parse_type_suffix(type);
}

Node *Parser::parse_atomic_type() {
    const Location location = token_.location();
    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    const auto identifier = token_.vkind == TokValue::String ? token_.string_value() : std::string_view{};
    switch (crystal_atomic_type(static_cast<CrystalTokenKind>(token_.type), keyword,
                               sv_make(identifier.data(), identifier.size()))) {
        case CRYSTAL_ATOMIC_TYPE_SELF:
            next_token_skip_space();
            return at(make(NodeKind::Self), location);
        case CRYSTAL_ATOMIC_TYPE_NILABLE_SELF:
            next_token_skip_space();
            return make_nilable_type(at(make(NodeKind::Self), location));
        case CRYSTAL_ATOMIC_TYPE_TYPEOF:
            return parse_typeof();
        case CRYSTAL_ATOMIC_TYPE_UNDERSCORE:
            next_token_skip_space();
            return at(make(NodeKind::Underscore), location);
        case CRYSTAL_ATOMIC_TYPE_GENERIC: {
            Node *type = parse_generic();
            skip_space();
            return type;
        }
        case CRYSTAL_ATOMIC_TYPE_TUPLE: {
            next_token_skip_space_or_newline();
            Node *type;
            if (named_tuple_start() || token_.type == Tok::DELIMITER_START) {
                type = make_named_tuple_type(parse_named_type_args(Tok::OP_RCURLY));
            } else {
                type = make_tuple_type(parse_union_types(Tok::OP_RCURLY, true));
            }
            check(Tok::OP_RCURLY);
            const Location end_location = token_end_location();
            next_token_skip_space();
            return at_end(at(type, location), end_location);
        }
        case CRYSTAL_ATOMIC_TYPE_PROC:
            return parse_proc_type_output(nullptr, location);
        case CRYSTAL_ATOMIC_TYPE_GROUP:
            return parse_grouped_type(location);
        default:
            unexpected_token();
    }
}

Node *Parser::parse_grouped_type(Location location) {
    struct Context {
        Parser* parser;
        Location location;
        std::vector<Node*> inputs{};
        Node* type = nullptr;
    } context{this, location};
    static const CrystalGroupedTypeParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
        [](void* data, bool first) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* input = p.parse_type_splat([&] { return p.parse_union_type(); });
            if (first && input->is(NodeKind::Union)) p.at_end(p.at(input, c.location), p.token_.location());
            c.inputs.push_back(input);
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.check(Tok::OP_RPAREN);
            p.next_token_skip_space();
        },
        [](void* data, bool arrow_inside) {
            auto& c = *static_cast<Context*>(data);
            const Location start = arrow_inside ? Loc(c.inputs.front()) : c.location;
            c.type = c.parser->parse_proc_type_output(&c.inputs, start);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.type = c.inputs.front();
            if (c.type->is(NodeKind::Splat)) c.parser->raise("invalid type splat", Loc(c.type));
        },
    };
    crystal_parse_grouped_type(&ops, &context);
    return context.type;
}

std::vector<Node *> Parser::parse_union_types(Tok end_tok, bool allow_splats) {
    struct Context {
        Parser* parser;
        bool allow_splats;
        std::vector<Node*> types{};
    } context{this, allow_splats};
    static const CrystalCommaListParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.types.push_back(c.allow_splats ? p.parse_type_splat([&] { return p.parse_union_type(); })
                                             : p.parse_union_type());
        },
    };
    crystal_parse_comma_list(&ops, &context, static_cast<CrystalTokenKind>(end_tok), true);
    return std::move(context.types);
}

Node *Parser::parse_generic(bool expression) {
    const Location location = token_.location();
    bool global = false;
    if (token_.type == Tok::OP_COLON_COLON) {
        next_token_skip_space_or_newline();
        global = true;
    }
    return parse_generic(global, location, expression);
}

Node *Parser::parse_generic(bool global, Location location, bool expression) {
    Node *path = parse_path(global, location);
    Node *type = parse_type_args(path);
    while (expression && token_.type == Tok::OP_QUESTION) {
        const Location end_location = token_end_location();
        next_token();
        type = at_end(make_nilable_expression(type), end_location);
    }
    return type;
}

Node *Parser::parse_path() {
    const Location location = token_.location();
    bool global = false;
    if (token_.type == Tok::OP_COLON_COLON) {
        next_token_skip_space_or_newline();
        global = true;
    }
    return parse_path(global, location);
}

Node *Parser::parse_path(bool global, Location location) {
    struct Context {
        Parser* parser;
        std::vector<std::string> names{};
        Location end{};
    } context{this};
    static const CrystalPathParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            c.names.push_back(p.check_const());
            c.end = p.token_end_location();
            p.wants_regex_ = false;
            p.next_token();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
    };
    crystal_parse_path_segments(&ops, &context);
    Node* path = make(NodeKind::Path);
    path->names = std::move(context.names);
    path->global = global;
    return at_end(at(path, location), context.end);
}

Node *Parser::parse_type_args(Node *name) {
    if (token_.type != Tok::OP_LPAREN) return name;

    next_token_skip_space_or_newline();
    std::vector<Node *> args;
    std::vector<Node *> named_args;
    bool has_named = false;
    if (named_tuple_start() || string_literal_start()) {
        named_args = parse_named_type_args(Tok::OP_RPAREN);
        has_named = true;
    } else {
        struct Context {
            Parser* parser;
            std::vector<Node*>& args;
        } context{this, args};
        static const CrystalGenericArgsParseOps ops{
            [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
            [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
            [](void* data) {
                auto& c = *static_cast<Context*>(data);
                Parser& p = *c.parser;
                Node* argument = p.parse_type_splat([&] { return p.parse_type_arg(); });
                c.args.push_back(argument);
                return static_cast<CrystalNodeKind>(argument->kind);
            },
        };
        if (crystal_parse_generic_arguments(&ops, &context)) {
            args = {parse_proc_type_output(&args, Loc(args.front()))};
        }
    }

    skip_space_or_newline();
    check(Tok::OP_RPAREN);
    const Location end_location = token_end_location();
    next_token();

    Node *g = make(NodeKind::Generic);
    g->name_node = name;
    g->exps = std::move(args);
    if (has_named) {
        g->named_args = std::move(named_args);
        g->has_named_args = true;
    }
    at(g, name);
    return at_end(g, end_location);
}

std::vector<Node *> Parser::parse_named_type_args(Tok end_tok) {
    std::vector<Node *> named_args;
    parse_collection_tail(end_tok, false, [&](bool) {
        const Location name_location = token_.location();
        std::string name;
        if (named_tuple_start()) {
            name = value_s();
            next_token();
        } else if (string_literal_start()) {
            name = parse_string_without_interpolation("named argument");
        } else {
            raise_at_token(std::string("expected '") + TokName(end_tok) + "' or named argument, not " + token_.to_s(),
                           token_);
        }
        switch (crystal_check_argument_name(sv_make(name.data(), name.size()), named_args.size(),
                                            argument_name_at, &named_args, true)) {
            case CRYSTAL_ARGUMENT_NAME_EMPTY: raise("named argument cannot have an empty name", name_location);
            case CRYSTAL_ARGUMENT_NAME_DUPLICATE: raise_at_token("duplicated key: " + name, token_);
            case CRYSTAL_ARGUMENT_NAME_OK: break;
        }
        check(Tok::OP_COLON);
        next_token_skip_space_or_newline();
        Node *type = parse_bare_proc_type();
        Node *na = make(NodeKind::NamedArgument);
        na->name = name;
        na->value_node = type;
        named_args.push_back(at(na, name_location));
    });
    return named_args;
}

Node *Parser::parse_type_arg() {
    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    const auto kind = static_cast<NodeKind>(crystal_type_argument_kind(static_cast<CrystalTokenKind>(token_.type),
                                                                       keyword));
    switch (kind) {
        case NodeKind::NumberLiteral: {
            Node* num = make(kind);
            num->value = value_s();
            num->number_kind = token_.number_kind;
            at(num, token_.location());
            next_token_skip_space();
            return num;
        }
        case NodeKind::SizeOf: case NodeKind::InstanceSizeOf: case NodeKind::AlignOf: case NodeKind::InstanceAlignOf:
            return parse_sizeof(kind);
        case NodeKind::OffsetOf:
            return parse_offsetof();
        default:
            return parse_union_type();
    }
}

Node *Parser::parse_type_suffix(Node *type) {
    struct Context {
        Parser* parser;
        Node* type;
        Node* size = nullptr;
        Location end{};
    } context{this, type};
    static const CrystalTypeSuffixParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.end = c.parser->token_end_location();
            return static_cast<CrystalTokenKind>(c.parser->token_.type);
        },
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.next_token_skip_space_or_newline();
            else p.next_token_skip_space();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->check_ident(Keyword::CLASS);
            c.end = c.parser->token_end_location();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.size = c.parser->parse_type_arg();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->skip_space_or_newline();
            c.parser->check(Tok::OP_RSQUARE);
            c.end = c.parser->token_end_location();
        },
        [](void* data, CrystalTokenKind suffix) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            Node* wrapped;
            switch (suffix) {
                case CRYSTAL_TOK_OP_PERIOD:
                    wrapped = p.make(NodeKind::Metaclass);
                    wrapped->name_node = c.type;
                    p.at(wrapped, c.type);
                    break;
                case CRYSTAL_TOK_OP_QUESTION: wrapped = p.make_nilable_type(c.type); break;
                case CRYSTAL_TOK_OP_STAR: wrapped = p.make_pointer_type(c.type); break;
                case CRYSTAL_TOK_OP_STAR_STAR: wrapped = p.make_pointer_type(p.make_pointer_type(c.type)); break;
                case CRYSTAL_TOK_OP_LSQUARE: wrapped = p.make_static_array_type(c.type, c.size); break;
                default: return;
            }
            c.type = p.at_end(wrapped, c.end);
        },
    };
    crystal_parse_type_suffixes(&ops, &context);
    return context.type;
}

Node *Parser::parse_proc_type_output(const std::vector<Node *> *input_types, Location location) {
    const bool has_output_type = type_start(false);
    check(Tok::OP_MINUS_GT);
    Location end_location = token_end_location();
    next_token_skip_space();
    Node *output_type = nullptr;
    if (has_output_type) {
        skip_space_or_newline();
        output_type = parse_union_type();
        end_location = EndLoc(output_type);
    }
    Node *p = make(NodeKind::ProcNotation);
    if (input_types) {
        p->exps = *input_types;
        p->has_exps = true;
    }
    p->right = output_type;
    return at_end(at(p, location), end_location);
}

Node *Parser::make_nilable_type(Node *type) {
    Node *nil = at(path_global("Nil"), type);
    Node *u = make(NodeKind::Union);
    u->exps = {type, nil};
    return at(u, type);
}

Node *Parser::make_nilable_expression(Node *type) {
    Node *g = make(NodeKind::Generic);
    g->name_node = at(path_global("Union"), type);
    g->exps = {type, at(path_global("Nil"), type)};
    at(g, type);
    g->suffix = GenericSuffix::Question;
    return g;
}

Node *Parser::make_pointer_type(Node *type) {
    Node *g = make(NodeKind::Generic);
    g->name_node = at(path_global("Pointer"), type);
    g->exps = {type};
    at(g, type);
    g->suffix = GenericSuffix::Asterisk;
    return g;
}

Node *Parser::make_static_array_type(Node *type, Node *size) {
    Node *g = make(NodeKind::Generic);
    g->name_node = at(path_global("StaticArray"), type);
    g->exps = {type, size};
    at(g, type);
    g->suffix = GenericSuffix::Bracket;
    return g;
}

Node *Parser::make_tuple_type(std::vector<Node *> types) {
    Node *g = make(NodeKind::Generic);
    g->name_node = path_global("Tuple");
    g->exps = std::move(types);
    return g;
}

Node *Parser::make_named_tuple_type(std::vector<Node *> named_args) {
    Node *g = make(NodeKind::Generic);
    g->name_node = path_global("NamedTuple");
    g->named_args = std::move(named_args);
    g->has_named_args = true;
    return g;
}

bool Parser::type_start(bool consume_newlines) {
    bool result = false;
    lookahead(
        [&] {
            try {
                if (consume_newlines) {
                    next_token_skip_space_or_newline();
                } else {
                    next_token_skip_space();
                }
                result = type_start_here();
            } catch (const SyntaxError &) {
                result = false;
            }
            return false;
        },
        true);
    return result;
}

bool Parser::type_start_here() {
    static constexpr CrystalParseTypeOps ops{
        [](const void* data) {
            return static_cast<CrystalTokenKind>(static_cast<const Parser*>(data)->token_.type);
        },
        [](const void* data) -> CrystalKeyword {
            const auto& token = static_cast<const Parser*>(data)->token_;
            return token.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token.kw) : CRYSTAL_KW_None;
        },
        [](void* data) { return static_cast<Parser*>(data)->named_tuple_start(); },
        [](const void* data) { return static_cast<const Parser*>(data)->value_is_str("self?"); },
        [](void* data, CrystalParseTypeMove move) {
            auto& parser = *static_cast<Parser*>(data);
            switch (move) {
            case CRYSTAL_TYPE_NEXT: parser.next_token(); break;
            case CRYSTAL_TYPE_NEXT_SPACE: parser.next_token_skip_space(); break;
            case CRYSTAL_TYPE_NEXT_LINE: parser.next_token_skip_space_or_newline(); break;
            case CRYSTAL_TYPE_SKIP_SPACE: parser.skip_space(); break;
            }
        },
    };
    return crystal_parse_type_start(&ops, this);
}

Node *Parser::parse_typeof() {
    const Location location = token_.location();
    next_token_skip_space();
    check(Tok::OP_LPAREN);
    next_token_skip_space_or_newline();
    if (token_.type == Tok::OP_RPAREN) raise("missing typeof argument");
    return with_lexical_var_scope([&]() -> Node * {
        struct Context {
            Parser* parser;
            std::vector<Node*> expressions{};
        } context{this};
        static const CrystalCommaListParseOps ops{
            [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
            [](void* data) { static_cast<Context*>(data)->parser->next_token_skip_space_or_newline(); },
            [](void* data) {
                auto& c = *static_cast<Context*>(data);
                c.expressions.push_back(c.parser->parse_op_assign());
            },
        };
        crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_OP_RPAREN, true);
        if (token_.type != Tok::OP_RPAREN) {
            skip_space_or_newline();
            check(Tok::OP_RPAREN);
        }
        const Location end_location = token_end_location();
        next_token_skip_space();
        Node *t = make(NodeKind::TypeOf);
        t->exps = std::move(context.expressions);
        return at_end(at(t, location), end_location);
    });
}

Node *Parser::parse_visibility_modifier(Visibility modifier) {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    const Location location = token_.location();
    next_token_skip_space();
    Node *exp = parse_op_assign();
    Node *m = make(NodeKind::VisibilityModifier);
    m->modifier = modifier;
    m->exp = exp;
    at(m, location);
    m->assign_doc(has_doc, doc);
    exp->assign_doc(has_doc, doc);
    return m;
}

Node *Parser::parse_asm() {
    next_token_skip_space();
    check(Tok::OP_LPAREN);
    next_token_skip_space_or_newline();
    const std::string text = parse_string_without_interpolation("asm");
    skip_space_or_newline();

    bool volatile_ = false, alignstack = false, intel = false, can_throw = false;
    std::vector<Node *> outputs, inputs;
    bool has_outputs = false, has_inputs = false, has_clobbers = false;
    std::vector<std::string> clobbers;

    int part_index = 0;
    while (token_.type != Tok::OP_RPAREN) {
        if (token_.type == Tok::OP_COLON_COLON) {
            next_token_skip_space_or_newline();
            part_index += 2;
        } else if (token_.type == Tok::OP_COLON) {
            next_token_skip_space_or_newline();
            part_index += 1;
        } else {
            unexpected_token();
        }
        bool stop = false;
        switch (part_index) {
            case 1:
                if (token_.type == Tok::DELIMITER_START) {
                    outputs = parse_asm_operands();
                    has_outputs = true;
                }
                break;
            case 2:
                if (token_.type == Tok::DELIMITER_START) {
                    inputs = parse_asm_operands();
                    has_inputs = true;
                }
                break;
            case 3:
                if (token_.type == Tok::DELIMITER_START) {
                    clobbers = parse_asm_clobbers();
                    has_clobbers = true;
                }
                break;
            case 4:
                if (token_.type == Tok::DELIMITER_START) parse_asm_options(volatile_, alignstack, intel, can_throw);
                break;
            default:
                stop = true;
        }
        if (stop) break;
    }

    check(Tok::OP_RPAREN);
    const Location end_location = token_end_location();
    next_token_skip_space();

    Node *a = make(NodeKind::Asm);
    a->value = text;
    if (has_outputs) {
        a->exps = std::move(outputs);
        a->has_exps = true;
    }
    if (has_inputs) {
        a->exps2 = std::move(inputs);
        a->has_exps2 = true;
    }
    if (has_clobbers) {
        a->names = std::move(clobbers);
        a->has_names = true;
    }
    a->volatile_ = volatile_;
    a->alignstack = alignstack;
    a->intel = intel;
    a->can_throw = can_throw;
    return at_end(a, end_location);
}

std::vector<Node *> Parser::parse_asm_operands() {
    std::vector<Node *> operands;
    while (true) {
        operands.push_back(parse_asm_operand());
        if (token_.type == Tok::OP_COMMA) next_token_skip_space_or_newline();
        if (token_.type != Tok::DELIMITER_START) break;
    }
    return operands;
}

Node *Parser::parse_asm_operand() {
    const std::string text = parse_string_without_interpolation("constraint");
    check(Tok::OP_LPAREN);
    next_token_skip_space_or_newline();
    Node *exp = parse_expression();
    check(Tok::OP_RPAREN);
    next_token_skip_space_or_newline();
    Node *o = make(NodeKind::AsmOperand);
    o->value = text;
    o->exp = exp;
    return o;
}

std::vector<std::string> Parser::parse_asm_clobbers() {
    std::vector<std::string> clobbers;
    while (true) {
        clobbers.push_back(parse_string_without_interpolation("asm clobber"));
        skip_space_or_newline();
        if (token_.type == Tok::OP_COMMA) next_token_skip_space_or_newline();
        if (token_.type != Tok::DELIMITER_START) break;
    }
    return clobbers;
}

void Parser::parse_asm_options(bool &volatile_, bool &alignstack, bool &intel, bool &can_throw) {
    while (true) {
        const Location location = token_.location();
        const std::string option = parse_string_without_interpolation("asm option");
        skip_space_or_newline();
        if (option == "volatile") {
            volatile_ = true;
        } else if (option == "alignstack") {
            alignstack = true;
        } else if (option == "intel") {
            intel = true;
        } else if (option == "unwind") {
            can_throw = true;
        } else {
            raise("unknown asm option: " + option, location);
        }
        if (token_.type == Tok::OP_COMMA) next_token_skip_space_or_newline();
        if (token_.type != Tok::DELIMITER_START) break;
    }
}

Node *Parser::parse_yield_with_scope() {
    const Location location = token_.location();
    next_token_skip_space();
    stop_on_yield_++;
    if (block_arity_ < 0) block_arity_ = 1;
    Node *scope = parse_op_assign();
    stop_on_yield_--;
    skip_space();
    check_ident(Keyword::YIELD);
    return parse_yield(scope, location);
}

Node *Parser::parse_yield(Node *scope, std::optional<Location> location_opt) {
    const Location location = location_opt ? *location_opt : token_.location();
    Location end_location = token_end_location();
    next_token();

    std::optional<CallArgs> call_args = preserve_stop_on_do(false, [&] { return parse_call_args(false, false, true); });
    std::vector<Node *> args;
    bool has_args = false;
    if (call_args) {
        args = call_args->args;
        has_args = call_args->has_args;
        end_location = Location();
    }

    block_arity_ = crystal_yield_arity(block_arity_, has_args, args.size());

    Node *y = make(NodeKind::Yield);
    y->exps = std::move(args);
    y->scope = scope;
    y->has_parentheses = call_args && call_args->has_parentheses;
    return at_end(at(y, location), end_location);
}

Node *Parser::parse_control_expression(NodeKind klass) {
    const Location end_location = token_end_location();
    next_token();

    std::optional<CallArgs> call_args = preserve_stop_on_do(false, [&] { return parse_call_args(false, true, true); });
    std::vector<Node *> args;
    if (call_args) args = call_args->args;

    const auto first_kind = args.empty() ? NodeKind::Nop : args.front()->kind;
    switch (crystal_control_value(args.size(), static_cast<CrystalNodeKind>(first_kind))) {
        case CRYSTAL_CONTROL_SINGLE_VALUE:
            return unary(klass, args.front());
        case CRYSTAL_CONTROL_TUPLE_VALUE: {
            Node* tuple = make(NodeKind::TupleLiteral);
            Node* first = args.front();
            Node* last = args.back();
            tuple->exps = std::move(args);
            at(tuple, first);
            at_end(tuple, last);
            return unary(klass, tuple);
        }
        default:
            return at_end(unary(klass, nullptr), end_location);
    }
}

Node *Parser::parse_lib() {
    return parse_member_declaration(true);
}

Node *Parser::parse_member_declaration(bool library) {
    const Location location = token_.location();
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    struct Context {
        Parser* parser;
        Node* name = nullptr;
        Node* restriction = nullptr;
        Node* body = nullptr;
        std::vector<Node*> members{};
        Location name_location{};
        Location end_location{};
    } context{this};
    static const CrystalMemberDeclarationParseOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space_or_newline();
            c.name_location = p.token_.location();
            c.name = p.parse_path();
        },
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.next_token_skip_space_or_newline();
            c.restriction = p.parse_path();
            p.skip_space();
        },
        [](void* data, bool library) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (library) p.check(kStatementEnd);
            else p.check({Tok::OP_SEMICOLON, Tok::NEWLINE});
            p.skip_statement_end();
        },
        [](void* data, bool library) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (library) {
                c.body = p.push_visibility([&] { return p.expressions_from(p.parse_lib_body_expressions()); });
            } else {
                c.members = p.parse_enum_body_expressions();
            }
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.check_ident(Keyword::END);
            c.end_location = p.token_end_location();
            p.next_token_skip_space();
        },
    };
    crystal_parse_member_declaration(&ops, &context, library);
    Node* node = make(library ? NodeKind::LibDef : NodeKind::EnumDef);
    node->name_node = context.name;
    if (library) {
        node->body = context.body;
        node->name_location = context.name_location;
    } else {
        node->exps = std::move(context.members);
        node->restriction = context.restriction;
    }
    node->assign_doc(has_doc, doc);
    return at_end(at(node, location), context.end_location);
}

Node *Parser::parse_lib_body() {
    next_token_skip_statement_end();
    return expressions_from(parse_lib_body_expressions());
}

std::vector<Node *> Parser::parse_lib_body_expressions() {
    return parse_declaration_members(true);
}

std::vector<Node *> Parser::parse_declaration_members(bool library) {
    struct Context {
        Parser* parser;
        bool library;
        std::vector<Node*> members{};
    } context{this, library};
    static const CrystalDeclarationBodyOps ops{
        [](void* data) { static_cast<Context*>(data)->parser->skip_statement_end(); },
        [](void* data) { return static_cast<Context*>(data)->parser->end_token(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Node* member = c.library ? c.parser->parse_lib_body_exp() : c.parser->parse_enum_member();
            if (member) c.members.push_back(member);
        },
    };
    crystal_parse_declaration_body(&ops, &context, library);
    return std::move(context.members);
}

CrystalDeclarationMember Parser::declaration_member(bool library) const {
    const auto keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                            : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    return crystal_declaration_member(library, static_cast<CrystalTokenKind>(token_.type), keyword);
}

Node *Parser::parse_lib_body_exp() {
    const Location location = token_.location();
    return at(parse_lib_body_exp_without_location(), location);
}

Node *Parser::parse_lib_body_exp_without_location() {
    switch (declaration_member(true)) {
        case CRYSTAL_MEMBER_ANNOTATION: return parse_annotation();
        case CRYSTAL_MEMBER_ALIAS: return parse_alias();
        case CRYSTAL_MEMBER_FUN: return parse_fun_def(false);
        case CRYSTAL_MEMBER_TYPE: return parse_type_def();
        case CRYSTAL_MEMBER_STRUCT: {
            inside_c_struct_ = true;
            Node* node = parse_c_struct_or_union(false);
            inside_c_struct_ = false;
            return node;
        }
        case CRYSTAL_MEMBER_UNION: return parse_c_struct_or_union(true);
        case CRYSTAL_MEMBER_ENUM: return parse_enum_def();
        case CRYSTAL_MEMBER_CONSTANT: {
            Node *ident = parse_path(false, token_.location());
            skip_space();
            check(Tok::OP_EQ);
            next_token_skip_space_or_newline();
            Node *value = parse_expression();
            skip_statement_end();
            Node *a = make(NodeKind::Assign);
            a->target = ident;
            a->value_node = value;
            return a;
        }
        case CRYSTAL_MEMBER_EXTERNAL_VAR: return parse_external_var();
        case CRYSTAL_MEMBER_MACRO_EXPRESSION: return parse_percent_macro_expression();
        case CRYSTAL_MEMBER_MACRO_CONTROL: return parse_percent_macro_control();
        default: unexpected_token();
    }
}

Node *Parser::parse_external_var() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    const Location location = token_.location();
    const std::string name = value_s().substr(1);
    struct Context {
        Parser* parser;
        const std::string& name;
        Location location;
        std::string external_name{};
        Node* type = nullptr;
        bool has_external_name = false;
    } context{this, name, location};
    static const CrystalExternalVarParseOps ops{
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.next_token_skip_space_or_newline();
            else p.next_token_skip_space();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.parser->check({Tok::IDENT, Tok::CONST});
            c.external_name = c.parser->value_s();
            c.has_external_name = true;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            p.check(Tok::OP_COLON);
            p.next_token_skip_space_or_newline();
            c.type = p.parse_bare_proc_type();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            std::string type;
            if (c.type->is(NodeKind::Path)) {
                for (size_t i = 0; i < c.type->names.size(); ++i) type += (i ? "::" : "") + c.type->names[i];
            } else {
                type = "?";
            }
            struct Message {
                Str text = STR_INIT;
                ~Message() { str_free(&text); }
            } message;
            crystal_render_external_var_error(&message.text, sv_make(c.name.data(), c.name.size()),
                                               sv_make(type.data(), type.size()));
            c.parser->raise(std::string(str_cstr(&message.text), message.text.len), c.location);
        },
        [](void* data) { static_cast<Context*>(data)->parser->skip_statement_end(); },
    };
    crystal_parse_external_var(&ops, &context, sv_make(name.data(), name.size()));
    Node* var = make(NodeKind::ExternalVar);
    var->name = name;
    var->restriction = context.type;
    if (context.has_external_name) {
        var->value = context.external_name;
        var->has_real_name = true;
    }
    at(var, location);
    var->assign_doc(has_doc, doc);
    return var;
}

Node *Parser::parse_fun_def(bool top_level, bool require_body) {
    const Location location = token_.location();
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);

    return with_isolated_var_scope(require_body, [&]() -> Node * {
        struct Signature {
            Parser* parser;
            bool require_body;
            std::vector<Node*> items{};
            Location end{};
            Location name_location{};
            std::string name{};
            std::string external_name{};
            Node* return_type = nullptr;
            Node* parameter_type = nullptr;
            Location parameter_location{};
            std::string parameter_name{};
        } signature{this, require_body};
        static const CrystalFunParseOps ops{
            [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Signature*>(data)->parser->token_.type); },
            [](void* data) { static_cast<Signature*>(data)->parser->next_token_skip_space_or_newline(); },
            [](void* data, bool named) {
                auto& c = *static_cast<Signature*>(data);
                Parser& p = *c.parser;
                if (!named) {
                    c.parameter_type = p.parse_union_type();
                    return sv_make("", 0);
                }
                c.parameter_name = p.value_s();
                c.parameter_location = p.token_.location();
                p.next_token_skip_space_or_newline();
                p.check(Tok::OP_COLON);
                p.next_token_skip_space_or_newline();
                c.parameter_type = p.parse_bare_proc_type();
                p.skip_space_or_newline();
                return sv_make(c.parameter_name.data(), c.parameter_name.size());
            },
            [](void* data, size_t index) {
                return argument_name_at(&static_cast<Signature*>(data)->items, index);
            },
            [](void* data, bool named) {
                auto& c = *static_cast<Signature*>(data);
                Parser& p = *c.parser;
                Node* arg = p.make(NodeKind::Arg);
                arg->restriction = c.parameter_type;
                if (!named) {
                    c.items.push_back(p.at(arg, c.parameter_type));
                    return;
                }
                arg->name = c.parameter_name;
                arg->external_name = c.parameter_name;
                c.items.push_back(p.at(arg, c.parameter_location));
                if (c.require_body) p.push_var_name(c.parameter_name);
            },
            [](void* data) {
                auto& c = *static_cast<Signature*>(data);
                c.parser->raise("duplicated fun parameter name: " + c.parameter_name, c.parameter_location);
            },
            [](void* data) {
                Parser& p = *static_cast<Signature*>(data)->parser;
                p.raise_at_token("top-level fun parameter must have a name", p.token_);
            },
            [](void* data, bool skip_space) {
                Parser& p = *static_cast<Signature*>(data)->parser;
                if (skip_space) p.skip_space_or_newline();
                p.check(Tok::OP_RPAREN);
            },
            [](void* data) {
                auto& c = *static_cast<Signature*>(data);
                c.end = c.parser->token_end_location();
                c.parser->next_token_skip_statement_end();
            },
            [](void* data, bool top_level_name) {
                auto& c = *static_cast<Signature*>(data);
                Parser& p = *c.parser;
                c.name_location = p.token_.location();
                if (top_level_name) {
                    c.name = p.check_ident();
                } else {
                    p.check({Tok::IDENT, Tok::CONST});
                    c.name = p.value_s();
                }
                c.external_name = c.name;
            },
            [](void* data, bool quoted) {
                auto& c = *static_cast<Signature*>(data);
                Parser& p = *c.parser;
                if (quoted) {
                    c.external_name = p.parse_string_without_interpolation("fun name");
                    p.skip_space();
                } else {
                    c.external_name = p.value_s();
                }
            },
            [](void* data) {
                auto& c = *static_cast<Signature*>(data);
                c.end = c.parser->token_end_location();
                c.return_type = c.parser->parse_bare_proc_type();
            },
            [](void* data) { static_cast<Signature*>(data)->parser->skip_statement_end(); },
            [](void* data) { static_cast<Signature*>(data)->parser->unexpected_token(); },
        };
        const bool varargs = crystal_parse_fun_signature(&ops, &signature, top_level);
        Location end_location = signature.end;

        Node *body = nullptr;
        if (require_body) {
            fun_nest_++;
            if (tok_kw(Keyword::END)) {
                body = nop();
                end_location = token_end_location();
                next_token();
            } else {
                body = parse_expressions();
                auto r = parse_exception_handler(body, true);
                body = r.first;
                end_location = r.second;
            }
            fun_nest_--;
        }

        Node *fun_def = make(NodeKind::FunDef);
        fun_def->name = signature.name;
        fun_def->args = std::move(signature.items);
        fun_def->return_type = signature.return_type;
        fun_def->varargs = varargs;
        fun_def->body = body;
        fun_def->value = signature.external_name;
        fun_def->name_location = signature.name_location;
        fun_def->assign_doc(has_doc, doc);
        return at_end(at(fun_def, location), end_location);
    });
}

Node *Parser::parse_alias() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    next_token_skip_space_or_newline();
    Node *name = parse_path();
    skip_space();
    check(Tok::OP_EQ);
    next_token_skip_space_or_newline();
    Node *value = parse_bare_proc_type();
    const Location end_location = EndLoc(value);
    skip_space();
    Node *a = make(NodeKind::Alias);
    a->name_node = name;
    a->value_node = value;
    at_end(a, end_location);
    a->assign_doc(has_doc, doc);
    return a;
}

Node *Parser::parse_pointerof() {
    return parse_type_intrinsic(NodeKind::PointerOf);
}

Node *Parser::parse_sizeof(NodeKind kind) {
    return parse_type_intrinsic(kind);
}

Node *Parser::parse_offsetof() {
    return parse_type_intrinsic(NodeKind::OffsetOf);
}

Node *Parser::parse_type_intrinsic(NodeKind kind) {
    const Location location = token_.location();
    struct Context {
        Parser* parser;
        Node* type = nullptr;
        Node* offset = nullptr;
        Location end{};
    } context{this};
    static const CrystalIntrinsicParseOps ops{
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.next_token_skip_space_or_newline();
            else p.next_token_skip_space();
        },
        [](void* data, CrystalTokenKind token) { static_cast<Context*>(data)->parser->check(static_cast<Tok>(token)); },
        [](void* data, CrystalNodeKind intrinsic) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            if (intrinsic == CRYSTAL_NODE_PointerOf) {
                if (p.tok_kw(Keyword::SELF)) {
                    p.raise("can't take address of self", p.token_.line_number, p.token_.column_number);
                }
                c.type = p.parse_op_assign();
            } else {
                const Location type_location = p.token_.location();
                c.type = p.at(p.parse_bare_proc_type(), type_location);
            }
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const auto token = static_cast<CrystalTokenKind>(p.token_.type);
            const auto number = static_cast<CrystalNumberKind>(p.token_.number_kind);
            if (const char* error = crystal_offset_operand_error(token, number)) {
                p.raise_at_token(std::string(error) + p.token_.to_s() + "'", p.token_);
            }
            if (p.token_.type == Tok::INSTANCE_VAR) {
                c.offset = p.make(NodeKind::InstanceVar);
                c.offset->name = p.value_s();
            } else {
                c.offset = p.make(NodeKind::NumberLiteral);
                c.offset->value = p.value_s();
                c.offset->number_kind = p.token_.number_kind;
            }
            p.at(c.offset, p.token_.location());
        },
        [](void* data, bool newline) {
            Parser& p = *static_cast<Context*>(data)->parser;
            if (newline) p.skip_space_or_newline();
            else p.skip_space();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.end = c.parser->token_end_location();
        },
    };
    const bool has_offset = kind == NodeKind::OffsetOf;
    crystal_parse_intrinsic(&ops, &context, static_cast<CrystalNodeKind>(kind));
    Node* node;
    if (has_offset) {
        node = make(kind);
        node->left = context.type;
        node->right = context.offset;
    } else {
        node = unary(kind, context.type);
    }
    if (kind != NodeKind::PointerOf) at(node, location);
    return at_end(node, context.end);
}

Node *Parser::parse_type_def() {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    next_token_skip_space_or_newline();
    const std::string name = check_const();
    const Location name_location = token_.location();
    next_token_skip_space_or_newline();
    check(Tok::OP_EQ);
    next_token_skip_space_or_newline();
    Node *type = parse_bare_proc_type();
    skip_space();
    Node *t = make(NodeKind::TypeDef);
    t->name = name;
    t->restriction = type;
    t->name_location = name_location;
    t->assign_doc(has_doc, doc);
    return t;
}

Node *Parser::parse_c_struct_or_union(bool is_union) {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    const Location location = token_.location();
    next_token_skip_space_or_newline();
    const std::string name = check_const();
    next_token();
    check(kStatementEnd);
    skip_statement_end();
    std::vector<Node *> body = parse_c_struct_or_union_body_expressions();
    check_ident(Keyword::END);
    const Location end_location = token_end_location();
    next_token_skip_space();
    Node *c = make(NodeKind::CStructOrUnionDef);
    c->name = name;
    c->body = expressions_from(std::move(body));
    c->is_union = is_union;
    at_end(at(c, location), end_location);
    c->assign_doc(has_doc, doc);
    return c;
}

std::vector<Node *> Parser::parse_c_struct_or_union_body_expressions() {
    struct Context {
        Parser* parser;
        std::vector<Node*> expressions{};
    } context{this};
    static const CrystalCFieldsParseOps ops{
        [](void* data) { return static_cast<CrystalTokenKind>(static_cast<Context*>(data)->parser->token_.type); },
        [](void* data) -> CrystalKeyword {
            const auto& token = static_cast<Context*>(data)->parser->token_;
            return token.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token.kw) : CRYSTAL_KW_None;
        },
        [](void* data, CrystalCFieldAction action) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            switch (action) {
                case CRYSTAL_C_FIELD_INCLUDE: {
                    const Location location = p.token_.location();
                    c.expressions.push_back(p.at(p.parse_include_or_extend(NodeKind::Include), location));
                    break;
                }
                case CRYSTAL_C_FIELD_GROUP: p.parse_c_struct_or_union_fields(c.expressions); break;
                case CRYSTAL_C_FIELD_MACRO_EXPRESSION:
                    c.expressions.push_back(p.parse_percent_macro_expression());
                    break;
                case CRYSTAL_C_FIELD_MACRO_CONTROL: c.expressions.push_back(p.parse_percent_macro_control()); break;
                case CRYSTAL_C_FIELD_SEPARATOR: p.skip_statement_end(); break;
            }
        },
    };
    crystal_parse_c_fields(&ops, &context, inside_c_struct_);
    return std::move(context.expressions);
}

void Parser::parse_c_struct_or_union_fields(std::vector<Node *> &exps) {
    bool has_doc;
    const std::string doc = doc_or_empty(has_doc);
    struct Context {
        Parser* parser;
        std::vector<Node*> vars{};
    } context{this};
    static const CrystalCFieldNamesOps ops{
        [](void* data) {
            Parser& p = *static_cast<Context*>(data)->parser;
            p.next_token_skip_space_or_newline();
            return static_cast<CrystalTokenKind>(p.token_.type);
        },
        [](void* data, bool first) {
            auto& c = *static_cast<Context*>(data);
            Parser& p = *c.parser;
            const std::string name = first ? p.value_s() : p.check_ident();
            c.vars.push_back(p.at_end(p.at(p.var_node(name), p.token_.location()), p.token_end_location()));
        },
    };
    crystal_parse_c_field_names(&ops, &context);
    check(Tok::OP_COLON);
    next_token_skip_space_or_newline();
    Node *type = parse_bare_proc_type();
    skip_statement_end();
    for (Node *var : context.vars) {
        var->assign_doc(has_doc, doc);
        Node *td = make(NodeKind::TypeDeclaration);
        td->var = var;
        td->declared_type = type;
        at(td, var);
        exps.push_back(at_end(td, type));
    }
}

Node *Parser::parse_enum_def() {
    return parse_member_declaration(false);
}

std::vector<Node *> Parser::parse_enum_body_expressions() {
    return parse_declaration_members(false);
}

Node *Parser::parse_enum_member() {
    const Location location = token_.location();
    switch (declaration_member(false)) {
        case CRYSTAL_MEMBER_CONSTANT: {
            const std::string constant_name = value_s();
            const bool member_has_doc = token_.has_doc;
            const std::string member_doc = token_.doc_string();
            next_token_skip_space();
            Node *constant_value = nullptr;
            if (token_.type == Tok::OP_EQ) {
                next_token_skip_space_or_newline();
                constant_value = parse_logical_or();
            }
            skip_space();
            if (token_.type == Tok::NEWLINE || token_.type == Tok::OP_SEMICOLON || token_.type == Tok::EOF_) {
                next_token_skip_statement_end();
            } else {
                if (!tok_kw(Keyword::END)) raise("expecting ';', 'end' or newline after enum member", location);
            }
            Node *arg = make(NodeKind::Arg);
            arg->name = constant_name;
            arg->external_name = constant_name;
            arg->default_value = constant_value;
            at(arg, location);
            if (constant_value) {
                at_end(arg, constant_value);
            } else {
                at_end(arg, location);
            }
            arg->assign_doc(member_has_doc, member_doc);
            return arg;
        }
        case CRYSTAL_MEMBER_METHOD: {
            bool has_vis = false;
            Visibility visibility = Visibility::Public;
            if (value_is(Keyword::PRIVATE)) {
                has_vis = true;
                visibility = Visibility::Private;
                next_token_skip_space();
            } else if (value_is(Keyword::PROTECTED)) {
                has_vis = true;
                visibility = Visibility::Protected;
                next_token_skip_space();
            }
            const Location def_location = token_.location();
            Node *member;
            if (value_is(Keyword::DEF)) {
                member = at(parse_def(), def_location);
            } else if (value_is(Keyword::MACRO)) {
                member = at(parse_macro(), def_location);
            } else {
                unexpected_token();
            }
            if (has_vis) {
                Node *m = make(NodeKind::VisibilityModifier);
                m->modifier = visibility;
                m->exp = member;
                member = at(m, location);
            }
            return member;
        }
        case CRYSTAL_MEMBER_CLASS_VAR: {
            Node *class_var = make(NodeKind::ClassVar);
            class_var->name = value_s();
            at(class_var, location);
            next_token_skip_space();
            check(Tok::OP_EQ);
            next_token_skip_space_or_newline();
            Node *value = parse_op_assign();
            Node *a = make(NodeKind::Assign);
            a->target = class_var;
            a->value_node = value;
            return at(a, class_var);
        }
        case CRYSTAL_MEMBER_MACRO_EXPRESSION: return parse_percent_macro_expression();
        case CRYSTAL_MEMBER_MACRO_CONTROL: return at(parse_percent_macro_control(), location);
        case CRYSTAL_MEMBER_ANNOTATION: return parse_annotation();
        case CRYSTAL_MEMBER_SEPARATOR:
            skip_statement_end();
            return nullptr;
        default: unexpected_token();
    }
}

Node *Parser::node_and_next_token(Node *node) {
    node->end_location = token_end_location();
    next_token();
    return node;
}

bool Parser::end_token() {
    CrystalKeyword keyword = token_.vkind == TokValue::Keyword ? static_cast<CrystalKeyword>(token_.kw)
                                                               : static_cast<CrystalKeyword>(CRYSTAL_KW_None);
    switch (crystal_parse_end_token(static_cast<CrystalTokenKind>(token_.type), keyword)) {
    case CRYSTAL_IS_END: return true;
    case CRYSTAL_END_UNLESS_COLON: return !next_comes_colon_space();
    case CRYSTAL_NOT_END: return false;
    }
    return false;
}

bool Parser::can_be_assigned(Node *node) {
    bool assignable_call = false;
    if (node->is(NodeKind::Call) && !node->has_parentheses) {
        const bool no_args = node->args.empty() && !node->has_named_args && !node->block;
        assignable_call = (no_args && Lexer::is_ident(node->name)) ||
                          (node->name == "[]" && (node->args_in_brackets || no_args));
    }
    return crystal_parse_assignable(static_cast<CrystalNodeKind>(node->kind), assignable_call);
}

std::string Parser::consume_def_or_macro_name() {
    wants_def_or_macro_name_begin();
    try {
        next_token_skip_space_or_newline();
        check(kDefOrMacroCheck1);
    } catch (...) {
        wants_def_or_macro_name_end();
        throw;
    }
    wants_def_or_macro_name_end();
    return token_.to_s();
}

std::pair<bool, Location> Parser::consume_def_equals_sign_skip_space() {
    auto r = consume_def_equals_sign();
    skip_space();
    return r;
}

std::pair<bool, Location> Parser::consume_def_equals_sign() {
    Location end_location = token_end_location();
    next_token();
    if (token_.type == Tok::OP_EQ) {
        end_location = token_end_location();
        next_token();
        return {true, end_location};
    }
    return {false, end_location};
}

void Parser::push_var(Node *var) {
    switch (var->kind) {
        case NodeKind::Var:
        case NodeKind::Arg:
            push_var_name(var->name);
            break;
        case NodeKind::TypeDeclaration: {
            Node *v = var->var;
            if (v->is(NodeKind::Var) || v->is(NodeKind::InstanceVar)) {
                push_var_name(v->name);
            } else {
                raise("can't happen");
            }
            break;
        }
        default: break;
    }
}

void Parser::check_void_value(Node *exp, Location location) {
    if (exp->is_control_expression()) raise("void value expression", location);
}

void Parser::check_void_expression_keyword() {
    if (value_is(Keyword::BREAK) || value_is(Keyword::NEXT) || value_is(Keyword::RETURN)) {
        if (!next_comes_colon_space()) {
            raise_at_token("void value expression", token_, static_cast<int>(Utf8Length(value_s())));
        }
    }
}

void Parser::check(std::initializer_list<Tok> types) {
    for (Tok t : types) {
        if (token_.type == t) return;
    }
    std::string list;
    bool first = true;
    for (Tok t : types) {
        if (!first) list += ", ";
        list += TokName(t);
        first = false;
    }
    raise_at_token("expecting any of these tokens: " + list + " (not '" + token_.to_s() + "')", token_);
}

void Parser::check(Tok type) {
    if (type != token_.type) {
        raise_at_token(std::string("expecting token '") + TokName(type) + "', not '" + token_.to_s() + "'", token_);
    }
}

void Parser::check_ident(Keyword k) {
    if (!tok_kw(k)) {
        raise_at_token(std::string("expecting identifier '") + KeywordName(k) + "', not '" + token_.to_s() + "'", token_);
    }
}

std::string Parser::check_ident() {
    check(Tok::IDENT);
    return value_s();
}

std::string Parser::check_const() {
    check(Tok::CONST);
    return value_s();
}

void Parser::unexpected_token(const std::string &msg, const Token *token) {
    const Token &t = token ? *token : token_;
    const std::string token_str = t.type == Tok::EOF_ ? "EOF" : StringInspect(t.to_s());
    if (!msg.empty()) raise_at_token("unexpected token: " + token_str + " (" + msg + ")", token_);
    raise_at_token("unexpected token: " + token_str, token_);
}

void Parser::unexpected_token_in_atomic() {
    if (!unclosed_stack_.empty()) {
        const Unclosed &u = unclosed_stack_.back();
        raise("unterminated " + u.name, u.location);
    }
    unexpected_token();
}

bool Parser::is_var(const std::string &name) {
    if (in_macro_expression_) return true;
    return name == "self" || var_in_scope(name);
}

std::string Parser::temp_arg_name() { return "__arg" + std::to_string(temp_arg_count_++); }

}  // namespace crystal
