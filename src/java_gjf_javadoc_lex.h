#ifndef MEP_JAVA_GJF_JAVADOC_LEX_H
#define MEP_JAVA_GJF_JAVADOC_LEX_H

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JavaGjfDocKind {
    GJF_DOC_BEGIN_JAVADOC,
    GJF_DOC_END_JAVADOC,
    GJF_DOC_FOOTER_JAVADOC_TAG_START,
    GJF_DOC_SNIPPET_BEGIN,
    GJF_DOC_SNIPPET_END,
    GJF_DOC_LIST_OPEN_TAG,
    GJF_DOC_LIST_CLOSE_TAG,
    GJF_DOC_LIST_ITEM_OPEN_TAG,
    GJF_DOC_LIST_ITEM_CLOSE_TAG,
    GJF_DOC_HEADER_OPEN_TAG,
    GJF_DOC_HEADER_CLOSE_TAG,
    GJF_DOC_PARAGRAPH_OPEN_TAG,
    GJF_DOC_PARAGRAPH_CLOSE_TAG,
    GJF_DOC_BLOCK_QUOTE_OPEN_TAG,
    GJF_DOC_BLOCK_QUOTE_CLOSE_TAG,
    GJF_DOC_PRE_OPEN_TAG,
    GJF_DOC_PRE_CLOSE_TAG,
    GJF_DOC_CODE_OPEN_TAG,
    GJF_DOC_CODE_CLOSE_TAG,
    GJF_DOC_TABLE_OPEN_TAG,
    GJF_DOC_TABLE_CLOSE_TAG,
    GJF_DOC_MOE_BEGIN_STRIP_COMMENT,
    GJF_DOC_MOE_END_STRIP_COMMENT,
    GJF_DOC_HTML_COMMENT,
    GJF_DOC_BR_TAG,
    GJF_DOC_WHITESPACE,
    GJF_DOC_FORCED_NEWLINE,
    GJF_DOC_OPTIONAL_LINE_BREAK,
    GJF_DOC_LITERAL,
} JavaGjfDocKind;

typedef struct JavaGjfDocToken {
    JavaGjfDocKind kind;
    StrView value;
} JavaGjfDocToken;

typedef ARRAY(JavaGjfDocToken) JavaGjfDocTokens;

typedef struct JavaGjfDocLex {
    JavaGjfDocTokens tokens;
    Str text;
    Arena joined;
} JavaGjfDocLex;

bool java_gjf_doc_lex(JavaGjfDocLex *out, StrView raw);
void java_gjf_doc_lex_free(JavaGjfDocLex *result);

int java_gjf_doc_utf16_length(StrView value);

#ifdef __cplusplus
}
#endif
#endif
