#ifndef MEP_RUBY_LSP_VOCAB_H
#define MEP_RUBY_LSP_VOCAB_H

#include "ruby_lsp_source.h"
#include "ruby_lsp_yard.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RUBY_BUILTIN_CLASS, RUBY_BUILTIN_MODULE, RUBY_BUILTIN_CONSTANT, RUBY_BUILTIN_METHOD } RubyBuiltinKind;

typedef struct {
    RubyBuiltinKind kind;
    StrView name, owner, superclass, return_type;
    Str fqn;
    RubyParams params;
    StrList includes;
    YardDoc *doc;
    bool singleton;
} RubyBuiltin;

typedef ARRAY(RubyBuiltin) RubyBuiltins;

RubyBuiltins ruby_lsp_build_builtins(void);
void ruby_lsp_builtins_free(RubyBuiltins *builtins);
const char *const *ruby_lsp_keywords(size_t *count);

#ifdef __cplusplus
}
#endif
#endif
