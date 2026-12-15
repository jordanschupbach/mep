#ifndef MEP_RUBY_LSP_EXTRACT_H
#define MEP_RUBY_LSP_EXTRACT_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RUBY_DEF_MODULE, RUBY_DEF_CLASS, RUBY_DEF_METHOD,
    RUBY_DEF_CONSTANT, RUBY_DEF_ATTR, RUBY_DEF_ALIAS,
} RubyDefinitionKind;

typedef struct {
    RubyDefinitionKind kind;
    Str name, owner, fqn, superclass, value, alias_of;
    StrList nesting, includes, extends;
    RubyParams params;
    const char *attr, *visibility;
    TSNode node, selection;
    bool singleton, documented;
} RubySourceDefinition;

/* Definitions own their strings and borrow nodes from the caller's tree. */
typedef ARRAY(RubySourceDefinition *) RubyDefinitions;
RubyDefinitions ruby_source_definitions(StrView source, TSNode root);
void ruby_source_definitions_free(RubyDefinitions *definitions);

#ifdef __cplusplus
}
#endif
#endif
