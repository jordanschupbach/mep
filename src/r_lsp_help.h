#ifndef MEP_R_LSP_HELP_H
#define MEP_R_LSP_HELP_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView topic, package, fallback_topic;
    const StrView *packages;
    size_t package_count;
    bool member;
} RLspHelpQuery;

// Reads installed Rd documentation without sourcing the document or attaching the package.
Str r_lsp_installed_help(const RLspHelpQuery *query, StrView directory);

#ifdef __cplusplus
}

// --- C++ shim
#include "r_lsp.h"

inline std::string RLspInstalledHelp(const RLspHoverInfo &info, const std::string &cwd) {
    std::vector<StrView> packages;
    packages.reserve(info.help_packages.size());
    for (const auto &package : info.help_packages) packages.push_back(mepc::sv(package));
    RLspHelpQuery query{mepc::sv(info.help_topic), mepc::sv(info.help_package), mepc::sv(info.help_fallback_topic),
                       packages.data(), packages.size(), info.help_member};
    Str text = r_lsp_installed_help(&query, mepc::sv(cwd));
    return mepc::take_std(text);
}
#endif

#endif
