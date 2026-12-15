#ifndef MEP_CSHARP_DOC_GRAMMAR_H
#define MEP_CSHARP_DOC_GRAMMAR_H

#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CS_DOC_STOP, CS_DOC_TEXT, CS_DOC_ELEMENT, CS_DOC_COMMENT, CS_DOC_CDATA, CS_DOC_INSTRUCTION
} CsDocNodeKind;

typedef struct {
    CsSyntaxKind (*current)(void* parser);
    void* (*parse)(void* parser, CsDocNodeKind kind);
    void (*append)(void* list, void* node);
} CsDocNodeOps;

typedef enum {
    CS_DOC_TAG_SPACE, CS_DOC_TAG_MISMATCH, CS_DOC_TAG_MISSING_END, CS_DOC_TAG_MISSING_CLOSE
} CsDocTagIssue;
typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected, bool report);
    void* (*name)(void* context);
    void (*attributes)(void* context, void** name);
    void (*children)(void* context);
    void (*mode)(void* context, bool tag);
    void (*restore)(void* context);
    bool (*missing)(const void* node);
    bool (*space)(const void* left, const void* right);
    bool (*matches)(void* start, void* end);
    void* (*diagnose)(void* context, void* node, CsDocTagIssue issue, void* start_name);
    void (*recover)(void* context, void** end_name);
    void* (*missing_token)(CsSyntaxKind kind);
    void* (*missing_name)(void);
} CsDocElementOps;

typedef struct {
    void* open;
    void* name;
    void* close;
    void* end_open;
    void* end_name;
    void* end_close;
} CsDocElement;

void cs_doc_parse_element(const CsDocElementOps* ops, void* context, CsDocElement* result);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected);
    int (*trivia_width)(const void* token, bool trailing);
    void* (*space_error)(void* context, void* token, int width);
    void* (*prefix)(void* identifier, void* colon);
    void* (*name)(void* prefix, void* identifier);
} CsDocNameOps;

void* cs_doc_parse_name(const CsDocNameOps* ops, void* context);
bool cs_doc_name_equal(CsFactText start, CsFactText end);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*parse)(void* context, void* element);
    CsFactText (*name)(void* context, void* attribute);
    size_t (*seen_count)(void* context);
    CsFactText (*seen_name)(void* context, size_t index);
    void (*append)(void* context, void* attribute, bool duplicate);
    bool (*recover)(void* context, void** element);
} CsDocAttributeOps;

void cs_doc_parse_attributes(const CsDocAttributeOps* ops, void* context, void** element);
bool cs_doc_attribute_recovery_stop(CsSyntaxKind kind);
bool cs_doc_skip_tokens(bool (*unexpected)(void*), bool (*abort)(void*),
                        void (*consume)(void*, bool first), void* context);

CsDocNodeKind cs_doc_node_kind(CsSyntaxKind token);
bool cs_doc_node_boundary(CsSyntaxKind token);
void cs_doc_parse_nodes(const CsDocNodeOps* ops, void* parser, void* list);
bool cs_doc_supports_name_attribute(CsFactText local_name);
enum { CS_DOC_KNOWN_TOKEN_COUNT = 18 };

int cs_doc_known_token(CsFactText text, bool leading_space);
CsFactText cs_doc_known_spelling(int index, bool* leading_space);
CsSyntaxKind cs_doc_quote_kind(CsSyntaxKind current);

typedef enum { CS_DOC_ATTR_TEXT, CS_DOC_ATTR_CREF, CS_DOC_ATTR_NAME } CsDocAttributeKind;

typedef struct {
    void* (*start_quote)(void* context);
    CsSyntaxKind (*kind)(const void* node);
    bool (*missing_without_text)(const void* node);
    void (*enter)(void* context, CsDocAttributeKind kind, bool single_quote);
    void* (*value)(void* context, CsDocAttributeKind kind);
    void (*leave)(void* context);
    void* (*end_quote)(void* context, CsSyntaxKind kind);
    void* (*missing_quote)(CsSyntaxKind kind);
} CsDocAttributeValueOps;

typedef struct {
    void* start;
    void* value;
    void* end;
} CsDocAttributeValue;

void cs_doc_parse_attribute_value(const CsDocAttributeValueOps* ops, void* context, CsDocAttributeKind kind,
                                  CsDocAttributeValue* result);

CsDocAttributeKind cs_doc_attribute_kind(CsFactText name, bool prefixed, CsFactText element, bool element_prefixed);
typedef enum {
    CS_DOC_RUN_TEXT, CS_DOC_RUN_ATTRIBUTE, CS_DOC_RUN_COMMENT, CS_DOC_RUN_RAW, CS_DOC_RUN_REMAINDER
} CsDocTextRun;
typedef enum { CS_DOC_TEXT_OK, CS_DOC_TEXT_LESS_THAN, CS_DOC_TEXT_DOUBLE_HYPHEN } CsDocTextIssue;

void cs_doc_parse_text(CsDocTextRun run, CsSyntaxKind (*current)(void*),
                       void (*consume)(void*, CsDocTextIssue), void* context);

typedef struct {
    void (*nodes)(void* context);
    CsSyntaxKind (*current)(void* context);
    void (*remainder)(void* context, bool end_tag);
    void* (*end)(void* context);
    CsFactText (*last_trivia)(void* context, void* end);
} CsDocCommentOps;

void* cs_doc_parse_comment(const CsDocCommentOps* ops, void* context, bool delimited, bool* terminated);

typedef struct {
    void* (*eat)(void* context, CsSyntaxKind kind);
    void (*enter)(void* context, CsDocNodeKind section, bool name);
    void* (*name)(void* context);
    void* (*text)(void* context, CsDocTextRun run);
    void (*restore)(void* context);
} CsDocSectionOps;

typedef struct {
    void* start;
    void* name;
    void* text;
    void* end;
} CsDocSection;

void cs_doc_parse_section(const CsDocSectionOps* ops, void* context, CsDocNodeKind section, CsDocSection* result);

bool cs_doc_attribute_end(CsSyntaxKind kind, CsFactText text, bool single_quote, bool double_quote);
bool cs_doc_cref_prefix(CsSyntaxKind kind, CsFactText value, CsSyntaxKind quote);
bool cs_doc_cref_colon(CsSyntaxKind kind, CsFactText value);
bool cs_doc_non_ascii_quote(CsFactText text);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind kind);
    bool (*missing)(const void* token);
    void* (*parameter)(void* context);
    void (*add)(void* context, void* node, bool separator);
} CsDocCrefListOps;

bool cs_doc_parse_cref_parameters(const CsDocCrefListOps* ops, void* context, bool bracketed,
                                  void** open, void** close);
typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind kind);
    void* (*type)(void* context, bool identifiers_only);
    CsSyntaxKind (*node_kind)(const void* node);
    void* (*invalid_type)(void* context, void* node);
    void (*add)(void* context, void* node, bool separator);
} CsDocCrefArgumentOps;

void cs_doc_parse_cref_arguments(const CsDocCrefArgumentOps* ops, void* context, bool identifiers_only,
                                 void** open, void** close);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected);
    void* (*wrap)(void* type, void* token, CsSyntaxKind suffix);
    void (*begin_array)(void* context);
    void (*begin_rank)(void* context);
    void (*dimension)(void* context, void* comma);
    void (*end_rank)(void* context, void* open, void* close);
    void* (*end_array)(void* context, void* type);
} CsDocCrefSuffixOps;

void* cs_doc_parse_cref_suffix(const CsDocCrefSuffixOps* ops, void* context, void* type);

typedef struct {
    CsSyntaxKind (*peek)(void* context, int offset);
    void* (*eat)(void* context);
    void* (*name)(void* context, bool identifiers_only);
    bool (*missing)(const void* node);
    void (*save)(void* context);
    void (*release)(void* context, bool rewind);
    void* (*predefined)(void* token);
    void* (*alias)(void* token);
    void* (*qualified)(void* left, void* delimiter, void* right, bool alias);
} CsDocCrefTypeOps;

void* cs_doc_parse_cref_type(const CsDocCrefTypeOps* ops, void* context, bool identifiers_only,
                             bool check_for_member);

typedef struct {
    void* (*type)(void* context);
    void* (*member)(void* context);
    void* (*parameters)(void* context);
    void* (*dot)(void* context);
    bool (*at_end)(void* context);
    CsSyntaxKind (*current)(void* context);
    CsSyntaxKind (*kind)(const void* node);
    bool (*diagnostics)(const void* node);
    void* (*make)(CsSyntaxKind kind, void* type, void* token, void* member);
    void* (*recover)(void* context, void* node);
    void* (*warn)(void* context, void* node);
} CsDocCrefOps;

void* cs_doc_parse_cref(const CsDocCrefOps* ops, void* context);
CsSyntaxKind cs_doc_cref_member_kind(CsSyntaxKind token, CsSyntaxKind contextual_kind);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context);
    void* (*arguments)(void* context);
    void* (*parameters)(void* context);
    void* (*member)(void* context);
    CsSyntaxKind (*kind)(const void* member);
    void* (*misplaced)(void* context, void* member);
} CsDocExtensionOps;

typedef struct {
    void* identifier;
    void* arguments;
    void* parameters;
    void* dot;
    void* member;
} CsDocExtension;

void cs_doc_parse_extension(const CsDocExtensionOps* ops, void* context, CsDocExtension* result);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    CsSyntaxKind (*kind)(const void* token);
    bool (*adjacent)(void* context, const void* left);
    void* (*eat)(void* context);
    void* (*invalid)(void* context, bool skip);
    void* (*combine)(CsSyntaxKind kind, void* first, void* second, void* third);
} CsDocOperatorOps;

void* cs_doc_parse_operator(const CsDocOperatorOps* ops, void* context);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected);
    void* (*misplaced)(void* context, void* keyword, void* modifier);
    void* (*type)(void* context);
    void* (*parameters)(void* context);
} CsDocConversionOps;

typedef struct {
    void* direction;
    void* keyword;
    void* checked_token;
    void* type;
    void* parameters;
} CsDocConversion;

void* cs_doc_parse_checked(const CsDocConversionOps* ops, void* context, void** keyword);
void cs_doc_parse_conversion(const CsDocConversionOps* ops, void* context, CsDocConversion* result);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context);
    void* (*misplaced)(void* context, void* ref_kind, void* readonly_token);
    void* (*type)(void* context);
} CsDocCrefParameterOps;

typedef struct {
    void* ref_kind;
    void* readonly_token;
    void* type;
} CsDocCrefParameter;

void cs_doc_parse_cref_parameter(const CsDocCrefParameterOps* ops, void* context, CsDocCrefParameter* result);
typedef struct {
    bool (*at_end)(void* context);
    void (*skip)(void* context);
    void* (*attach)(void* context, void* node);
} CsDocValueRecoveryOps;

void* cs_doc_recover_value(const CsDocValueRecoveryOps* ops, void* context, void* node);
bool cs_doc_attribute_has_value(bool equals_missing, CsSyntaxKind next);


#ifdef __cplusplus
}
#endif

#endif
