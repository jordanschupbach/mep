#ifndef MEP_CSHARP_FORMAT_RUNTIME_H
#define MEP_CSHARP_FORMAT_RUNTIME_H

#include <stddef.h>

#include "csharp_format_operations.h"
#include "csharp_format_text.h"

typedef enum {
    CS_FORMAT_WHITESPACE,
    CS_FORMAT_MODIFIED_WHITESPACE,
    CS_FORMAT_FORMATTED_WHITESPACE,
    CS_FORMAT_COMPLEX,
    CS_FORMAT_MODIFIED_COMPLEX,
    CS_FORMAT_FORMATTED_COMPLEX
} CsFormatTriviaKind;

typedef struct CsFormatTriviaState {
    CsFormatTriviaKind type;
    int line_breaks;
    int spaces;
} CsFormatTriviaState;

typedef struct CsFormatTokenData {
    int index;
    CsFormatToken token;
} CsFormatTokenData;

typedef struct CsFormatLineDelta {
    int lines;
    int spaces;
    bool whitespace_only;
    bool force_update;
} CsFormatLineDelta;

typedef struct CsFormatLineColumn {
    int line;
    int column;
    bool whitespace_only;
} CsFormatLineColumn;

typedef struct CsFormatPairEntry CsFormatPairEntry;

enum {
    CS_FORMAT_BEGINNING = -1,
    CS_FORMAT_END = -2,
    CS_FORMAT_LEADING_ORIGINAL = -3,
    CS_FORMAT_TRAILING_ORIGINAL = -4,
    CS_FORMAT_UNCACHED = -5
};

typedef struct CsFormatPairCache {
    CsFormatPairEntry* entries;
    void* beginning;
    void* end;
} CsFormatPairCache;

typedef struct CsFormatPairOps {
    CsFormatSpaces space;
    CsFormatLines line;
} CsFormatPairOps;

typedef enum {
    CS_FORMAT_KEEP_TRIVIA,
    CS_FORMAT_CHANGE_LINES,
    CS_FORMAT_CHANGE_INDENTATION,
    CS_FORMAT_CHANGE_SPACES
} CsFormatTriviaAction;

typedef struct {
    CsFormatTriviaAction action;
    bool handled;
    int lines;
    int spaces;
} CsFormatTriviaDecision;

#ifdef __cplusplus
extern "C" {
#endif

CsFormatLineDelta cs_format_combine_line_delta(CsFormatLineDelta before, CsFormatLineDelta after);
CsFormatLineColumn cs_format_apply_line_delta(CsFormatLineColumn column, CsFormatLineDelta delta);

bool cs_format_pair_cache_init(CsFormatPairCache* cache, size_t token_count);
void cs_format_pair_cache_destroy(CsFormatPairCache* cache);
void* cs_format_pair_original(CsFormatPairCache* cache, int index, const void* context,
                               void* (*create)(const void*, int));
void* cs_format_pair_change(const CsFormatPairCache* cache, int index);
void cs_format_pair_set_change(CsFormatPairCache* cache, int index, void* change);

typedef struct {
    CsFormatTokenData (*previous)(const void* context, CsFormatTokenData token);
    const CsFormatTriviaState* (*trivia)(const void* context, CsFormatTokenData left, CsFormatTokenData right,
                                        bool original);
    void (*length)(const void* context, CsFormatToken token, int* length, bool* multiline);
} CsFormatColumnOps;

int cs_format_token_column(const void* context, const CsFormatColumnOps* ops, CsFormatTokenData token, bool original);
void cs_format_token_length(const char16_t* text, size_t size, int tab_size, const void* context, CsFormatToken token,
                             int (*original_column)(const void*, CsFormatToken), int* length, bool* multiline);

CsFormatTriviaDecision cs_format_line_decision(CsFormatLines operation, const CsFormatTriviaState* trivia,
                                                int indent, bool same_line);
CsFormatTriviaDecision cs_format_space_decision(CsFormatSpaces operation, const CsFormatTriviaState* trivia,
                                                 int indent, int end_column);

typedef struct {
    bool (*disabled)(void* context, int pair);
    bool (*end_disabled)(void* context);
    void (*format)(void* context, int pair);
} CsFormatFinalPassOps;

void cs_format_final_trivia(void* context, const CsFormatFinalPassOps* ops, int token_count, bool format_end);

typedef struct {
    bool (*changed)(const void* context, int pair);
    CsTextSpan (*token_span)(const void* context, int index);
    void (*append_source)(void* output, const void* context, CsTextSpan span);
    void (*append_replacement)(void* output, const void* context, int pair);
} CsFormatResultOps;

bool cs_format_has_changes(const void* context, const CsFormatResultOps* ops, int count, bool beginning, bool end);
void cs_format_emit_result(void* output, const void* context, const CsFormatResultOps* ops, CsTextSpan document,
                            int count, bool beginning, bool end);

typedef struct {
    int (*prepare)(void* context);
    CsFormatPairOps* (*pairs)(void* context, size_t count);
    CsFormatToken (*token)(void* context, int index);
    bool (*missing)(CsFormatToken token);
    CsTextSpan (*span)(CsFormatToken token);
    CsFormatSpaces (*space)(void* context, CsFormatToken left, CsFormatToken right);
    CsFormatLines (*line)(void* context, CsFormatToken left, CsFormatToken right);
    void (*install_context)(void* context);
    void (*begin)(void* context);
    const CsFormatTriviaState* (*trivia)(void* context, int pair);
    bool (*suppressed)(void* context, CsTextSpan span, bool wrapping);
    bool (*same_line)(void* context, CsFormatToken left, CsFormatToken right);
    int (*indentation)(void* context, CsFormatToken token);
    int (*end_column)(void* context, CsFormatToken token);
    void (*apply)(void* context, int pair, const CsFormatTriviaState* trivia, CsFormatTriviaDecision decision);
    void (*anchors)(void* context, const CsFormatPairOps* pairs);
    void (*finish)(void* context);
} CsFormatEngineOps;

void cs_format_engine_run(void* context, const CsFormatEngineOps* ops);

CsFormatTokenData cs_format_stream_step(const CsFormatToken* tokens, int count, CsFormatTokenData current,
                                         int direction, const void* context,
                                         CsFormatToken (*adjacent)(const void*, CsFormatToken, int));
CsFormatToken cs_format_first_token_on_line(const void* context, CsFormatTokenData current,
                                             bool (*first)(const void*, CsFormatToken),
                                             CsFormatTokenData (*previous)(const void*, CsFormatTokenData));
bool cs_format_stream_same_line(const void* context, const CsFormatToken* tokens,
                                 CsFormatTokenData left, CsFormatTokenData right, bool original,
                                 const CsFormatTriviaState* (*trivia)(const void*, CsFormatTokenData,
                                                                       CsFormatTokenData, bool));
int cs_format_trivia_route(CsFormatTokenData left, CsFormatTokenData right,
                            CsFormatToken tree_first, CsFormatToken tree_last,
                            CsFormatToken stream_first, CsFormatToken stream_last,
                            bool original);
int cs_format_original_column(const char16_t* text, int position, int tab_size);

#ifdef __cplusplus
}
#endif

#endif
