// C++ adapters for the Common Lisp language server.
#include "lisp_lsp_library_cxx.h"

#include "base/cxx_shim.h"
#include "lisp_lsp_library_doc.h"

namespace {

struct OwnedStrings {
    StrList value;
    ~OwnedStrings() { strlist_free(&value); }
};

}  // namespace

std::vector<std::string> LispLibDocSignatures(std::string_view doc, std::string_view lower_name) {
    OwnedStrings signatures{lisp_lib_doc_signatures(mepc::sv(doc), mepc::sv(lower_name))};
    return mepc::to_std(signatures.value);
}

std::string LispLibDocMarkdown(std::string_view doc) {
    mepc::OwnedStr result;
    *result.get() = lisp_lib_doc_markdown(mepc::sv(doc));
    return result.str();
}

LispLibrary::LispLibrary(Entry entry)
    : entry_(std::move(entry)), view_(lisp_lib_library_view(entry_.get())) {}

const LispLibPackage *LispLibrary::Package(std::string_view name) const {
    return static_cast<const LispLibPackage *>(lisp_lib_view_package(view_, mepc::sv(name)));
}

const LispLibFile *LispLibrary::FileOf(const LispLibPackage *p) const {
    return static_cast<const LispLibFile *>(lisp_lib_view_package_file(view_, p));
}

const LispLibFile *LispLibrary::FileOfDef(const LispLibDef *d) const {
    return static_cast<const LispLibFile *>(lisp_lib_view_def_file(view_, d));
}

std::vector<const LispLibDef *> LispLibrary::Defs(const std::string &pkg, const std::string &symbol) const {
    const LispLibViewDefs defs = lisp_lib_view_defs(view_, mepc::sv(pkg), mepc::sv(symbol));
    std::vector<const LispLibDef *> result;
    result.reserve(defs.count);
    for (size_t i = 0; i < defs.count; ++i) result.push_back(static_cast<const LispLibDef *>(defs.items[i]));
    return result;
}

std::vector<std::string> LispLibrary::Symbols(const std::string &pkg) const {
    OwnedStrings symbols{lisp_lib_view_symbols(view_, mepc::sv(pkg))};
    return mepc::to_std(symbols.value);
}

std::vector<std::string> LispLibAsdFiles(const std::string &doc_path) {
    OwnedStrings paths{lisp_lib_document_asds(mepc::sv(doc_path))};
    return mepc::to_std(paths.value);
}
