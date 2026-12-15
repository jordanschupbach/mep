#ifndef MEP_BASH_LSP_INDEX_H
#define MEP_BASH_LSP_INDEX_H

// Private to mep-bash-lsp's analysis files (bash_lsp*.cpp): the parse of a
// document plus every variable and function occurrence in it, resolved to
// a scope. See bash_lsp.h for the scoping rules.

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "bash_parse.h"
#include "bash_lsp_records.h"

namespace bash_lsp {

using OccKind = BashOccKind;
using Occurrence = BashOccurrence;
using FunctionDef = BashFunctionDef;
using VarInfo = BashIndexVarInfo;

struct Index {
    std::vector<std::string> lines;
    BashParseResult parse;
    ~Index() { bash_index_records_free(&records); }

    BashIndexRecords records{};
    std::span<const Occurrence> Vars() const { return {records.vars.items, records.vars.len}; }
    std::span<const Occurrence> Funcs() const { return {records.calls.items, records.calls.len}; }
    std::span<const FunctionDef> Functions() const { return {records.definitions.items, records.definitions.len}; }

    void CollectSimple(const BashCommand *function, const BashIndexCommandInput &input) {
        bash_index_collect_simple(&records, scopes_.get(), function, &input);
    }

    const BashCommand *Scope(const BashCommand *function, std::string_view name) const {
        return function && bash_index_has_local(scopes_.get(), function, sv_make(name.data(), name.size()))
                   ? function : nullptr;
    }

    const VarInfo *Info(const BashCommand *scope, std::string_view name) const {
        return bash_index_find_var(scopes_.get(), scope, sv_make(name.data(), name.size()));
    }

    void FinishRecords() { bash_index_records_finish(&records, scopes_.get()); }

    /** @brief The occurrences (variables or functions) touching a position, innermost first. */
    const Occurrence *VarAt(int line, int col) const;
    const Occurrence *FuncAt(int line, int col) const;
    /** @brief Whether a function of this name is defined anywhere in the file. */
    bool DefinesFunction(const std::string &name) const;

private:
    std::unique_ptr<BashIndexScopes, decltype(&bash_index_scopes_free)> scopes_{
        bash_index_scopes_new(), bash_index_scopes_free};
};

/** @brief Parses and indexes a document. */
std::unique_ptr<Index> BuildIndex(const std::vector<std::string> &lines);

/** @brief The literal text of a word when it is one unquoted literal (no quotes, escapes or expansions). */
bool PlainWord(const BashWord &w, std::string *out);

/** @brief The first character offset of a line that is not a blank, or -1 for a blank line. */
int FirstNonBlank(const std::string &line);

/** @brief Whether a variable is one bash or the environment provides (PATH, HOME, BASH_SOURCE, ...). */
bool IsKnownShellVariable(const std::string &name);

}  // namespace bash_lsp

#endif  // MEP_BASH_LSP_INDEX_H
