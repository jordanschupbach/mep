#ifndef MEP_CSHARP_INTERPOLATION_GRAMMAR_H
#define MEP_CSHARP_INTERPOLATION_GRAMMAR_H

#include "csharp_parser_directives.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CsGreenText colon;
    CsGreenText format;
    CsGreenText closing;
    bool has_format;
} CsInterpolationText;

typedef struct {
    CsGreenNode* (*consume_unexpected)(void* parser, CsGreenNode* expression);
    CsGreenNode* (*format)(void* context, CsGreenText text);
} CsInterpolationOps;

CsGreenNode* cs_interpolation_parse(void* parser, const CsUsingParserOps* tokens, const CsInterpolationOps* ops,
                                    void* context, CsSyntaxArena* arena, CsGreenNode* opening, CsInterpolationText text);

typedef enum {
    CS_INTERPOLATION_NORMAL, CS_INTERPOLATION_VERBATIM, CS_INTERPOLATION_RAW, CS_INTERPOLATION_MULTILINE_RAW
} CsInterpolationKind;

typedef struct { size_t begin; size_t end; } CsInterpolationRange;

typedef struct {
    CsInterpolationRange (*hole_range)(void* context, size_t index);
    CsGreenNode* (*content)(void* context, CsGreenText text, bool first, bool last);
    CsGreenNode* (*hole)(void* context, size_t index);
} CsInterpolationAssemblyOps;

CsGreenNode* cs_interpolation_assemble(CsSyntaxArena* arena, CsSyntaxBuilder* contents, const CsGreenNode* original,
                                       CsInterpolationKind kind, CsGreenText source, CsInterpolationRange opening,
                                       CsInterpolationRange closing, size_t holes, const CsInterpolationAssemblyOps* ops,
                                       void* context);

typedef struct {
    size_t offset;
    size_t width;
    char16_t actual;
    char16_t expected;
    bool invalid;
    bool different_whitespace;
} CsInterpolationIndentError;

CsGreenText cs_interpolation_indentation(CsGreenText closing);
bool cs_interpolation_dedent(CsSyntaxArena* arena, CsGreenText text, CsGreenText indentation, bool first, bool last,
                              CsGreenText* value, CsInterpolationIndentError* error);

CsGreenNode* cs_interpolation_raw_literal(CsSyntaxArena* arena, const CsGreenNode* original,
                                          const CsGreenNode* parsed, unsigned contents_field, unsigned start_field,
                                          unsigned text_field);
CsGreenNode* cs_interpolation_text_token(CsSyntaxArena* arena, CsGreenText text, CsInterpolationKind kind,
                                          void* context, CsGreenNode* (*lex)(void*, CsGreenText));

#ifdef __cplusplus
}
#endif

#endif
