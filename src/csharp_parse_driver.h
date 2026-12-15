#ifndef MEP_CSHARP_PARSE_DRIVER_H
#define MEP_CSHARP_PARSE_DRIVER_H

#include "csharp_syntax.h"
#include "csharp_syntax_text.h"
#include "csharp_source_index.h"
#include "csharp_tree_positions.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef CsGreenNode* (*CsParseEntry)(void* context, CsGreenText text, CsSyntaxArena* arena);

typedef struct {
    char16_t* text;
    size_t length;
    CsSourceIndex index;
    CsSyntaxArena arena;
} CsParseSource;

typedef struct {
    CsParseSource source;
    const CsGreenNode* green_root;
    const CsPositionedNode* root;
    CsSyntaxBuilder tokens;
    CsSyntaxBuilder diagnostics;
} CsParsedTree;

/* Initialize source in a zeroed tree, then build once. Free the tree even on failure. */
bool cs_parsed_tree_build(CsParsedTree* tree, CsParseEntry entry, void* context);
void cs_parsed_tree_free(CsParsedTree* tree);

bool cs_parse_source_utf8(CsParseSource* source, const char* text, size_t length);
bool cs_parse_source_utf16(CsParseSource* source, const char16_t* text, size_t length);
void cs_parse_source_free(CsParseSource* source);

/* Provided by the grammar adapter. Free the tree regardless of the return value. */
bool cs_parse_language_utf8(CsParsedTree* tree, const char* text, size_t length);

const char* cs_parse_without_bom(const char* text, size_t* length);
CsGreenNode* cs_parse_run(CsParseSource* source, CsParseEntry entry, void* context);
void cs_tree_dump(const CsGreenNode* root, const char* path, size_t path_length,
                   CsSyntaxTextSink sink, void* context);
void cs_tree_dump_diagnostic(uint16_t code, int start, int end, const char* message, size_t length,
                              CsSyntaxTextSink sink, void* context);

#ifdef __cplusplus
}
#endif

#endif
