#ifndef MEP_RUBY_LSP_OUTLINE_H
#define MEP_RUBY_LSP_OUTLINE_H

#include "ruby_lsp_diagnostic.h"
#include "ruby_lsp_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView name, owner, superclass, alias_of, attr, value, parameters;
    RubySourceRange range, selection;
    RubyDefinitionKind kind;
    bool singleton;
} RubyOutlineDefinition;
typedef struct {
    Str name, detail;
    RubySourceRange range, selection;
    int kind, parent;
} RubyOutlineSymbol;
typedef ARRAY(RubyOutlineSymbol) RubyOutline;

RubyOutline ruby_lsp_outline(const RubyOutlineDefinition *definitions, size_t count);
void ruby_lsp_outline_free(RubyOutline *outline);

#ifdef __cplusplus
}
#endif
#endif
