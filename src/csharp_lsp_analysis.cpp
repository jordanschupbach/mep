// The C# language server's model of a file: the document, binding of
// locals, the file's declarations and the context of a position. See
// csharp_lsp_analysis.h.
#include "csharp_lsp_analysis.h"
#include "csharp_lsp_type_name.h"
#include "csharp_lsp_doc_text.h"
#include "csharp_lsp_document.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>

namespace cslsp {

using csharp::GreenNode;
using csharp::SyntaxTrivia;

namespace {

struct DocString {
    Str value = STR_INIT;
    ~DocString() { str_free(&value); }
    std::string string() const { return {str_cstr(&value), value.len}; }
};

StrView DocTextView(const std::string& text) {
    return sv_make(text.data(), text.size());
}

}  // namespace

// --- Doc ---------------------------------------------------------------------------------

Doc::Doc(const std::vector<std::string>& lines)
    : Doc(&lines, lines.size(), [](const void* context, size_t index) {
        return DocTextView((*static_cast<const std::vector<std::string>*>(context))[index]);
    }) {}

Doc::Doc(const StrList* lines)
    : Doc(lines, lines ? lines->len : 0, [](const void* context, size_t index) {
        return str_view(&static_cast<const StrList*>(context)->items[index]);
    }) {}

Doc::Doc(const void* context, size_t count, StrView (*line)(const void*, size_t)) {
    DocString text;
    cs_lsp_doc_join_lines(context, count, line, &text.value);
    tree = SyntaxTree::Parse({str_cstr(&text.value), text.value.len});
}

CsRange Doc::RangeOf(TextSpan span) const {
    const auto range = cs_source_range(&tree->SourceIndex(), span.start, span.end);
    return {range.start_line, range.start_col, range.end_line, range.end_col};
}

std::string Doc::TokenValue(const SyntaxNode *token) {
    DocString output;
    cs_lsp_doc_token_value(token ? token->green : nullptr, &output.value);
    return output.string();
}

const SyntaxNode *Doc::TokenAt(int line, int col) const {
    const int pos = OffsetAt(line, col);
    const auto& entries = tree->TokenIndex();
    return static_cast<const SyntaxNode*>(cs_lsp_token_at(&cs_tree_token_reader, entries.data, entries.count, pos));
}

// --- Tree helpers --------------------------------------------------------------------------

bool IsTypeDeclKind(SyntaxKind kind) {
    return cs_lsp_type_declaration(static_cast<CsSyntaxKind>(kind));
}

bool HasModifier(const SyntaxNode *decl, SyntaxKind kind) {
    return cs_lsp_has_modifier(&cs_lsp_symbol_ops, decl, static_cast<CsSyntaxKind>(kind));
}

const SyntaxNode *DeclNameToken(const SyntaxNode *decl) {
    return static_cast<const SyntaxNode*>(cs_lsp_declaration_name(&cs_lsp_symbol_ops, decl));
}

std::string DocSummary(const Doc &doc, const SyntaxNode *decl) {
    DocString output;
    const auto& source = doc.tree->Text16();
    cs_lsp_doc_summary(&cs_lsp_documentation_ops, {source.data(), source.size()}, decl, &output.value);
    return output.string();
}

std::string DeclHeader(const Doc &doc, const SyntaxNode *decl) {
    DocString output;
    const auto& source = doc.tree->Text16();
    cs_lsp_declaration_signature(&cs_lsp_symbol_ops, {source.data(), source.size()}, decl, &output.value);
    return output.string();
}

// --- Binding -----------------------------------------------------------------------------------

LocalSymbolView Binding::Symbol(size_t index) const {
    const auto row = Row(index);
    const auto node = [](const void* ptr) { return static_cast<const SyntaxNode*>(ptr); };
    return {
        static_cast<SymKind>(row.declaration.kind), {row.name.ptr, row.name.len},
        node(row.declaration.name_token), node(row.declaration.declaration), node(row.declaration.type),
        node(row.declaration.initializer), node(row.declaration.scope),
    };
}

Binding Bind(const Doc &doc) {
    Binding binding;
    binding.records.reset(cs_lsp_bindings_create());
    cs_lsp_analyze_tree(&doc.tree->ParsedTree(), binding.records.get(), nullptr);
    return binding;
}

int SymbolAt(const Binding &binding, const SyntaxNode *token) {
    return cs_lsp_binding_find(binding.records.get(), token);
}

// --- Declarations -------------------------------------------------------------------------------

std::string SourceType::FullName() const {
    const CsLspSourceTypeCandidate type{sv_make(name.data(), name.size()), sv_make(ns.data(), ns.size()),
                                        sv_make(owner.data(), owner.size()), type_params.size(), this};
    Str full = STR_INIT;
    const std::unique_ptr<Str, decltype(&str_free)> storage(&full, str_free);
    cs_lsp_source_type_full_name(&type, &full);
    return {str_cstr(&full), full.len};
}

namespace {

std::vector<std::string> ProjectStrings(const StrList& list) {
    std::vector<std::string> output;
    output.reserve(list.len);
    for (size_t i = 0; i < list.len; ++i)
        output.emplace_back(str_cstr(&list.items[i]), list.items[i].len);
    return output;
}

std::string ProjectString(const Str& text) {
    return {str_cstr(&text), text.len};
}

}  // namespace

void ProjectDeclarations(const CsLspSourceRows& rows, const std::string& path, SourceIndex* out) {
    out->types.reserve(out->types.size() + rows.types.len);
    for (size_t i = 0; i < rows.types.len; ++i) {
        const auto& row = rows.types.items[i];
        SourceType type;
        type.ns = ProjectString(row.namespace_name);
        type.owner = ProjectString(row.owner);
        type.name = ProjectString(row.name);
        type.kind = row.kind;
        type.type_params = ProjectStrings(row.type_parameters);
        type.bases = ProjectStrings(row.bases);
        type.signature = ProjectString(row.signature);
        type.doc = ProjectString(row.documentation);
        type.path = path;
        type.range = {row.range.start_line, row.range.start_col, row.range.end_line, row.range.end_col};
        out->types.push_back(std::move(type));
    }
    out->members.reserve(out->members.size() + rows.members.len);
    for (size_t i = 0; i < rows.members.len; ++i) {
        const auto& row = rows.members.items[i];
        SourceMember member;
        member.owner_full = ProjectString(row.owner);
        member.kind = row.kind;
        member.name = ProjectString(row.name);
        member.type = ProjectString(row.type);
        member.params = ProjectString(row.parameters);
        member.signature = ProjectString(row.signature);
        member.doc = ProjectString(row.documentation);
        member.path = path;
        member.range = {row.range.start_line, row.range.start_col, row.range.end_line, row.range.end_col};
        member.is_static = row.is_static;
        member.is_extension = row.is_extension;
        out->members.push_back(std::move(member));
    }
}

Binding BindAndIndex(const Doc &doc, SourceIndex *out) {
    Binding binding;
    binding.records.reset(cs_lsp_bindings_create());
    CsLspSourceRows rows{};
    const std::unique_ptr<CsLspSourceRows, decltype(&cs_lsp_source_rows_free)> owner(&rows, cs_lsp_source_rows_free);
    cs_lsp_analyze_tree(&doc.tree->ParsedTree(), binding.records.get(), &rows);
    ProjectDeclarations(rows, "", out);
    return binding;
}

// --- Context -------------------------------------------------------------------------------------

Context ContextAt(const Doc &doc, const SyntaxNode *node) {
    struct ContextOwner {
        CsLspContext value{};
        ~ContextOwner() { cs_lsp_context_free(&value); }
    } owner;
    const auto& source = doc.tree->Text16();
    cs_lsp_context_at(&cs_lsp_symbol_ops, cs_lsp_context_fields, {source.data(), source.size()}, doc.tree->Root(), node, &owner.value);
    const auto& row = owner.value;
    Context context;
    context.ns.assign(str_cstr(&row.namespace_name), row.namespace_name.len);
    context.usings = ProjectStrings(row.usings);
    context.enclosing = ProjectStrings(row.enclosing);
    context.type_decl = static_cast<const SyntaxNode*>(row.type_decl);
    context.member_decl = static_cast<const SyntaxNode*>(row.member_decl);
    context.in_static = row.in_static;
    return context;
}

}  // namespace cslsp
