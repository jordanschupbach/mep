// Compatibility for macro ordering and Windows path spelling.
#ifdef _WIN32
#include <filesystem>
#endif
#include <string>
#include <unordered_map>

#include "base/cxx_shim.h"
#include "cpp_lsp_compile_db.h"
#include "cpp_lsp_lookup.h"

#ifdef _WIN32
Str cpp_lsp_normalize_compile_path(StrView directory, StrView name) {
    std::filesystem::path path(mepc::to_std(name));
    if (path.is_relative()) path = std::filesystem::path(mepc::to_std(directory)) / path;
    return str_from(mepc::sv(path.lexically_normal().string()));
}

Str cpp_lsp_compile_path_parent(StrView path) {
    return str_from(mepc::sv(std::filesystem::path(mepc::to_std(path)).parent_path().string()));
}

Str cpp_lsp_compile_path_filename(StrView path) {
    return str_from(mepc::sv(std::filesystem::path(mepc::to_std(path)).filename().string()));
}

#endif

void cpp_index_visit_macros_compat(const CppPpMacros *macros, void *context, CppIndexEmitMacro emit) {
    // Preserve the symbol insertion order used by the existing completion API.
    const auto &entries = macros->entries;
    std::unordered_map<std::string, const CppPpMacro *> ordered;
    for (size_t i = 0; i < strmap_len(&entries); ++i) {
        const auto *macro = static_cast<const CppPpMacro *>(strmap_value_at(&entries, i));
        if (!macro->predefined) ordered[mepc::to_std(strmap_key_at(&entries, i))] = macro;
    }
    for (const auto &[name, macro] : ordered) emit(context, mepc::sv(name), macro);
}
