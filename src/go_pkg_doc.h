#ifndef MEP_GO_PKG_DOC_H
#define MEP_GO_PKG_DOC_H

#include "go_pkg_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoPkgEntryView {
    StrView kind, signature, doc, file;
    int line;
} GoPkgEntryView;

/** @brief Renders a package entry, with its source location. */
Str go_pkg_entry_markdown(GoPkgEntryView entry, StrView package_name);
Str go_pkg_doc_query(StrView name, StrView dir, const GoLspDocSource *files, size_t count);
Str go_pkg_member_doc(StrView receiver, StrView member, StrView dir, const GoLspDocSource *files, size_t count, StrView before);
StrView go_pkg_import_basename(StrView path);

#ifdef __cplusplus
}
#endif
#endif
