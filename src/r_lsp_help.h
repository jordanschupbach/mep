#ifndef MEP_R_LSP_HELP_H
#define MEP_R_LSP_HELP_H

#include "base/str.h"

typedef struct {
    StrView topic, package, fallback_topic;
    const StrView *packages;
    size_t package_count;
    bool member;
} RLspHelpQuery;

// Reads installed Rd documentation without sourcing the document or attaching the package.
Str r_lsp_installed_help(const RLspHelpQuery *query, StrView directory);

#endif
