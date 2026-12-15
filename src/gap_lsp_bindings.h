#ifndef MEP_GAP_LSP_BINDINGS_H
#define MEP_GAP_LSP_BINDINGS_H

#include "base/array.h"
#include "base/map.h"
#include "gap_expression.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapBinding {
    Str name;
    char kind;           /* p: parameter, l: local, g: global */
    int decl_tok, func;  /* Function 0 is the file. */
    int reads, writes, isbound, unbinds, loop_writes;
} GapBinding;

typedef struct GapOccurrence {
    int tok, binding;
    char how;           /* d: declaration, r: read, w: write, b: IsBound, u: Unbind, s: string */
    int func;           /* Innermost function, or -1 at the top level. */
} GapOccurrence;

typedef ARRAY(int) GapTokenList;

typedef struct GapBindings {
    ARRAY(GapBinding) records;
    ARRAY(GapOccurrence) occurrences;
    ARRAY(int) by_token;
    StrMap globals;
    StrMap bound_from;
    StrMap definitions;
    StrMap fields;
    StrList definition_names, field_names;
} GapBindings;

void gap_bindings_init(GapBindings *bindings, size_t token_count);
void gap_bindings_free(GapBindings *bindings);
int gap_binding_add(GapBindings *bindings, StrView name, char kind, int decl, int function);
int gap_binding_global(GapBindings *bindings, StrView name);
void gap_binding_occurrence(GapBindings *bindings, int token, int binding, char how, int function);
const GapOccurrence *gap_binding_at(const GapBindings *bindings, int token);
void gap_binding_loop_write(GapBindings *bindings, int token);
void gap_binding_mark_bound(GapBindings *bindings, StrView name, int token);
int gap_binding_bound_from(const GapBindings *bindings, StrView name);

const GapTokenList *gap_binding_definitions(const GapBindings *bindings, StrView name);
void gap_bindings_walk(GapBindings *bindings, const GapNativeParse *parse,
                       void (*function_named)(void *ctx, int node, StrView name), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
