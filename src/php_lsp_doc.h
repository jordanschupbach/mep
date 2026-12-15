#ifndef MEP_PHP_LSP_DOC_H
#define MEP_PHP_LSP_DOC_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str tag, type, name, text;
} PhpDocTag;

typedef struct {
    Str description;
    ARRAY(PhpDocTag) tags;
} PhpParsedDoc;

PhpParsedDoc php_doc_parse(StrView source);
void php_doc_free(PhpParsedDoc *doc);
Str php_doc_summary(StrView source);
Str php_doc_markdown(StrView source);

#ifdef __cplusplus
}
#endif
#endif
