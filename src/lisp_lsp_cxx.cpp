// C++ compatibility adapters for the Common Lisp analyzer.

#include "lisp_lsp.h"

#include "base/cxx_shim.h"

// --- The COMMON-LISP table ---------------------------------------------

const LispClDecl *LispLspFindCl(const std::string &upper_name) {
    return lisp_lsp_find_cl(upper_name.c_str());
}

bool LispLspClHasKind(const LispClDecl &decl, const char *kind) {
    return lisp_lsp_cl_has_kind(&decl, mepc::sv(kind));
}

namespace {

struct LambdaStrings {
    StrList value;
    ~LambdaStrings() { strlist_free(&value); }
};

LispLambdaShape CopyShape(LispLspLambdaShape shape) {
    LambdaStrings keys{shape.keys};
    return {shape.required, shape.optional, shape.rest, shape.key, shape.allow_other_keys, mepc::to_std(keys.value)};
}

}  // namespace

std::vector<std::string> LispLspSplitLambdaList(const std::string &text) {
    LambdaStrings parts{lisp_lsp_lambda_split(mepc::sv(text))};
    return mepc::to_std(parts.value);
}

LispLambdaShape LispLspShapeOfLambdaList(const std::string &text) {
    return CopyShape(lisp_lsp_lambda_text(mepc::sv(text)));
}

std::string LispLspFormatDiagnostic(const std::string &path, const LispLspDiagnostic &d) {
    const LispReaderRange range{d.range.line, d.range.col, d.range.end_line, d.range.end_col};
    mepc::OwnedStr result;
    *result.get() = lisp_lsp_format_diagnostic(mepc::sv(path), range, static_cast<LispCallSeverity>(d.severity),
                                               mepc::sv(d.code), mepc::sv(d.message));
    return result.str();
}

bool LispLspDiagnosticFails(const LispLspDiagnostic &d) {
    return lisp_lsp_diagnostic_fails(static_cast<LispCallSeverity>(d.severity));
}

std::vector<LispLspDiagnostic> LispLspDiagnostics(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct DiagnosticsOwner {
        LispDocumentDiagnostics value;
        ~DiagnosticsOwner() { lisp_lsp_diagnostics_free(&value); }
    } diagnostics{lisp_lsp_diagnostics(views.data(), views.size())};
    std::vector<LispLspDiagnostic> out;
    out.reserve(diagnostics.value.len);
    for (size_t i = 0; i < diagnostics.value.len; ++i) {
        const LispDocumentDiagnostic &d = diagnostics.value.items[i];
        out.push_back({lisp_reader_shim::ToCppRange(d.range), static_cast<LispLspSeverity>(d.severity),
                       mepc::to_std(d.code), mepc::to_std(d.message)});
    }
    return out;
}

// --- Hover -------------------------------------------------------------

LispLspHoverInfo LispLspHover(const std::vector<std::string> &lines, int line, int col, const std::string &path) {
    const auto views = mepc::views(lines);
    const LispDocumentHover hover = lisp_lsp_hover(views.data(), views.size(), line, col, mepc::sv(path));
    mepc::OwnedStr text;
    *text.get() = hover.text;
    return {hover.found, text.str(), lisp_reader_shim::ToCppRange(hover.range), hover.markdown};
}

// --- Completion --------------------------------------------------------

std::vector<LispLspCompletionItem> LispLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                      const std::string &path) {
    const auto views = mepc::views(lines);
    struct OwnedCompletions {
        LispDocumentCompletions value;
        ~OwnedCompletions() { lisp_lsp_completions_free(&value); }
    } completions{lisp_lsp_completions(views.data(), views.size(), line, col, mepc::sv(path))};
    std::vector<LispLspCompletionItem> out;
    out.reserve(completions.value.len);
    for (size_t i = 0; i < completions.value.len; ++i) {
        const LispDocumentCompletion &item = completions.value.items[i];
        out.push_back({mepc::to_std(item.label), mepc::to_std(item.insert_text), static_cast<LispLspKind>(item.kind),
                       mepc::to_std(item.detail), mepc::to_std(item.documentation),
                       item.replace_start, item.replace_end});
    }
    return out;
}

// --- Document symbols and folding -------------------------------------

std::vector<LispLspSymbol> LispLspSymbols(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct OwnedSymbols {
        LispDocumentSymbols value;
        ~OwnedSymbols() { lisp_lsp_document_symbols_free(&value); }
    } symbols{lisp_lsp_document_symbols(views.data(), views.size())};
    std::vector<LispLspSymbol> out;
    out.reserve(symbols.value.len);
    for (size_t i = 0; i < symbols.value.len; ++i) {
        const auto &symbol = symbols.value.items[i];
        out.push_back({mepc::to_std(symbol.name), mepc::to_std(symbol.detail), static_cast<LispLspSymbolKind>(symbol.kind),
                       lisp_reader_shim::ToCppRange(symbol.range), lisp_reader_shim::ToCppRange(symbol.selection),
                       symbol.parent});
    }
    return out;
}

std::vector<LispLspFold> LispLspFolds(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct OwnedFolds {
        LispDocumentFolds value;
        ~OwnedFolds() { array_free(&value); }
    } folds{lisp_lsp_document_folds(views.data(), views.size())};
    std::vector<LispLspFold> out;
    out.reserve(folds.value.len);
    for (size_t i = 0; i < folds.value.len; ++i) {
        const auto &fold = folds.value.items[i];
        out.push_back({fold.start_line, fold.end_line, fold.comment ? "comment" : ""});
    }
    return out;
}

// --- Definition / references / rename --------------------------------

LispLspLocation LispLspDefinition(const std::vector<std::string> &lines, int line, int col, const std::string &path) {
    const auto views = mepc::views(lines);
    const LispDocumentDefinition definition = lisp_lsp_definition(views.data(), views.size(), line, col, mepc::sv(path));
    mepc::OwnedStr source;
    *source.get() = definition.path;
    return {definition.found, lisp_reader_shim::ToCppRange(definition.range), source.str()};
}

std::vector<LispLspReference> LispLspReferences(const std::vector<std::string> &lines, int line, int col) {
    const auto views = mepc::views(lines);
    struct OwnedReferences {
        LispScopeReferences value;
        ~OwnedReferences() { array_free(&value); }
    } refs{lisp_lsp_references(views.data(), views.size(), line, col)};
    std::vector<LispLspReference> out;
    out.reserve(refs.value.len);
    for (size_t i = 0; i < refs.value.len; ++i) {
        const LispScopeReference &ref = refs.value.items[i];
        out.push_back({lisp_reader_shim::ToCppRange(ref.range), ref.write, ref.definition});
    }
    return out;
}

LispLspRenameTarget LispLspPrepareRename(const std::vector<std::string> &lines, int line, int col) {
    const auto views = mepc::views(lines);
    const LispRenameTarget target = lisp_lsp_prepare_rename(views.data(), views.size(), line, col);
    mepc::OwnedStr placeholder;
    *placeholder.get() = target.placeholder;
    return {target.found, lisp_reader_shim::ToCppRange(target.range), placeholder.str()};
}

std::vector<LispLspTextEdit> LispLspRename(const std::vector<std::string> &lines, int line, int col,
                                           const std::string &new_name, std::string *error) {
    const auto views = mepc::views(lines);
    struct OwnedRename {
        LispRenameResult value;
        ~OwnedRename() { lisp_lsp_rename_result_free(&value); }
    } rename{lisp_lsp_rename(views.data(), views.size(), line, col, mepc::sv(new_name))};
    if (rename.value.error.len && error) *error = mepc::to_std(rename.value.error);
    std::vector<LispLspTextEdit> out;
    out.reserve(rename.value.references.len);
    for (size_t i = 0; i < rename.value.references.len; ++i) {
        const LispScopeReference &ref = rename.value.references.items[i];
        out.push_back({lisp_reader_shim::ToCppRange(ref.range), new_name});
    }
    return out;
}

// --- Signature help ----------------------------------------------------

LispLspSignature LispLspSignatureHelp(const std::vector<std::string> &lines, int line, int col,
                                      const std::string &path) {
    const auto views = mepc::views(lines);
    struct OwnedSignature {
        LispDocumentSignature value;
        ~OwnedSignature() { lisp_lsp_signature_free(&value); }
    } signature{lisp_lsp_signature(views.data(), views.size(), line, col, mepc::sv(path))};
    const auto &value = signature.value;
    return {value.found, mepc::to_std(value.label), mepc::to_std(value.documentation),
            mepc::to_std(value.parameters.params), value.parameters.active};
}

// --- Formatting -------------------------------------------------------

std::vector<LispLspTextEdit> LispLspFormat(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    LispDocumentEdit edit = lisp_lsp_document_format(views.data(), views.size());
    mepc::OwnedStr replacement;
    *replacement.get() = edit.text;
    if (!edit.changed) return {};
    return {{lisp_reader_shim::ToCppRange(edit.range), replacement.str()}};
}
