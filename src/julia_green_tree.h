#ifndef MEP_JULIA_GREEN_TREE_H
#define MEP_JULIA_GREEN_TREE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
enum class JuliaKind : uint16_t {};
enum class JuliaDiagnosticLevel : uint8_t { Error, Warning };
extern "C" {
#else
typedef uint16_t JuliaKind;
typedef uint8_t JuliaDiagnosticLevel;
enum { JULIA_DIAG_ERROR, JULIA_DIAG_WARNING };
#endif

typedef struct JuliaSyntaxHead {
    JuliaKind kind;
    uint16_t flags;
} JuliaSyntaxHead;

typedef struct JuliaSyntaxToken {
    JuliaKind kind;
    uint16_t flags;
    JuliaKind orig_kind;
    bool preceding_whitespace;
    uint32_t next_byte;  // 1-based byte index following the token
} JuliaSyntaxToken;

typedef struct JuliaTaggedRange {
    JuliaKind kind;
    uint16_t flags;
    uint32_t first_token, last_token;  // 1-based and inclusive
} JuliaTaggedRange;

typedef struct JuliaGreenNode {
    JuliaKind kind;
    uint16_t flags;
    uint32_t offset, span;
    uint32_t end;  // index after this node and its descendants
    bool leaf;
#ifdef __cplusplus
    JuliaSyntaxHead head() const { return {kind, flags}; }
#endif
} JuliaGreenNode;

typedef ARRAY(JuliaGreenNode) JuliaGreenTree;

void julia_green_build(JuliaGreenTree *tree, const JuliaSyntaxToken *tokens, size_t token_count,
                       const JuliaTaggedRange *ranges, size_t range_count,
                       JuliaKind tombstone, JuliaKind wrapper);
void julia_green_free(JuliaGreenTree *tree);
uint32_t julia_green_children(const JuliaGreenNode *nodes, uint32_t index, uint32_t *children);

typedef struct JuliaDiagnostic {
    int64_t first_byte, last_byte;  // 1-based and inclusive
    JuliaDiagnosticLevel level;
    Str message;
} JuliaDiagnostic;

typedef ARRAY(JuliaDiagnostic) JuliaDiagnostics;

void julia_diagnostics_add(JuliaDiagnostics *diags, int64_t first, int64_t last,
                           JuliaDiagnosticLevel level, StrView message);
void julia_diagnostics_truncate(JuliaDiagnostics *diags, size_t count);
void julia_diagnostics_sort(JuliaDiagnostics *diags);
bool julia_diagnostics_any_error(const JuliaDiagnostics *diags);
void julia_diagnostics_free(JuliaDiagnostics *diags);

#ifdef __cplusplus
}
#endif
#endif
