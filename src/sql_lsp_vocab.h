#ifndef MEP_SQL_LSP_VOCAB_H
#define MEP_SQL_LSP_VOCAB_H

#include "base/str.h"
#include "sql_lsp_names.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SqlLspKeywordDoc {
    const char *name;
    const char *synopsis;
    const char *doc;
} SqlLspKeywordDoc;

typedef struct SqlVocabColumn {
    StrView name, type;
    bool primary_key, not_null;
} SqlVocabColumn;

typedef struct SqlVocabObject {
    const char *kind;
    StrView name, table, sql;
    const SqlVocabColumn *columns;
    size_t column_count;
} SqlVocabObject;

const SqlLspKeywordDoc *SqlLspKeywordDocTable(size_t *count);
const SqlLspFunction *sql_vocab_find_function(StrView name);
const SqlLspPragma *sql_vocab_find_pragma(StrView name);
const SqlLspKeywordDoc *sql_vocab_find_keyword(StrView name);
bool sql_vocab_arity_ok(const SqlLspFunction *function, int n);
void sql_vocab_wrap(Str *out, StrView text, size_t width);
void sql_vocab_describe(Str *out, StrView raw, const SqlVocabObject *objects, size_t count);

#ifdef __cplusplus
}
#endif

#endif
