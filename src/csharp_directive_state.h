#ifndef MEP_CSHARP_DIRECTIVE_STATE_H
#define MEP_CSHARP_DIRECTIVE_STATE_H

#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsDirectiveCell CsDirectiveCell;
typedef struct {
    CsDirectiveCell* head;
    bool seen_any_if;
} CsDirectiveState;

typedef struct {
    CsSyntaxKind kind;
    CsFactText identifier;
    bool branch_taken;
} CsDirectiveRecord;

typedef enum {
    CS_DIRECTIVE_DEFINED, CS_DIRECTIVE_UNDEFINED, CS_DIRECTIVE_UNSPECIFIED
} CsDirectiveDefineState;

typedef struct {
    CsSyntaxKind kind;
    bool missing;
    bool leading_trivia;
    bool trailing_trivia;
    int value;
    CsSyntaxKind contextual_kind;
    bool diagnostics;
    CsFactText text;
} CsDirectiveToken;

typedef struct {
    void* (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected, unsigned diagnostic, bool report);
    CsDirectiveToken (*read)(const void* token);
    void* (*error)(void* context, void* node, unsigned diagnostic);
    void* (*position)(void* open, void* line, void* comma, void* character, void* close);
    void* (*end)(void* context, bool ignore_errors, bool after_pragma, bool after_line_number);
    void* (*eat_contextual)(void* context, CsSyntaxKind expected);
} CsDirectiveTokenOps;

typedef struct {
    void* line;
    void* start;
    void* minus;
    void* end_position;
    void* offset;
    void* file;
    void* end;
} CsDirectiveLine;

bool cs_directive_parse_line(const CsDirectiveTokenOps* ops, void* context, const void* keyword,
                             bool active, CsDirectiveLine* result);

typedef struct {
    void* setting;
    void* target;
    void* end;
} CsDirectiveNullable;
void cs_directive_parse_nullable(const CsDirectiveTokenOps* ops, void* context, bool active,
                                 CsDirectiveNullable* result);

typedef struct {
    void* keyword;
    void* style;
    void* file;
    void* guid;
    void* bytes;
    void* end;
} CsDirectivePragma;

bool cs_directive_parse_pragma(const CsDirectiveTokenOps* ops, void* context, bool active,
                               void (*add_id)(void* list, void* token, CsSyntaxKind kind),
                               void* list, CsDirectivePragma* result);

typedef struct {
    void* keyword;
    void* file;
    void* end;
} CsDirectiveScriptFile;
bool cs_directive_parse_script_file(const CsDirectiveTokenOps* ops, void* context, void* keyword, bool active,
                                    CsDirectiveScriptFile* result);

unsigned cs_directive_hash_placement(int position, bool trailing_trivia);
void* cs_directive_keyword_placement(const CsDirectiveTokenOps* ops, void* context, void* keyword,
                                     bool active, bool following_token, bool seen_if);
size_t cs_directive_identifier_limit(void);

typedef struct {
    int (*count)(const void* list);
    const void* (*item)(const void* list, int index);
    CsSyntaxKind (*kind)(const void* item);
    int (*append)(void* buffer, const void* item);
} CsDirectiveMessageOps;
int cs_directive_message(const CsDirectiveMessageOps* ops, const void* trailing, const void* leading, void* buffer);
unsigned cs_directive_message_error(CsSyntaxKind keyword);
bool cs_directive_message_is_version(CsSyntaxKind keyword, CsFactText message);

typedef struct {
    void* prefix;
    void* name;
    void* end;
} CsDirectiveSymbol;

void cs_directive_parse_symbol(const CsDirectiveTokenOps* ops, void* context, void* keyword,
                               bool following_token, void* (*truncate)(void* token), CsDirectiveSymbol* result);
void cs_directive_parse_unknown(const CsDirectiveTokenOps* ops, void* context, void* hash,
                                CsDirectiveSymbol* result);

CsSyntaxKind cs_directive_parse_kind(CsSyntaxKind keyword, bool hash_has_trivia);
typedef struct {
    void (*directive)(void* context, bool active, bool end_active, bool following_token, CsDirectiveRecord* result);
    bool (*disabled)(void* context);
} CsDirectiveTriviaOps;
void cs_directive_lex_trivia(const CsDirectiveTriviaOps* ops, void* context, bool following_token);

bool cs_directive_has_identifier(CsSyntaxKind kind);
bool cs_directive_is_branch(CsSyntaxKind kind);
CsDirectiveState cs_directive_empty(void);
bool cs_directive_is_empty(CsDirectiveState state);
CsDirectiveState cs_directive_retain(CsDirectiveState state);
void cs_directive_release(CsDirectiveState state);
/* On success out receives a new owned reference. Failure leaves the input unchanged. */
bool cs_directive_add(CsDirectiveState state, CsDirectiveRecord directive, CsDirectiveState* out);
CsDirectiveDefineState cs_directive_is_defined(CsDirectiveState state, CsFactText name);
bool cs_directive_previous_branch_taken(CsDirectiveState state);
CsSyntaxKind cs_directive_previous_branch_or_region(CsDirectiveState state);
typedef struct {
    void* (*expression)(void* context);
    void* (*end)(void* context, bool optional_message);
    bool (*evaluate)(void* context, void* expression);
    void* (*preserve)(void* end, void* expression);
} CsDirectiveConditionalOps;

typedef struct {
    void* expression;
    void* end;
    unsigned diagnostic;
    bool active;
    bool condition;
    bool taken;
} CsDirectiveConditional;

void cs_directive_parse_conditional(const CsDirectiveConditionalOps* ops, void* context, CsDirectiveState state,
                                    CsSyntaxKind keyword, bool active, bool end_active,
                                    CsDirectiveConditional* result);

typedef struct {
    const void* leading;
    const void* trailing;
    int slots;
    bool token;
    bool directive;
    bool contains_directives;
} CsDirectiveNode;
typedef struct {
    CsDirectiveNode (*read)(const void* node);
    const void* (*slot)(const void* node, int index);
    void (*apply)(void* context, const void* node);
} CsDirectiveTreeOps;
void cs_directive_apply_tree(const CsDirectiveTreeOps* ops, void* context, const void* node);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void (*skip)(void* context, unsigned diagnostic);
    void* (*finish)(void* context, bool consume_end);
} CsDirectiveEndOps;
void* cs_directive_parse_end(const CsDirectiveEndOps* ops, void* context, bool ignore_errors,
                             bool after_pragma, bool after_line_number);

typedef struct {
    CsSyntaxKind (*current)(void* context);
    void* (*eat)(void* context, CsSyntaxKind expected);
    void* (*identifier)(void* context, bool valid);
    void* (*make)(CsSyntaxKind kind, void* first, void* second, void* third);
} CsDirectiveParseOps;
void* cs_directive_parse_expression(const CsDirectiveParseOps* ops, void* context);

typedef enum {
    CS_DIRECTIVE_EXPRESSION, CS_DIRECTIVE_LEFT, CS_DIRECTIVE_RIGHT, CS_DIRECTIVE_OPERAND, CS_DIRECTIVE_TOKEN
} CsDirectiveExprField;
typedef struct {
    CsSyntaxKind (*kind)(const void* node);
    const void* (*field)(const void* node, CsDirectiveExprField field);
    CsFactText (*identifier)(const void* node);
    bool (*defined)(const void* context, CsFactText name);
} CsDirectiveExprOps;
bool cs_directive_eval(const CsDirectiveExprOps* ops, const void* context, const void* expression);
bool cs_directive_dotnet_whitespace(char16_t c);
bool cs_directive_guid_valid(CsFactText text);

#ifdef __cplusplus
}
#endif

#endif
