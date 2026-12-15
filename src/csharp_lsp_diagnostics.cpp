// The C# language server's diagnostics: Roslyn's own syntax errors (from
// mep's port of its parser), then lints a single file can show without a
// compiler -- each one Roslyn's own warning where Roslyn has one (same code,
// same wording), calibrated so that code which compiles cleanly gets next to
// nothing. See CsLspDiagnostics in csharp_lsp.h.

#include "csharp_lsp_analysis.h"
#include "csharp_lsp_flow.h"

using namespace cslsp;

namespace {

struct OutputText {
    Str text = STR_INIT;
    ~OutputText() { str_free(&text); }
    std::string Take() const { return {str_cstr(&text), text.len}; }
};

static_assert(static_cast<int>(CsLspSeverity::Error) == CS_LSP_DIAGNOSTIC_ERROR);
static_assert(static_cast<int>(CsLspSeverity::Warning) == CS_LSP_DIAGNOSTIC_WARNING);
static_assert(static_cast<int>(CsLspSeverity::Information) == CS_LSP_DIAGNOSTIC_INFORMATION);
static_assert(static_cast<int>(CsLspSeverity::Hint) == CS_LSP_DIAGNOSTIC_HINT);

}  // namespace

std::vector<CsLspDiagnostic> CsLspDiagnostics(const std::vector<std::string>& lines, const std::string& path) {
    (void)path;
    std::vector<CsLspDiagnostic> output;
    Doc doc(lines);
    CsLspDiagnosticRows rows{};
    const std::unique_ptr<CsLspDiagnosticRows, decltype(&cs_lsp_free_diagnostics)> owner(&rows, cs_lsp_free_diagnostics);
    cs_lsp_run_diagnostics(&doc.tree->ParsedTree(), &rows);
    output.reserve(rows.len);
    for (size_t i = 0; i < rows.len; ++i) {
        const auto& row = rows.items[i];
        CsLspDiagnostic diagnostic;
        diagnostic.range = {row.range.start_line, row.range.start_col, row.range.end_line, row.range.end_col};
        diagnostic.severity = static_cast<CsLspSeverity>(row.severity);
        diagnostic.code.assign(str_cstr(&row.code), row.code.len);
        diagnostic.message.assign(str_cstr(&row.message), row.message.len);
        diagnostic.unnecessary = row.unnecessary;
        output.push_back(std::move(diagnostic));
    }
    return output;
}

std::string CsLspFormatDiagnostic(const std::string &path, const CsLspDiagnostic &d) {
    OutputText output;
    cs_lsp_render_diagnostic(sv_make(path.data(), path.size()), d.range.start_line, d.range.start_col,
                             static_cast<int>(d.severity), sv_make(d.message.data(), d.message.size()),
                             sv_make(d.code.data(), d.code.size()), &output.text);
    return output.Take();
}

bool CsLspDiagnosticFails(const CsLspDiagnostic &d) {
    return cs_lsp_diagnostic_fails(static_cast<int>(d.severity));
}
