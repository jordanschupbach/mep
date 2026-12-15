#ifndef MEP_APL_LSP_INDEX_H
#define MEP_APL_LSP_INDEX_H

// The other APL files mep's APL language server answers from: every APL
// source under the workspace root the client opened (hidden directories
// and build output skipped), the directories in MEP_APL_PATH
// (colon-separated; where an installed binding such as datamunge's
// generated namespace lives), and the files the client has open. Their
// definitions -- functions, operators, namespaces and namespace members --
// feed hover, completion, signature help and go-to-definition across files.
// Parsed files are cached by path, modification time and size.

#include "apl_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplWorkspaceIndexC AplWorkspaceIndexC;

/* The parser returns an owned document, or NULL. The index releases non-NULL
 * documents on replacement, close or destruction. */
typedef void *(*AplIndexParse)(StrView text, StrView path);
typedef void (*AplIndexRelease)(void *document);
typedef void (*AplIndexVisit)(const void *document, void *context);

AplWorkspaceIndexC *apl_workspace_index_create(AplIndexParse parse, AplIndexRelease release);
void apl_workspace_index_free(AplWorkspaceIndexC *index);
void apl_workspace_index_set_root(AplWorkspaceIndexC *index, StrView root);
/** @brief Takes ownership of document. A NULL entry also shadows the disk file. */
void apl_workspace_index_set_open(AplWorkspaceIndexC *index, StrView path, void *document);
void apl_workspace_index_close(AplWorkspaceIndexC *index, StrView path);
void apl_workspace_index_refresh(AplWorkspaceIndexC *index, StrView path);
/** @brief Visits indexed documents except the given path. The visitor borrows
 * each document for the duration of its call and must not modify the index.
 */
void apl_workspace_index_visit(AplWorkspaceIndexC *index, StrView exclude_path, AplIndexVisit visit, void *context);
size_t apl_workspace_index_file_count(const AplWorkspaceIndexC *index);

bool apl_source_name(StrView name);
/** @brief Splits at newlines, removing one trailing CR from each line. Caller frees the list. */
StrList apl_split_lines(StrView text);

/** @brief Analyzes a source buffer, accepting LF and CRLF line endings. */
AplAnalysis *apl_lsp_analyze_text(StrView text, StrView path);
/** @brief Creates an index that stores owned AplAnalysis documents. */
AplWorkspaceIndexC *apl_lsp_analysis_index_create(void);
typedef ARRAY(const AplResolveDocument *) AplIndexedViews;
/** @brief Returns borrowed analysis views in index order. Free the array only.
 * The views are valid until the next mutation or visit of the index.
 */
AplIndexedViews apl_lsp_index_views(AplWorkspaceIndexC *index, StrView exclude_path);

#ifdef __cplusplus
}

#endif

#endif  // MEP_APL_LSP_INDEX_H
