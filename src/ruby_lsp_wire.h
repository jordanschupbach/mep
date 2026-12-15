#ifndef MEP_RUBY_LSP_WIRE_H
#define MEP_RUBY_LSP_WIRE_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RubyNativeDocument RubyWireDocument;

typedef enum {
    RUBY_WIRE_COMPLETION,
    RUBY_WIRE_HOVER,
    RUBY_WIRE_SYMBOLS,
    RUBY_WIRE_FOLDS,
    RUBY_WIRE_DEFINITION,
    RUBY_WIRE_REFERENCES,
    RUBY_WIRE_HIGHLIGHTS,
    RUBY_WIRE_SIGNATURE,
    RUBY_WIRE_PREPARE_RENAME,
    RUBY_WIRE_RENAME,
    RUBY_WIRE_FORMAT,
} RubyWireRequest;

RubyWireDocument *ruby_wire_document_new(StrView path, StrView source);
void ruby_wire_document_free(RubyWireDocument *doc);
JsonValue ruby_wire_diagnostics(const RubyWireDocument *doc);
JsonValue ruby_wire_query(const RubyWireDocument *doc, RubyWireRequest request, const JsonValue *params, Str *error);
bool ruby_wire_lint(const RubyWireDocument *doc, StrView file, Str *output);
Str ruby_wire_doc_for(const RubyWireDocument *doc, StrView name);
int ruby_wire_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif
