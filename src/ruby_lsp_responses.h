#ifndef MEP_RUBY_LSP_RESPONSES_H
#define MEP_RUBY_LSP_RESPONSES_H

#include "ruby_lsp_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int line, col, end_line, end_col; } RubyWireRange;
typedef struct { StrView label, insert_text, detail, documentation; int kind, start, end; } RubyWireCompletion;
typedef struct { RubyWireRange range; StrView code, message; int severity; bool unnecessary, deprecated; } RubyWireDiagnostic;
typedef struct { RubyWireRange range, selection; StrView name, detail; int kind, parent; } RubyWireSymbol;
typedef struct { int start, end; StrView kind; } RubyWireFold;
typedef struct { RubyWireRange range; StrView path; } RubyWireLocation;
typedef struct { RubyWireRange range; bool definition; } RubyWireReference;
typedef struct { RubyWireRange range; StrView text; } RubyWireEdit;
typedef struct { StrView label, documentation; } RubyWireParameter;
typedef struct {
    StrView label, documentation;
    const RubyWireParameter *parameters;
    size_t count;
} RubyWireSignature;

typedef struct {
    StrView uri, new_name;
    int line, col;
    bool include_declaration;
} RubyWireQuery;

JsonValue ruby_wire_diagnostics_json(const RubyWireDiagnostic *items, size_t count);
JsonValue ruby_wire_completion_json(const RubyWireCompletion *items, size_t count, int line);
JsonValue ruby_wire_hover_json(RubyWireRange range, StrView text);
JsonValue ruby_wire_symbols_json(const RubyWireSymbol *items, size_t count);
JsonValue ruby_wire_folds_json(const RubyWireFold *items, size_t count);
JsonValue ruby_wire_locations_json(const RubyWireLocation *items, size_t count, StrView uri);
JsonValue ruby_wire_references_json(const RubyWireReference *items, size_t count, const RubyWireQuery *query, bool highlights);
JsonValue ruby_wire_prepare_rename_json(RubyWireRange range, StrView placeholder);
JsonValue ruby_wire_edits_json(const RubyWireEdit *items, size_t count, const StrView *rename_uri);
JsonValue ruby_wire_signatures_json(const RubyWireSignature *items, size_t count, int active_signature, int active_param);
JsonValue ruby_wire_analysis_query(const RubyWireDocument *doc, RubyWireRequest request, const RubyWireQuery *query, Str *error);

#ifdef __cplusplus
}
#endif
#endif
