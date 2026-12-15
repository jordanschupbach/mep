#ifndef MEP_APL_LSP_QUERIES_H
#define MEP_APL_LSP_QUERIES_H

#include "apl_lsp_analysis.h"
#include "apl_lsp_completion.h"
#include "apl_lsp_signature.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplQueryLocation { StrView path; AplAnalysisRange range; } AplQueryLocation;
typedef ARRAY(AplQueryLocation) AplQueryLocations;
typedef struct AplQueryReference { AplAnalysisRange range; bool is_definition; } AplQueryReference;
typedef ARRAY(AplQueryReference) AplQueryReferences;
typedef ARRAY(AplAnalysisRange) AplQueryRanges;
typedef struct AplQueryRenameTarget { bool found; AplAnalysisRange range; StrView placeholder; } AplQueryRenameTarget;
typedef struct AplQueryRename { AplQueryRanges ranges; Str error; } AplQueryRename;
typedef struct AplQuerySignature { bool found; AplSignature signature; StrView documentation; } AplQuerySignature;
typedef struct AplQueryCompletions { AplBuiltinCompletions items; int start, end; } AplQueryCompletions;

/* Workspace entries use the resolve_view of an AplAnalysis. Paths, signature
 * parameters and documentation, and rename placeholders borrow from input.
 * Array results own their storage. Signature labels and rename errors own
 * their strings. Release them with array_free, str_free, and the matching
 * completion cleanup function.
 */
AplQueryLocations apl_lsp_definition_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                        size_t count, int line, int col);
AplQueryReferences apl_lsp_references_at(const AplAnalysis *doc, int line, int col);
AplQueryRenameTarget apl_lsp_prepare_rename(const AplAnalysis *doc, int line, int col);
AplQueryRename apl_lsp_rename_at(const AplAnalysis *doc, int line, int col, StrView new_name);
AplQuerySignature apl_lsp_signature_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                       size_t count, int line, int col);
AplQueryCompletions apl_lsp_completions_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                           size_t count, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
