// The analysis behind mep-crystal-lsp (crystal_lsp_analysis.h).

#include "crystal_lsp_analysis.h"
#include "crystal_lsp_positions.h"
#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_lsp_type_text.h"
#include "crystal_lsp_recovery.h"
#include "crystal_lsp_walk.h"

#include <algorithm>

#include "crystal_parser.h"

namespace crlsp {

using crystal::Location;

// --- positions ------------------------------------------------------------------------

namespace {

StrView PositionLine(const void* context, size_t index) {
    const auto& line = static_cast<const Analysis*>(context)->lines[index];
    return sv_make(line.data(), line.size());
}

}  // namespace

CrRange Analysis::RangeOf(Location loc, Location end) const {
    const auto range = crystal_lsp_location_range({loc.line, loc.column}, {end.line, end.column},
                                                  lines.size(), PositionLine, this);
    return {range.start_line, range.start_col, range.end_line, range.end_col};
}

CrRange Analysis::RangeAt(Location loc, int chars) const {
    const auto range = crystal_lsp_range_at({loc.line, loc.column}, chars, lines.size(), PositionLine, this);
    return {range.start_line, range.start_col, range.end_line, range.end_col};
}

CrRange Analysis::NodeRange(const Node *n) const { return RangeOf(crystal::Loc(n), crystal::EndLoc(n)); }

bool Before(int l1, int c1, int l2, int c2) {
    return crystal_lsp_position_before(l1, c1, l2, c2);
}

bool Contains(const CrRange& range, int line, int col) {
    return crystal_lsp_range_contains({range.start_line, range.start_col, range.end_line, range.end_col}, line, col);
}

int ScopeAt(const Analysis& analysis, int line, int col) {
    return crystal_lsp_scope_at(analysis.scopes.size(), [](const void* context, size_t index) {
        const auto& range = static_cast<const Analysis*>(context)->scopes[index].range;
        return CrystalDiagRange{range.start_line, range.start_col, range.end_line, range.end_col};
    }, &analysis, line, col);
}

// --- type text and inference -------------------------------------------------------------

static void RenderType(Str* output, const void* n) {
    static constexpr CrystalTypeTextOps ops{
        [](const void* data) {
            const auto& node = *static_cast<const Node*>(data);
            CrystalTypeSuffix suffix = CRYSTAL_TYPE_SUFFIX_NONE;
            switch (node.suffix) {
            case crystal::GenericSuffix::None: break;
            case crystal::GenericSuffix::Question: suffix = CRYSTAL_TYPE_SUFFIX_QUESTION; break;
            case crystal::GenericSuffix::Asterisk: suffix = CRYSTAL_TYPE_SUFFIX_ASTERISK; break;
            case crystal::GenericSuffix::Bracket: suffix = CRYSTAL_TYPE_SUFFIX_BRACKET; break;
            }
            return CrystalTypeTextNode{
                static_cast<CrystalNodeKind>(node.kind), suffix, node.global, node.name_node,
                node.is(NodeKind::Splat) ? node.exp : node.right, sv_make(node.value.data(), node.value.size()),
                node.names.size(), node.exps.size(), node.named_args.size(),
            };
        },
        [](const void* data, size_t index) {
            const auto& name = static_cast<const Node*>(data)->names[index];
            return sv_make(name.data(), name.size());
        },
        [](const void* data, size_t index) -> const void* {
            return static_cast<const Node*>(data)->exps[index];
        },
        [](const void* data, size_t index) {
            const auto* arg = static_cast<const Node*>(data)->named_args[index];
            return CrystalTypeNamedArgument{sv_make(arg->name.data(), arg->name.size()), arg->value_node};
        },
    };
    crystal_lsp_type_text(output, n, &ops);
}

std::string TypeText(const Node* n) {
    struct Output {
        Str text{};
        ~Output() { str_free(&text); }
    } output;
    RenderType(&output.text, n);
    return {str_cstr(&output.text), output.text.len};
}

std::string BaseType(const std::string &type_in) {
    const auto base = crystal_lsp_base_type(sv_make(type_in.data(), type_in.size()));
    return {base.ptr, base.len};
}

namespace {

int LocalAtNode(const Analysis &a, const Node *n) {
    const CrRange range = a.NodeRange(n);
    return crystal_lsp_local_at_range(&a.local_occs, {range.start_line, range.start_col, range.end_line, range.end_col});
}

}  // namespace

std::string InferType(const Analysis &a, const Node *n, int depth) {
    static constexpr CrystalInferOps ops{
        [](const void* data) {
            const auto& node = *static_cast<const Node*>(data);
            CrystalInferNode view{};
            view.kind = static_cast<CrystalNodeKind>(node.kind);
            view.number = static_cast<CrystalNumberKind>(node.number_kind);
            switch (node.kind) {
            case NodeKind::ArrayLiteral:
                view.explicit_type = node.name_node;
                view.first = node.of;
                view.elements = node.exps.size();
                break;
            case NodeKind::HashLiteral:
                view.explicit_type = node.name_node;
                view.typed_hash = node.has_of;
                view.elements = node.entries.size();
                if (node.has_of) {
                    view.first = node.of_key;
                    view.second = node.of_value;
                } else if (!node.entries.empty()) {
                    view.first = node.entries.front().first;
                    view.second = node.entries.front().second;
                }
                break;
            case NodeKind::Cast: case NodeKind::NilableCast:
                view.first = node.right;
                break;
            case NodeKind::Expressions:
                view.elements = node.exps.size();
                break;
            case NodeKind::Call:
                view.name = sv_make(node.name.data(), node.name.size());
                view.receiver = node.obj;
                if (node.obj) view.receiver_kind = static_cast<CrystalNodeKind>(node.obj->kind);
                break;
            default: break;
            }
            return view;
        },
        [](const void* data, size_t index) -> const void* { return static_cast<const Node*>(data)->exps[index]; },
        RenderType,
        [](const void* data, const void* node) {
            const auto& analysis = *static_cast<const Analysis*>(data);
            const int id = LocalAtNode(analysis, static_cast<const Node*>(node));
            if (id < 0) return CrystalInferLocal{};
            const auto& local = analysis.locals[static_cast<size_t>(id)];
            return CrystalInferLocal{local.declared_type, local.first_value};
        },
        [](const void* data, size_t index) {
            const auto& def = static_cast<const Analysis*>(data)->defs[index];
            const auto view = [](const std::string& text) { return sv_make(text.data(), text.size()); };
            return CrystalInferDefinition{view(def.kind), view(def.name), view(def.owner), view(def.ret)};
        },
    };
    struct Output {
        Str text{};
        ~Output() { str_free(&text); }
    } output;
    crystal_lsp_infer_type(&output.text, n, depth, a.defs.size(), &ops, &a);
    return {str_cstr(&output.text), output.text.len};
}

// --- header text ----------------------------------------------------------------------

std::string HeaderText(const Analysis &a, const Node *n) {
    const Location loc = crystal::Loc(n);
    struct Header {
        Str text{};
        ~Header() { str_free(&text); }
    } header;
    crystal_lsp_header_text(&header.text, {loc.line, loc.column}, a.lines.size(), PositionLine, &a);
    return {str_cstr(&header.text), header.text.len};
}

// --- the walk -----------------------------------------------------------------------------

namespace {

class Walker {
public:
    explicit Walker(Analysis &a) : a_(a) {}
    Walker(const Walker&) = delete;
    Walker& operator=(const Walker&) = delete;
    ~Walker() { crystal_lsp_owners_free(&owners_); }

    void Run() {
        Scope file;
        file.kind = ScopeKind::File;
        file.range.start_line = 0;
        file.range.end_line = static_cast<int>(a_.lines.size());
        file.range.end_col = 1 << 20;
        a_.scopes.push_back(std::move(file));
        cur_ = 0;
        if (a_.root) Visit(a_.root);
    }

private:
    Analysis &a_;
    int cur_ = 0;
    CrystalTypeOwners owners_{};

    std::string Owner() const {
        const auto owner = crystal_lsp_owner_name(&owners_);
        return {owner.ptr ? owner.ptr : "", owner.len};
    }

    int PushScope(ScopeKind kind, const Node *range_node) {
        Scope s;
        s.kind = kind;
        s.parent = cur_;
        s.owner = Owner();
        s.range = a_.NodeRange(range_node);
        a_.scopes.push_back(std::move(s));
        cur_ = static_cast<int>(a_.scopes.size()) - 1;
        return cur_;
    }
    void PopScope(int saved) { cur_ = saved; }

    // A name visible from the current scope: up the chain through blocks and procs,
    // stopping at a def, a type body or the file.
    int Lookup(const std::string &name) const {
        return crystal_lsp_lookup_binding(cur_, sv_make(name.data(), name.size()), [](const void* data, int scope) {
            return static_cast<const Analysis*>(data)->scopes[static_cast<size_t>(scope)].Bindings();
        }, &a_);
    }

    int Bind(const std::string &name, const CrRange &range, bool is_param = false, bool is_block_param = false) {
        Local l;
        l.name = name;
        l.scope = cur_;
        l.def_range = range;
        l.is_param = is_param;
        l.is_block_param = is_block_param;
        a_.locals.push_back(l);
        const int id = static_cast<int>(a_.locals.size()) - 1;
        crystal_lsp_bind(&a_.scopes[static_cast<size_t>(cur_)].vars, sv_make(name.data(), name.size()), id);
        return id;
    }

    void AddOcc(int id, const CrRange &r, bool write, bool def) {
        Local &l = a_.locals[static_cast<size_t>(id)];
        crystal_lsp_add_local_occurrence(&a_.local_occs, &l.occs, id,
                                         {{r.start_line, r.start_col, r.end_line, r.end_col}, def, write});
    }

    // A local's use (read) or binding (write).
    void VarRef(Node *var, bool write, Node *value = nullptr, Node *declared = nullptr, int bind_kind = 0) {
        if (var->name == "self" || var->name.empty()) return;
        const CrRange r = a_.NodeRange(var);
        int id = Lookup(var->name);
        if (id < 0) {
            id = Bind(var->name, r);
            Local &l = a_.locals[static_cast<size_t>(id)];
            l.first_value = value;
            l.declared_type = declared;
            l.bind_kind = bind_kind;
            AddOcc(id, r, write, true);
            return;
        }
        Local &l = a_.locals[static_cast<size_t>(id)];
        if (!l.declared_type && declared) l.declared_type = declared;
        if (!l.first_value && value) l.first_value = value;
        AddOcc(id, r, write, false);
    }

    void AddName(NameKind kind, const std::string &name, const CrRange &r, Node *node, bool is_def,
                 bool write = false) {
        crystal_lsp_add_name_occurrence(&a_.names,
            {static_cast<CrystalNameKind>(kind), sv_make(name.data(), name.size()), crystal_lsp_owner_name(&owners_),
             {{r.start_line, r.start_col, r.end_line, r.end_col}, is_def, write}}, node);
    }

    int AddDef(const std::string &kind, const std::string &name, Node *node, const CrRange &name_range) {
        Def d;
        d.kind = kind;
        d.owner = Owner();
        d.name = name;
        d.node = node;
        d.range = name_range;
        d.full_range = node ? a_.NodeRange(node) : name_range;
        if (node && node->has_doc) d.doc = node->doc;
        d.parent = crystal_lsp_owner_definition(&owners_);
        a_.defs.push_back(d);
        return static_cast<int>(a_.defs.size()) - 1;
    }

    std::string QualifiedName(const std::string& owner, const std::string& name, bool global = false) const {
        struct Output {
            Str text{};
            ~Output() { str_free(&text); }
        } output;
        crystal_lsp_qualified_name(&output.text, sv_make(owner.data(), owner.size()),
                                   sv_make(name.data(), name.size()), global);
        return {str_cstr(&output.text), output.text.len};
    }

    std::string Join(const std::string& owner, const Node* path) const {
        return QualifiedName(owner, TypeText(path), path && path->global);
    }

    // The range of an Arg's internal name (after an external name if any).
    CrRange ArgNameRange(const Node *arg) const {
        const auto range = crystal_lsp_argument_range(
            {arg->location.line, arg->location.column}, sv_make(arg->name.data(), arg->name.size()),
            sv_make(arg->external_name.data(), arg->external_name.size()), a_.lines.size(), PositionLine, &a_);
        return {range.start_line, range.start_col, range.end_line, range.end_col};
    }

    void VisitArgs(Node* def) {
        static constexpr CrystalParameterOps ops{
            [](const void* data, size_t index) -> void* {
                return static_cast<const Node*>(data)->args[index];
            },
            [](const void* data) {
                const auto& arg = *static_cast<const Node*>(data);
                return CrystalParameter{arg.default_value, !arg.name.empty()};
            },
            [](void* context, void* node) {
                static_cast<Walker*>(context)->Visit(static_cast<Node*>(node));
            },
            [](void* context, void* data, bool abstract_owner) {
                auto& walker = *static_cast<Walker*>(context);
                const auto* arg = static_cast<const Node*>(data);
                const int id = walker.Bind(arg->name, walker.ArgNameRange(arg), true, false);
                auto& local = walker.a_.locals[static_cast<size_t>(id)];
                local.declared_type = arg->restriction;
                local.abstract_owner = abstract_owner;
                walker.AddOcc(id, local.def_range, true, true);
            },
        };
        const auto* body = def->body;
        crystal_lsp_walk_parameters(def, def->args.size(), def->double_splat, def->block_arg, def->is_abstract,
                                    body ? static_cast<CrystalNodeKind>(body->kind) : CRYSTAL_NODE_Nop,
                                    body ? body->exps.size() : 0, &ops, this);
    }

    // Expressions: also records code after a jump as unreachable.
    void VisitStatements(Node *n) {
        struct Context {
            Walker& walker;
            const std::vector<Node*>& statements;
        } context{*this, n->exps};
        static constexpr CrystalStatementOps ops{
            [](void* data, size_t index, bool unreachable) {
                auto& state = *static_cast<Context*>(data);
                Node* statement = state.statements[index];
                if (unreachable) state.walker.a_.unreachable_ranges.push_back(state.walker.a_.NodeRange(statement));
                state.walker.Visit(statement);
            },
            [](void* data, size_t index) {
                const auto* statement = static_cast<const Context*>(data)->statements[index];
                return CrystalStatement{static_cast<CrystalNodeKind>(statement->kind),
                                        sv_make(statement->name.data(), statement->name.size()),
                                        statement->obj != nullptr, statement->block != nullptr};
            },
        };
        crystal_lsp_walk_statements(n->exps.size(), &ops, &context);
    }

    struct MacroFields {
        Walker& walker;
        Node* call;
        Node* name_node = nullptr;
        std::string type;
    };

    static CrystalAccessorArgument ReadMacroField(MacroFields& state, size_t index, bool allow_literal) {
        auto* arg = state.call->args[index];
        state.name_node = arg;
        state.type.clear();
        const std::string* name = nullptr;
        if (arg->is(NodeKind::TypeDeclaration) && arg->var) {
            state.name_node = arg->var;
            name = &arg->var->name;
            state.type = TypeText(arg->declared_type);
        } else if (arg->is(NodeKind::Assign) && arg->target) {
            state.name_node = arg->target;
            name = &arg->target->name;
            state.type = InferType(state.walker.a_, arg->value_node);
        } else if (arg->is(NodeKind::Var) || arg->is(NodeKind::Call)) {
            name = &arg->name;
        } else if (allow_literal && (arg->is(NodeKind::SymbolLiteral) || arg->is(NodeKind::StringLiteral))) {
            name = &arg->value;
        }
        return {name ? sv_make(name->data(), name->size()) : StrView{}, sv_make(state.type.data(), state.type.size())};
    }

    static void AddMacroMethod(void* data, size_t index, const char* kind, StrView name, StrView signature, StrView type,
                               bool class_method) {
        auto& state = *static_cast<MacroFields*>(data);
        auto& walker = state.walker;
        const int id = walker.AddDef(kind, {name.ptr, name.len}, state.call->args[index],
                                     walker.a_.NodeRange(state.name_node));
        auto& def = walker.a_.defs[static_cast<size_t>(id)];
        def.ret.assign(type.ptr ? type.ptr : "", type.len);
        def.signature.assign(signature.ptr, signature.len);
        def.class_method = class_method;
    }

    void Accessors(Node* call) {
        MacroFields context{*this, call, nullptr, {}};
        static constexpr CrystalAccessorOps ops{
            [](void* data, size_t index) { return ReadMacroField(*static_cast<MacroFields*>(data), index, true); },
            AddMacroMethod,
            [](void* data, size_t index, StrView name) {
                auto& state = *static_cast<MacroFields*>(data);
                auto& walker = state.walker;
                walker.AddName(NameKind::InstanceVar, {name.ptr, name.len}, walker.a_.NodeRange(state.name_node),
                               state.call->args[index], true, true);
            },
        };
        crystal_lsp_walk_accessors(sv_make(call->name.data(), call->name.size()), call->args.size(), &ops, &context);
    }

    void Record(Node* call) {
        MacroFields context{*this, call, nullptr, {}};
        static constexpr CrystalRecordOps ops{
            [](void* data, size_t index) { return ReadMacroField(*static_cast<MacroFields*>(data), index, false); },
            [](void* data) {
                auto& state = *static_cast<MacroFields*>(data);
                auto& walker = state.walker;
                auto* path = state.call->args.front();
                const CrRange range = walker.a_.NodeRange(path);
                const int id = walker.AddDef("struct", path->names.back(), state.call, range);
                auto& def = walker.a_.defs[static_cast<size_t>(id)];
                def.signature = HeaderText(walker.a_, state.call);
                def.superclass = "Struct";
                const auto owner = walker.Join(walker.Owner(), path);
                walker.AddName(NameKind::Path, owner, range, path, true);
                crystal_lsp_owner_push(&walker.owners_, sv_make(owner.data(), owner.size()), id);
            },
            [](void* data) {
                auto& walker = static_cast<MacroFields*>(data)->walker;
                crystal_lsp_owner_pop(&walker.owners_);
            },
            AddMacroMethod,
        };
        const bool path_name = !call->args.empty() && call->args.front()->is(NodeKind::Path);
        crystal_lsp_walk_record(sv_make(call->name.data(), call->name.size()), path_name, call->args.size(),
                                &ops, &context);
    }

    void VisitTypeDeclaration(Node* node) {
        struct Context {
            Walker& walker;
            Node* node;
        } context{*this, node};
        static constexpr CrystalTypeDeclarationOps ops{
            [](void* data, const char* kind, bool path, bool visit_superclass) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                auto* declaration = state.node;
                CrRange range;
                if (path) {
                    range = walker.a_.NodeRange(declaration->name_node);
                } else if (declaration->is(NodeKind::CStructOrUnionDef)) {
                    range = walker.a_.RangeAt(declaration->location, 0);
                } else {
                    range = walker.a_.RangeAt(declaration->name_location,
                        static_cast<int>(crystal::Utf8Length(declaration->name)));
                }
                const auto& name = path ? declaration->name_node->names.back() : declaration->name;
                const int id = walker.AddDef(kind, name, declaration, range);
                auto& def = walker.a_.defs[static_cast<size_t>(id)];
                def.signature = HeaderText(walker.a_, declaration);
                if (visit_superclass) {
                    def.is_abstract = declaration->is_abstract;
                    if (declaration->superclass) def.superclass = TypeText(declaration->superclass);
                }
                if (path) {
                    walker.AddName(NameKind::Path, walker.Join(walker.Owner(), declaration->name_node),
                                   range, declaration->name_node, true);
                }
                return id;
            },
            [](void* data, int id, bool path) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                const auto owner = walker.Owner();
                const auto& name = state.node->name;
                const auto full = path ? walker.Join(owner, state.node->name_node) : walker.QualifiedName(owner, name);
                crystal_lsp_owner_push(&walker.owners_, sv_make(full.data(), full.size()), id);
            },
            [](void* data) {
                auto& walker = static_cast<Context*>(data)->walker;
                crystal_lsp_owner_pop(&walker.owners_);
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                const int saved = state.walker.cur_;
                state.walker.PushScope(ScopeKind::Type, state.node);
                return saved;
            },
            [](void* data, int saved) { static_cast<Context*>(data)->walker.PopScope(saved); },
            [](void* data, void* child) { static_cast<Context*>(data)->walker.Visit(static_cast<Node*>(child)); },
            [](void* data, size_t index) -> void* { return static_cast<Context*>(data)->node->exps[index]; },
            [](void* data, void* child, int parent) {
                auto& walker = static_cast<Context*>(data)->walker;
                auto* member = static_cast<Node*>(child);
                if (!member->is(NodeKind::Arg)) return;
                const auto range = walker.a_.RangeAt(member->location,
                    static_cast<int>(crystal::Utf8Length(member->name)));
                const int id = walker.AddDef("member", member->name, member, range);
                auto& def = walker.a_.defs[static_cast<size_t>(id)];
                def.parent = parent;
                def.signature = member->name;
            },
        };
        crystal_lsp_walk_type_declaration({static_cast<CrystalNodeKind>(node->kind), node->body, node->value_node,
                                          node->exps.size(), node->is_struct, node->is_union}, &ops, &context);
    }

    void VisitAssignment(Node* n) {
        struct Context {
            Walker& walker;
            Node* assignment;
        } context{*this, n};
        static constexpr CrystalAssignmentOps ops{
            [](const void* data) {
                const auto* target = static_cast<const Node*>(data);
                if (!target) return CrystalAssignmentTarget{CRYSTAL_NODE_Nop, nullptr};
                return CrystalAssignmentTarget{static_cast<CrystalNodeKind>(target->kind), target->exp};
            },
            [](const void* data, bool value, size_t index) -> void* {
                const auto* node = static_cast<const Context*>(data)->assignment;
                return (value ? node->exps2 : node->exps)[index];
            },
            [](void* data, void* node) {
                static_cast<Context*>(data)->walker.Visit(static_cast<Node*>(node));
            },
            [](void* data, void* target, bool write, void* value, void* type, int bind_kind) {
                static_cast<Context*>(data)->walker.VarRef(static_cast<Node*>(target), write,
                    static_cast<Node*>(value), static_cast<Node*>(type), bind_kind);
            },
            [](void* data, void* target) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                auto* path = static_cast<Node*>(target);
                const CrRange range = walker.a_.NodeRange(path);
                const int index = walker.AddDef("const", path->names.back(), state.assignment, range);
                auto& def = walker.a_.defs[static_cast<size_t>(index)];
                def.signature = HeaderText(walker.a_, state.assignment);
                def.ret = InferType(walker.a_, state.assignment->value_node);
                walker.AddName(NameKind::Path, walker.Join(walker.Owner(), path), range, path, true);
            },
            [](void* data, void* target, bool class_var, bool definition) {
                auto& state = *static_cast<Context*>(data);
                auto* var = static_cast<Node*>(target);
                state.walker.AddName(class_var ? NameKind::ClassVar : NameKind::InstanceVar,
                    var->name, state.walker.a_.NodeRange(var), state.assignment, definition, true);
            },
        };
        Node* target = n->target;
        if (n->is(NodeKind::TypeDeclaration) || n->is(NodeKind::UninitializedVar)) target = n->var;
        else if (n->is(NodeKind::Out)) target = n->exp;
        crystal_lsp_walk_assignment(static_cast<CrystalNodeKind>(n->kind), target, n->value_node, n->declared_type,
                                     n->exps.size(), n->exps2.size(),
                                     a_.scopes[static_cast<size_t>(cur_)].kind == ScopeKind::Type, &ops, &context);
    }

    CrystalAnalysisScope ReadScope(int index) const {
        const auto& scope = a_.scopes[static_cast<size_t>(index)];
        return {scope.parent, scope.kind == ScopeKind::Block || scope.kind == ScopeKind::Proc,
                scope.kind == ScopeKind::Type, scope.kind == ScopeKind::File};
    }

    void VisitCall(Node* n) {
        struct Context {
            Walker& walker;
            Node* call;
        } context{*this, n};
        static constexpr CrystalAnalysisCallOps ops{
            [](const void* data, int index) { return static_cast<const Context*>(data)->walker.ReadScope(index); },
            [](const void* data, size_t index, bool named) {
                const auto* call = static_cast<const Context*>(data)->call;
                if (named) return CrystalAnalysisArgument{nullptr, call->named_args[index]->value_node, false};
                auto* arg = call->args[index];
                const Node* target = arg->is(NodeKind::Assign) ? arg->target :
                                     arg->is(NodeKind::TypeDeclaration) ? arg->var : nullptr;
                return CrystalAnalysisArgument{arg, arg->value_node, target && target->is(NodeKind::Var)};
            },
            [](void* data, void* node) { static_cast<Context*>(data)->walker.Visit(static_cast<Node*>(node)); },
            [](void* data, int scope) {
                static_cast<Context*>(data)->walker.a_.scopes[static_cast<size_t>(scope)].has_macro = true;
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                const int width = crystal::NameSize(state.call);
                if (width > 0) {
                    state.walker.AddName(NameKind::Call, state.call->name,
                        state.walker.a_.RangeAt(state.call->name_location, width), state.call, false);
                }
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                state.walker.Accessors(state.call);
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                state.walker.Record(state.call);
            },
        };
        StrView receiver_root{};
        if (n->obj && n->obj->is(NodeKind::Path) && !n->obj->names.empty()) {
            const auto& name = n->obj->names.front();
            receiver_root = sv_make(name.data(), name.size());
        }
        crystal_lsp_walk_call({sv_make(n->name.data(), n->name.size()), receiver_root, n->obj, n->block_arg,
                              n->block, n->args.size(), n->named_args.size(),
                              n->name_location.known() && n->name_size_ != 0}, cur_, &ops, &context);
    }

    void VisitBlock(Node* node) {
        const int saved = cur_;
        PushScope(ScopeKind::Block, node);
        struct Context {
            Walker& walker;
            Node* node;
            int parent;
        } context{*this, node, saved};
        static constexpr CrystalBlockOps ops{
            [](const void* data, size_t index) {
                const auto& name = static_cast<const Context*>(data)->node->exps[index]->name;
                return sv_make(name.data(), name.size());
            },
            [](const void* data, StrView name) {
                const auto& state = *static_cast<const Context*>(data);
                return crystal_lsp_lookup_binding(state.parent, name, [](const void* analysis, int index) {
                    return static_cast<const Analysis*>(analysis)->scopes[static_cast<size_t>(index)].Bindings();
                }, &state.walker.a_) >= 0;
            },
            [](void* data, size_t index, bool shadow) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                const auto* arg = state.node->exps[index];
                CrRange range = walker.a_.NodeRange(arg);
                if (shadow || range.start_col == range.end_col) {
                    const auto name_range = walker.a_.RangeAt(arg->location,
                        static_cast<int>(crystal::Utf8Length(arg->name)));
                    if (shadow) walker.a_.shadows.push_back({name_range, arg->name});
                    if (range.start_col == range.end_col) range = name_range;
                }
                const int id = walker.Bind(arg->name, range, false, true);
                walker.AddOcc(id, range, true, true);
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                for (auto& entry : state.node->unpacks) state.walker.BindUnpack(entry.second);
            },
            [](void* data) {
                auto& state = *static_cast<Context*>(data);
                state.walker.Visit(state.node->body);
            },
        };
        crystal_lsp_walk_block(node->exps.size(), &ops, &context);
        PopScope(saved);
    }

    void VisitCallable(Node* node) {
        struct Context {
            Walker& walker;
            Node* node;
        } context{*this, node};
        static constexpr CrystalCallableOps ops{
            [](void* data, const char* kind, bool class_method, bool render_type) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                auto* declaration = state.node;
                const auto range = walker.a_.RangeAt(declaration->name_location,
                    static_cast<int>(crystal::Utf8Length(declaration->name)));
                const int id = walker.AddDef(kind, declaration->name, declaration, range);
                auto& def = walker.a_.defs[static_cast<size_t>(id)];
                def.class_method = class_method;
                def.is_abstract = declaration->is(NodeKind::Def) && declaration->is_abstract;
                def.signature = HeaderText(walker.a_, declaration);
                if (render_type) def.ret = TypeText(declaration->return_type);
                walker.AddName(NameKind::DefName, declaration->name, range, declaration, true);
            },
            [](void* data, bool proc) {
                auto& state = *static_cast<Context*>(data);
                const int saved = state.walker.cur_;
                state.walker.PushScope(proc ? ScopeKind::Proc : ScopeKind::Def, state.node);
                return saved;
            },
            [](void* data, int saved) { static_cast<Context*>(data)->walker.PopScope(saved); },
            [](void* data, void* child) { static_cast<Context*>(data)->walker.Visit(static_cast<Node*>(child)); },
            [](void* data, void* declaration) {
                static_cast<Context*>(data)->walker.VisitArgs(static_cast<Node*>(declaration));
            },
            [](void* data, size_t index) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                const auto* arg = state.node->args[index];
                if (arg->name.empty()) return;
                const auto range = walker.ArgNameRange(arg);
                const int id = walker.Bind(arg->name, range, true);
                walker.a_.locals[static_cast<size_t>(id)].declared_type = arg->restriction;
                walker.AddOcc(id, range, true, true);
            },
        };
        auto* declaration = node->is(NodeKind::ProcLiteral) ? node->def_ : node;
        crystal_lsp_walk_callable({static_cast<CrystalNodeKind>(node->kind), declaration, declaration->receiver,
                                   declaration->body, declaration->args.size()}, &ops, &context);
    }

    void VisitRescue(Node* node) {
        struct Context {
            Walker& walker;
            Node* node;
        } context{*this, node};
        static constexpr CrystalRescueOps ops{
            [](const void* data, size_t index) -> void* { return static_cast<const Context*>(data)->node->exps[index]; },
            [](void* data, void* child) { static_cast<Context*>(data)->walker.Visit(static_cast<Node*>(child)); },
            [](void* data, CrystalDiagRange source) {
                auto& state = *static_cast<Context*>(data);
                auto& walker = state.walker;
                const auto& name = state.node->name;
                const CrRange range{source.start_line, source.start_col, source.end_line, source.end_col};
                int id = walker.Lookup(name);
                if (id < 0) {
                    id = walker.Bind(name, range);
                    walker.a_.locals[static_cast<size_t>(id)].bind_kind = 2;
                }
                walker.AddOcc(id, range, true, walker.a_.locals[static_cast<size_t>(id)].occs.first == 0);
            },
            [](const void* data, size_t index) {
                return PositionLine(&static_cast<const Context*>(data)->walker.a_, index);
            },
        };
        crystal_lsp_walk_rescue(node->exps.size(), node->body, node->has_name,
            sv_make(node->name.data(), node->name.size()), {node->location.line, node->location.column},
            a_.lines.size(), &ops, &context);
    }

    void Visit(Node *n) {
        static constexpr CrystalAnalysisWalkOps ops{
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitStatements(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VarRef(static_cast<Node*>(node), false); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitAssignment(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitCall(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitBlock(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitCallable(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitTypeDeclaration(static_cast<Node*>(node)); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->VisitRescue(static_cast<Node*>(node)); },
            [](void* ctx, void* data, CrystalNameKind kind) {
                auto& walker = *static_cast<Walker*>(ctx);
                auto* node = static_cast<Node*>(data);
                walker.AddName(static_cast<NameKind>(kind), kind == CRYSTAL_NAME_PATH ? TypeText(node) : node->name,
                               walker.a_.NodeRange(node), node, false);
            },
            [](void* ctx, void* data, bool collect) {
                auto& walker = *static_cast<Walker*>(ctx);
                auto* node = static_cast<Node*>(data);
                const int parent = crystal_lsp_owner_definition(&walker.owners_);
                if (collect && parent >= 0 && node->name_node) {
                    auto& def = walker.a_.defs[static_cast<size_t>(parent)];
                    def.includes.push_back(TypeText(node->name_node));
                }
                walker.Visit(node->name_node);
            },
            [](void* ctx) { static_cast<Walker*>(ctx)->MarkMacro(); },
            [](void* ctx, void* node) { static_cast<Walker*>(ctx)->a_.require_nodes.push_back(static_cast<Node*>(node)); },
            [](void* ctx, void* node) {
                static_cast<Walker*>(ctx)->VisitChildren(static_cast<Node*>(node));
            },
        };
        if (n) crystal_lsp_walk_node(static_cast<CrystalNodeKind>(n->kind), n, &ops, this);
    }

    void MarkMacro() {
        crystal_lsp_mark_macro(cur_, [](const void* data, int scope) {
            return static_cast<const Walker*>(data)->ReadScope(scope);
        }, [](void* data, int scope) {
            static_cast<Walker*>(data)->a_.scopes[static_cast<size_t>(scope)].has_macro = true;
        }, this);
    }

    void BindUnpack(Node *n) {
        static constexpr CrystalUnpackOps ops{
            [](const void* data) {
                const auto& node = *static_cast<const Node*>(data);
                return CrystalUnpackNode{static_cast<CrystalNodeKind>(node.kind),
                                         sv_make(node.name.data(), node.name.size()), node.exps.size(), node.exp};
            },
            [](const void* data, size_t index) -> void* {
                return static_cast<const Node*>(data)->exps[index];
            },
            [](void* context, void* data, StrView name) {
                auto& walker = *static_cast<Walker*>(context);
                const auto& node = *static_cast<const Node*>(data);
                const int width = static_cast<int>(crystal::Utf8Length({name.ptr, name.len}));
                const CrRange range = walker.a_.RangeAt(node.location, width);
                const int id = walker.Bind(node.name, range, false, true);
                walker.AddOcc(id, range, true, true);
            },
        };
        crystal_lsp_walk_unpack(n, &ops, this);
    }

    void VisitChildren(Node* n) {
        std::vector<CrystalWalkChild> kids;
        auto add = [&](Node* child) {
            if (!child) return;
            const auto loc = crystal::Loc(child);
            kids.push_back({child, {loc.line, loc.column}});
        };
        add(n->obj);
        add(n->receiver);
        add(n->cond);
        add(n->target);
        add(n->var);
        add(n->left);
        add(n->exp);
        add(n->value_node);
        add(n->declared_type);
        add(n->of);
        add(n->name_node);
        add(n->superclass);
        add(n->restriction);
        add(n->default_value);
        add(n->return_type);
        add(n->scope);
        add(n->then_);
        add(n->else_);
        add(n->body);
        add(n->ensure_);
        add(n->right);
        add(n->double_splat);
        add(n->def_);
        add(n->of_key);
        add(n->of_value);
        for (Node *c : n->exps) add(c);
        for (Node *c : n->exps2) add(c);
        for (Node *c : n->args) add(c);
        for (Node *c : n->named_args) add(c);
        for (auto &e : n->entries) {
            add(e.first);
            add(e.second);
        }
        for (auto &e : n->named_entries) add(e.second);
        add(n->block_arg);
        add(n->block);
        crystal_lsp_walk_children(kids.data(), kids.size(), [](CrystalWalkChild* children, size_t count) {
            // Preserve the legacy ordering for the rare synthesized nodes without locations.
            std::stable_sort(children, children + count, [](const CrystalWalkChild& x, const CrystalWalkChild& y) {
                const auto a = x.location;
                const auto b = y.location;
                if (a.line <= 0 || b.line <= 0) return false;
                return a.line < b.line || (a.line == b.line && a.column < b.column);
            });
        }, [](void* data, void* child) {
            static_cast<Walker*>(data)->Visit(static_cast<Node*>(child));
        }, this);
    }
};

}  // namespace

std::unique_ptr<Analysis> Analyze(const std::vector<std::string> &lines) {
    auto a = std::make_unique<Analysis>();
    a->lines = lines;

    struct Context {
        Analysis& analysis;
        std::string error;
        std::vector<std::string> warnings;
    } context{*a, {}, {}};
    struct Recovery {
        CrystalRecoveryResult result;
        ~Recovery() { str_free(&result.error); }
    } recovery{crystal_lsp_parse_recover(lines.size(), [](const void* data, size_t index) {
        return PositionLine(&static_cast<const Context*>(data)->analysis, index);
    }, [](void* data, StrView text, bool initial, CrystalParseFailure* failure) {
        auto& state = *static_cast<Context*>(data);
        try {
            crystal::Parser parser({text.ptr ? text.ptr : "", text.len}, state.analysis.ast);
            parser.set_wants_doc(true);
            state.analysis.root = parser.parse();
            if (initial) state.warnings = std::move(parser.warnings);
            return true;
        } catch (const crystal::SyntaxError& error) {
            state.analysis.root = nullptr;
            state.error = error.what();
            *failure = {sv_make(state.error.data(), state.error.size()), error.line, error.column};
            return false;
        }
    }, &context)};
    a->ok = recovery.result.ok;
    a->repaired = recovery.result.repaired;
    a->error.assign(str_cstr(&recovery.result.error), recovery.result.error.len);
    a->error_line = recovery.result.line;
    a->error_col = recovery.result.column;
    for (const auto& warning : context.warnings) {
        CrystalDiagSite site;
        if (!crystal_lsp_parse_warning(sv_make(warning.data(), warning.size()), a->lines.size(),
                                       PositionLine, a.get(), &site)) continue;
        const auto& range = site.range;
        a->warnings.push_back({{range.start_line, range.start_col, range.end_line, range.end_col},
                               std::string(site.text.ptr, site.text.len)});
    }
    Walker(*a).Run();
    return a;
}

}  // namespace crlsp
