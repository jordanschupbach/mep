#ifndef MEP_OCTAVE_LSP_SCOPE_H
#define MEP_OCTAVE_LSP_SCOPE_H

#include "base/map.h"
#include "octave_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OCTAVE_LSP_VARIABLE = 1,
    OCTAVE_LSP_PARAMETER = 2,
    OCTAVE_LSP_OUTPUT = 4,
    OCTAVE_LSP_GLOBAL = 8,
    OCTAVE_LSP_LOOP_VARIABLE = 16
};

typedef struct OctaveLspOccurrence {
    int tok, scope;
    bool write, read, command, handle;
} OctaveLspOccurrence;

typedef struct OctaveLspScope {
    int parent, fn;
    bool anon, nested, dynamic;
    StrMap names;
} OctaveLspScope;

typedef struct OctaveLspFunction {
    StrView name;  // Borrows token text.
    int node, name_tok, parent;
    bool method;
} OctaveLspFunction;

typedef struct OctaveLspCasePair {
    int first, second;
} OctaveLspCasePair;

typedef struct OctaveLspScopes {
    ARRAY(OctaveLspScope) scopes;
    ARRAY(OctaveLspOccurrence) occ;
    ARRAY(int) tok_occ, unreachable;
    ARRAY(OctaveLspFunction) functions;
    ARRAY(OctaveLspCasePair) duplicate_cases;
} OctaveLspScopes;

void octave_lsp_scopes_build(const OctaveAst *nodes, const OctaveTokenBuffer *tokens, int root, OctaveLspScopes *result);
void octave_lsp_scopes_free(OctaveLspScopes *result);
unsigned octave_lsp_scope_flags(const OctaveLspScope *scope, StrView name);
int octave_lsp_scope_resolve(const OctaveLspScopes *scopes, StrView name, int scope);

#ifdef __cplusplus
}
#endif
#endif
