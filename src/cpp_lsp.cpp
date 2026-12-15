// C++ adapters for the native C++ language server index and feature APIs.

#include "cpp_lsp.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cpp_ast.h"
#include "cpp_ast_text.h"
#include "cpp_lsp_index.h"
#include "base/cxx_shim.h"
#include "cpp_lsp_lookup.h"
#include "cpp_lsp_header.h"
#include "cpp_lsp_compile_db.h"
#include "cpp_lsp_file_diagnostics.h"
#include "cpp_lsp_completion.h"
#include "cpp_lsp_fold.h"
#include "cpp_lsp_hover.h"
#include "cpp_lsp_navigation.h"
#include "cpp_lsp_signature.h"
#include "cpp_lsp_symbols.h"
#include "cpp_lsp_text.h"

namespace {

// A header's declarations cost one parse each; the budget keeps a
// deeply-including translation unit from making every keystroke slow.

// --- The header cache -------------------------------------------------

CppIndexHeaderCache &HeaderCache() {
    struct CacheOwner {
        CppIndexHeaderCache cache{};
        CacheOwner() {
            cpp_index_header_cache_init(&cache, [](void *header) { cpp_lsp_free_header(static_cast<CppLspHeader *>(header)); });
        }
        ~CacheOwner() { cpp_index_header_cache_free(&cache); }
    };
    static CacheOwner owner;
    return owner.cache;
}

}  // namespace

namespace {

// --- Small helpers ----------------------------------------------------

}  // namespace

std::string CppSymbolDetail(const CppSymbol &symbol) {
    auto detail = cpp_lsp_symbol_detail(str_view(&symbol.name), str_view(&symbol.detail), str_view(&symbol.type_text));
    return mepc::take_std(detail);
}

namespace {

// --- The index builder ------------------------------------------------

}  // namespace

// --- Public index API -------------------------------------------------

CppIndex BuildCppIndex(const std::vector<std::string> &lines, const CppLspOptions &opts) {
    CppIndex index;
    const auto source = mepc::views(lines);
    const auto dirs = mepc::views(opts.include_dirs);
    const auto defines = mepc::views(opts.defines);
    const CppIndexOptions options{
        {mepc::sv(opts.doc_dir), dirs.data(), dirs.size(), defines.data(), defines.size(),
         opts.check_files && !opts.doc_dir.empty()},
        mepc::sv(opts.file_name), opts.check_files, &HeaderCache(), cpp_lsp_compile_path_parent,
        cpp_index_visit_macros_compat,
    };
    cpp_index_build(&index, source.data(), source.size(), &options);
    return index;
}

int CppScopeAt(const CppIndex &index, const CppPos &pos) {
    return cpp_index_scope_at(&index, &pos);
}

const CppOccurrence *CppOccurrenceAt(const CppIndex &index, int line, int col) {
    return cpp_index_occurrence_at(&index.occurrences, line, col);
}

int CppLookupMember(const CppIndex &index, int class_scope, const std::string &name) {
    return cpp_index_lookup_member(&index, class_scope, mepc::sv(name));
}

std::vector<int> CppGuessMembers(const CppIndex &index, const std::string &name, bool hover, std::string *note) {
    struct GuessOwner {
        CppIndexCompletionIds ids{};
        Str note{};
        ~GuessOwner() { array_free(&ids); str_free(&note); }
    } guess;
    guess.note = cpp_index_guess_members(&index, mepc::sv(name), static_cast<int>(CppSymbolKind::Method),
                                         static_cast<int>(CppSymbolKind::Field), hover, &guess.ids);
    *note = mepc::to_std(guess.note);
    if (!guess.ids.len) return {};
    return {guess.ids.items, guess.ids.items + guess.ids.len};
}

std::string CppNearestName(const CppIndex &index, int scope, const std::string &name) {
    return mepc::to_std(cpp_index_nearest_name(&index, scope, mepc::sv(name)));
}

int CppCallDiagnosticTarget(const CppIndex &index, CppPos pos, StrView name) {
    return cpp_index_call_diagnostic_target(&index, pos, name);
}

int CppInitializerScope(const CppIndex &index, CppPos pos) {
    return cpp_index_initializer_scope(&index, pos);
}

int CppDefinitionTarget(const CppIndex &index, int symbol) {
    return cpp_index_definition_target(&index, symbol);
}

int CppCompletionOwner(const CppIndex &index, int scope, const std::string &qualified) {
    return cpp_index_completion_owner(&index, scope, mepc::sv(qualified));
}

std::vector<int> CppCompletionIds(const CppIndex &index, int scope, const std::string &prefix, bool unqualified) {
    struct CompletionOwner {
        CppIndexCompletionIds ids{};
        ~CompletionOwner() { array_free(&ids); }
    } completion;
    cpp_index_completion_ids(&index, scope, mepc::sv(prefix), unqualified, &completion.ids);
    if (!completion.ids.len) return {};
    return {completion.ids.items, completion.ids.items + completion.ids.len};
}

int CppLookupName(const CppIndex &index, int scope, const std::string &name) {
    return CppLookupNameFiltered(index, scope, name, false);
}

int CppLookupNameFiltered(const CppIndex &index, int scope, const std::string &name, bool types_only) {
    return cpp_index_lookup_name(&index, scope, mepc::sv(name), types_only);
}

int CppLookupTypeName(const CppIndex &index, int scope, const std::string &spelled) {
    return cpp_index_lookup_type(&index, scope, mepc::sv(spelled));
}

int CppLookupConstructor(const CppIndex &index, int type_id) {
    return cpp_index_constructor(&index, type_id);
}

int CppResolveTypeName(const CppIndex &index, int scope, const std::string &spelled_type) {
    return cpp_index_resolve_type(&index, scope, mepc::sv(spelled_type));
}

namespace {

CppLspComments CommentView(const std::vector<CppComment> &comments) {
    return {
        &comments, comments.size(),
        [](const void *context, size_t i, CppLexComment *out) {
            const auto &comment = (*static_cast<const std::vector<CppComment> *>(context))[i];
            *out = {{comment.line, comment.col}, {comment.end_line, comment.end_col}, mepc::sv(comment.text),
                    comment.own_line, comment.block, comment.doc};
        },
    };
}

}  // namespace

bool CppPositionInLiteral(const CppIndex &index, int line, int col) {
    return cpp_index_position_in_literal(&index, line, col);
}

std::string CppWordAt(const std::vector<std::string> &lines, int line, int col, int *start, int *end) {
    const StrView text = line >= 0 && static_cast<size_t>(line) < lines.size()
        ? mepc::sv(lines[static_cast<size_t>(line)]) : StrView{};
    return mepc::to_std(cpp_lsp_word_at(text, col, start, end));
}

std::string CppDocCommentAbove(const CppIndex &index, int line) {
    auto result = cpp_lsp_doc_above(cpp_index_comments(&index), line);
    return mepc::take_std(result);
}

std::string CppFormatDocComment(const std::string &raw) {
    auto result = cpp_lsp_format_doc(mepc::sv(raw));
    return mepc::take_std(result);
}

std::string CppDocCommentAbove(const std::vector<CppComment> &comments, int line) {
    auto result = cpp_lsp_doc_above(CommentView(comments), line);
    return mepc::take_std(result);
}


CppDiagnosticRecords CppLspCollectDiagnostics(const std::vector<std::string> &lines, const CppLspOptions &opts) {
    const CppIndex index = BuildCppIndex(lines, opts);
    const auto source = opts.max_line_length > 0 ? mepc::views(lines) : std::vector<StrView>{};
    return cpp_lsp_collect_index_diagnostics(&index, source.data(), source.size(), opts.max_line_length,
                                             opts.check_files && !opts.doc_dir.empty(), !opts.include_dirs.empty());
}

std::vector<CppLspDiagnostic> CppLspDiagnostics(const std::vector<std::string> &lines, const CppLspOptions &opts) {
    struct DiagnosticsOwner {
        CppDiagnosticRecords data;
        ~DiagnosticsOwner() { cpp_lsp_free_diagnostics(&data); }
    } records{CppLspCollectDiagnostics(lines, opts)};
    std::vector<CppLspDiagnostic> result;
    result.reserve(records.data.len);
    for (size_t i = 0; i < records.data.len; i++) {
        const auto &record = records.data.items[i];
        result.push_back({record.pos.line, record.pos.col, record.col_end,
                          static_cast<CppLspSeverity>(record.severity),
                          mepc::to_std(record.code), mepc::to_std(record.message)});
    }
    return result;
}

namespace {

CppLspOptions PositionOptions() {
    // The position-taking features are pure by default: no filesystem,
    // no include resolution. The two that need it (completion inside an
    // `#include`, and go to definition across one) take an options
    // argument of their own.
    CppLspOptions opts;
    opts.check_files = false;
    return opts;
}

}  // namespace

// --- Document symbols -------------------------------------------------

std::vector<CppLspSymbol> CppLspSymbols(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct OutlineOwner {
        CppOutlineSymbols symbols{};
        ~OutlineOwner() { cpp_lsp_outline_free(&symbols); }
    } outline;
    cpp_lsp_collect_symbols(views.data(), views.size(), &outline.symbols);
    std::vector<CppLspSymbol> result;
    result.reserve(outline.symbols.len);
    for (size_t i = 0; i < outline.symbols.len; i++) {
        const auto &entry = outline.symbols.items[i];
        result.push_back({mepc::to_std(entry.name), mepc::to_std(entry.detail), entry.kind, entry.line_start,
                          entry.line_end, entry.sel_col_start, entry.sel_col_end, entry.sel_line, entry.parent});
    }
    return result;
}

// --- Folding ----------------------------------------------------------

std::vector<CppLspFold> CppLspFolds(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    struct FoldOwner {
        CppFoldRanges ranges{};
        ~FoldOwner() { cpp_lsp_folds_free(&ranges); }
    } folds;
    cpp_lsp_folds(views.data(), views.size(), &folds.ranges);
    std::vector<CppLspFold> result;
    result.reserve(folds.ranges.len);
    for (size_t i = 0; i < folds.ranges.len; i++) {
        const auto &range = folds.ranges.items[i];
        result.push_back({range.start_line, range.end_line, range.kind});
    }
    return result;
}

// --- Hover ------------------------------------------------------------

CppLspHoverInfo CppLspHover(const std::vector<std::string> &lines, int line, int col, const CppLspOptions &opts) {
    const CppIndex index = BuildCppIndex(lines, opts);
    const auto source = mepc::views(lines);
    auto info = cpp_index_hover_at(&index, source.data(), source.size(), line, col, cpp_lsp_compile_path_filename);
    return {info.found, mepc::take_std(info.text), info.line, info.col_start, info.col_end};
}

// --- Definition -------------------------------------------------------

CppLspLocation CppLspDefinition(const std::vector<std::string> &lines, int line, int col,
                                const CppLspOptions &opts) {
    const CppIndex index = BuildCppIndex(lines, opts);
    const auto source = mepc::views(lines);
    const auto location = cpp_index_definition_at(&index, source.data(), source.size(), line, col);
    return {location.found, mepc::to_std(location.path), location.line, location.col};
}

// --- References, highlight and rename ---------------------------------

CppLspRefResult CppLspCollectReferences(const std::vector<std::string> &lines, int line, int col) {
    if (line < 0 || static_cast<size_t>(line) >= lines.size()) return {};
    const CppIndex index = BuildCppIndex(lines, PositionOptions());
    return cpp_index_references_at(&index, mepc::sv(lines[static_cast<size_t>(line)]), line, col,
                                   cpp_lsp_compile_path_filename);
}

CppLspReferenceSet CppLspReferences(const std::vector<std::string> &lines, int line, int col) {
    struct ReferenceOwner {
        CppLspRefResult result;
        ~ReferenceOwner() { cpp_lsp_reference_result_free(&result); }
    } owned{CppLspCollectReferences(lines, line, col)};
    const auto &refs = owned.result;
    CppLspReferenceSet result;
    result.name = mepc::to_std(refs.name);
    result.rename_blocked_reason = mepc::to_std(refs.blocked_reason);
    result.found = refs.ranges.len != 0;
    result.refs.reserve(refs.ranges.len);
    for (size_t i = 0; i < refs.ranges.len; i++) {
        const auto &ref = refs.ranges.items[i];
        result.refs.push_back({ref.line, ref.col_start, ref.col_end, ref.is_write});
    }
    return result;
}

// --- Signature help ---------------------------------------------------

CppLspSignature CppLspSignatureHelp(const std::vector<std::string> &lines, int line, int col) {
    return CppLspSignatureHelp(lines, line, col, PositionOptions());
}

CppLspSignature CppLspSignatureHelp(const std::vector<std::string> &lines, int line, int col,
                                    const CppLspOptions &opts) {
    if (line < 0 || static_cast<size_t>(line) >= lines.size()) return {};
    const CppIndex index = BuildCppIndex(lines, opts);
    const auto source = mepc::views(lines);
    struct SignatureOwner {
        CppIndexSignature value;
        ~SignatureOwner() { cpp_index_free_signature(&value); }
    } result{cpp_index_signature_at(&index, source.data(), source.size(), line, col)};
    const auto &value = result.value;
    return {value.found, mepc::to_std(value.label), mepc::to_std(value.documentation),
            mepc::to_std(value.params), mepc::to_std(value.param_docs), value.active_param};
}

// --- Completion -------------------------------------------------------

std::vector<CppLspCompletionItem> CppLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                    const CppLspOptions &opts) {
    if (line < 0 || static_cast<size_t>(line) >= lines.size()) return {};
    const CppIndex index = BuildCppIndex(lines, opts);
    const auto dirs = mepc::views(opts.include_dirs);
    CppIndexOptions options{};
    options.frontend.doc_dir = mepc::sv(opts.doc_dir);
    options.frontend.include_dirs = dirs.data();
    options.frontend.include_count = dirs.size();
    options.check_files = opts.check_files;
    struct CompletionOwner {
        CppIndexCompletions items;
        ~CompletionOwner() { cpp_index_free_completions(&items); }
    } result{cpp_index_complete_at(&index, mepc::sv(lines[static_cast<size_t>(line)]), line, col, &options)};
    std::vector<CppLspCompletionItem> items;
    items.reserve(result.items.len);
    for (size_t i = 0; i < result.items.len; ++i) {
        const auto &item = result.items.items[i];
        const std::string label = mepc::to_std(item.label);
        items.push_back({label, label, item.kind, mepc::to_std(item.detail), mepc::to_std(item.documentation),
                         item.replace_start, item.replace_end});
    }
    return items;
}
