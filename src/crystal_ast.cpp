// The Crystal AST's helpers (see crystal_ast.h) and the dump printer that
// matches tools/crystal_ast_dump.cr (format: tools/crystal_ast_dump.md).

#include "crystal_ast.h"

#include <cstddef>
#include <cstdio>
#include <memory>

namespace crystal {

const char* NodeKindName(NodeKind kind) {
    return crystal_node_kind_name(static_cast<CrystalNodeKind>(kind));
}

static void DestroyNode(void* node) { std::destroy_at(static_cast<Node*>(node)); }

Ast::~Ast() { crystal_ast_storage_free(storage_, DestroyNode); }

Ast::Ast(Ast&& other) noexcept : storage_(std::exchange(other.storage_, nullptr)) {}

Ast& Ast::operator=(Ast&& other) noexcept {
    if (this != &other) {
        crystal_ast_storage_free(storage_, DestroyNode);
        storage_ = std::exchange(other.storage_, nullptr);
    }
    return *this;
}

Node* Ast::make(NodeKind kind) {
    static_assert(alignof(Node) <= alignof(std::max_align_t));
    return static_cast<Node*>(crystal_ast_storage_make(&storage_, sizeof(Node), static_cast<CrystalNodeKind>(kind),
        [](void* address, CrystalNodeKind id) {
            auto* node = std::construct_at(static_cast<Node*>(address));
            node->kind = static_cast<NodeKind>(id);
        }));
}

static CrystalAstLocationView ReadLocation(const void* node) {
    const auto& n = *static_cast<const Node*>(node);
    return {
        static_cast<CrystalNodeKind>(n.kind),
        {n.location.line, n.location.column},
        {n.end_location.line, n.end_location.column},
        !n.exps.empty(),
        n.exps.empty() ? nullptr : n.exps.front(),
        n.exps.empty() ? nullptr : n.exps.back(),
        n.exps2.empty() ? nullptr : n.exps2.back(),
        n.value_node, n.right, n.exp, n.name_node,
    };
}

Location Loc(const Node* n) {
    CrystalAstLocation loc = crystal_ast_location(n, false, ReadLocation);
    return {loc.line, loc.column};
}

Location EndLoc(const Node* n) {
    CrystalAstLocation loc = crystal_ast_location(n, true, ReadLocation);
    return {loc.line, loc.column};
}

static CrystalAstText AstText(std::string_view text) { return {text.data(), text.size()}; }

int NameSize(Node* n) {
    CrystalAstName name{
        static_cast<CrystalNodeKind>(n->kind),
        AstText(n->name),
        n->var ? AstText(n->var->name) : CrystalAstText{},
        static_cast<CrystalNodeKind>(n->var ? n->var->kind : NodeKind::Nop),
        n->names.size(), n->global,
    };
    return crystal_ast_name_size(name, &n->name_size_, [](const void* node, size_t index) {
        return AstText(static_cast<const Node*>(node)->names[index]);
    }, n);
}

void Node::assign_doc(bool has, const std::string& documentation) {
    if (!crystal_ast_accepts_doc(static_cast<CrystalNodeKind>(kind))) return;
    has_doc = has;
    doc = has ? documentation : std::string();
}

void Node::set_visibility(Visibility new_visibility) {
    Node* node = this;
    while (node) {
        switch (crystal_ast_visibility_action(static_cast<CrystalNodeKind>(node->kind))) {
        case CRYSTAL_VISIBILITY_IGNORE: return;
        case CRYSTAL_VISIBILITY_SET: node->visibility = new_visibility; return;
        case CRYSTAL_VISIBILITY_TARGET: node = node->target; break;
        }
    }
}

// --- the dump -----------------------------------------------------------------------

namespace {

std::string Escape(std::string_view text, char quote) {
    std::string out;
    crystal_ast_dump_escape(AstText(text), quote, [](void* data, const char* value, size_t length) {
        static_cast<std::string*>(data)->append(value, length);
    }, &out);
    return out;
}

std::string Str(std::string_view s) { return "\"" + Escape(s, '"') + "\""; }

std::string LocS(const Location &l) {
    if (!l.known()) return "?";
    return std::to_string(l.line) + ":" + std::to_string(l.column);
}

const char *VisName(Visibility v) {
    switch (v) {
        case Visibility::Public: return "Public";
        case Visibility::Protected: return "Protected";
        case Visibility::Private: return "Private";
    }
    return "Public";
}

std::string StrArray(const std::vector<std::string> &v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) {
        if (i) s += ", ";
        s += Str(v[i]);
    }
    return s + "]";
}

class DumpProjection {
public:
    struct Child {
        CrystalAstDumpChildKind kind;
        std::string label;
        std::string key;
        const Node* first;
        const Node* second;
    };

    struct Fields {
        std::vector<std::string> scalars;
        std::vector<Child> children;
        void scalar(const char* name, const std::string& value) { scalars.push_back(std::string(name) + "=" + value); }
    };

    static void child(Fields& f, const char* name, const Node* node) {
        if (node) f.children.push_back({CRYSTAL_DUMP_NODE, name, {}, node, nullptr});
    }

    static void list(Fields& f, const char* name, const std::vector<Node*>& nodes) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            std::string label = std::string(name) + "[" + std::to_string(i) + "]";
            f.children.push_back({CRYSTAL_DUMP_NODE, std::move(label), {}, nodes[i], nullptr});
        }
    }

    static std::string B(bool b) { return b ? "true" : "false"; }

    static void fields(const Node *n, Fields &f) {
        switch (n->kind) {
            case NodeKind::Nop: case NodeKind::NilLiteral: case NodeKind::ImplicitObj: case NodeKind::Self:
            case NodeKind::Underscore:
                break;
            case NodeKind::Expressions:
                list(f, "expressions", n->exps);
                f.scalar("keyword", n->keyword == ExpressionsKeyword::None    ? "None"
                                    : n->keyword == ExpressionsKeyword::Paren ? "Paren"
                                                                              : "Begin");
                break;
            case NodeKind::BoolLiteral: f.scalar("value", B(n->bool_value)); break;
            case NodeKind::NumberLiteral:
                f.scalar("value", Str(n->value));
                f.scalar("kind", NumberKindName(n->number_kind));
                break;
            case NodeKind::CharLiteral: f.scalar("value", "'" + Escape(Utf8Encode(n->ch), '\'') + "'"); break;
            case NodeKind::StringLiteral:
            case NodeKind::SymbolLiteral:
            case NodeKind::MacroLiteral:
                f.scalar("value", Str(n->value));
                break;
            case NodeKind::StringInterpolation:
                list(f, "expressions", n->exps);
                f.scalar("heredoc_indent", std::to_string(n->heredoc_indent));
                break;
            case NodeKind::ArrayLiteral:
                list(f, "elements", n->exps);
                child(f, "of", n->of);
                child(f, "name", n->name_node);
                break;
            case NodeKind::HashLiteral: {
                for (size_t i = 0; i < n->entries.size(); i++) {
                    const std::string label = "entries[" + std::to_string(i) + "]";
                    const Node *k = n->entries[i].first;
                    const Node *v = n->entries[i].second;
                    f.children.push_back({CRYSTAL_DUMP_HASH_ENTRY, label, {}, k, v});
                }
                if (n->has_of) {
                    const Node *k = n->of_key;
                    const Node *v = n->of_value;
                    f.children.push_back({CRYSTAL_DUMP_HASH_ENTRY, "of", {}, k, v});
                }
                child(f, "name", n->name_node);
                break;
            }
            case NodeKind::NamedTupleLiteral:
                for (size_t i = 0; i < n->named_entries.size(); i++) {
                    const std::string label = "entries[" + std::to_string(i) + "]";
                    const std::string key = n->named_entries[i].first;
                    const Node *v = n->named_entries[i].second;
                    f.children.push_back({CRYSTAL_DUMP_NAMED_ENTRY, label, key, v, nullptr});
                }
                break;
            case NodeKind::RangeLiteral:
                child(f, "from", n->left);
                child(f, "to", n->right);
                f.scalar("exclusive", B(n->exclusive));
                break;
            case NodeKind::RegexLiteral:
                child(f, "value", n->value_node);
                f.scalar("options", std::to_string(n->regex_options));
                break;
            case NodeKind::TupleLiteral: list(f, "elements", n->exps); break;
            case NodeKind::Var: case NodeKind::InstanceVar: case NodeKind::ClassVar: case NodeKind::Global:
                f.scalar("name", Str(n->name));
                break;
            case NodeKind::Block:
                list(f, "args", n->exps);
                child(f, "body", n->body);
                if (n->splat_index >= 0) f.scalar("splat_index", std::to_string(n->splat_index));
                for (const auto &kv : n->unpacks) {
                    const std::string label = "unpacks{" + std::to_string(kv.first) + "}";
                    const Node *c = kv.second;
                    f.children.push_back({CRYSTAL_DUMP_NODE, label, {}, c, nullptr});
                }
                break;
            case NodeKind::Call:
                child(f, "obj", n->obj);
                f.scalar("name", Str(n->name));
                list(f, "args", n->args);
                child(f, "block", n->block);
                child(f, "block_arg", n->block_arg);
                list(f, "named_args", n->named_args);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                f.scalar("global", B(n->global));
                f.scalar("name_size", std::to_string(n->name_size_));
                f.scalar("visibility", VisName(n->visibility));
                f.scalar("args_in_brackets", B(n->args_in_brackets));
                f.scalar("has_parentheses", B(n->has_parentheses));
                break;
            case NodeKind::NamedArgument:
                f.scalar("name", Str(n->name));
                child(f, "value", n->value_node);
                break;
            case NodeKind::If:
                child(f, "cond", n->cond);
                child(f, "then", n->then_);
                child(f, "else", n->else_);
                f.scalar("ternary", B(n->ternary));
                if (n->else_location.known()) f.scalar("else_location", LocS(n->else_location));
                break;
            case NodeKind::Unless:
                child(f, "cond", n->cond);
                child(f, "then", n->then_);
                child(f, "else", n->else_);
                if (n->else_location.known()) f.scalar("else_location", LocS(n->else_location));
                break;
            case NodeKind::Assign:
                child(f, "target", n->target);
                child(f, "value", n->value_node);
                break;
            case NodeKind::OpAssign:
                child(f, "target", n->target);
                f.scalar("op", Str(n->value));
                child(f, "value", n->value_node);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                break;
            case NodeKind::MultiAssign:
                list(f, "targets", n->exps);
                list(f, "values", n->exps2);
                break;
            case NodeKind::ReadInstanceVar:
                child(f, "obj", n->obj);
                f.scalar("name", Str(n->name));
                break;
            case NodeKind::And:
            case NodeKind::Or:
                child(f, "left", n->left);
                child(f, "right", n->right);
                break;
            case NodeKind::Arg:
                f.scalar("name", Str(n->name));
                f.scalar("external_name", Str(n->external_name));
                child(f, "default_value", n->default_value);
                child(f, "restriction", n->restriction);
                list(f, "parsed_annotations", n->annotations);
                break;
            case NodeKind::ProcNotation:
                list(f, "inputs", n->exps);
                child(f, "output", n->right);
                break;
            case NodeKind::Def:
                if (n->has_names) f.scalar("free_vars", StrArray(n->names));
                child(f, "receiver", n->receiver);
                f.scalar("name", Str(n->name));
                list(f, "args", n->args);
                child(f, "double_splat", n->double_splat);
                child(f, "body", n->body);
                child(f, "block_arg", n->block_arg);
                child(f, "return_type", n->return_type);
                if (n->block_arity >= 0) f.scalar("block_arity", std::to_string(n->block_arity));
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                if (n->splat_index >= 0) f.scalar("splat_index", std::to_string(n->splat_index));
                f.scalar("abstract", B(n->is_abstract));
                f.scalar("visibility", VisName(n->visibility));
                f.scalar("calls_super", B(n->calls_super));
                f.scalar("calls_initialize", B(n->calls_initialize));
                f.scalar("calls_previous_def", B(n->calls_previous_def));
                f.scalar("uses_block_arg", B(n->uses_block_arg));
                f.scalar("assigns_special_var", B(n->assigns_special_var));
                break;
            case NodeKind::Macro:
                f.scalar("name", Str(n->name));
                list(f, "args", n->args);
                child(f, "body", n->body);
                child(f, "double_splat", n->double_splat);
                child(f, "block_arg", n->block_arg);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                if (n->splat_index >= 0) f.scalar("splat_index", std::to_string(n->splat_index));
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::Not: case NodeKind::PointerOf: case NodeKind::SizeOf: case NodeKind::InstanceSizeOf:
            case NodeKind::AlignOf: case NodeKind::InstanceAlignOf: case NodeKind::Out: case NodeKind::MacroVerbatim:
            case NodeKind::Splat: case NodeKind::DoubleSplat: case NodeKind::Return: case NodeKind::Break:
            case NodeKind::Next:
                child(f, "exp", n->exp);
                break;
            case NodeKind::OffsetOf:
                child(f, "offsetof_type", n->left);
                child(f, "offset", n->right);
                break;
            case NodeKind::VisibilityModifier:
                f.scalar("modifier", VisName(n->modifier));
                child(f, "exp", n->exp);
                break;
            case NodeKind::IsA:
                child(f, "obj", n->obj);
                child(f, "const", n->right);
                f.scalar("nil_check", B(n->nil_check));
                break;
            case NodeKind::RespondsTo:
                child(f, "obj", n->obj);
                f.scalar("name", Str(n->name));
                break;
            case NodeKind::Require: f.scalar("string", Str(n->value)); break;
            case NodeKind::When:
                list(f, "conds", n->exps);
                child(f, "body", n->body);
                f.scalar("exhaustive", B(n->exhaustive));
                break;
            case NodeKind::Case:
                child(f, "cond", n->cond);
                list(f, "whens", n->exps);
                child(f, "else", n->else_);
                f.scalar("exhaustive", B(n->exhaustive));
                break;
            case NodeKind::Select:
                list(f, "whens", n->exps);
                child(f, "else", n->else_);
                break;
            case NodeKind::Path:
                f.scalar("names", StrArray(n->names));
                f.scalar("global", B(n->global));
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::ClassDef:
                child(f, "name", n->name_node);
                child(f, "body", n->body);
                child(f, "superclass", n->superclass);
                if (n->has_names) f.scalar("type_vars", StrArray(n->names));
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                if (n->splat_index >= 0) f.scalar("splat_index", std::to_string(n->splat_index));
                f.scalar("abstract", B(n->is_abstract));
                f.scalar("struct", B(n->is_struct));
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::ModuleDef:
                child(f, "name", n->name_node);
                child(f, "body", n->body);
                if (n->has_names) f.scalar("type_vars", StrArray(n->names));
                if (n->splat_index >= 0) f.scalar("splat_index", std::to_string(n->splat_index));
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::AnnotationDef:
                child(f, "name", n->name_node);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                break;
            case NodeKind::While:
            case NodeKind::Until:
                child(f, "cond", n->cond);
                child(f, "body", n->body);
                break;
            case NodeKind::Generic:
                child(f, "name", n->name_node);
                list(f, "type_vars", n->exps);
                list(f, "named_args", n->named_args);
                f.scalar("suffix", n->suffix == GenericSuffix::None       ? "None"
                                   : n->suffix == GenericSuffix::Question ? "Question"
                                   : n->suffix == GenericSuffix::Asterisk ? "Asterisk"
                                                                          : "Bracket");
                break;
            case NodeKind::TypeDeclaration:
                child(f, "var", n->var);
                child(f, "declared_type", n->declared_type);
                child(f, "value", n->value_node);
                break;
            case NodeKind::UninitializedVar:
                child(f, "var", n->var);
                child(f, "declared_type", n->declared_type);
                break;
            case NodeKind::Rescue:
                child(f, "body", n->body);
                list(f, "types", n->exps);
                if (n->has_name) f.scalar("name", Str(n->name));
                break;
            case NodeKind::ExceptionHandler:
                child(f, "body", n->body);
                list(f, "rescues", n->exps);
                child(f, "else", n->else_);
                child(f, "ensure", n->ensure_);
                if (n->else_location.known()) f.scalar("else_location", LocS(n->else_location));
                if (n->ensure_location.known()) f.scalar("ensure_location", LocS(n->ensure_location));
                f.scalar("implicit", B(n->implicit));
                f.scalar("suffix", B(n->suffix_));
                break;
            case NodeKind::ProcLiteral: child(f, "def", n->def_); break;
            case NodeKind::ProcPointer:
                child(f, "obj", n->obj);
                f.scalar("name", Str(n->name));
                list(f, "args", n->args);
                f.scalar("global", B(n->global));
                break;
            case NodeKind::Union: list(f, "types", n->exps); break;
            case NodeKind::Yield:
                list(f, "exps", n->exps);
                child(f, "scope", n->scope);
                f.scalar("has_parentheses", B(n->has_parentheses));
                break;
            case NodeKind::Include: case NodeKind::Extend: case NodeKind::Metaclass:
                child(f, "name", n->name_node);
                break;
            case NodeKind::LibDef:
                child(f, "name", n->name_node);
                child(f, "body", n->body);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::FunDef:
                f.scalar("name", Str(n->name));
                list(f, "args", n->args);
                child(f, "return_type", n->return_type);
                child(f, "body", n->body);
                f.scalar("real_name", Str(n->value));
                f.scalar("varargs", B(n->varargs));
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                break;
            case NodeKind::TypeDef:
                f.scalar("name", Str(n->name));
                child(f, "type_spec", n->restriction);
                if (n->name_location.known()) f.scalar("name_location", LocS(n->name_location));
                break;
            case NodeKind::CStructOrUnionDef:
                f.scalar("name", Str(n->name));
                child(f, "body", n->body);
                f.scalar("union", B(n->is_union));
                break;
            case NodeKind::EnumDef:
                child(f, "name", n->name_node);
                list(f, "members", n->exps);
                child(f, "base_type", n->restriction);
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::ExternalVar:
                f.scalar("name", Str(n->name));
                child(f, "type_spec", n->restriction);
                if (n->has_real_name) f.scalar("real_name", Str(n->value));
                break;
            case NodeKind::Alias:
                child(f, "name", n->name_node);
                child(f, "value", n->value_node);
                f.scalar("visibility", VisName(n->visibility));
                break;
            case NodeKind::Cast:
            case NodeKind::NilableCast:
                child(f, "obj", n->obj);
                child(f, "to", n->right);
                break;
            case NodeKind::TypeOf: list(f, "expressions", n->exps); break;
            case NodeKind::Annotation:
                child(f, "path", n->name_node);
                list(f, "args", n->args);
                list(f, "named_args", n->named_args);
                break;
            case NodeKind::MacroExpression:
                child(f, "exp", n->exp);
                f.scalar("output", B(n->output));
                break;
            case NodeKind::MacroIf:
                child(f, "cond", n->cond);
                child(f, "then", n->then_);
                child(f, "else", n->else_);
                f.scalar("is_unless", B(n->is_unless));
                break;
            case NodeKind::MacroFor:
                list(f, "vars", n->exps);
                child(f, "exp", n->exp);
                child(f, "body", n->body);
                break;
            case NodeKind::MacroVar:
                f.scalar("name", Str(n->name));
                list(f, "exps", n->exps);
                break;
            case NodeKind::MagicConstant: f.scalar("name", TokName(n->magic)); break;
            case NodeKind::Asm:
                f.scalar("text", Str(n->value));
                list(f, "outputs", n->exps);
                list(f, "inputs", n->exps2);
                if (n->has_names) f.scalar("clobbers", StrArray(n->names));
                f.scalar("volatile", B(n->volatile_));
                f.scalar("alignstack", B(n->alignstack));
                f.scalar("intel", B(n->intel));
                f.scalar("can_throw", B(n->can_throw));
                break;
            case NodeKind::AsmOperand:
                f.scalar("constraint", Str(n->value));
                child(f, "exp", n->exp);
                break;
        }
    }


};

}  // namespace

std::string DumpAst(const Node *root) {
    static constexpr CrystalAstDumpOps ops{
        [](const void* opaque) {
            const auto* node = static_cast<const Node*>(opaque);
            auto fields = std::make_unique<DumpProjection::Fields>();
            DumpProjection::fields(node, *fields);
            size_t scalar_count = fields->scalars.size();
            size_t child_count = fields->children.size();
            return CrystalAstDumpNode{static_cast<CrystalNodeKind>(node->kind), fields.release(),
                                      scalar_count, child_count};
        },
        [](const void* fields, size_t index) {
            return AstText(static_cast<const DumpProjection::Fields*>(fields)->scalars[index]);
        },
        [](const void* fields, size_t index) {
            const auto& child = static_cast<const DumpProjection::Fields*>(fields)->children[index];
            return CrystalAstDumpChild{child.kind, AstText(child.label), AstText(child.key), child.first, child.second};
        },
        [](const void* fields) { delete static_cast<const DumpProjection::Fields*>(fields); },
        ReadLocation,
        [](void* data, const char* text, size_t length) { static_cast<std::string*>(data)->append(text, length); },
    };
    std::string result;
    crystal_ast_dump(root, &ops, &result);
    return result;
}

}  // namespace crystal
