#ifndef MEP_RUBY_LSP_MARKDOWN_H
#define MEP_RUBY_LSP_MARKDOWN_H

#include "ruby_lsp_infer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    RubyDefinitionKind kind;
    StrView name, owner, fqn, superclass, value, attr, alias_of, visibility, returns, path;
    const RubyParamView *params;
    size_t count;
    const YardDoc *doc;
    int line;
    bool singleton, builtin;
} RubyDocSymbol;

Str ruby_lsp_definition_markdown(const RubyDocSymbol *symbol, StrView current_file, StrView alias);
RubyDocSymbol ruby_lsp_doc_symbol(const RubyWorldSymbol *symbol);
Str ruby_lsp_doc_for(const RubyWorld *world, StrView file, StrView name);
Str ruby_lsp_definition_detail(const RubyDocSymbol *symbol, StrView alias);
Str ruby_lsp_local_markdown(const RubyInferOps *doc, const RubyLocal *local, RubyTypeName type);

#ifdef __cplusplus
}
#endif
#endif
