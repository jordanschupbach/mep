#ifndef RUST_PARSE_ATTR_H
#define RUST_PARSE_ATTR_H

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t lo, hi; } RustParseAttrSpan;

typedef struct {
    bool (*eat)(void* parser, RustLexTokenKind kind);
    void (*expect)(void* parser, RustLexTokenKind kind);
    bool (*eat_keyword)(void* parser, RustLexKeyword keyword);
    RustParseAttrSpan (*previous_span)(void* parser);
    void (*parse_item)(void* parser, void* attribute);
    void (*parse_path)(void* parser, void* attribute);
    void (*parse_args)(void* parser, void* attribute);
} RustParseAttrOps;

bool rust_parse_attribute(const RustParseAttrOps* ops, void* parser, void* attribute);
bool rust_parse_attribute_item(const RustParseAttrOps* ops, void* parser, void* attribute,
                               RustParseAttrSpan* safety_span);
const char* rust_parse_forbidden_inner_attribute(bool after_doc, bool after_attribute);

typedef enum {
    RUST_ATTR_PERMITTED,
    RUST_ATTR_FORBIDDEN,
    RUST_ATTR_AFTER_OUTER_DOC,
    RUST_ATTR_AFTER_OUTER_ATTRIBUTE,
} RustParseInnerPolicy;

typedef struct {
    bool (*check_pound)(void* parser);
    bool (*next_is_bang)(void* parser);
    uint8_t (*doc_style)(void* parser);
    bool (*append_attribute)(void* parser, void* list, RustParseInnerPolicy policy);
    void (*append_doc)(void* parser, void* list, bool inner, const char* diagnostic);
} RustParseAttrListOps;

void rust_parse_attribute_list(const RustParseAttrListOps* ops, void* parser, void* list, bool inner);

#ifdef __cplusplus
}
#endif

#endif
