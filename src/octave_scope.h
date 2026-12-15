#ifndef MEP_OCTAVE_SCOPE_H
#define MEP_OCTAVE_SCOPE_H

#include "base/map.h"
#include "octave_ast.h"
#include "octave_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveScope {
    StrMap variables;
    ARRAY(int) commands;
    int parent;
    bool explicit_end;
} OctaveScope;

typedef struct OctaveScopes {
    ARRAY(OctaveScope) scopes;
    ARRAY(int) stack;
    StrList parent_names;
    StrMap all_names;
} OctaveScopes;

void octave_scopes_init(OctaveScopes *scopes);
void octave_scopes_free(OctaveScopes *scopes);
void octave_scope_open(OctaveScopes *scopes, bool has_function, bool nested);
void octave_scope_close_function(OctaveScopes *scopes, bool explicit_end);
void octave_scope_mark_variable(OctaveScopes *scopes, StrView name);
void octave_scope_add_command(OctaveScopes *scopes, int node);
bool octave_scope_name_function(OctaveScopes *scopes, StrView name, StrView file_base,
                                bool qualify_with_file, bool check, bool reject_duplicates);
/** Returns the first conflicting command token, or -1. */
int octave_scope_command_conflict(const OctaveScopes *scopes, const OctaveAst *ast, const OctaveTokenBuffer *tokens);

#ifdef __cplusplus
}
#endif

#endif
