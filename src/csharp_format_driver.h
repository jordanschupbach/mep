#ifndef MEP_CSHARP_FORMAT_DRIVER_H
#define MEP_CSHARP_FORMAT_DRIVER_H

#include "base/str.h"
#include "csharp_syntax_kind_facts.h"
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView body;
    StrView new_line;
    int tab_size;
    int indent_size;
    bool bom;
} CsFormatInput;

typedef struct {
    StrView new_line;
    int tab_size;
    int indent_size;
    bool use_tabs;
    bool verify;
} CsFormatOptions;

typedef struct {
    Str text;
    const char* error;
    int error_line;
} CsFormatResult;

/* Parser and layout adapter used by the C driver. */
bool cs_format_parse_body(const CsFormatInput* input, const CsFormatOptions* options,
                          Str* output, int* error_line);

/* The caller owns result.text and releases it with str_free. */
bool cs_format_source(StrView source, const CsFormatOptions* options, CsFormatResult* result);

typedef struct {
    const char16_t* units;
    size_t length;
} CsFormatProofText;

typedef struct {
    CsSyntaxKind kind;
    CsFormatProofText text;
} CsFormatProofTrivia;

typedef struct {
    CsSyntaxKind kind;
    bool token;
    bool missing;
    size_t children;
    size_t leading;
    size_t trailing;
    CsFormatProofText text;
} CsFormatProofNode;

typedef struct {
    int code;
    int start;
} CsFormatProofDiagnostic;

typedef struct {
    CsFormatProofNode (*node)(const void* node);
    const void* (*child)(const void* node, size_t index);
    int (*start)(const void* node);
    CsFormatProofTrivia (*trivia)(const void* tree, const void* token, bool trailing, size_t index);
    size_t (*diagnostic_count)(const void* tree);
    CsFormatProofDiagnostic (*diagnostic)(const void* tree, size_t index);
} CsFormatProofOps;

bool cs_format_verify(const CsFormatProofOps* ops, const void* original, const void* original_root,
                      const void* formatted, const void* formatted_root, int* position);

#ifdef __cplusplus
}
#endif

#endif
