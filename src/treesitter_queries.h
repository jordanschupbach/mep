#ifndef MEP_TREESITTER_QUERIES_H
#define MEP_TREESITTER_QUERIES_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TSLanguage TSLanguage;
typedef struct TSQuery TSQuery;

/* Query and source addresses are process-lifetime identities. Serialize cache access. */
TSQuery *mep_ts_compiled_query(const TSLanguage *language, const char *source);

typedef struct TsGrammarQuery {
    const TSLanguage *(*language)(void);
    const char *query_source;
} TsGrammarQuery;

/** @brief Selects the process-lifetime highlight query for a compiled-in grammar. */
const TsGrammarQuery *ts_highlight_query(StrView filetype);
/** @brief Selects the process-lifetime fold query for a compiled-in grammar. */
const TsGrammarQuery *ts_fold_query(StrView filetype);
/** @brief Returns the inline Markdown grammar and its highlight query. */
const TsGrammarQuery *ts_markdown_inline_query(void);

typedef struct TsResolvedHighlight {
    const TSLanguage *language;
    const TSQuery *query;
    bool markdown;
} TsResolvedHighlight;

/* Serialize access to the dynamic grammar and compiled-query caches. */
TsResolvedHighlight mep_ts_resolve_highlight(StrView filetype, bool compile_query);

typedef struct TsDynamicHighlightQuery {
    const char *canonical_name;
    const char *query_source;
} TsDynamicHighlightQuery;

#if !defined(__EMSCRIPTEN__)
/** @brief Looks up an embedded highlight query and its dynamically loaded grammar name. */
const TsDynamicHighlightQuery *ts_dynamic_highlight_query(StrView filetype);
#endif

#ifdef __cplusplus
}
#endif
#endif
