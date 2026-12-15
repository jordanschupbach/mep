// The C# language server's type model: type names, the BCL table's
// indexes, the universe of BCL and source types, and the types of
// expressions as far as a reader can see them. See csharp_lsp_analysis.h.
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <set>

#include "csharp_lsp_project.h"
#include "csharp_lsp_analysis.h"
#include "csharp_lsp_type_name.h"
#include "csharp_lsp_bcl_index.h"
#include "csharp_lsp_inference.h"

namespace cslsp {

// --- Type names --------------------------------------------------------------------------

namespace {

StrView View(std::string_view text) { return sv_make(text.data(), text.size()); }

std::string String(StrView text) { return {text.ptr ? text.ptr : "", text.len}; }

TypeName ProjectTypeName(const CsLspTypeName& source) {
    TypeName result;
    result.name.assign(str_cstr(&source.name), source.name.len);
    result.nullable = source.nullable;
    result.pointer = source.pointer;
    if (source.ranks.len) result.ranks.assign(source.ranks.items, source.ranks.items + source.ranks.len);
    result.args.reserve(source.args.len);
    for (size_t i = 0; i < source.args.len; ++i) result.args.push_back(ProjectTypeName(source.args.items[i]));
    result.tuple.reserve(source.tuple.len);
    result.tuple_names.reserve(source.tuple_names.len);
    for (size_t i = 0; i < source.tuple.len; ++i) result.tuple.push_back(ProjectTypeName(source.tuple.items[i]));
    for (size_t i = 0; i < source.tuple_names.len; ++i) {
        const Str& name = source.tuple_names.items[i];
        result.tuple_names.emplace_back(str_cstr(&name), name.len);
    }
    return result;
}

const CsLspTypeViewOps type_view_ops{
    [](const void* data) {
        const auto& type = *static_cast<const TypeName*>(data);
        return CsLspTypeView{sv_make(type.name.data(), type.name.size()), type.args.size(), type.tuple.size(),
                             type.tuple_names.size(), type.ranks.data(), type.ranks.size(), type.nullable, type.pointer};
    },
    [](const void* data, bool tuple, size_t index) -> const void* {
        const auto& type = *static_cast<const TypeName*>(data);
        return &(tuple ? type.tuple : type.args)[index];
    },
    [](const void* data, size_t index) {
        const auto& name = static_cast<const TypeName*>(data)->tuple_names[index];
        return sv_make(name.data(), name.size());
    },
};

}  // namespace

TypeName ParseTypeName(const std::string &text) {
    CsLspTypeName parsed{};
    const std::unique_ptr<CsLspTypeName, decltype(&cs_lsp_free_type_name)> owner(&parsed, cs_lsp_free_type_name);
    cs_lsp_parse_type_name(sv_make(text.data(), text.size()), &parsed);
    return ProjectTypeName(parsed);
}

std::string KeywordTypeFullName(const std::string &name) {
    auto translated = cs_lsp_keyword_type_full_name(sv_make(name.data(), name.size()));
    return {translated.ptr, translated.len};
}

std::string FullNameKeyword(const std::string &name) {
    auto translated = cs_lsp_full_name_keyword(sv_make(name.data(), name.size()));
    return {translated.ptr, translated.len};
}

std::string ShowType(const TypeName &t) {
    Str output = STR_INIT;
    const std::unique_ptr<Str, decltype(&str_free)> owner(&output, str_free);
    cs_lsp_show_type(&type_view_ops, &t, &output);
    return {str_cstr(&output), output.len};
}

TypeName Substitute(const TypeName &t, const std::map<std::string, TypeName> &subst) {
    if (subst.empty()) return t;
    CsLspTypeName replaced{};
    const std::unique_ptr<CsLspTypeName, decltype(&cs_lsp_free_type_name)> owner(&replaced, cs_lsp_free_type_name);
    cs_lsp_substitute_type(&type_view_ops, &t, &subst, [](const void* data, StrView name) -> const void* {
        const auto& substitutions = *static_cast<const std::map<std::string, TypeName>*>(data);
        const auto it = substitutions.find(String(name));
        return it == substitutions.end() ? nullptr : &it->second;
    }, &replaced);
    return ProjectTypeName(replaced);
}

std::string MetadataKey(const TypeName &t) { return KeywordTypeFullName(t.name); }

std::string BclNamespace(const CsBclType &t) {
    TypeName name = ParseTypeName(t.name);
    return String(cs_lsp_bcl_namespace(View(name.name)));
}

// --- The BCL table's indexes -------------------------------------------------------------------

const BclIndex &Bcl() {
    static const BclIndex index = [] {
        BclIndex b;
        b.types = CsBclTypes(&b.type_count);
        b.members = CsBclMembers(&b.member_count);
        return b;
    }();
    return index;
}

// --- ResolvedType --------------------------------------------------------------------------------

std::string ResolvedType::FullName() const {
    if (bcl) return ParseTypeName(bcl->name).name;
    if (source) return source->FullName();
    return name.name;
}

std::string ResolvedType::Kind() const {
    if (bcl) return bcl->kind;
    if (source) return source->kind;
    return "";
}

// --- Universe ------------------------------------------------------------------------------------

namespace {

/** @brief The workspace's declarations as source tables. */
std::shared_ptr<const SourceTables> ProjectTables(const CsProject &project) {
    const auto* store = project.storage.get();
    const size_t version = cs_lsp_project_store_version(store);
    if (project.cache && project.cache_version == version) {
        return std::static_pointer_cast<const SourceTables>(project.cache);
    }
    SourceIndex idx;
    for (size_t i = 0; i < cs_lsp_project_store_count(store); ++i) {
        const auto file = cs_lsp_project_store_file(store, i);
        ProjectDeclarations(*file.declarations, {file.path.ptr, file.path.len}, &idx);
    }
    auto tables = std::make_shared<SourceTables>();
    tables->Load(idx);
    project.cache = tables;
    project.cache_version = version;
    return tables;
}

}  // namespace

Universe::Universe(const SourceIndex *current, const CsProject *project) {
    if (current) {
        auto tables = std::make_shared<SourceTables>();
        tables->Load(*current);
        layers_.push_back(tables);
    }
    if (project) layers_.push_back(ProjectTables(*project));
}

void SourceTables::Load(const SourceIndex &idx) {
    for (const SourceType &type : idx.types) {
        cs_lsp_source_add_type(index.get(), View(type.name), type.type_params.size(), View(type.ns), View(type.owner), types.size());
        types.push_back(type);
    }
    for (const SourceMember &member : idx.members) {
        cs_lsp_source_add_member(index.get(), View(member.owner_full), members.size(), member.is_extension);
        members.push_back(member);
    }
}

namespace {

void BindTypeArguments(ResolvedType& type) {
    const size_t count = type.source ? type.source->type_params.size() : 0;
    cs_lsp_bind_type_arguments(type.bcl ? type.bcl->name : nullptr, count, type.name.args.size(), &type,
        [](const void* data, size_t index) {
            return View(static_cast<const ResolvedType*>(data)->source->type_params[index]);
        },
        [](void* data, StrView name, size_t index) {
            auto& value = *static_cast<ResolvedType*>(data);
            const auto& arg = value.name.args[index];
            if (!value.bcl || !arg.Empty()) value.subst[String(name)] = arg;
        });
}

ResolvedType FromBcl(size_t index, const TypeName &ref) {
    ResolvedType type;
    type.bcl = &Bcl().types[index];
    type.name = ref;
    BindTypeArguments(type);
    return type;
}

ResolvedType FromSource(const SourceType &source, const TypeName &ref) {
    ResolvedType type;
    type.source = &source;
    type.name = ref;
    BindTypeArguments(type);
    return type;
}

}  // namespace

ResolvedType Universe::Resolve(const TypeName &t0, const std::vector<std::string> &usings, const std::string &ns,
                               const std::vector<std::string> &enclosing) const {
    ResolvedType none;
    none.name = t0;
    if (t0.IsArray()) {
        // Arrays: System.Array's members (and IEnumerable<T> for LINQ through the element type).
        TypeName arr;
        arr.name = "System.Array";
        size_t index = cs_bcl_type_by_full_name(SV_LIT("System.Array"));
        if (index == SV_NPOS) return none;
        ResolvedType r = FromBcl(index, arr);
        r.name = t0;
        TypeName elem = t0;
        elem.ranks.erase(elem.ranks.begin());
        r.subst["T"] = elem;  // for the IEnumerable<T> the array implements
        return r;
    }
    if (!t0.tuple.empty()) {
        TypeName vt;
        Str name = STR_INIT;
        const std::unique_ptr<Str, decltype(&str_free)> owner(&name, str_free);
        cs_lsp_tuple_metadata_name(t0.tuple.size(), &name);
        vt.name = String(str_view(&name));
        vt.args = t0.tuple;
        ResolvedType r = Resolve(vt, usings, ns, enclosing);
        r.name = t0;
        return r;
    }
    TypeName t = t0;
    if (t.nullable) {
        // int? is Nullable<int>; a reference type's ? changes nothing here.
        t.nullable = false;
        std::string full = KeywordTypeFullName(t.name);
        if (cs_lsp_supports_nullable_value(View(full))) {
            TypeName nt;
            nt.name = "System.Nullable`1";
            nt.args.push_back(t);
            ResolvedType r = Resolve(nt, usings, ns, enclosing);
            r.name = t0;
            return r;
        }
    }
    std::vector<StrView> imports;
    imports.reserve(usings.size());
    for (const auto& item : usings) imports.push_back(View(item));
    std::vector<StrView> owners;
    owners.reserve(enclosing.size());
    for (const auto& item : enclosing) owners.push_back(View(item));
    const auto match = cs_lsp_resolve_indexed_type(View(t.name), View(ns), imports.data(), imports.size(),
        owners.data(), owners.size(), &layers_, layers_.size(),
        [](const void* data, size_t index) -> const CsLspSourceTables* {
            return (*static_cast<const decltype(layers_)*>(data))[index]->index.get();
        },
        [](const void* data, size_t layer, size_t index) {
            const auto& source = (*static_cast<const decltype(layers_)*>(data))[layer]->types[index];
            return CsLspSourceTypeCandidate{View(source.name), View(source.ns), View(source.owner),
                                             source.type_params.size(), &source};
        });
    if (match.source_type) return FromSource(*static_cast<const SourceType*>(match.source_type), t);
    if (match.bcl_type != SV_NPOS) return FromBcl(match.bcl_type, t);
    return none;
}

std::vector<ResolvedType> Universe::Bases(const ResolvedType &t) const {
    std::vector<ResolvedType> out;
    if (t.bcl) {
        struct BasesRun {
            std::vector<ResolvedType>& output;
            const std::map<std::string, TypeName>& substitutions;
        } run{out, t.subst};
        cs_lsp_bcl_bases(sv_from_cstr(t.bcl->kind), sv_from_cstr(t.bcl->base),
                         sv_from_cstr(t.bcl->interfaces), t.name.IsArray(),
            [](void* data, StrView text) {
                auto& result = *static_cast<BasesRun*>(data);
                TypeName name = Substitute(ParseTypeName(String(text)), result.substitutions);
                const size_t index = cs_bcl_type_by_full_name(View(name.name));
                if (index != SV_NPOS) result.output.push_back(FromBcl(index, name));
            }, &run);
    } else if (t.source) {
        std::vector<std::string> enclosing;
        if (!t.source->owner.empty()) enclosing.push_back(t.source->owner);
        enclosing.push_back(t.source->name);
        bool hasClassBase = false;
        for (const std::string &bs : t.source->bases) {
            TypeName n = Substitute(ParseTypeName(bs), t.subst);
            ResolvedType r = Resolve(n, {"System", "System.Collections.Generic"}, t.source->ns, enclosing);
            if (r.Known()) {
                if (r.Kind() != "interface") hasClassBase = true;
                out.push_back(r);
            }
        }
        if (const char* base = cs_lsp_source_fallback_base(View(t.source->kind), hasClassBase)) {
            const size_t index = cs_bcl_type_by_full_name(sv_from_cstr(base));
            TypeName fallback;
            fallback.name = base;
            if (index != SV_NPOS) out.push_back(FromBcl(index, fallback));
        }
    }
    return out;
}

namespace {

std::string BclKindName(uint8_t kind) {
    switch (kind) {
    case kCsBclMethod:
        return "method";
    case kCsBclConstructor:
        return "constructor";
    case kCsBclProperty:
        return "property";
    case kCsBclField:
        return "field";
    case kCsBclEvent:
        return "event";
    case kCsBclEnumMember:
        return "enum member";
    case kCsBclIndexer:
        return "indexer";
    default:
        return "method";
    }
}

MemberInfo FromBclMember(const CsBclMember &m, const ResolvedType &owner) {
    MemberInfo mi;
    mi.bcl = &m;
    mi.name = m.name;
    mi.kind = BclKindName(m.kind);
    if (m.kind == kCsBclField && (m.flags & kCsBclConst)) mi.kind = "const";
    mi.type = Substitute(ParseTypeName(m.type), owner.subst);
    mi.signature = m.signature;
    mi.params = m.params;
    mi.doc = m.doc;
    mi.owner = ShowType(ParseTypeName(m.owner));
    mi.is_static = (m.flags & kCsBclStatic) != 0;
    mi.is_extension = (m.flags & kCsBclExtension) != 0;
    return mi;
}

MemberInfo FromSourceMember(const SourceMember &m, const ResolvedType &owner) {
    MemberInfo mi;
    mi.source = &m;
    mi.name = m.name;
    mi.kind = m.kind;
    mi.type = Substitute(ParseTypeName(m.type), owner.subst);
    mi.signature = m.signature;
    mi.params = m.params;
    mi.doc = m.doc;
    mi.owner = owner.source ? owner.source->name : "";
    mi.is_static = m.is_static;
    mi.is_extension = m.is_extension;
    return mi;
}

template <typename Visit>
bool WalkTypeBases(const Universe& universe, const ResolvedType& type, bool inherited, Visit visit, bool deduplicate = true) {
    struct Walk {
        const Universe& universe;
        std::vector<ResolvedType> queued;
        Visit& visit;
    } walk{universe, {type}, visit};
    static const CsLspTypeWalkOps ops{
        [](const void* data, size_t index, Str* output) {
            const auto& state = *static_cast<const Walk*>(data);
            const auto name = state.queued[index].FullName();
            str_append(output, View(name));
        },
        [](void* data, size_t index) {
            auto& state = *static_cast<Walk*>(data);
            return state.visit(state.queued[index], index != 0);
        },
        [](void* data, size_t index) {
            auto& state = *static_cast<Walk*>(data);
            auto bases = state.universe.Bases(state.queued[index]);
            for (auto& base : bases) state.queued.push_back(std::move(base));
            return state.queued.size();
        },
    };
    auto traversal = ops;
    if (!deduplicate) traversal.name = nullptr;
    return cs_lsp_walk_type_bases(&traversal, &walk, inherited);
}

}  // namespace

std::vector<MemberInfo> Universe::Members(const ResolvedType &t, const std::string &name, bool include_inherited) const {
    std::vector<MemberInfo> out;
    const std::unique_ptr<CsLspMemberSearch, decltype(&cs_lsp_member_search_free)> search(
        cs_lsp_member_search_create(View(name)), cs_lsp_member_search_free);
    struct Projection {
        const decltype(layers_)& layers;
        const ResolvedType& owner;
        std::vector<MemberInfo>& output;
    };
    static const CsLspMemberSearchOps ops{
        [](const void* data, size_t index) -> const CsLspSourceTables* {
            return static_cast<const Projection*>(data)->layers[index]->index.get();
        },
        [](const void* data, size_t layer, size_t index) {
            const auto& member = static_cast<const Projection*>(data)->layers[layer]->members[index];
            return CsLspSourceMemberView{View(member.name), View(member.kind), View(member.signature)};
        },
        [](void* data, size_t layer, size_t index) {
            auto& input = *static_cast<Projection*>(data);
            if (layer == SV_NPOS) {
                input.output.push_back(FromBclMember(Bcl().members[index], input.owner));
            } else {
                input.output.push_back(FromSourceMember(input.layers[layer]->members[index], input.owner));
            }
        },
    };
    WalkTypeBases(*this, t, include_inherited, [&](const ResolvedType& cur, bool inherited) {
        Projection projection{layers_, cur, out};
        if (cur.bcl) {
            cs_lsp_member_search_type(search.get(), sv_from_cstr(cur.bcl->name), true, inherited,
                                      layers_.size(), &ops, &projection);
        } else if (cur.source) {
            const auto owner = cur.source->FullName();
            cs_lsp_member_search_type(search.get(), View(owner), false, inherited, layers_.size(), &ops, &projection);
        }
        return false;
    });
    return out;
}

namespace {

bool MatchesThis(const Universe &u, const ResolvedType &t, StrView receiver, StrView signature, StrView method,
                 std::map<std::string, TypeName>& substitutions) {
    CsLspTypeName type{};
    const std::unique_ptr<CsLspTypeName, decltype(&cs_lsp_free_type_name)> owner(&type, cs_lsp_free_type_name);
    cs_lsp_parse_type_name(receiver, &type);
    const auto action = cs_lsp_extension_match_kind(&type, signature, method, t.name.IsArray());
    switch (action) {
    case CS_LSP_EXTENSION_NO_MATCH:
        return false;
    case CS_LSP_EXTENSION_ARRAY:
        return true;
    case CS_LSP_EXTENSION_BIND_RECEIVER:
    case CS_LSP_EXTENSION_BIND_ELEMENT: {
        TypeName actual = t.name;
        if (action == CS_LSP_EXTENSION_BIND_ELEMENT) actual.ranks.erase(actual.ranks.begin());
        substitutions[String(cs_lsp_keyword_type_full_name(str_view(&type.name)))] = std::move(actual);
        return true;
    }
    case CS_LSP_EXTENSION_SEARCH_BASES:
        return WalkTypeBases(u, t, true, [&](const ResolvedType& current, bool) {
            struct Match {
                const ResolvedType& type;
                std::map<std::string, TypeName>& substitutions;
            } match{current, substitutions};
            const auto full = current.FullName();
            return cs_lsp_extension_match_base(&type, View(full), current.bcl ? current.bcl->name : nullptr,
                current.source ? current.source->type_params.size() : 0, &match,
                [](const void* data, size_t index) {
                    return View(static_cast<const Match*>(data)->type.source->type_params[index]);
                },
                [](void* data, StrView source, StrView target) {
                    auto& state = *static_cast<Match*>(data);
                    const auto value = state.type.subst.find(String(source));
                    if (value != state.type.subst.end() && !value->second.Empty())
                        state.substitutions[String(target)] = value->second;
                });
        });
    }
    return false;
}

}  // namespace

std::vector<MemberInfo> Universe::Extensions(const ResolvedType &t, const std::string &name,
                                             const std::vector<std::string> &usings) const {
    std::vector<MemberInfo> out;
    if (!t.Known() || t.is_static_ref) return out;
    std::vector<StrView> imports;
    imports.reserve(usings.size());
    for (const auto& name_space : usings) imports.push_back(View(name_space));
    struct Projection {
        const Universe& universe;
        const decltype(layers_)& layers;
        const ResolvedType& receiver;
        std::vector<MemberInfo>& output;
    } projection{*this, layers_, t, out};
    static const CsLspExtensionSearchOps ops{
        [](const void* data, size_t layer) -> const CsLspSourceTables* {
            return static_cast<const Projection*>(data)->layers[layer]->index.get();
        },
        [](const void* data, size_t layer, size_t index, StrView* name, StrView* parameters) {
            const auto& member = static_cast<const Projection*>(data)->layers[layer]->members[index];
            *name = View(member.name);
            *parameters = View(member.params);
        },
        [](void* data, size_t layer, size_t index, StrView receiver) {
            auto& input = *static_cast<Projection*>(data);
            ResolvedType owner;
            if (layer == SV_NPOS) {
                const auto& member = Bcl().members[index];
                if (MatchesThis(input.universe, input.receiver, receiver, View(member.signature), View(member.name),
                                owner.subst))
                    input.output.push_back(FromBclMember(member, owner));
            } else {
                const auto& member = input.layers[layer]->members[index];
                if (MatchesThis(input.universe, input.receiver, receiver, View(member.signature), View(member.name),
                                owner.subst))
                    input.output.push_back(FromSourceMember(member, owner));
            }
        },
    };
    cs_lsp_extension_candidates(View(name), imports.data(), imports.size(), layers_.size(), &ops, &projection);
    return out;
}

std::vector<ResolvedType> Universe::VisibleTypes(const std::vector<std::string> &usings, const std::string &ns) const {
    std::vector<ResolvedType> out;
    std::vector<StrView> imports;
    imports.reserve(usings.size());
    for (const auto& name : usings) imports.push_back(View(name));
    StrList namespaces = STRLIST_INIT;
    const std::unique_ptr<StrList, decltype(&strlist_free)> owner(&namespaces, strlist_free);
    cs_lsp_visible_namespaces(View(ns), imports.data(), imports.size(), &namespaces);
    for (size_t i = 0; i < namespaces.len; ++i) {
        for (ResolvedType& type : TypesIn(String(str_view(&namespaces.items[i])))) out.push_back(type);
    }
    return out;
}

std::vector<ResolvedType> Universe::TypesIn(const std::string &ns) const {
    std::vector<ResolvedType> out;
    struct Projection {
        const decltype(layers_)& layers;
        std::vector<ResolvedType>& output;
    } projection{layers_, out};
    cs_lsp_namespace_types(View(ns), &layers_, layers_.size(),
        [](const void* data, size_t index) -> const CsLspSourceTables* {
            return (*static_cast<const decltype(layers_)*>(data))[index]->index.get();
        },
        [](void* data, size_t layer, size_t index) {
            auto& input = *static_cast<Projection*>(data);
            TypeName ref;
            if (layer == SV_NPOS) {
                ref.name = String(cs_bcl_normalized_type_name(index));
                input.output.push_back(FromBcl(index, ref));
            } else {
                const auto& source = input.layers[layer]->types[index];
                ref.name = source.name;
                input.output.push_back(FromSource(source, ref));
            }
        }, &projection);
    return out;
}

bool Universe::IsNamespace(const std::string &ns) const {
    if (cs_bcl_namespace_exists(View(ns))) return true;
    for (const auto &layer : layers_) {
        if (cs_lsp_source_has_namespace(layer->index.get(), View(ns))) return true;
    }
    return false;
}

std::vector<std::string> Universe::ChildNamespaces(const std::string &ns) const {
    StrList names{};
    const std::unique_ptr<StrList, decltype(&strlist_free)> owner(&names, strlist_free);
    cs_lsp_child_namespaces(View(ns), &layers_, layers_.size(), [](const void* data, size_t index) -> const CsLspSourceTables* {
        return static_cast<const decltype(layers_)*>(data)->at(index)->index.get();
    }, &names);
    std::vector<std::string> out;
    out.reserve(names.len);
    for (size_t i = 0; i < names.len; ++i) out.push_back(String(str_view(&names.items[i])));
    return out;
}

// --- Model: the types of expressions ---------------------------------------------------------------

namespace {

ResolvedType Unknown() { return ResolvedType(); }

}  // namespace

ResolvedType Model::ResolveTypeText(const std::string &text, const SyntaxNode *context) const {
    Context ctx = ContextAt(doc, context);
    TypeName t = ParseTypeName(text);
    return universe.Resolve(t, ctx.usings, ctx.ns, ctx.enclosing);
}

ResolvedType Model::ResolveTypeNode(const SyntaxNode *type) const {
    if (!type) return Unknown();
    std::string text = doc.Text(type);
    if (text == "var") return Unknown();
    return ResolveTypeText(text, type);
}

ResolvedType Model::TypeOfSymbol(int symbol, int depth) const {
    if (symbol < 0 || depth > 12) return Unknown();
    const auto s = binding.Symbol(static_cast<size_t>(symbol));
    const auto row = binding.Row(static_cast<size_t>(symbol));
    const auto source = doc.tree->Text16();
    const auto action = cs_lsp_classify_local(&row.declaration, {source.data(), source.size()});
    if (action == CS_LSP_LOCAL_INFER_DECLARED) return ResolveTypeNode(s.type);
    if (action == CS_LSP_LOCAL_INFER_COLLECTION) {
        // foreach (var x in xs): the element type of xs.
        ResolvedType coll = TypeOf(s.init, depth + 1);
        if (coll.name.IsArray()) {
            TypeName e = coll.name;
            e.ranks.erase(e.ranks.begin());
            return ResolveTypeText(ShowType(e), s.init);
        }
        if (coll.Known()) {
            ResolvedType element;
            WalkTypeBases(universe, coll, true, [&](const ResolvedType& collection_base, bool) {
                const auto full = collection_base.FullName();
                const char* parameter = cs_lsp_foreach_type_parameter(View(full));
                if (!parameter) return false;
                const auto argument = collection_base.subst.find(parameter);
                if (argument == collection_base.subst.end()) return false;
                Context scope = ContextAt(doc, s.init);
                element = universe.Resolve(argument->second, scope.usings, scope.ns, scope.enclosing);
                return true;
            }, false);
            return element;
        }
        return Unknown();
    }
    if (action == CS_LSP_LOCAL_INFER_INITIALIZER) return TypeOf(s.init, depth + 1);
    if (action == CS_LSP_LOCAL_INFER_EXCEPTION) return ResolveTypeText("System.Exception", s.decl);
    return Unknown();
}

std::vector<MemberInfo> Model::EnclosingMembers(const SyntaxNode *node, const std::string &name) const {
    std::vector<MemberInfo> out;
    Context ctx = ContextAt(doc, node);
    struct Search {
        const Universe& universe;
        const Context& scope;
        const std::string& name;
        std::vector<MemberInfo>& output;
    } search{universe, ctx, name, out};
    if (cs_lsp_find_enclosing(ctx.enclosing.size(), &search, [](void* data, size_t index) {
            auto& input = *static_cast<Search*>(data);
            const auto& scope = input.scope;
            TypeName type;
            type.name = scope.enclosing[index];
            const std::vector<std::string> outer(scope.enclosing.data(), scope.enclosing.data() + index);
            ResolvedType resolved = input.universe.Resolve(type, scope.usings, scope.ns, outer);
            if (resolved.Known()) input.output = input.universe.Members(resolved, input.name);
            return !input.output.empty();
        })) return out;
    // Top-level statements' local functions.
    if (ctx.enclosing.empty()) {
        for (const auto &layer : universe.Layers()) {
            const auto matches = cs_lsp_source_find_members(layer->index.get(), SV_LIT("Program"));
            for (size_t i = 0; i < matches.length; ++i) {
                const SourceMember &m = layer->members[matches.items[i]];
                if (!name.empty() && m.name != name) continue;
                MemberInfo mi;
                mi.source = &m;
                mi.name = m.name;
                mi.kind = m.kind;
                mi.type = ParseTypeName(m.type);
                mi.signature = m.signature;
                mi.params = m.params;
                mi.doc = m.doc;
                out.push_back(mi);
            }
        }
    }
    return out;
}

std::vector<MemberInfo> Model::MembersOf(const ResolvedType &receiver, const std::string &name,
                                         const SyntaxNode *context) const {
    std::vector<MemberInfo> out;
    if (!receiver.Known()) return out;
    for (MemberInfo &m : universe.Members(receiver, name)) {
        if (!cs_lsp_member_accessible(View(m.kind), m.is_static, receiver.is_static_ref,
                                       m.bcl && (m.bcl->flags & kCsBclProtected), context)) continue;
        out.push_back(m);
    }
    if (!receiver.is_static_ref) {
        Context ctx = ContextAt(doc, context);
        for (MemberInfo &m : universe.Extensions(receiver, name, ctx.usings)) out.push_back(m);
    }
    return out;
}

ResolvedType Model::TypeOf(const SyntaxNode *expression, int depth) const {
    struct Evaluation {
        const Model& model;
        const SyntaxNode* node;
        ResolvedType values[2];
        std::vector<MemberInfo> members;

        ResolvedType Resolve(const TypeName& type) const {
            Context scope = ContextAt(model.doc, node);
            return model.universe.Resolve(type, scope.usings, scope.ns, scope.enclosing);
        }
    } evaluation{*this, expression, {}, {}};
    static const CsLspExpressionOps ops{
        [](void* data, const SyntaxNode* node, int level, size_t slot) {
            auto& run = *static_cast<Evaluation*>(data);
            run.values[slot] = run.model.TypeOf(node, level);
        },
        [](void* data, const SyntaxNode* node) {
            auto& run = *static_cast<Evaluation*>(data);
            run.values[0] = run.model.ResolveTypeNode(node);
        },
        [](void* data, int symbol, int level) {
            auto& run = *static_cast<Evaluation*>(data);
            run.values[0] = run.model.TypeOfSymbol(symbol, level);
        },
        [](void* data, StrView text, bool use_expression) {
            auto& run = *static_cast<Evaluation*>(data);
            run.values[0] = run.model.ResolveTypeText(use_expression ? run.model.doc.Text(run.node) : String(text), run.node);
        },
        [](void* data, bool base) {
            auto& run = *static_cast<Evaluation*>(data);
            Context scope = ContextAt(run.model.doc, run.node);
            if (scope.enclosing.empty()) return;
            TypeName type;
            type.name = std::move(scope.enclosing.back());
            scope.enclosing.pop_back();
            auto enclosing = run.model.universe.Resolve(type, scope.usings, scope.ns, scope.enclosing);
            if (base && enclosing.Known()) {
                for (auto& candidate : run.model.universe.Bases(enclosing)) {
                    if (candidate.Kind() != "interface") {
                        run.values[0] = std::move(candidate);
                        return;
                    }
                }
            }
            run.values[0] = std::move(enclosing);
        },
        [](const void* data, size_t slot) {
            const auto& value = static_cast<const Evaluation*>(data)->values[slot];
            return CsLspInferenceValue{value.Known(), value.is_static_ref, value.name.IsArray(), View(value.ns)};
        },
        [](const void* data, size_t slot, Str* output) {
            str_append(output, View(static_cast<const Evaluation*>(data)->values[slot].FullName()));
        },
        [](void* data) { static_cast<Evaluation*>(data)->values[0].is_static_ref = true; },
        [](const void* data, StrView name) {
            return static_cast<const Evaluation*>(data)->model.universe.IsNamespace(String(name));
        },
        [](void* data, StrView name) {
            auto& result = static_cast<Evaluation*>(data)->values[0];
            result = {};
            result.ns = String(name);
        },
        [](void* data, size_t slot, const char* parameter) {
            auto& run = *static_cast<Evaluation*>(data);
            const auto& substitutions = run.values[slot].subst;
            const auto argument = substitutions.find(parameter);
            if (argument == substitutions.end()) return false;
            run.values[0] = run.Resolve(argument->second);
            return true;
        },
        [](void* data) {
            auto& run = *static_cast<Evaluation*>(data);
            auto element = run.values[1].name;
            element.ranks.erase(element.ranks.begin());
            run.values[0] = run.Resolve(element);
        },
        [](void* data, CsLspInferenceMembers mode, StrView name) {
            auto& run = *static_cast<Evaluation*>(data);
            switch (mode) {
            case CS_LSP_INFER_ENCLOSING_MEMBERS:
                run.members = run.model.EnclosingMembers(run.node, String(name));
                break;
            case CS_LSP_INFER_ACCESSIBLE_MEMBERS:
                run.members = run.model.MembersOf(run.values[1], String(name), run.node);
                break;
            case CS_LSP_INFER_ALL_MEMBERS:
                run.members = run.model.universe.Members(run.values[1], "");
                break;
            }
            return run.members.size();
        },
        [](const void* data, size_t index) {
            const auto& member = static_cast<const Evaluation*>(data)->members[index];
            return CsLspMethodCandidate{View(member.kind), View(member.params), member.is_extension};
        },
        [](void* data, size_t index) {
            auto& run = *static_cast<Evaluation*>(data);
            run.values[0] = run.Resolve(run.members[index].type);
        },
    };
    const size_t selected = cs_lsp_infer_expression(expression, depth, binding.records.get(), &ops, &evaluation);
    return selected == SV_NPOS ? Unknown() : std::move(evaluation.values[selected]);
}

}  // namespace cslsp
