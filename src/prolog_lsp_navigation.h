#ifndef MEP_PROLOG_LSP_NAVIGATION_H
#define MEP_PROLOG_LSP_NAVIGATION_H

#include "prolog_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef StrView (*PrologLibraryRoot)(void);

typedef struct { Str path; PrologRange range; } PrologLocation;
typedef ARRAY(PrologLocation) PrologLocations;

typedef struct { Str placeholder; PrologRange range; bool found; } PrologRenameTarget;
typedef struct { Str text; PrologRange range; } PrologTextEdit;
typedef ARRAY(PrologTextEdit) PrologTextEdits;

PrologLocations prolog_lsp_definitions(const PrologLspDocument *doc, int line, int col,
                                      PrologLibraryRoot library_root, PrologModuleLoader load_module);
void prolog_lsp_locations_free(PrologLocations *locations);
Str prolog_lsp_hover(const PrologLspDocument *doc, int line, int col, PrologLibraryRoot library_root,
                     PrologModuleLoader load_module, PrologRange *range);
void prolog_lsp_prepare_rename(const PrologLspDocument *doc, int line, int col, PrologRenameTarget *target);
PrologTextEdits prolog_lsp_rename(const PrologLspDocument *doc, int line, int col, StrView name, Str *error);
void prolog_lsp_text_edits_free(PrologTextEdits *edits);

#ifdef __cplusplus
}
#endif
#endif
