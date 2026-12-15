#ifndef MEP_CPP_LSP_INDEX_H
#define MEP_CPP_LSP_INDEX_H

#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
// --- C++ shim ---------------------------------------------------------

#include <string>
#include <vector>

#include "cpp_ast.h"
#include "cpp_lsp_symbol_kind.h"
#include "cpp_lsp.h"

// The scope model behind mep's C++ language server: one pass over the
// syntax tree that produces every declaration in the file, the scopes
// they live in, and every place a name is used. Both halves of the
// analysis read it, including diagnostics, completion, hover, definition,
// references, and signature help.
//
// What it models, and what it deliberately does not:
//   - Namespaces (re-opened ones merge), classes with their base
//     classes, functions with their parameters, and every nested block.
//     Using-directives and using-declarations are recorded per scope, so
//     lookup honours them.
//   - Types are tracked as *written*, not deduced: a variable knows the
//     spelling of its declared type and the bare name inside it, which
//     is enough to offer members of a class defined in this file. `auto`
//     is followed only where the initializer says so outright
//     (`auto p = Point(...)`).
//   - Overloads are kept as separate symbols under the same name; the
//     argument-count check is the only thing that cares, and it steps
//     aside as soon as a name has more than one.
//   - Nothing here reads another file. A base class, a member or a type
//     from a header this server never opened resolves to nothing, and
//     every feature treats "not found" as "say nothing" rather than as
//     "report a problem".


// Owns the native frontend alongside the scopes and symbols that borrow its tree.
struct CppIndex : CppIndexData {
    CppIndex() : CppIndexData{} {}
    CppIndex(CppIndex &&other) noexcept : CppIndexData(other) {
        static_cast<CppIndexData &>(other) = {};
    }
    CppIndex &operator=(CppIndex &&other) noexcept {
        if (this != &other) {
            cpp_index_free(this);
            static_cast<CppIndexData &>(*this) = other;
            static_cast<CppIndexData &>(other) = {};
        }
        return *this;
    }
    ~CppIndex() { cpp_index_free(this); }
};

/**
 * @brief Parses a document and builds its scope model, symbols and name occurrences.
 * @param lines the document's text, one entry per line
 * @param opts filesystem-resolution and predefined-macro options
 * @return the index every feature answers from
 */
CppIndex BuildCppIndex(const std::vector<std::string> &lines, const CppLspOptions &opts);

/** @brief Finds the innermost scope containing a position, or 0 (the file scope). */
int CppScopeAt(const CppIndex &index, const CppPos &pos);

/** @brief Finds the occurrence covering a position, or nullptr. */
const CppOccurrence *CppOccurrenceAt(const CppIndex &index, int line, int col);

/**
 * @brief Looks a name up from a scope outward, honouring base classes and using-directives.
 * @return the symbol index, or -1 when the name is not declared in this file
 */
int CppLookupName(const CppIndex &index, int scope, const std::string &name);

/**
 * @brief Looks a name up from a scope outward, optionally considering only names that are types.
 * @param types_only when true, skips a constructor, function or variable that shares the type's name
 */
int CppLookupNameFiltered(const CppIndex &index, int scope, const std::string &name, bool types_only);

/** @brief Looks a member name up in a class scope and its base classes. */
int CppLookupMember(const CppIndex &index, int class_scope, const std::string &name);

std::vector<int> CppGuessMembers(const CppIndex &index, const std::string &name, bool hover, std::string *note);
std::string CppNearestName(const CppIndex &index, int scope, const std::string &name);
int CppCallDiagnosticTarget(const CppIndex &index, CppPos pos, StrView name);
int CppInitializerScope(const CppIndex &index, CppPos pos);
int CppDefinitionTarget(const CppIndex &index, int symbol);
int CppCompletionOwner(const CppIndex &index, int scope, const std::string &qualified);
std::vector<int> CppCompletionIds(const CppIndex &index, int scope, const std::string &prefix, bool unqualified);

// The type a written name (`ns::Widget`, `Widget`) refers to from `scope`,
// qualifiers walked, *without* following typedefs or `using` aliases.
int CppLookupTypeName(const CppIndex &index, int scope, const std::string &spelled);

// Finds the constructor of a class or of the class named by an alias.
int CppLookupConstructor(const CppIndex &index, int type_id);

/** @brief Resolves a type's bare name to the class/enum symbol it names, or -1. */
int CppResolveTypeName(const CppIndex &index, int scope, const std::string &type_base);

/** @brief Reports whether a position sits inside a string literal, a character literal or a comment. */
bool CppPositionInLiteral(const CppIndex &index, int line, int col);

/** @brief Returns the identifier at a position, with its byte range, or "" when there is none. */
std::string CppWordAt(const std::vector<std::string> &lines, int line, int col, int *out_start, int *out_end);

/** @brief The comment block immediately above a line, rendered as plain text ("" when there is none). */
std::string CppDocCommentAbove(const CppIndex &index, int line);
// The same, over a bare comment list: a header's declarations are read
// from its parse alone, with no CppIndex built for it.
std::string CppDocCommentAbove(const std::vector<CppComment> &comments, int line);

/**
 * @brief Renders a marker-stripped Doxygen comment as hover text.
 *
 * `@param`/`@tparam`/`@return`/`@throws` become aligned "Parameters:",
 * "Returns:" and "Throws:" sections, `@code` examples keep their
 * indentation and move after the contract, `@see` becomes "See also:",
 * and inline commands such as `@p name` lose their marker.
 */
std::string CppFormatDocComment(const std::string &raw);

/** @brief Renders a symbol the way hover shows it (`int Editor::width` / `void f(int a) const`). */
std::string CppSymbolDetail(const CppSymbol &symbol);

#endif  // __cplusplus

#endif  // MEP_CPP_LSP_INDEX_H
