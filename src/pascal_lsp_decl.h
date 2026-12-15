#ifndef MEP_PASCAL_LSP_DECL_H
#define MEP_PASCAL_LSP_DECL_H

#include "base/map.h"
#include "pascal_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

size_t pascal_lsp_skip_to(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start, StrView target);
size_t pascal_lsp_skip_block(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start);
Str pascal_lsp_decl_span(const PascalTokens *tokens, const PascalTokenIndices *code, size_t first, size_t last);
Str pascal_lsp_decl_comment(const PascalTokens *tokens, const PascalTokenIndices *code, size_t position);

typedef enum PascalDeclKind {
    PASCAL_DECL_UNIT,
    PASCAL_DECL_PROGRAM,
    PASCAL_DECL_CLASS,
    PASCAL_DECL_RECORD,
    PASCAL_DECL_OBJECT,
    PASCAL_DECL_INTERFACE,
    PASCAL_DECL_HELPER,
    PASCAL_DECL_ENUM,
    PASCAL_DECL_TYPE,
    PASCAL_DECL_FUNCTION,
    PASCAL_DECL_PROCEDURE,
    PASCAL_DECL_CONSTRUCTOR,
    PASCAL_DECL_DESTRUCTOR,
    PASCAL_DECL_OPERATOR,
    PASCAL_DECL_PROPERTY,
    PASCAL_DECL_FIELD,
    PASCAL_DECL_VAR,
    PASCAL_DECL_CONST,
    PASCAL_DECL_VALUE,
} PascalDeclKind;

bool pascal_decl_is_type(PascalDeclKind kind);
bool pascal_decl_is_nominal(PascalDeclKind kind);
bool pascal_decl_is_routine(PascalDeclKind kind);
const char *pascal_decl_kind_word(PascalDeclKind kind);

typedef enum PascalCompletionKind {
    PASCAL_COMPLETION_TEXT = 1,
    PASCAL_COMPLETION_METHOD = 2,
    PASCAL_COMPLETION_FUNCTION = 3,
    PASCAL_COMPLETION_CONSTRUCTOR = 4,
    PASCAL_COMPLETION_FIELD = 5,
    PASCAL_COMPLETION_VARIABLE = 6,
    PASCAL_COMPLETION_CLASS = 7,
    PASCAL_COMPLETION_INTERFACE = 8,
    PASCAL_COMPLETION_MODULE = 9,
    PASCAL_COMPLETION_PROPERTY = 10,
    PASCAL_COMPLETION_VALUE = 12,
    PASCAL_COMPLETION_ENUM = 13,
    PASCAL_COMPLETION_KEYWORD = 14,
    PASCAL_COMPLETION_SNIPPET = 15,
    PASCAL_COMPLETION_ENUM_MEMBER = 20,
    PASCAL_COMPLETION_CONSTANT = 21,
    PASCAL_COMPLETION_STRUCT = 22,
    PASCAL_COMPLETION_TYPE_PARAMETER = 25,
} PascalCompletionKind;

typedef enum PascalSymbolKind {
    PASCAL_SYMBOL_FILE = 1,
    PASCAL_SYMBOL_MODULE = 2,
    PASCAL_SYMBOL_NAMESPACE = 3,
    PASCAL_SYMBOL_CLASS = 5,
    PASCAL_SYMBOL_METHOD = 6,
    PASCAL_SYMBOL_PROPERTY = 7,
    PASCAL_SYMBOL_FIELD = 8,
    PASCAL_SYMBOL_CONSTRUCTOR = 9,
    PASCAL_SYMBOL_ENUM = 10,
    PASCAL_SYMBOL_INTERFACE = 11,
    PASCAL_SYMBOL_FUNCTION = 12,
    PASCAL_SYMBOL_VARIABLE = 13,
    PASCAL_SYMBOL_CONSTANT = 14,
    PASCAL_SYMBOL_ENUM_MEMBER = 22,
    PASCAL_SYMBOL_STRUCT = 23,
    PASCAL_SYMBOL_OPERATOR = 25,
    PASCAL_SYMBOL_TYPE_PARAMETER = 26,
} PascalSymbolKind;

PascalCompletionKind pascal_decl_completion_kind(PascalDeclKind kind, bool member);

PascalSymbolKind pascal_decl_symbol_kind(PascalDeclKind kind, bool member);

bool pascal_lsp_routine_word(StrView word);
bool pascal_lsp_section_word(StrView word);
bool pascal_lsp_visibility_word(StrView word);
bool pascal_lsp_directive_word(StrView word);

typedef struct PascalDeclParam {
    Str name, type, modifier, default_value;
} PascalDeclParam;

typedef ARRAY(PascalDeclParam) PascalDeclParams;

/** Reads grouped parameter declarations in the half-open code-token range. */
PascalDeclParams pascal_lsp_decl_params(const PascalTokens *tokens, const PascalTokenIndices *code,
                                       size_t first, size_t end);
void pascal_lsp_decl_params_free(PascalDeclParams *params);

Str pascal_decl_param_text(StrView name, StrView type, StrView modifier, StrView default_value);
Str pascal_decl_nominal_name(StrView type);

typedef struct PascalDeclFieldList {
    PascalTokenIndices names;
    Str type, doc;
    size_t next;
} PascalDeclFieldList;

PascalDeclFieldList pascal_decl_field_list(const PascalTokens *tokens, const PascalTokenIndices *code,
                                          size_t first, size_t limit);
void pascal_decl_field_list_free(PascalDeclFieldList *fields);

typedef struct PascalDeclEnumValue {
    size_t position;
    Str signature, doc;
} PascalDeclEnumValue;

typedef ARRAY(PascalDeclEnumValue) PascalDeclEnumValues;

PascalDeclEnumValues pascal_decl_enum_values(const PascalTokens *tokens, const PascalTokenIndices *code,
                                            size_t open, size_t close);
void pascal_decl_enum_values_free(PascalDeclEnumValues *values);

typedef struct PascalDeclHeader {
    PascalDeclKind kind;
    size_t name, next, signature_end;
    bool is_static, bodyless, has_params;
    Str owner, type, signature, doc;
    PascalDeclParams params;
} PascalDeclHeader;

PascalDeclHeader pascal_decl_property_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start);
PascalDeclHeader pascal_decl_routine_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start);
void pascal_decl_header_free(PascalDeclHeader *header);

/* Routine scope bounds are inclusive token indices. */
typedef struct PascalLocal {
    Str name, lname, type;
    bool param;
    size_t decl_tok, scope_s, scope_e;
} PascalLocal;

typedef struct PascalRoutineFrame {
    size_t s, e;
    Str cls, result;
    int decl;
} PascalRoutineFrame;

typedef ARRAY(PascalLocal) PascalLocals;
typedef ARRAY(PascalRoutineFrame) PascalRoutineFrames;

void pascal_decl_add_local(PascalLocals *locals, StrView name, StrView lname, StrView type,
                           size_t decl_tok, size_t scope_start, bool parameter);
void pascal_decl_locals_free(PascalLocals *locals);
/** Appends the frame, taking ownership of its strings. */
void pascal_decl_add_frame(PascalRoutineFrames *frames, PascalRoutineFrame frame);
void pascal_decl_frames_free(PascalRoutineFrames *frames);
const PascalLocal *pascal_decl_local_at(const PascalLocals *locals, size_t token, StrView name);
const PascalRoutineFrame *pascal_decl_frame_at(const PascalRoutineFrames *frames, size_t token);

typedef ARRAY(int) PascalDeclMatches;

typedef struct PascalDeclIndex {
    StrMap by_name, by_container;
} PascalDeclIndex;

void pascal_decl_index_init(PascalDeclIndex *index);
void pascal_decl_index_add(PascalDeclIndex *index, StrView name, StrView container, int id);
void pascal_decl_index_free(PascalDeclIndex *index);
const PascalDeclMatches *pascal_decl_index_named(const PascalDeclIndex *index, StrView name);
const PascalDeclMatches *pascal_decl_index_members(const PascalDeclIndex *index, StrView container);

typedef struct PascalTypeHeader {
    PascalDeclKind kind;
    size_t next, enum_open, enum_close;
    bool has_body, emit;
    Str type, spelling, doc, helper_for;
    StrList parents;
} PascalTypeHeader;

/** Finds the name and right-hand side of the next declaration in a type section. */
bool pascal_decl_type_start(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start,
                            size_t *name, size_t *value);
PascalTypeHeader pascal_decl_type_header(const PascalTokens *tokens, const PascalTokenIndices *code,
                                         size_t name, size_t value);
void pascal_decl_type_header_free(PascalTypeHeader *header);

typedef struct PascalVarDecl {
    PascalDeclFieldList fields;
    Str constant_signature;
    bool found, untyped_constant;
} PascalVarDecl;

/** Reads one declaration in a variable or constant section; next is the resume position. */
PascalVarDecl pascal_decl_var(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start);
void pascal_decl_var_free(PascalVarDecl *declaration);

typedef enum PascalMemberKind {
    PASCAL_MEMBER_SKIP, PASCAL_MEMBER_END, PASCAL_MEMBER_STATIC,
    PASCAL_MEMBER_VAR, PASCAL_MEMBER_CONST, PASCAL_MEMBER_TYPE,
    PASCAL_MEMBER_ROUTINE, PASCAL_MEMBER_PROPERTY, PASCAL_MEMBER_VARIANT, PASCAL_MEMBER_FIELD,
} PascalMemberKind;

PascalMemberKind pascal_decl_member_kind(const PascalTokens *tokens, const PascalTokenIndices *code,
                                          size_t position, bool record, size_t *next);

typedef struct PascalVariantFieldRange {
    size_t start, end;
} PascalVariantFieldRange;

typedef ARRAY(PascalVariantFieldRange) PascalVariantFieldRanges;

typedef struct PascalRecordVariant {
    size_t tag, next;
    Str tag_type;
    PascalVariantFieldRanges branches;
} PascalRecordVariant;

PascalRecordVariant pascal_decl_record_variant(const PascalTokens *tokens, const PascalTokenIndices *code,
                                               size_t start);
void pascal_decl_record_variant_free(PascalRecordVariant *variant);

typedef enum PascalSectionKind {
    PASCAL_SECTION_OTHER, PASCAL_SECTION_UNIT, PASCAL_SECTION_INTERFACE, PASCAL_SECTION_IMPLEMENTATION,
    PASCAL_SECTION_SKIP, PASCAL_SECTION_VAR, PASCAL_SECTION_CONST, PASCAL_SECTION_TYPE,
    PASCAL_SECTION_ROUTINE, PASCAL_SECTION_BODY,
} PascalSectionKind;

typedef struct PascalSection {
    PascalSectionKind kind;
    size_t next, end;
} PascalSection;

PascalSection pascal_decl_section(const PascalTokens *tokens, const PascalTokenIndices *code,
                                  size_t start, bool routine);
PascalDeclHeader pascal_decl_unit_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start);
void pascal_decl_finish_scope(PascalLocals *locals, size_t first, size_t end);
void pascal_decl_locate_params(PascalLocals *locals, size_t first, const PascalTokens *tokens,
                               const PascalTokenIndices *code, size_t start, size_t end);

typedef struct PascalDeclaration {
    PascalDeclKind kind;
    Str name, lname, container, display_container, signature, type, helper_for, doc;
    PascalDeclParams params;
    StrList parents;
    bool has_params, is_static, impl, in_interface;
    int line, col, end_col, end_line, depth;
} PascalDeclaration;

typedef ARRAY(PascalDeclaration) PascalDeclarations;

typedef struct PascalExtractResult {
    Str unit;
    PascalDeclarations declarations;
    PascalLocals locals;
    PascalRoutineFrames frames;
} PascalExtractResult;

PascalExtractResult pascal_decl_extract(const PascalTokens *tokens, const PascalTokenIndices *code, bool want_locals);
void pascal_decl_extract_free(PascalExtractResult *result);

#ifdef __cplusplus
}
#endif
#endif
