#ifndef MEP_PERL_LSP_TARGET_H
#define MEP_PERL_LSP_TARGET_H

#include "perl_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PERL_TARGET_NONE,
    PERL_TARGET_METHOD,
    PERL_TARGET_FUNCTION,
    PERL_TARGET_PACKAGE,
    PERL_TARGET_VARIABLE,
    PERL_TARGET_DECLARATION,
} PerlLspTargetKind;

typedef struct {
    PerlLspTargetKind kind;
    Str name, receiver;
    bool receiver_is_class;
} PerlLspTarget;

typedef struct {
    PerlLspRange range;
    bool declaration;
} PerlLspOccurrence;

typedef ARRAY(PerlLspOccurrence) PerlLspOccurrences;

PerlLspOccurrences perl_lsp_occurrences(const TSTree *tree, StrView source, const PerlLspFile *file,
                                        PerlLspTargetKind kind, StrView name, int line);
bool perl_lsp_valid_rename_name(StrView name);

void perl_lsp_node_at(const TSTree *tree, StrView row, int line, int column, struct TSNode *node);
Str perl_lsp_variable_key(struct TSNode node, StrView source);
PerlLspTarget perl_lsp_target(const PerlLspTypeContext *ctx, struct TSNode node, StrView source, int line);
PerlLspDeclRefs perl_lsp_resolve_target(const PerlLspTypeContext *ctx, PerlLspTargetKind kind, StrView name,
                                        StrView receiver, bool receiver_is_class, struct TSNode node);
bool perl_lsp_variable_declaration(const TSTree *tree, StrView source, StrView key, int line, PerlLspRange *range);

#ifdef __cplusplus
}
#endif
#endif
