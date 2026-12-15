#ifndef MEP_RUBY_LSP_LOCALS_H
#define MEP_RUBY_LSP_LOCALS_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RUBY_LOCAL_PARAM, RUBY_LOCAL_ASSIGNMENT, RUBY_LOCAL_BLOCK, RUBY_LOCAL_RESCUE, RUBY_LOCAL_FOR } RubyLocalKind;
typedef struct {
    StrView name;
    RubyLocalKind kind;
    TSNode definition, value, owner;
} RubyLocal;
typedef ARRAY(RubyLocal) RubyLocals;
typedef struct { TSNode node; bool definition; } RubyOccurrence;
typedef ARRAY(RubyOccurrence) RubyOccurrences;

RubyLocals ruby_lsp_locals(StrView source, TSNode root, uint32_t offset);
void ruby_lsp_locals_free(RubyLocals *locals);
RubyOccurrences ruby_lsp_local_occurrences(StrView source, TSNode root, const RubyLocal *local);
RubyOccurrences ruby_lsp_word_occurrences(StrView source, TSNode root, TSNode target);
void ruby_lsp_occurrences_free(RubyOccurrences *occurrences);
bool ruby_lsp_valid_local_name(StrView name);

#ifdef __cplusplus
}
#endif
#endif
