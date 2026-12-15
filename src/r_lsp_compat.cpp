// C++ compatibility adapters for the native R language server analysis.
#include "r_lsp.h"

#include <memory>

namespace {

std::vector<StrView> SourceViews(const std::vector<std::string> &lines) {
    std::vector<StrView> source;
    source.reserve(lines.size());
    for (const auto &line : lines) source.push_back(mepc::sv(line));
    return source;
}

// --- Tiny string helpers ----------------------------------------------

// --- The scope model --------------------------------------------------


RRange CxxRange(RLexRange range) {
    return {range.line, range.col, range.end_line, range.end_col};
}

struct NativeDocument {
    const std::vector<StrView> source;
    RLspDocument data{};
    NativeDocument(const std::vector<std::string> &lines, const RLspOptions &opts)
        : source(SourceViews(lines)) {
        r_lsp_document_init(&data, source.data(), source.size(), mepc::sv(opts.doc_dir), opts.check_files);
    }
    NativeDocument(const NativeDocument &) = delete;
    NativeDocument &operator=(const NativeDocument &) = delete;
    ~NativeDocument() { r_lsp_document_free(&data); }
};

}  // namespace

std::vector<std::string> RLspSplitParams(const std::string &params) {
    StrList native = r_lsp_split_params(mepc::sv(params));
    const std::unique_ptr<StrList, decltype(&strlist_free)> owner(&native, strlist_free);
    std::vector<std::string> result;
    result.reserve(native.len);
    for (size_t i = 0; i < native.len; ++i) result.push_back(mepc::take_std(native.items[i]));
    return result;
}

// --- Diagnostics ------------------------------------------------------

std::vector<RLspDiagnostic> RLspDiagnostics(const std::vector<std::string> &lines, const RLspOptions &opts) {
    const NativeDocument document(lines, opts);
    auto diagnostics = r_lsp_document_diagnostics(&document.data);
    const std::unique_ptr<RDiagnostics, decltype(&r_lsp_diagnostics_free)> owner(
        &diagnostics, r_lsp_diagnostics_free);
    std::vector<RLspDiagnostic> result;
    result.reserve(diagnostics.len);
    for (size_t i = 0; i < diagnostics.len; ++i) {
        auto &item = diagnostics.items[i];
        result.push_back({CxxRange(item.range), static_cast<RLspSeverity>(item.severity), item.code,
                          mepc::take_std(item.message)});
    }
    return result;
}

std::vector<RLspCompletionItem> RLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                const RLspOptions &opts) {
    const auto source = SourceViews(lines);
    auto items = r_lsp_completions(source.data(), source.size(), line, col, mepc::sv(opts.doc_dir), opts.check_files);
    const std::unique_ptr<RCompletions, decltype(&r_lsp_completions_free)> owner(&items, r_lsp_completions_free);
    std::vector<RLspCompletionItem> result;
    result.reserve(items.len);
    for (size_t i = 0; i < items.len; ++i) {
        auto &item = items.items[i];
        result.push_back({mepc::take_std(item.label), mepc::take_std(item.insert_text), static_cast<RLspKind>(item.kind),
                          mepc::take_std(item.detail), mepc::take_std(item.documentation),
                          item.replace_start, item.replace_end});
    }
    return result;
}

// --- Hover ------------------------------------------------------------

RLspHoverInfo RLspHover(const std::vector<std::string> &lines, int line, int col) {
    const auto source = SourceViews(lines);
    RHover hover = r_lsp_hover(source.data(), source.size(), line, col);
    const std::unique_ptr<RHover, decltype(&r_lsp_hover_free)> owner(&hover, r_lsp_hover_free);
    RLspHoverInfo result;
    result.found = hover.found;
    result.text = mepc::take_std(hover.text);
    result.range = CxxRange(hover.range);
    result.help_topic = mepc::take_std(hover.help_topic);
    result.help_package = mepc::take_std(hover.help_package);
    result.help_fallback_topic = mepc::take_std(hover.help_fallback_topic);
    result.help_member = hover.help_member;
    result.help_packages.reserve(hover.help_packages.len);
    for (size_t i = 0; i < hover.help_packages.len; ++i) {
        result.help_packages.push_back(mepc::take_std(hover.help_packages.items[i]));
    }
    return result;
}

// --- Signature help ---------------------------------------------------

RLspSignature RLspSignatureHelp(const std::vector<std::string> &lines, int line, int col) {
    const auto source = SourceViews(lines);
    RSignature signature = r_lsp_signature(source.data(), source.size(), line, col);
    const std::unique_ptr<RSignature, decltype(&r_lsp_signature_free)> owner(&signature, r_lsp_signature_free);
    RLspSignature result;
    result.found = signature.label.len != 0;
    result.label = mepc::take_std(signature.label);
    result.documentation = mepc::take_std(signature.documentation);
    result.active_param = signature.active_param;
    result.params.reserve(signature.params.len);
    for (size_t i = 0; i < signature.params.len; ++i) result.params.push_back(mepc::take_std(signature.params.items[i]));
    return result;
}

// --- Definition and references ----------------------------------------

RLspLocation RLspDefinition(const std::vector<std::string> &lines, int line, int col, const RLspOptions &opts) {
    const NativeDocument document(lines, opts);
    RDefinition location = r_lsp_definition(&document.data.ast, &document.data.scopes, line, col,
                                             mepc::sv(opts.doc_dir));
    const std::unique_ptr<Str, decltype(&str_free)> owner(&location.path, str_free);
    return {location.found, mepc::take_std(location.path), CxxRange(location.range)};
}

std::vector<RLspReference> RLspReferences(const std::vector<std::string> &lines, int line, int col) {
    RLspOptions opts;
    opts.check_files = false;
    const NativeDocument document(lines, opts);
    RReferences refs = r_lsp_references(&document.data.scopes, line, col);
    const std::unique_ptr<RReferences, decltype(&r_lsp_references_free)> owner(&refs, r_lsp_references_free);
    std::vector<RLspReference> out;
    out.reserve(refs.len);
    for (size_t i = 0; i < refs.len; ++i) {
        const auto &ref = refs.items[i];
        out.push_back({CxxRange(ref.range), ref.write, ref.definition});
    }
    return out;
}

namespace {



}  // namespace

std::vector<RLspSymbol> RLspSymbols(const std::vector<std::string> &lines) {
    const auto source = SourceViews(lines);
    RAst ast = r_lsp_parse(source.data(), source.size());
    const std::unique_ptr<RAst, decltype(&r_lsp_parse_free)> parser(&ast, r_lsp_parse_free);
    ROutlineSymbols symbols = r_lsp_symbols(&ast, source.data(), source.size());
    const std::unique_ptr<ROutlineSymbols, decltype(&r_lsp_symbols_free)> owner(&symbols, r_lsp_symbols_free);
    std::vector<RLspSymbol> result;
    result.reserve(symbols.len);
    for (size_t i = 0; i < symbols.len; ++i) {
        auto &symbol = symbols.items[i];
        result.push_back({mepc::take_std(symbol.name), mepc::take_std(symbol.detail),
                          static_cast<RLspSymbolKind>(symbol.kind), CxxRange(symbol.range),
                          CxxRange(symbol.selection), symbol.parent});
    }
    return result;
}

std::vector<RLspFold> RLspFolds(const std::vector<std::string> &lines) {
    const auto source = SourceViews(lines);
    RAst ast = r_lsp_parse(source.data(), source.size());
    const std::unique_ptr<RAst, decltype(&r_lsp_parse_free)> parser(&ast, r_lsp_parse_free);
    ROutlineFolds folds = r_lsp_folds(&ast, source.data(), source.size());
    const std::unique_ptr<ROutlineFolds, decltype(&r_lsp_folds_free)> owner(&folds, r_lsp_folds_free);
    std::vector<RLspFold> result;
    result.reserve(folds.len);
    for (size_t i = 0; i < folds.len; ++i) {
        const auto &fold = folds.items[i];
        result.push_back({fold.start_line, fold.end_line, fold.kind});
    }
    return result;
}
