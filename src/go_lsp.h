#ifndef MEP_GO_LSP_H
#define MEP_GO_LSP_H

// The analysis half of mep's own Go language server (the wire half is
// go_lsp_server.c, the `mep-go-lsp` binary; the `go_ls` entry
// in main.cpp's kBuiltinLsp spawns it). Everything here is a pure function
// of the document text, so the whole server is testable without a client
// (go_lsp_test.cpp). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`).
//
// The parser is a port of go/parser (go_parse.h): syntax errors are gofmt's
// own, message and position. Names resolve through Go's blocks within the
// one file. A declaration in another file of the same package is unresolved.

#include "go_lsp_analysis.h"
#include "go_lsp_features.h"
#include "go_lsp_format.h"
#include "go_lsp_navigation.h"

#ifdef __cplusplus
// --- C++ shim
#include <memory>
#include <span>
#include <string>
#include <vector>

struct GoLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class GoLspDocument {
public:
    GoLspDocument() = default;
    ~GoLspDocument() { go_lsp_analysis_free(&analysis); }
    GoLspDocument(const GoLspDocument &) = delete;
    GoLspDocument &operator=(const GoLspDocument &) = delete;

    GoLspAnalysis analysis{};
    std::string_view Text() const { return mepc::view(analysis.source.text); }
    size_t LineCount() const { return analysis.source.count; }
    std::string_view SourceLine(size_t line) const { return mepc::view(go_lsp_source_line(&analysis.source, line)); }
    goast::File *File() const { return analysis.source.parse.file; }
    int PhysicalLine(goast::Pos pos) const { return go_lsp_source_physical_line(&analysis.source, pos); }
    std::span<const GoLspRef> References() const { return {analysis.refs.items, analysis.refs.len}; }
    std::span<const GoLspImport> Imports() const { return {analysis.imports.items, analysis.imports.len}; }

    GoLspRange RangeOf(goast::Pos a, goast::Pos b) const;
    GoLspRange RangeOfNode(const goast::Node *n) const { return RangeOf(goast::NodePos(n), goast::NodeEnd(n)); }
    /** @brief The Pos of 0-based (line, byte col), clamped into the text. */
    goast::Pos PosAt(int line, int col) const;
    std::string Slice(goast::Pos a, goast::Pos b) const;
    std::string SliceNode(const goast::Node *n) const { return Slice(goast::NodePos(n), goast::NodeEnd(n)); }
    /** @brief The reference whose identifier covers `p` (or ends exactly at it), or nullptr. */
    const GoLspRef *RefAt(goast::Pos p) const;
    /** @brief The innermost scope containing `p`. */
    int ScopeAt(goast::Pos p) const;
    /** @brief Resolves `name` as seen from position `p` (locals declared after `p` do not count). */
    int Lookup(std::string_view name, goast::Pos p) const;
};

/**
 * @brief Parses and analyses a document; every query below runs on the result. `path` (may be empty)
 * only decides build constraints: a `_windows.go` file is not checked against linux's standard library.
 */
std::shared_ptr<const GoLspDocument> GoLspAnalyze(const std::vector<std::string> &lines, const std::string &path = "");

// --- Diagnostics ------------------------------------------------------------------

enum class GoLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct GoLspDiagnostic {
    GoLspRange range;
    GoLspSeverity severity = GoLspSeverity::Error;
    std::string code;  // stable id: syntax-error, ...
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<GoLspDiagnostic> GoLspDiagnostics(const GoLspDocument &doc);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string GoLspFormatDiagnostic(const std::string &path, const GoLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool GoLspDiagnosticFails(const GoLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class GoLspKind {
    Text = 1, Method = 2, Function = 3, Field = 5, Variable = 6, Class = 7, Interface = 8, Module = 9, Property = 10,
    Value = 12, Keyword = 14, Snippet = 15, Folder = 19, Constant = 21, Struct = 22, TypeParameter = 25,
};

struct GoLspCompletionItem {
    std::string label;
    std::string insert_text;
    GoLspKind kind = GoLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<GoLspCompletionItem> GoLspCompletions(const GoLspDocument &doc, int line, int col);

struct GoLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    GoLspRange range;
};

GoLspHoverInfo GoLspHover(const GoLspDocument &doc, int line, int col);

struct GoLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label
    std::string documentation;
    int active_param = 0;
};

GoLspSignatureHelp GoLspSignatureAt(const GoLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct GoLspLocation {
    GoLspRange range;
};

std::vector<GoLspLocation> GoLspDefinition(const GoLspDocument &doc, int line, int col);

struct GoLspReference {
    GoLspRange range;
    bool is_definition = false;
};

std::vector<GoLspReference> GoLspReferences(const GoLspDocument &doc, int line, int col);

struct GoLspTextEdit {
    GoLspRange range;
    std::string new_text;
};

struct GoLspRenameTarget {
    bool found = false;
    GoLspRange range;
    std::string placeholder;
};

GoLspRenameTarget GoLspPrepareRename(const GoLspDocument &doc, int line, int col);
std::vector<GoLspTextEdit> GoLspRename(const GoLspDocument &doc, int line, int col,
                                               const std::string &new_name, std::string *error);

// --- Outline / folding --------------------------------------------------------------------

enum class GoLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Package = 4, Class = 5, Method = 6, Property = 7, Field = 8, Function = 12,
    Interface = 11, Variable = 13, Constant = 14, String = 15, Number = 16, Boolean = 17, Array = 18, Object = 19,
    Key = 20, Null = 21, Struct = 23, TypeParameter = 26,
};

struct GoLspSymbol {
    std::string name;
    std::string detail;
    GoLspSymbolKind kind = GoLspSymbolKind::Variable;
    GoLspRange range;
    GoLspRange sel_range;
    int parent = -1;
};

std::vector<GoLspSymbol> GoLspSymbols(const GoLspDocument &doc);

struct GoLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment"
};

std::vector<GoLspFold> GoLspFolds(const GoLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/** @brief The formatter as one edit over the changed lines; none when already formatted. */
std::vector<GoLspTextEdit> GoLspFormat(const std::vector<std::string> &lines, int width, std::string *error);

inline GoLspRange GoLspDocument::RangeOf(goast::Pos a, goast::Pos b) const {
    const auto range = go_lsp_source_range(&analysis.source, a, b);
    return {range.line, range.col, range.end_line, range.end_col};
}

inline goast::Pos GoLspDocument::PosAt(int line, int col) const {
    return go_lsp_source_pos(&analysis.source, line, col);
}

inline std::string GoLspDocument::Slice(goast::Pos a, goast::Pos b) const {
    return mepc::to_std(go_lsp_source_slice(&analysis.source, a, b));
}

inline const GoLspRef *GoLspDocument::RefAt(goast::Pos p) const {
    return go_lsp_ref_at(analysis.refs.items, analysis.refs.len, p);
}

inline int GoLspDocument::ScopeAt(goast::Pos p) const {
    return go_lsp_scope_at(&analysis.scopes, analysis.file_scope, p);
}

inline int GoLspDocument::Lookup(std::string_view name, goast::Pos p) const {
    return go_lsp_scope_lookup_at(&analysis.scopes, &analysis.syms, analysis.file_scope, mepc::sv(name), p);
}

namespace golsp {

inline std::vector<StrView> LineViews(const std::vector<std::string> &lines) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    return views;
}

}  // namespace golsp

inline std::shared_ptr<const GoLspDocument> GoLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<GoLspDocument>();
    const auto views = golsp::LineViews(lines);
    go_lsp_analysis_init(&doc->analysis, views.data(), views.size(), mepc::sv(path));
    return doc;
}

inline std::vector<GoLspDiagnostic> GoLspDiagnostics(const GoLspDocument &doc) {
    std::vector<GoLspDiagnostic> out;
    out.reserve(doc.analysis.diagnostics.len);
    for (size_t i = 0; i < doc.analysis.diagnostics.len; ++i) {
        const GoLspDiag &diag = doc.analysis.diagnostics.items[i];
        const auto &range = diag.range;
        out.push_back({{range.line, range.col, range.end_line, range.end_col},
                       static_cast<GoLspSeverity>(diag.severity), mepc::to_std(diag.code), mepc::to_std(diag.message),
                       diag.unnecessary, diag.deprecated});
    }
    return out;
}

inline std::string GoLspFormatDiagnostic(const std::string &path, const GoLspDiagnostic &d) {
    mepc::OwnedStr text;
    go_lsp_diag_format(text.get(), mepc::sv(path), {d.range.line, d.range.col, d.range.end_line, d.range.end_col},
                       static_cast<int>(d.severity), mepc::sv(d.code), mepc::sv(d.message));
    return text.str();
}

inline bool GoLspDiagnosticFails(const GoLspDiagnostic &d) {
    return go_lsp_diag_fails(static_cast<int>(d.severity));
}

inline std::vector<GoLspTextEdit> GoLspFormat(const std::vector<std::string> &lines, int, std::string *error) {
    const auto views = golsp::LineViews(lines);
    GoLspFormatRange range{};
    mepc::OwnedStr replacement, message;
    if (go_lsp_format_lines(views.data(), views.size(), &range, replacement.get(), message.get())) {
        return {{{range.line, range.col, range.end_line, range.end_col}, replacement.str()}};
    }
    if (!message.str().empty()) *error = message.str();
    return {};
}

namespace golsp {

template <class T, void (*Free)(T *)>
struct OwnedQuery {
    T value{};
    ~OwnedQuery() { Free(&value); }
};

inline GoLspRange ToRange(GoLspSourceRange r) {
    return {r.line, r.col, r.end_line, r.end_col};
}

}  // namespace golsp

inline std::vector<GoLspLocation> GoLspDefinition(const GoLspDocument &doc, int line, int col) {
    GoLspSourceRange range;
    if (!go_lsp_definition(&doc.analysis, line, col, &range)) return {};
    return {{golsp::ToRange(range)}};
}

inline std::vector<GoLspReference> GoLspReferences(const GoLspDocument &doc, int line, int col) {
    golsp::OwnedQuery<GoLspReferenceRanges, go_lsp_reference_ranges_free> refs;
    go_lsp_references(&doc.analysis, line, col, &refs.value);
    std::vector<GoLspReference> out;
    out.reserve(refs.value.len);
    for (size_t i = 0; i < refs.value.len; i++) {
        const auto &entry = refs.value.items[i];
        out.push_back({golsp::ToRange(entry.range), entry.definition});
    }
    return out;
}

inline GoLspRenameTarget GoLspPrepareRename(const GoLspDocument &doc, int line, int col) {
    const GoLspRef *ref = go_lsp_prepare_rename(&doc.analysis, line, col);
    if (!ref) return {};
    return {true, doc.RangeOf(ref->pos, ref->pos + ref->len), ref->ident->Name.str()};
}

inline std::vector<GoLspTextEdit> GoLspRename(const GoLspDocument &doc, int line, int col, const std::string &name,
                                    std::string *error) {
    golsp::OwnedQuery<GoLspRenameRanges, go_lsp_rename_ranges_free> ranges;
    mepc::OwnedStr message;
    if (!go_lsp_rename(&doc.analysis, line, col, mepc::sv(name), &ranges.value, message.get())) {
        *error = message.str();
        return {};
    }
    std::vector<GoLspTextEdit> out;
    out.reserve(ranges.value.len);
    for (size_t i = 0; i < ranges.value.len; i++) out.push_back({golsp::ToRange(ranges.value.items[i]), name});
    return out;
}

inline std::vector<GoLspSymbol> GoLspSymbols(const GoLspDocument &doc) {
    golsp::OwnedQuery<GoLspOutline, go_lsp_outline_free> outline;
    go_lsp_outline(&doc.analysis, &outline.value);
    std::vector<GoLspSymbol> out;
    out.reserve(outline.value.len);
    for (size_t i = 0; i < outline.value.len; i++) {
        const auto &entry = outline.value.items[i];
        out.push_back({mepc::to_std(entry.name), mepc::to_std(entry.detail), static_cast<GoLspSymbolKind>(entry.kind),
                       golsp::ToRange(entry.range), golsp::ToRange(entry.selection), entry.parent});
    }
    return out;
}

inline std::vector<GoLspFold> GoLspFolds(const GoLspDocument &doc) {
    golsp::OwnedQuery<GoLspFoldRanges, go_lsp_fold_ranges_free> folds;
    go_lsp_folds(&doc.analysis, &folds.value);
    std::vector<GoLspFold> out;
    out.reserve(folds.value.len);
    for (size_t i = 0; i < folds.value.len; i++) {
        const auto &entry = folds.value.items[i];
        out.push_back({entry.start_line, entry.end_line, entry.kind});
    }
    return out;
}

inline std::vector<GoLspCompletionItem> GoLspCompletions(const GoLspDocument &doc, int line, int col) {
    golsp::OwnedQuery<GoLspCompletionArray, go_lsp_completions_free> result;
    go_lsp_complete(&doc.analysis, line, col, &result.value);
    std::vector<GoLspCompletionItem> out;
    out.reserve(result.value.len);
    for (size_t i = 0; i < result.value.len; i++) {
        const auto &entry = result.value.items[i];
        std::string label = mepc::to_std(entry.label);
        out.push_back({label, label, static_cast<GoLspKind>(entry.kind), mepc::to_std(entry.detail),
                       mepc::to_std(entry.documentation), entry.replace_start, entry.replace_end});
    }
    return out;
}

inline GoLspHoverInfo GoLspHover(const GoLspDocument &doc, int line, int col) {
    golsp::OwnedQuery<GoLspHoverResult, go_lsp_hover_free> result;
    go_lsp_hover(&doc.analysis, line, col, &result.value);
    return {result.value.found, mepc::to_std(result.value.text), golsp::ToRange(result.value.range)};
}

inline GoLspSignatureHelp GoLspSignatureAt(const GoLspDocument &doc, int line, int col) {
    golsp::OwnedQuery<GoLspSignature, go_lsp_signature_free> result;
    go_lsp_signature(&doc.analysis, line, col, &result.value);
    const auto &sig = result.value;
    GoLspSignatureHelp out{sig.found, mepc::to_std(sig.label), {}, mepc::to_std(sig.documentation), sig.active_param};
    out.params.reserve(sig.params.len);
    for (size_t i = 0; i < sig.params.len; i++) out.params.push_back(mepc::to_std(sig.params.items[i]));
    return out;
}

#endif  // __cplusplus
#endif  // MEP_GO_LSP_H
