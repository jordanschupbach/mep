// mep's Tcl language server, analysis half: see tcl_lsp.h.
//
// The document is parsed with tcl_parse.h (a port of Tcl's own parser), and
// every script Tcl would run is parsed in place: proc bodies, the bodies and
// conditions of if/while/for/foreach/switch/try/catch, namespace eval and
// class definitions, `[...]` substitutions, braced `expr` arguments. A syntax
// error anywhere is reported with Tcl's message, where tclsh points.
//
// Variables are tracked per proc (and per namespace outside procs); the lints
// are calibrated on Tcl's, Tk's and tcllib's sources (help/tcl-lsp.org):
//   syntax-error       Tcl's parser rejects a script or an expression
//   wrong-args         a built-in command or subcommand gets an argument count
//                      tclsh refuses ("wrong # args"), with Tcl's usage line
//   unknown-subcommand an ensemble (string, dict, file, ...) has no such subcommand
//   unused-variable    a proc sets a local variable and never reads it
//   unbraced-expr      an expression with substitutions that is not in braces
//   missing-dollar     a local variable's name where its value is expected
#include "tcl_lsp.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <unordered_map>

#include "base/cxx_shim.h"
#include "tcl_lsp_vocab_lookup.h"
#include "tcl_lsp_index.h"
#include "tcl_lsp_document.h"
#include "tcl_lsp_completion.h"
#include "tcl_lsp_help.h"
#include "tcl_lsp_lint.h"
#include "tcl_lsp_walk.h"
#include "tcl_lsp_workspace.h"

namespace {


using Span = TclLspSpan;

using VarSite = TclLspVarSite;

// --- Vocabulary -------------------------------------------------------------------------

// Preserve the legacy completion order of these two unordered maps.
TclLspCompletionOrder CompletionOrder() {
    static const auto order = [] {
        const auto legacy_order = [](TclVocabGroup group) {
            size_t count = 0;
            const TclLspApi *rows = tcl_lsp_vocab_group(group, &count);
            std::unordered_map<std::string, const TclLspApi *> map;
            for (size_t i = 0; i < count; ++i) map[rows[i].name] = &rows[i];
            std::vector<const TclLspApi *> pointers;
            pointers.reserve(map.size());
            for (const auto &entry : map) pointers.push_back(entry.second);
            return pointers;
        };
        return std::pair{legacy_order(TCL_VOCAB_FUNCTION), legacy_order(TCL_VOCAB_VARIABLE)};
    }();
    return {order.first.data(), order.second.data(), order.first.size(), order.second.size()};
}

struct OwnedNames {
    StrList names{};
    ~OwnedNames() { strlist_free(&names); }

    std::vector<std::string> strings() const {
        std::vector<std::string> out;
        out.reserve(names.len);
        for (size_t i = 0; i < names.len; ++i) out.emplace_back(mepc::view(names.items[i]));
        return out;
    }
};



}  // namespace

class TclLspDocument {
public:
    explicit TclLspDocument(const std::vector<StrView> &lines, StrView path)
        : state(tcl_lsp_document_new(lines.data(), lines.size(), path), tcl_lsp_document_free) {}

    std::unique_ptr<TclLspDocumentState, decltype(&tcl_lsp_document_free)> state;

    int Off(int line, int col) const {
        return tcl_lsp_text_offset(state->line_starts.items, state->line_starts.len,
                                   static_cast<int>(state->text.len), line, col);
    }
    TclLspRange Range(int start, int end) const {
        TclLspRange range;
        tcl_lsp_text_range(state->line_starts.items, state->line_starts.len, start, end, &range);
        return range;
    }

};

namespace {

void SortDiagnostics(TclLspDocument &doc) {
    size_t count = 0;
    TclLspDiagRow *rows = tcl_lsp_lint_rows(doc.state->lint, &count);
    if (count > 1) {
        std::sort(rows, rows + count, [](const TclLspDiagRow &a, const TclLspDiagRow &b) {
            return a.start != b.start ? a.start < b.start : sv_cmp(str_view(&a.code), str_view(&b.code)) < 0;
        });
    }
}

struct ReferenceSites {
    TclLspVarSites sites{};
    ~ReferenceSites() { free(sites.items); }

    void preserve_order() {
        if (sites.len > 1) {
            std::sort(sites.items, sites.items + sites.len,
                      [](const VarSite &a, const VarSite &b) { return a.start < b.start; });
            tcl_lsp_var_sites_deduplicate(&sites);
        }
    }
};

void CollectReferences(const TclLspDocument &doc, int off, ReferenceSites &out) {
    if (tcl_lsp_records_references(doc.state->records, doc.state->procs, doc.state->variables, off, &out.sites))
        out.preserve_order();
}

TclLspWorkspace *Workspace();

}  // namespace

static std::vector<StrView> LineViews(const std::vector<std::string> &lines) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    return views;
}

std::shared_ptr<const TclLspDocument> TclLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<TclLspDocument>(LineViews(lines), mepc::sv(path));
    SortDiagnostics(*doc);
    return doc;
}

std::string TclLspParseReport(const std::string &text) {
    mepc::OwnedStr report;
    tcl_lsp_document_report(mepc::sv(text), report.get());
    return report.str();
}

std::vector<TclLspDiagnostic> TclLspDiagnostics(const TclLspDocument &doc) {
    std::vector<TclLspDiagnostic> out;
    size_t count = 0;
    const TclLspDiagRow *rows = tcl_lsp_lint_rows(doc.state->lint, &count);
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const TclLspDiagRow &g = rows[i];
        out.push_back({doc.Range(g.start, g.end), static_cast<TclLspSeverity>(g.severity),
                       mepc::to_std(g.code), mepc::to_std(g.message), g.unnecessary});
    }
    return out;
}

std::string TclLspFormatDiagnostic(const std::string &path, const TclLspDiagnostic &d) {
    mepc::OwnedStr out;
    tcl_lsp_lint_format(out.get(), mepc::sv(path), d.range.line, d.range.col,
                        static_cast<TclLspDiagSeverity>(d.severity), mepc::sv(d.code), mepc::sv(d.message));
    return out.str();
}

bool TclLspDiagnosticFails(const TclLspDiagnostic &d) {
    return tcl_lsp_lint_fails(static_cast<TclLspDiagSeverity>(d.severity));
}

std::vector<TclLspCompletionItem> TclLspCompletions(const TclLspDocument &doc, int line, int col) {
    struct Completion {
        TclLspCompletionResult result{};
        ~Completion() { tcl_lsp_completion_free(&result); }
    } completion;
    tcl_lsp_complete(doc.state->lines.items, doc.state->line_starts.items, doc.state->lines.len, doc.state->scopes, doc.state->variables,
                     doc.state->records, CompletionOrder(), line, col, &completion.result);
    const auto &result = completion.result;
    std::vector<TclLspCompletionItem> out;
    out.reserve(result.rows.len);
    for (size_t i = 0; i < result.rows.len; ++i) {
        const auto &row = result.rows.items[i];
        const std::string label(mepc::view(row.label));
        out.push_back({label, label, static_cast<TclLspKind>(row.kind), std::string(mepc::view(row.detail)),
                       std::string(mepc::view(row.documentation)), result.start, result.end});
    }
    return out;
}

TclLspHoverInfo TclLspHover(const TclLspDocument &doc, int line, int col) {
    const TclLspHelpContext ctx{str_view(&doc.state->text), str_view(&doc.state->path), doc.state->lines.items, doc.state->lines.len,
                               doc.state->scopes, doc.state->variables, doc.state->records, doc.state->procs,
                               Workspace(), tcl_lsp_document_load_defs};
    Span range;
    mepc::OwnedStr text;
    if (!tcl_lsp_hover(&ctx, doc.state->functions.items, doc.state->functions.len, doc.Off(line, col), &range, text.get())) return {};
    return {true, text.str(), doc.Range(range.start, range.end)};
}

TclLspSignatureHelp TclLspSignatureAt(const TclLspDocument &doc, int line, int col) {
    TclLspSignatureHelp out;
    const TclLspHelpContext ctx{str_view(&doc.state->text), str_view(&doc.state->path), doc.state->lines.items, doc.state->lines.len,
                               doc.state->scopes, doc.state->variables, doc.state->records, doc.state->procs,
                               Workspace(), tcl_lsp_document_load_defs};
    struct Signature {
        TclLspSignature result{};
        ~Signature() { tcl_lsp_help_signature_free(&result); }
    } signature;
    if (!tcl_lsp_signature(&ctx, doc.Off(line, col), &signature.result)) return out;
    out.found = true;
    out.label = mepc::to_std(signature.result.label);
    out.documentation = mepc::to_std(signature.result.documentation);
    for (size_t i = 0; i < signature.result.params.len; ++i)
        out.params.emplace_back(mepc::view(signature.result.params.items[i]));
    out.active_param = signature.result.active;
    return out;
}

std::vector<TclLspLocation> TclLspDefinition(const TclLspDocument &doc, int line, int col) {
    ReferenceSites refs;
    CollectReferences(doc, doc.Off(line, col), refs);
    const VarSite *site = tcl_lsp_sites_definition(&refs.sites);
    if (!site) return {};
    return {{doc.Range(site->start, site->end)}};
}

std::vector<TclLspReference> TclLspReferences(const TclLspDocument &doc, int line, int col) {
    ReferenceSites refs;
    CollectReferences(doc, doc.Off(line, col), refs);
    std::vector<TclLspReference> out;
    out.reserve(refs.sites.len);
    for (size_t i = 0; i < refs.sites.len; ++i) {
        const VarSite &site = refs.sites.items[i];
        out.push_back({doc.Range(site.start, site.end), site.def});
    }
    return out;
}

TclLspRenameTarget TclLspPrepareRename(const TclLspDocument &doc, int line, int col) {
    Span span;
    StrView name;
    if (!tcl_lsp_records_rename_target(doc.state->records, doc.state->procs, doc.state->variables,
                                       str_view(&doc.state->text), doc.Off(line, col), &span, &name)) return {};
    TclLspRenameTarget result;
    result.found = true;
    result.range = doc.Range(span.start, span.end);
    result.placeholder = mepc::view(name);
    return result;
}

std::vector<TclLspTextEdit> TclLspRename(const TclLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error) {
    ReferenceSites refs;
    mepc::OwnedStr message;
    bool sort_sites = false;
    if (!tcl_lsp_records_rename(doc.state->records, doc.state->procs, doc.state->variables, str_view(&doc.state->text),
                                doc.Off(line, col), mepc::sv(new_name), &refs.sites, &sort_sites, message.get())) {
        *error = message.str();
        return {};
    }
    if (sort_sites) refs.preserve_order();
    std::vector<TclLspTextEdit> edits;
    edits.reserve(refs.sites.len);
    for (size_t i = 0; i < refs.sites.len; ++i) {
        const VarSite &site = refs.sites.items[i];
        edits.push_back({doc.Range(site.start, site.end), new_name});
    }
    return edits;
}

std::vector<TclLspSymbol> TclLspSymbols(const TclLspDocument &doc) {
    std::vector<TclLspSymbol> out;
    const size_t count = tcl_lsp_records_symbol_count(doc.state->records);
    const TclLspSymbolRecord *symbols = tcl_lsp_records_symbols(doc.state->records);
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const auto &s = symbols[i];
        out.push_back({mepc::to_std(s.name), mepc::to_std(s.detail), static_cast<TclLspSymbolKind>(s.kind),
                       doc.Range(s.range.start, s.range.end), doc.Range(s.selection.start, s.selection.end), s.parent});
    }
    return out;
}

std::vector<TclLspFold> TclLspFolds(const TclLspDocument &doc) {
    struct FoldStorage {
        TclLspFoldRows rows{};
        ~FoldStorage() { free(rows.items); }
    } storage;
    tcl_lsp_text_folds(doc.state->line_starts.items, doc.state->line_starts.len, doc.state->folds.items, doc.state->folds.len,
                       doc.state->lines.items, doc.state->lines.len, &storage.rows);
    std::vector<TclLspFold> out;
    out.reserve(storage.rows.len);
    for (size_t i = 0; i < storage.rows.len; ++i) {
        const auto &fold = storage.rows.items[i];
        out.push_back({fold.start_line, fold.end_line, fold.comment ? "comment" : ""});
    }
    std::sort(out.begin(), out.end(),
              [](const TclLspFold &a, const TclLspFold &b) { return a.start_line < b.start_line; });
    return out;
}

std::vector<TclLspTextEdit> TclLspFormat(const std::vector<std::string> &lines, int width, std::string *error) {
    const auto views = LineViews(lines);
    mepc::OwnedStr replacement, message;
    TclLspRange range;
    if (tcl_lsp_text_format(views.data(), views.size(), width, &range, replacement.get(), message.get()))
        return {{range, replacement.str()}};
    if (message.get()->len) *error = message.str();
    return {};
}

// --- Procs of other files -----------------------------------------------------------

std::string TclLspUriToPath(const std::string &uri) {
    mepc::OwnedStr path;
    tcl_lsp_uri_path(mepc::sv(uri), path.get());
    return path.str();
}

namespace {

TclLspWorkspace *Workspace() {
    static const std::unique_ptr<TclLspWorkspace, decltype(&tcl_lsp_workspace_free)> workspace{
        tcl_lsp_workspace_new(tcl_workspace_defs_free), tcl_lsp_workspace_free};
    return workspace.get();
}

std::vector<std::string> ProjectNames(const StrList &names) {
    std::vector<std::string> result;
    result.reserve(names.len);
    for (size_t i = 0; i < names.len; ++i) result.emplace_back(mepc::view(names.items[i]));
    return result;
}

TclLspProcDoc ProjectProc(const TclWorkspaceProc *proc) {
    if (!proc) return {};
    return {true, proc->method, mepc::to_std(proc->klass), mepc::to_std(proc->qname),
            mepc::to_std(proc->written), mepc::to_std(proc->params_label), ProjectNames(proc->params),
            mepc::to_std(proc->doc), mepc::to_std(proc->path), proc->line};
}

}  // namespace

void TclLspSetSearchPath(const std::vector<std::string> &dirs) {
    const auto paths = LineViews(dirs);
    tcl_lsp_workspace_set_paths(Workspace(), paths.data(), paths.size());
}

std::vector<std::string> TclLspTclFilesIn(const std::vector<std::string> &dirs) {
    const auto paths = LineViews(dirs);
    OwnedNames out;
    tcl_lsp_workspace_list(paths.data(), paths.size(), &out.names);
    return out.strings();
}

std::vector<std::string> TclLspSearchFiles(const TclLspDocument &doc) {
    OwnedNames out;
    tcl_lsp_workspace_search(Workspace(), str_view(&doc.state->path), doc.state->lines.items, doc.state->lines.len, &out.names);
    return out.strings();
}

TclLspProcDoc TclLspFindProc(const std::string &name, const std::vector<std::string> &files, const std::string &ns) {
    const auto paths = LineViews(files);
    return ProjectProc(tcl_workspace_find_proc(Workspace(), tcl_lsp_document_load_defs, paths.data(), paths.size(),
                                               mepc::sv(name), mepc::sv(ns)));
}

TclLspClassDoc TclLspFindClass(const std::string &name, const std::vector<std::string> &files, const std::string &ns) {
    const auto paths = LineViews(files);
    const auto *klass = tcl_workspace_find_class(Workspace(), tcl_lsp_document_load_defs, paths.data(), paths.size(),
                                                mepc::sv(name), mepc::sv(ns));
    if (!klass) return {};
    return {true, mepc::to_std(klass->qname), ProjectNames(klass->supers), mepc::to_std(klass->doc),
            mepc::to_std(klass->path), klass->line};
}

TclLspProcDoc TclLspFindMethod(const std::string &klass, const std::string &method,
                               const std::vector<std::string> &files, const std::string &ns) {
    const auto paths = LineViews(files);
    return ProjectProc(tcl_workspace_find_method(Workspace(), tcl_lsp_document_load_defs, paths.data(), paths.size(),
                                                 mepc::sv(klass), mepc::sv(method), mepc::sv(ns)));
}

std::vector<TclLspProcDoc> TclLspFindMethods(const std::string &method, const std::vector<std::string> &files) {
    struct Methods {
        TclWorkspaceMethods rows{};
        ~Methods() { free(rows.items); }
    } found;
    const auto paths = LineViews(files);
    tcl_workspace_find_methods(Workspace(), tcl_lsp_document_load_defs, paths.data(), paths.size(), mepc::sv(method), &found.rows);
    std::vector<TclLspProcDoc> out;
    out.reserve(found.rows.len);
    for (size_t i = 0; i < found.rows.len; ++i) out.push_back(ProjectProc(found.rows.items[i]));
    return out;
}

std::vector<std::string> TclLspClassMethods(const std::string &qname, const std::vector<std::string> &files) {
    const auto paths = LineViews(files);
    OwnedNames out;
    tcl_workspace_class_methods(Workspace(), tcl_lsp_document_load_defs, paths.data(), paths.size(), mepc::sv(qname), &out.names);
    return out.strings();
}

std::string TclLspClassMarkdown(const TclLspClassDoc &c) {
    const auto supers = LineViews(c.supers);
    mepc::OwnedStr text;
    tcl_lsp_help_class(mepc::sv(c.qname), supers.data(), supers.size(), mepc::sv(c.doc),
                       mepc::sv(c.path), c.line, text.get());
    return text.str();
}

std::string TclLspProcMarkdown(const TclLspProcDoc &p) {
    mepc::OwnedStr text;
    tcl_lsp_help_proc(p.method, mepc::sv(p.qname), mepc::sv(p.params_label), mepc::sv(p.doc),
                      mepc::sv(p.path), p.line, text.get());
    return text.str();
}

std::string TclLspBuiltinDoc(const std::string &name) {
    mepc::OwnedStr out;
    tcl_lsp_vocab_doc(mepc::sv(name), out.get());
    return out.str();
}
