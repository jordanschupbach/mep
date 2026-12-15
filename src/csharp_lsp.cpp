// The features of mep's own C# language server over the analysis
// (csharp_lsp_analysis.h): the project index, completion, hover, signature
// help, outline, folds, definition, references, rename. See csharp_lsp.h.
#include "csharp_lsp.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <set>

#include "csharp_lsp_project.h"
#include "csharp_lsp_analysis.h"
#include "csharp_lsp_folds.h"
#include "csharp_lsp_edits.h"
#include "csharp_lsp_symbols.h"
#include "csharp_lsp_signatures.h"
#include "csharp_lsp_features.h"

using namespace cslsp;
using csharp::GreenNode;
using csharp::SyntaxTrivia;

namespace {

/** @brief Everything one request needs about one file. */
struct Analysis {
    Doc doc;
    SourceIndex current;
    Binding binding;
    Universe universe;
    Model model;
    Analysis(Doc document, const CsProject *project)
        : doc(std::move(document)), binding(BindAndIndex(doc, &current)), universe(&current, project),
          model(doc, binding, universe, current) {}
};

StrView TextView(std::string_view text) { return sv_make(text.data(), text.size()); }

struct FeatureText {
    Str text = STR_INIT;
    ~FeatureText() { str_free(&text); }
    std::string String() const { return {str_cstr(&text), text.len}; }
};

std::string MemberDisplay(const MemberInfo &m) {
    if (!m.signature.empty()) return m.signature;
    return ShowType(m.type) + " " + m.name + m.params;
}


/** @brief A local's type as a reader sees it ("int", "List<string>", or "var" when not visible). */
std::string LocalTypeText(const Analysis &a, int sym) {
    const auto s = a.binding.Symbol(static_cast<size_t>(sym));
    if (s.kind == SymKind::LocalFunction) {
        return s.decl ? DeclHeader(a.doc, s.decl) : std::string(s.name);
    }
    if (s.type && a.doc.Text(s.type) != "var") return a.doc.Text(s.type);
    ResolvedType t = a.model.TypeOfSymbol(sym);
    if (t.Known()) return ShowType(t.name.Empty() ? ParseTypeName(t.FullName()) : t.name);
    return s.type ? "var" : "";
}

}  // namespace

// --- Project ----------------------------------------------------------------------------------------

extern "C" void* cs_lsp_project_create(void) { return new CsProject; }

extern "C" void cs_lsp_project_free(void* project) { delete static_cast<CsProject*>(project); }

extern "C" CsLspProject* cs_lsp_project_storage(void* project) {
    return static_cast<CsProject*>(project)->storage.get();
}

void CsProjectAddFile(CsProject *project, const std::string &path, const std::vector<std::string> &lines) {
    Doc doc(lines);
    cs_lsp_project_store_update(project->storage.get(), TextView(path), &doc.tree->ParsedTree());
}

// --- Completion ----------------------------------------------------------------------------------------

static CsLspCompletion* Complete(const Analysis& analysis, StrView text, int line, int col) {
    struct Query {
        const Analysis& analysis;
        ResolvedType receiver;
        std::string static_name;
    } query{analysis, {}, {}};
    static const CsLspCompletionOps ops{
        [](void* data, const SyntaxNode* node) {
            auto& input = *static_cast<Query*>(data);
            input.receiver = input.analysis.model.TypeOf(node);
            if (input.receiver.is_static_ref) input.static_name = input.receiver.FullName();
            return CsLspCompletionReceiver{TextView(input.receiver.ns), TextView(input.static_name),
                                           input.receiver.Known(), input.receiver.is_static_ref};
        },
        [](void* data, CsLspCompletion* completion, const SyntaxNode* node, bool qualified) {
            auto& input = *static_cast<Query*>(data);
            const auto& model = input.analysis.model;
            struct Members {
                std::vector<MemberInfo> values;
                mutable std::string display;
            } members{qualified ? model.MembersOf(input.receiver, "", node) : model.EnclosingMembers(node, ""), {}};
            cs_lsp_completion_members(completion, members.values.size(), &members,
                [](const void* rows, size_t index) {
                    return TextView(static_cast<const Members*>(rows)->values[index].name);
                },
                [](const void* rows, size_t index) {
                    const auto& group = *static_cast<const Members*>(rows);
                    const auto& member = group.values[index];
                    group.display = MemberDisplay(member);
                    return CsLspMemberDisplay{TextView(member.name), TextView(member.kind), TextView(group.display),
                                              TextView(member.doc), member.is_extension};
                });
        },
        [](void* data, CsLspCompletion* completion, const SyntaxNode* node, StrView ns, CsLspCompletionType kind) {
            const auto& source = static_cast<const Query*>(data)->analysis;
            std::vector<ResolvedType> types;
            if (kind == CS_LSP_COMPLETION_VISIBLE_TYPE) {
                const Context context = ContextAt(source.doc, node);
                types = source.universe.VisibleTypes(context.usings, context.ns);
            } else {
                types = source.universe.TypesIn(std::string(ns.ptr, ns.len));
            }
            for (const auto& type : types) {
                const std::string display = ShowType(ParseTypeName(type.FullName()));
                cs_lsp_completion_type(completion, kind, TextView(display), TextView(type.Kind()),
                    TextView(type.bcl ? type.bcl->signature : (type.source ? type.source->signature : "")),
                    TextView(type.bcl ? type.bcl->doc : (type.source ? type.source->doc : "")));
            }
        },
        [](void* data, CsLspCompletion* completion, StrView parent) {
            const auto& universe = static_cast<const Query*>(data)->analysis.universe;
            for (const auto& name : universe.ChildNamespaces(std::string(parent.ptr, parent.len)))
                cs_lsp_completion_namespace(completion, parent, TextView(name));
        },
        [](void* data, int symbol, Str* output) {
            str_append(output, TextView(LocalTypeText(static_cast<const Query*>(data)->analysis, symbol)));
        },
    };
    return cs_lsp_completions_at(&analysis.doc.tree->ParsedTree(), analysis.binding.records.get(), text,
                                 line, col, &ops, &query);
}

extern "C" CsLspCompletion* cs_lsp_feature_completion(const void* project, const StrList* lines, int line, int column) {
    Analysis analysis(Doc(lines), static_cast<const CsProject*>(project));
    StrView text = lines && line >= 0 && static_cast<size_t>(line) < lines->len
        ? str_view(&lines->items[static_cast<size_t>(line)]) : SV_LIT("");
    return Complete(analysis, text, line, column);
}

std::vector<CsLspCompletionItem> CsLspCompletions(const std::vector<std::string>& lines, int line, int col,
                                                  const CsProject* project) {
    Analysis analysis(Doc(lines), project);
    const std::string_view text = line >= 0 && static_cast<size_t>(line) < lines.size()
        ? std::string_view(lines[static_cast<size_t>(line)]) : std::string_view();
    const std::unique_ptr<CsLspCompletion, decltype(&cs_lsp_completion_free)> completion(
        Complete(analysis, TextView(text), line, col), cs_lsp_completion_free);
    if (!completion) return {};
    std::vector<CsLspCompletionItem> items;
    const size_t count = cs_lsp_completion_count(completion.get());
    items.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& row = *cs_lsp_completion_at(completion.get(), i);
        CsLspCompletionItem item;
        item.label.assign(str_cstr(&row.label), row.label.len);
        item.insert_text = item.label;
        item.detail.assign(str_cstr(&row.detail), row.detail.len);
        item.documentation.assign(str_cstr(&row.documentation), row.documentation.len);
        item.sort_text.assign(str_cstr(&row.sort), row.sort.len);
        item.kind = static_cast<CsLspKind>(row.kind);
        item.replace_start = cs_lsp_completion_start(completion.get());
        item.replace_end = col;
        items.push_back(std::move(item));
    }
    return items;
}

// --- Hover ---------------------------------------------------------------------------------------

namespace {

void TypeHover(const ResolvedType &t, Str* output) {
    const std::string_view signature = t.bcl ? std::string_view(t.bcl->signature) :
        (t.source ? std::string_view(t.source->signature) : std::string_view());
    const std::string_view documentation = t.bcl ? std::string_view(t.bcl->doc) :
        (t.source ? std::string_view(t.source->doc) : std::string_view());
    const std::string full_name = t.bcl ? std::string(t.bcl->name) : (t.source ? t.source->FullName() : "");
    cs_lsp_hover_type(TextView(signature), TextView(full_name), TextView(documentation), t.bcl != nullptr, output);
}

void MembersHover(const std::vector<MemberInfo>& members, Str* output) {
    struct HoverMembers {
        const std::vector<MemberInfo>& values;
        mutable std::string display;
    } input{members, {}};
    cs_lsp_hover_members(members.size(), &input,
        [](const void* data, size_t index) {
            const auto& group = *static_cast<const HoverMembers*>(data);
            group.display = MemberDisplay(group.values[index]);
            return TextView(group.display);
        },
        [](const void* data, size_t index) {
            return TextView(static_cast<const HoverMembers*>(data)->values[index].doc);
        }, output);
}

/** @brief What a name token refers to, when it is not a local: members (via receiver or enclosing type), a type, a
 *         namespace. */
struct NameTarget {
    std::vector<MemberInfo> members;
    ResolvedType type;
    std::string ns;
    const SyntaxNode *decl = nullptr;  // a declaration in this file whose name this token is
};

NameTarget ResolveName(const Analysis &a, const SyntaxNode *tok) {
    NameTarget output;
    struct Lookup {
        const Analysis& analysis;
        NameTarget& output;
        ResolvedType receiver;
    } lookup{a, output, {}};

    static const CsLspNameResolveOps ops{
        [](void* data, const SyntaxNode* syntax) {
            auto& run = *static_cast<Lookup*>(data);
            run.receiver = run.analysis.model.TypeOf(syntax);
            return CsLspNameReceiver{TextView(run.receiver.ns), run.receiver.is_static_ref};
        },
        [](void* data, const SyntaxNode* syntax, StrView name, bool qualified) {
            auto& run = *static_cast<Lookup*>(data);
            const std::string member(name.ptr, name.len);
            run.output.members = qualified ? run.analysis.model.MembersOf(run.receiver, member, syntax) :
                                             run.analysis.model.EnclosingMembers(syntax, member);
            return !run.output.members.empty();
        },
        [](void* data, const SyntaxNode* syntax, StrView text) {
            auto& run = *static_cast<Lookup*>(data);
            ResolvedType resolved = run.analysis.model.ResolveTypeText(std::string(text.ptr, text.len), syntax);
            if (!resolved.Known()) return false;
            run.output.type = std::move(resolved);
            return true;
        },
        [](const void* data, StrView name) {
            return static_cast<const Lookup*>(data)->analysis.universe.IsNamespace(std::string(name.ptr, name.len));
        },
    };
    FeatureText namespace_name;
    const auto source = a.doc.tree->Text16();
    output.decl = cs_lsp_resolve_name_site(tok, {source.data(), source.size()}, &ops, &lookup, &namespace_name.text);
    output.ns = namespace_name.String();
    return output;
}

struct FeatureLookup {
    const Analysis& analysis;
    NameTarget target;
};

CsLspHoverTarget LookupFeatureTarget(void* data, const SyntaxNode* node) {
    auto& run = *static_cast<FeatureLookup*>(data);
    run.target = ResolveName(run.analysis, node);
    return {run.target.decl, run.target.members.size(), run.target.type.Known(), TextView(run.target.ns)};
}

}  // namespace

static bool HoverAt(const Analysis& analysis, int line, int col, CsSourceRange* range, Str* output) {
    FeatureLookup hover{analysis, {}};
    static const CsLspHoverOps ops{
        [](void* data, const SyntaxNode* node, Str* output) {
            const auto& run = *static_cast<const FeatureLookup*>(data);
            const auto type = run.analysis.model.ResolveTypeText(Doc::TokenValue(node), node);
            if (!type.Known()) return false;
            TypeHover(type, output);
            return true;
        },
        [](void* data, int symbol, Str* output) {
            str_append(output, TextView(LocalTypeText(static_cast<const FeatureLookup*>(data)->analysis, symbol)));
        },
        LookupFeatureTarget,
        [](void* data, Str* output) { TypeHover(static_cast<const FeatureLookup*>(data)->target.type, output); },
        [](void* data, Str* output) { MembersHover(static_cast<const FeatureLookup*>(data)->target.members, output); },
    };
    const auto* token = analysis.doc.TokenAt(line, col);
    return cs_lsp_hover_at(&analysis.doc.tree->ParsedTree(), token, analysis.binding.records.get(),
                           &ops, &hover, range, output);
}

extern "C" bool cs_lsp_feature_hover(const void* project, const StrList* lines, int line, int column,
                                      CsSourceRange* range, Str* text) {
    Analysis analysis(Doc(lines), static_cast<const CsProject*>(project));
    return HoverAt(analysis, line, column, range, text);
}

CsLspHoverInfo CsLspHover(const std::vector<std::string>& lines, int line, int col, const CsProject* project) {
    Analysis analysis(Doc(lines), project);
    FeatureText output;
    CsSourceRange range{};
    const bool found = HoverAt(analysis, line, col, &range, &output.text);
    return {found, output.String(), {range.start_line, range.start_col, range.end_line, range.end_col}};
}

// --- Signature help ------------------------------------------------------------------------------------

static void Signatures(const Analysis& a, int line, int col, CsLspSignatureRows* output) {
    struct Candidates {
        const Analysis& analysis;
        std::vector<MemberInfo> members;
        mutable std::string type;
    } candidates{a, {}, {}};
    static const CsLspSignatureQueryOps ops{
        [](void* data, CsLspCallPosition call, StrView name) {
            auto& input = *static_cast<Candidates*>(data);
            const auto& model = input.analysis.model;
            switch (call.kind) {
            case CS_LSP_CALL_MEMBER:
                input.members = model.MembersOf(model.TypeOf(call.receiver), std::string(name.ptr, name.len), call.target);
                break;
            case CS_LSP_CALL_NAME:
                input.members = model.EnclosingMembers(call.target, std::string(name.ptr, name.len));
                break;
            case CS_LSP_CALL_CONSTRUCTOR:
                input.members = input.analysis.universe.Members(model.ResolveTypeNode(call.target), "", false);
                break;
            case CS_LSP_CALL_INDEXER:
                input.members = input.analysis.universe.Members(model.TypeOf(call.receiver), "");
                break;
            case CS_LSP_CALL_NONE:
                break;
            }
            return input.members.size();
        },
        [](const void* data, size_t index) {
            const auto& input = *static_cast<const Candidates*>(data);
            const auto& member = input.members[index];
            if (member.kind == "method" || member.kind == "indexer") input.type = ShowType(member.type);
            else input.type.clear();
            return CsLspSignatureView{TextView(member.name), TextView(input.type), TextView(member.kind),
                                      TextView(member.params), TextView(member.doc), member.is_extension, member.bcl != nullptr};
        },
    };
    cs_lsp_signatures_at(&a.doc.tree->ParsedTree(), line, col, a.binding.records.get(), &ops, &candidates, output);
}

extern "C" void cs_lsp_feature_signatures(const void* project, const StrList* lines, int line, int column,
                                           CsLspSignatureRows* output) {
    Analysis analysis(Doc(lines), static_cast<const CsProject*>(project));
    Signatures(analysis, line, column, output);
}

CsLspSignatureHelp CsLspSignatures(const std::vector<std::string>& lines, int line, int col, const CsProject* project) {
    CsLspSignatureHelp help;
    Analysis analysis(Doc(lines), project);
    CsLspSignatureRows rows{};
    const std::unique_ptr<CsLspSignatureRows, decltype(&cs_lsp_free_signatures)> owner(&rows, cs_lsp_free_signatures);
    Signatures(analysis, line, col, &rows);
    if (!rows.len) return help;
    help.found = true;
    help.active_param = rows.active_parameter;
    help.active_signature = rows.active_signature;
    for (size_t i = 0; i < rows.len; ++i) {
        const auto& row = rows.items[i];
        CsLspSignature signature;
        signature.label.assign(str_cstr(&row.label), row.label.len);
        signature.documentation.assign(str_cstr(&row.documentation), row.documentation.len);
        for (size_t j = 0; j < row.parameters.len; ++j) {
            const Str& parameter = row.parameters.items[j];
            signature.params.emplace_back(str_cstr(&parameter), parameter.len);
        }
        help.signatures.push_back(std::move(signature));
    }
    return help;
}

// --- Symbols ---------------------------------------------------------------------------------------------

std::vector<CsLspSymbol> CsLspSymbols(const std::vector<std::string> &lines) {
    Doc doc(lines);
    CsLspSymbolRows rows{};
    const std::unique_ptr<CsLspSymbolRows, decltype(&cs_lsp_free_symbols)> owner(&rows, cs_lsp_free_symbols);
    const auto& source = doc.tree->Text16();
    cs_lsp_collect_symbols(&cs_lsp_symbol_ops, {source.data(), source.size()}, doc.tree->Root(), &rows);
    std::vector<CsLspSymbol> output;
    output.reserve(rows.len);
    for (size_t i = 0; i < rows.len; ++i) {
        const auto& row = rows.items[i];
        CsLspSymbol symbol;
        symbol.name.assign(str_cstr(&row.name), row.name.len);
        symbol.detail.assign(str_cstr(&row.detail), row.detail.len);
        symbol.kind = static_cast<CsLspSymbolKind>(row.kind);
        symbol.range = doc.RangeOf(row.range);
        symbol.sel_range = doc.RangeOf(row.selection);
        symbol.parent = row.parent;
        output.push_back(std::move(symbol));
    }
    return output;
}

// --- Folds -------------------------------------------------------------------------------------------------

std::vector<CsLspFold> CsLspFolds(const std::vector<std::string> &lines) {
    Doc doc(lines);
    CsLspFoldRecords records{};
    const std::unique_ptr<CsLspFoldRecords, decltype(&cs_lsp_free_folds)> owner(&records, cs_lsp_free_folds);
    cs_lsp_document_folds(&doc.tree->ParsedTree(), &lines, lines.size(),
        [](const void* context, size_t index) {
            return TextView((*static_cast<const std::vector<std::string>*>(context))[index]);
        }, &records);
    std::vector<CsLspFold> out;
    out.reserve(records.len);
    for (size_t i = 0; i < records.len; ++i) {
        const auto& fold = records.items[i];
        out.push_back({fold.start_line, fold.end_line, fold.kind});
    }
    return out;
}

// --- Navigation --------------------------------------------------------------------------------------------

static bool DefinitionAt(const Analysis& analysis, int line, int col, CsSourceRange* range, Str* path) {
    FeatureLookup lookup{analysis, {}};
    static const CsLspDefinitionOps ops{
        LookupFeatureTarget,
        [](const void* data, size_t index, CsLspDefinitionTarget* result) {
            const auto* source = static_cast<const FeatureLookup*>(data)->target.members[index].source;
            if (!source) return false;
            const auto& range = source->range;
            *result = {TextView(source->path), {range.start_line, range.start_col, range.end_line, range.end_col}};
            return true;
        },
        [](const void* data, CsLspDefinitionTarget* result) {
            const auto* source = static_cast<const FeatureLookup*>(data)->target.type.source;
            if (!source) return false;
            const auto& range = source->range;
            *result = {TextView(source->path), {range.start_line, range.start_col, range.end_line, range.end_col}};
            return true;
        },
    };
    CsLspDefinitionTarget result{};
    const auto* token = analysis.doc.TokenAt(line, col);
    if (!cs_lsp_definition_at(&analysis.doc.tree->ParsedTree(), token, analysis.binding.records.get(),
                              &ops, &lookup, &result)) return false;
    *range = result.range;
    str_append(path, result.path);
    return true;
}

extern "C" bool cs_lsp_feature_definition(const void* project, const StrList* lines, int line, int column,
                                           CsSourceRange* range, Str* path) {
    Analysis analysis(Doc(lines), static_cast<const CsProject*>(project));
    return DefinitionAt(analysis, line, column, range, path);
}

CsLspLocation CsLspDefinition(const std::vector<std::string>& lines, int line, int col, const CsProject* project) {
    Analysis analysis(Doc(lines), project);
    FeatureText path;
    CsSourceRange range{};
    if (!DefinitionAt(analysis, line, col, &range, &path.text)) return {};
    return {true, path.String(), {range.start_line, range.start_col, range.end_line, range.end_col}};
}

namespace {

/** @brief The tokens a rename / references request covers: a local's declaration and uses, or every identifier in
 *         the file spelling a name the file declares (a type or member). */
std::vector<CsLspReference> Occurrences(const Doc &doc, const SyntaxNode *token, bool *found, CsRange *target) {
    CsLspOccurrences rows{};
    const std::unique_ptr<CsLspOccurrences, decltype(&cs_lsp_occurrences_free)> owner(&rows, cs_lsp_occurrences_free);
    *found = cs_lsp_occurrences(&doc.tree->ParsedTree(), token, &rows);
    const auto range = [](CsSourceRange span) {
        return CsRange{span.start_line, span.start_col, span.end_line, span.end_col};
    };
    if (*found) *target = range(rows.target);
    std::vector<CsLspReference> output;
    output.reserve(rows.len);
    for (size_t i = 0; i < rows.len; ++i) {
        const auto& row = rows.items[i];
        output.push_back({range(row.range), row.declaration, row.write});
    }
    return output;
}

}  // namespace

std::vector<CsLspReference> CsLspReferences(const std::vector<std::string> &lines, int line, int col) {
    Doc doc(lines);
    bool found = false;
    CsRange target;
    return Occurrences(doc, doc.TokenAt(line, col), &found, &target);
}

CsLspRenameTarget CsLspPrepareRename(const std::vector<std::string> &lines, int line, int col) {
    CsLspRenameTarget t;
    Doc doc(lines);
    const SyntaxNode *tok = doc.TokenAt(line, col);
    bool found = false;
    CsRange target;
    Occurrences(doc, tok, &found, &target);
    if (!found) return t;
    t.found = true;
    t.range = target;
    t.placeholder = Doc::TokenValue(tok);
    return t;
}

std::vector<CsLspTextEdit> CsLspRename(const std::vector<std::string> &lines, int line, int col,
                                       const std::string &new_name, std::string *error) {
    std::vector<CsLspTextEdit> edits;
    if (!cs_lsp_valid_rename(sv_make(new_name.data(), new_name.size()))) {
        *error = "'" + new_name + "' is not a valid C# identifier";
        return edits;
    }
    Doc doc(lines);
    bool found = false;
    CsRange target;
    std::vector<CsLspReference> refs = Occurrences(doc, doc.TokenAt(line, col), &found, &target);
    if (!found) {
        *error = "Nothing to rename here";
        return edits;
    }
    for (const CsLspReference &r : refs) edits.push_back(CsLspTextEdit{r.range, new_name});
    return edits;
}

std::vector<CsLspTextEdit> CsLspFormat(const std::vector<std::string> &lines) {
    // The formatter `gf` runs, as one edit over the lines that changed.
    CsLspFormatEdit formatted{};
    const std::unique_ptr<Str, decltype(&str_free)> owner(&formatted.text, str_free);
    if (!cs_lsp_format_edit(&lines, lines.size(), [](const void* context, size_t index) {
            return TextView((*static_cast<const std::vector<std::string>*>(context))[index]);
        }, &formatted)) return {};
    CsLspTextEdit edit;
    edit.range.start_line = formatted.start_line;
    edit.range.end_line = formatted.end_line;
    edit.new_text.assign(str_cstr(&formatted.text), formatted.text.len);
    return {std::move(edit)};
}
