#ifndef MEP_CSHARP_PARSER_CURSOR_H
#define MEP_CSHARP_PARSER_CURSOR_H

#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int first;
    int offset;
    int count;
    int checkpoint_count;
    int checkpoint_start;
} CsParserCursor;

static inline int cs_parser_position(const CsParserCursor* cursor) {
    return cursor->first + cursor->offset;
}

static inline void cs_parser_advance(CsParserCursor* cursor) {
    ++cursor->offset;
}

static inline void cs_parser_invalidate_lookahead(CsParserCursor* cursor) {
    cursor->count = cursor->offset;
}

int cs_parser_save(CsParserCursor* cursor);
void cs_parser_release(CsParserCursor* cursor);
void cs_parser_restore(CsParserCursor* cursor, int position, void (*append)(void*), void* context);
int cs_parser_lookahead(CsParserCursor* cursor, int distance, void (*append)(void*), void* context);

typedef struct {
    void (*plain)(void* context, int index);
    void (*blended)(void* context, int index, int previous);
} CsParserBufferOps;
void cs_parser_buffer_token(CsParserCursor* cursor, bool blended, const CsParserBufferOps* ops, void* context);
bool cs_parser_stack_limit(int recursion_depth);

unsigned cs_parser_expected_error(CsSyntaxKind expected, CsSyntaxKind actual);
bool cs_parser_making_progress(const CsParserCursor* cursor, int* last_position);

typedef struct {
    int offset;
    int width;
} CsParserSpan;

CsParserSpan cs_parser_missing_span(int missing_leading, int missing_width, int missing_trailing,
                                    bool previous_ends_line, int previous_width, int next_leading, int next_width);
typedef struct {
    bool token;
    bool skipped;
    int full_width;
    int width;
    const void* leading;
    const void* trailing;
} CsParserDiagnosticNode;

typedef struct {
    const void* (*next)(void* context);
    CsParserDiagnosticNode (*read)(const void* node);
    int (*trivia_count)(const void* list);
    const void* (*trivia_at)(const void* list, int index);
} CsParserDiagnosticOps;

CsParserSpan cs_parser_skipped_span(const CsParserDiagnosticOps* ops, void* context);
CsParserSpan cs_parser_last_span(int node_width, int node_trailing, bool has_token, int token_full_width,
                                 int token_leading, int token_width);

typedef struct {
    bool (*token)(const void* node);
    bool (*list)(const void* node);
    int (*count)(const void* node);
    void* (*slot)(const void* node, int index);
    void* (*replace_slot)(void* node, int index, void* child);
    void* (*shift_diagnostics)(void* node, int delta);
} CsParserReplaceOps;

void* cs_parser_replace_first(const CsParserReplaceOps* ops, void* node, void* token, int delta);
void* cs_parser_replace_last(const CsParserReplaceOps* ops, void* node, void* token);
typedef struct {
    bool token;
    int leading_width;
    int trailing_width;
    int width;
    int full_width;
    const void* leading;
    const void* trailing;
    const void* diagnostic;
    int diagnostic_offset;
} CsParserSkippedNode;
typedef struct {
    const void* (*next)(void* context);
    CsParserSkippedNode (*read)(const void* node);
    void (*add_trivia)(void* context, const void* trivia);
    void (*add_token)(void* context, const void* token);
    void* (*finish)(void* context, void* target, bool trailing, const void* diagnostic, int offset);
} CsParserSkippedOps;
void* cs_parser_add_skipped(const CsParserSkippedOps* ops, void* context, void* target,
                            int skipped_width, bool trailing);
typedef enum {
    CS_PARSER_EAT_TRY, CS_PARSER_EAT_EXPECTED, CS_PARSER_EAT_QUIET, CS_PARSER_EAT_EXPLICIT,
    CS_PARSER_EAT_AS_KIND, CS_PARSER_EAT_INCORRECT
} CsParserEatPolicy;
typedef struct {
    void* (*current)(void* context);
    CsSyntaxKind (*kind)(void* token, bool contextual);
    void (*advance)(void* context);
    void* (*missing)(void* context, CsSyntaxKind expected, CsSyntaxKind actual, CsParserEatPolicy policy);
    void* (*skip)(void* context, void* replacement, void* token);
    void* (*wrong)(void* context, void* token, CsSyntaxKind expected);
    void* (*keyword)(void* token);
} CsParserEatOps;
void* cs_parser_eat(const CsParserEatOps* ops, void* context, CsSyntaxKind expected,
                    CsParserEatPolicy policy, bool contextual);
#ifdef __cplusplus
}
#endif

#endif
