#ifndef MEP_LISP_LSP_LIBRARY_CXX_H
#define MEP_LISP_LSP_LIBRARY_CXX_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "lisp_lsp_library.h"

using LispLibDef = LispLibSourceDef;
using LispLibPackage = LispLibSourcePackage;
using LispLibFile = LispLibIndexedSource;

/** @brief The signature lines of a docstring for `name`: each `(name ...)` line's text inside the parens
 *         after the name, e.g. "a &optional (b 10)" for `  (add a &optional (b 10)) → integer`. */
std::vector<std::string> LispLibDocSignatures(std::string_view doc, std::string_view lower_name);

/** @brief Renders a Rosetta-style docstring as markdown: indented runs become code blocks, ``` fences pass. */
std::string LispLibDocMarkdown(std::string_view doc);

/** @brief The merged index a document sees. */
class LispLibrary {
public:
    using Entry = std::unique_ptr<LispLibCachedIndex, decltype(&lisp_lib_cached_index_release)>;
    explicit LispLibrary(Entry entry);

    /** @brief A package by canonical name or global nickname, or null. */
    const LispLibPackage *Package(std::string_view name) const;
    /** @brief The file defining a package (by its primary name), or null. */
    const LispLibFile *FileOf(const LispLibPackage *p) const;
    /** @brief The definitions of `symbol` (canonical) in the package with primary name `pkg`, source order. */
    std::vector<const LispLibDef *> Defs(const std::string &pkg, const std::string &symbol) const;
    /** @brief The symbol names (canonical) with definitions in a package, sorted. */
    std::vector<std::string> Symbols(const std::string &pkg) const;
    /** @brief The file a definition comes from. */
    const LispLibFile *FileOfDef(const LispLibDef *d) const;

    const LispLibView *View() const { return view_; }

private:
    Entry entry_;
    const LispLibView *view_;
};

/** @brief The `.asd` files a document's project offers (see the header comment), cached briefly. */
std::vector<std::string> LispLibAsdFiles(const std::string &doc_path);

#endif  // MEP_LISP_LSP_LIBRARY_CXX_H
