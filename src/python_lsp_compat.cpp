// C++ adapters for the Python LSP analysis API.
#include "python_lsp.h"

#include <cstddef>
#include <memory>

namespace {

// --- Small helpers ----------------------------------------------------

std::vector<StrView> SourceViews(const std::vector<std::string> &lines) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    return views;
}


class Analyzer {
public:
    Analyzer(const std::vector<std::string> &lines, const PythonLspOptions &opts)
        : lines_(SourceViews(lines)), opts_(opts) {
        python_lsp_document_init(&document_, {lines_.data(), lines_.size()});
    }

    Analyzer(const Analyzer &) = delete;
    Analyzer &operator=(const Analyzer &) = delete;
    ~Analyzer() { python_lsp_document_free(&document_); }

    const PythonParseResult &parse() const { return document_.parse; }
    const PythonLspAnalysis &analysis() const { return document_.analysis; }
    const PythonLspOptions &opts() const { return opts_; }
    PythonLspSource source() const { return document_.source; }

private:
    const std::vector<StrView> lines_;
    const PythonLspOptions &opts_;
    PythonLspDocument document_{};
};

}  // namespace

std::vector<PythonLspDiagnostic> PythonLspDiagnostics(const std::vector<std::string> &lines,
                                                      const PythonLspOptions &opts) {
    const Analyzer analyzer(lines, opts);
    PythonTreeDiagnostics diagnostics = python_lsp_diagnostics(
        analyzer.source(), &analyzer.parse(), &analyzer.analysis(), mepc::sv(opts.file_name), opts.max_line_length);
    const std::unique_ptr<PythonTreeDiagnostics, decltype(&python_lsp_tree_diagnostics_free)> owner(
        &diagnostics, python_lsp_tree_diagnostics_free);
    std::vector<PythonLspDiagnostic> result;
    result.reserve(diagnostics.len);
    for (size_t i = 0; i < diagnostics.len; ++i) {
        auto &item = diagnostics.items[i];
        result.push_back({item.line, item.col_start, item.col_end, static_cast<PythonLspSeverity>(item.severity),
                          item.code, mepc::take_std(item.message)});
    }
    return result;
}

namespace {

PythonType NativeExternalType(const PythonLspExternalType &type) {
    PythonType result{};
    result.qualified_name = str_from(mepc::sv(type.qualified_name));
    for (const auto &element : type.elements) {
        *python_type_append_element(&result) = NativeExternalType(element);
    }
    return result;
}

PythonType ExternalReturnType(const void *context, StrView name) {
    const auto &analyzer = *static_cast<const Analyzer *>(context);
    if (!analyzer.opts().external_return_type) return {};
    return NativeExternalType(analyzer.opts().external_return_type(mepc::to_std(name)));
}

template <auto Callback>
bool ExternalCompletion(const void *context, StrView name, PythonCompletionOffer offer, void *offer_context) {
    const auto &analyzer = *static_cast<const Analyzer *>(context);
    const auto &lookup = analyzer.opts().*Callback;
    const auto *members = lookup(mepc::to_std(name));
    if (!members || members->empty()) return false;
    for (const auto &member : *members) {
        offer(offer_context, mepc::sv(member.name), member.kind, mepc::sv(member.detail), mepc::sv(member.doc));
    }
    return true;
}

}  // namespace

std::vector<PythonLspCompletionItem> PythonLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                          const PythonLspOptions &opts) {
    if (line < 0 || static_cast<size_t>(line) >= lines.size()) return {};
    const Analyzer analyzer(lines, opts);
    const PythonCompletionOptions options{
        mepc::sv(opts.doc_dir), mepc::sv(opts.file_name), opts.check_files,
        opts.external_members ? ExternalCompletion<&PythonLspOptions::external_members> : nullptr,
        opts.external_modules ? ExternalCompletion<&PythonLspOptions::external_modules> : nullptr,
        ExternalReturnType, &analyzer,
    };
    PythonCompletions items = python_lsp_completions(analyzer.source(), &analyzer.parse(), &analyzer.analysis(),
                                                     {line, col}, &options);
    const std::unique_ptr<PythonCompletions, decltype(&python_lsp_completions_free)> owner(
        &items, python_lsp_completions_free);
    std::vector<PythonLspCompletionItem> result;
    result.reserve(items.len);
    for (size_t i = 0; i < items.len; ++i) {
        auto &item = items.items[i];
        result.push_back({mepc::take_std(item.label), mepc::take_std(item.insert_text),
                          static_cast<PythonLspKind>(item.kind), mepc::take_std(item.detail),
                          mepc::take_std(item.documentation), item.replace_start, item.replace_end});
    }
    return result;
}

PythonLspHoverInfo PythonLspHover(const std::vector<std::string> &lines, int line, int col) {
    PythonLspOptions opts;
    opts.check_files = false;
    const Analyzer analyzer(lines, opts);
    PythonHover hover = python_lsp_hover(analyzer.source(), &analyzer.parse(), &analyzer.analysis(), {line, col});
    const bool found = hover.text.len != 0;
    return {found, mepc::take_std(hover.text), hover.line, hover.col_start, hover.col_end};
}

std::string PythonLspQualifiedName(const std::vector<std::string> &lines, int line, int col,
                                 const PythonLspOptions &opts) {
    const Analyzer analyzer(lines, opts);
    Str name = python_lsp_qualified_name_at(&analyzer.analysis(), &analyzer.parse(), {line, col},
                                            ExternalReturnType, &analyzer);
    return mepc::take_std(name);
}

PythonLspLocation PythonLspDefinition(const std::vector<std::string> &lines, int line, int col,
                                      const PythonLspOptions &opts) {
    const Analyzer analyzer(lines, opts);
    PythonDefinition found = python_lsp_definition(&analyzer.analysis(), &analyzer.parse(), {line, col},
                                                   mepc::sv(opts.doc_dir), opts.check_files);
    PythonLspLocation result;
    result.found = found.found;
    if (found.found) {
        result.line = found.pos.line;
        result.col = found.pos.col;
    }
    result.path = mepc::take_std(found.path);
    return result;
}

std::string PythonLspImportTarget(const std::vector<std::string> &lines, int line, int col) {
    const std::vector<StrView> views = SourceViews(lines);
    PythonParseResult parse = python_parse(views.data(), views.size());
    const std::unique_ptr<PythonParseResult, decltype(&python_parse_result_free)> owner(
        &parse, python_parse_result_free);
    Str target = python_lsp_import_target(parse.module, views.data(), views.size(), {line, col});
    return mepc::take_std(target);
}

PythonLspReferenceSet PythonLspReferences(const std::vector<std::string> &lines, int line, int col) {
    PythonLspReferenceSet out;
    PythonLspOptions opts;
    opts.check_files = false;
    const Analyzer analyzer(lines, opts);
    PythonReferences refs = python_lsp_references(&analyzer.analysis(), &analyzer.parse(), {line, col});
    out.found = refs.name.len != 0;
    out.name = mepc::to_std(refs.name);
    const std::unique_ptr<PythonReferences, decltype(&python_lsp_references_free)> owner(
        &refs, python_lsp_references_free);
    out.rename_blocked_reason = mepc::take_std(refs.rename_blocked_reason);
    out.refs.reserve(refs.refs.len);
    for (size_t i = 0; i < refs.refs.len; ++i) {
        const PythonReference &ref = refs.refs.items[i];
        out.refs.push_back({ref.line, ref.col_start, ref.col_end, ref.is_write});
    }
    return out;
}

std::vector<PythonLspSemanticToken> PythonLspSemanticTokens(const std::vector<std::string> &lines) {
    const std::vector<StrView> views = SourceViews(lines);
    PythonSemanticTokens tokens = python_semantic_tokens(views.data(), views.size());
    const std::unique_ptr<PythonSemanticTokens, decltype(&python_semantic_tokens_free)> owner(
        &tokens, python_semantic_tokens_free);
    std::vector<PythonLspSemanticToken> result;
    result.reserve(tokens.len);
    for (size_t i = 0; i < tokens.len; ++i) {
        const PythonSemanticToken &token = tokens.items[i];
        result.push_back({token.line, token.col_start, token.col_end, static_cast<PythonLspTokenType>(token.type),
                          token.modifiers});
    }
    return result;
}

std::vector<PythonLspSymbol> PythonLspSymbols(const std::vector<std::string> &lines) {
    const std::vector<StrView> views = SourceViews(lines);
    PythonLspSource source{views.data(), views.size()};
    PythonParseResult parse = python_parse(source.lines, source.count);
    const std::unique_ptr<PythonParseResult, decltype(&python_parse_result_free)> parse_owner(
        &parse, python_parse_result_free);
    PythonSymbols symbols = python_lsp_symbols(source, parse.module);
    const std::unique_ptr<PythonSymbols, decltype(&python_lsp_symbols_free)> symbols_owner(
        &symbols, python_lsp_symbols_free);
    std::vector<PythonLspSymbol> result;
    result.reserve(symbols.len);
    for (size_t i = 0; i < symbols.len; ++i) {
        const PythonSymbol &symbol = symbols.items[i];
        result.push_back({mepc::to_std(symbol.name), mepc::to_std(symbol.detail), symbol.kind,
                          symbol.line_start, symbol.line_end, symbol.sel_col_start, symbol.sel_col_end,
                          symbol.sel_line, symbol.parent});
    }
    return result;
}

std::vector<PythonLspFold> PythonLspFolds(const std::vector<std::string> &lines) {
    const std::vector<StrView> views = SourceViews(lines);
    PythonParseResult parse = python_parse(views.data(), views.size());
    const std::unique_ptr<PythonParseResult, decltype(&python_parse_result_free)> parse_owner(
        &parse, python_parse_result_free);
    PythonFolds folds = python_lsp_folds(&parse);
    const std::unique_ptr<PythonFolds, decltype(&python_lsp_folds_free)> folds_owner(&folds, python_lsp_folds_free);
    std::vector<PythonLspFold> result;
    result.reserve(folds.len);
    for (size_t i = 0; i < folds.len; ++i) {
        const PythonFold &fold = folds.items[i];
        result.push_back({fold.start_line, fold.end_line, fold.kind});
    }
    return result;
}

PythonLspSignature PythonLspSignatureHelp(const std::vector<std::string> &lines, int line, int col) {
    PythonLspOptions opts;
    opts.check_files = false;
    const Analyzer analyzer(lines, opts);
    PythonSignature signature = python_lsp_signature(&analyzer.analysis(), &analyzer.parse().lex.tokens, {line, col});
    const std::unique_ptr<PythonSignature, decltype(&python_lsp_signature_free)> owner(
        &signature, python_lsp_signature_free);
    PythonLspSignature result;
    result.found = signature.label.len != 0;
    result.label = mepc::take_std(signature.label);
    result.documentation = mepc::take_std(signature.documentation);
    result.active_param = signature.active_param;
    result.params.reserve(signature.params.len);
    for (size_t i = 0; i < signature.params.len; ++i) {
        result.params.push_back(mepc::take_std(signature.params.items[i]));
    }
    return result;
}
