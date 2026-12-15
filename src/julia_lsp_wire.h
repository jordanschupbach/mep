#ifndef MEP_JULIA_LSP_WIRE_H
#define MEP_JULIA_LSP_WIRE_H

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaWireDocument JuliaWireDocument;
typedef enum JuliaWireMethod {
    JULIA_WIRE_COMPLETION, JULIA_WIRE_HOVER, JULIA_WIRE_SYMBOLS, JULIA_WIRE_FOLDS,
    JULIA_WIRE_DEFINITION, JULIA_WIRE_REFERENCES, JULIA_WIRE_HIGHLIGHTS, JULIA_WIRE_SIGNATURE,
    JULIA_WIRE_PREPARE_RENAME, JULIA_WIRE_RENAME, JULIA_WIRE_FORMAT,
} JuliaWireMethod;

typedef struct JuliaWireQuery {
    JuliaWireMethod method;
    StrView uri, new_name;
    int line, column;
    bool include_declaration;
} JuliaWireQuery;

typedef struct JuliaWireRange { int line, column, end_line, end_column; } JuliaWireRange;

typedef struct JuliaWireDiagnostic {
    JuliaWireRange range;
    int severity;
    StrView code, message;
    bool unnecessary, deprecated;
} JuliaWireDiagnostic;

typedef struct JuliaWireCompletion {
    StrView label, insert_text, detail, documentation;
    int kind, start, end;
} JuliaWireCompletion;

typedef struct JuliaWireSymbol {
    StrView name, detail;
    JuliaWireRange range, selection;
    int kind, parent;
} JuliaWireSymbol;

typedef struct JuliaWireFold {
    int start, end;
    StrView kind;
} JuliaWireFold;

typedef struct JuliaWireLocation {
    JuliaWireRange range;
    StrView path;
} JuliaWireLocation;

typedef struct JuliaWireReference {
    JuliaWireRange range;
    bool is_definition;
} JuliaWireReference;

typedef struct JuliaWireSignature {
    bool found;
    StrView label, documentation;
    StrView *params;
    size_t param_count;
    int active;
} JuliaWireSignature;

typedef struct JuliaWireTextTarget {
    bool found;
    JuliaWireRange range;
    StrView text;
} JuliaWireTextTarget;

typedef struct JuliaWireEdit {
    JuliaWireRange range;
    StrView text;
} JuliaWireEdit;

typedef struct JuliaWireResult {
    Arena arena;
    size_t count;
    StrView error;
    union {
        JuliaWireDiagnostic *diagnostics;
        JuliaWireCompletion *completions;
        JuliaWireSymbol *symbols;
        JuliaWireFold *folds;
        JuliaWireLocation *locations;
        JuliaWireReference *references;
        JuliaWireSignature signature;
        JuliaWireTextTarget target;
        JuliaWireEdit *edits;
    } data;
} JuliaWireResult;

JuliaWireDocument *julia_wire_open(StrView text, StrView path);
void julia_wire_close(JuliaWireDocument *document);
/** @brief Result text and arrays are owned by result->arena, initialized by the caller. */
void julia_wire_diagnostics(const JuliaWireDocument *document, JuliaWireResult *result);
void julia_wire_query(const JuliaWireDocument *document, const JuliaWireQuery *query, JuliaWireResult *result);

#ifdef __cplusplus
}
#endif
#endif
