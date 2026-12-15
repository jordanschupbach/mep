#ifndef MEP_GO_LSP_PKGDOC_WIRE_H
#define MEP_GO_LSP_PKGDOC_WIRE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspDocSource {
    StrView path, text;
} GoLspDocSource;

void go_lsp_package_doc(Str *out, StrView name, StrView dir, const GoLspDocSource *files, size_t count);
void go_lsp_package_member_doc(Str *out, StrView receiver, StrView member, StrView dir,
                               GoLspDocSource file, StrView before);
bool go_lsp_package_exports(Str *out, StrView pkg, StrView dir, bool all);

#ifdef __cplusplus
}
#endif
#endif
