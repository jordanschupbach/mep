#ifndef MEP_CSHARP_LSP_FLOW_H
#define MEP_CSHARP_LSP_FLOW_H

#include "csharp_lsp_document.h"
#include "base/str.h"
#include "csharp_tree_positions.h"
#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned expression;
    unsigned operand;
    unsigned left;
    unsigned right;
    unsigned statements;
    unsigned else_clause;
    unsigned statement;
    unsigned condition;
    unsigned block;
    unsigned finally_clause;
    unsigned catches;
    unsigned sections;
    unsigned labels;
    unsigned identifier;
    unsigned modifiers;
    unsigned attributes;
    unsigned members;
    unsigned declaration;
    unsigned variables;
    unsigned initializer;
    unsigned type;
    unsigned value;
    unsigned explicit_interface;
    unsigned usings;
    unsigned namespace_or_type;
    unsigned name;
    unsigned static_keyword;
    unsigned alias;
    unsigned global_keyword;
    unsigned body;
    unsigned expression_body;
} CsLspFlowFields;

typedef struct {
    CsTreeReadOps nodes;
    CsLspFlowFields fields;
} CsLspFlowOps;

typedef void (*CsLspNameSink)(void* context, StrView name);
bool cs_lsp_contains_word(StrView text, StrView word);
void cs_lsp_collect_names(const CsGreenNode* root, CsLspNameSink emit, void* context);
int cs_lsp_count_name(const CsGreenNode* root, CsGreenText source, StrView name);
void cs_lsp_disabled_text(const CsGreenNode* root, CsGreenText source, Str* output);

typedef enum {
    CS_LSP_UNUSED_FIELD,
    CS_LSP_UNUSED_FIELD_ASSIGNED,
    CS_LSP_UNUSED_METHOD
} CsLspUnusedMember;

typedef struct {
    void (*report)(void* context, const void* identifier, StrView full_name, CsLspUnusedMember kind);
} CsLspMemberOps;

void cs_lsp_check_members(const CsLspFlowOps* flow, const void* root, CsGreenText source, StrView disabled,
                          const CsLspMemberOps* ops, void* context);

typedef struct {
    void (*report)(void* context, const void* node, StrView name, bool duplicate);
} CsLspUsingOps;

void cs_lsp_check_usings(const CsLspFlowOps* flow, const void* container, CsGreenText source,
                         bool file_has_directives, bool has_query, const CsLspUsingOps* ops, void* context);

typedef struct CsLspPragmas CsLspPragmas;

CsLspPragmas* cs_lsp_collect_pragmas(const CsGreenNode* root, CsGreenText source,
                                    unsigned disable_or_restore_field, unsigned error_codes_field);
bool cs_lsp_pragma_suppresses(const CsLspPragmas* pragmas, int position, StrView code);
void cs_lsp_free_pragmas(CsLspPragmas* pragmas);
bool cs_lsp_tree_has_query(const CsGreenNode* root);

typedef enum {
    CS_LSP_MISTAKEN_EMPTY_STATEMENT,
    CS_LSP_SELF_ASSIGNMENT,
    CS_LSP_SELF_COMPARISON
} CsLspStatementLint;

bool cs_lsp_body_only_throws(const CsLspFlowOps* flow, const void* declaration);

typedef enum {
    CS_LSP_UNUSED_VARIABLE,
    CS_LSP_UNUSED_ASSIGNED_VARIABLE,
    CS_LSP_UNUSED_LOCAL_FUNCTION,
    CS_LSP_UNUSED_LABEL,
    CS_LSP_UNUSED_PARAMETER
} CsLspBindingLint;

typedef struct {
    int start_line;
    int start_col;
    int end_line;
    int end_col;
} CsLspDiagnosticRange;

typedef struct {
    CsLspDiagnosticRange range;
    int position;
    int severity;
    bool unnecessary;
    size_t sequence;
    Str code;
    Str message;
} CsLspDiagnosticRow;

typedef struct {
    CsLspDiagnosticRow* items;
    size_t len;
    size_t cap;
} CsLspDiagnosticRows;

void cs_lsp_add_diagnostic(CsLspDiagnosticRows* rows, CsLspDiagnosticRange range, int position, int severity,
                           bool unnecessary, StrView code, StrView message);
void cs_lsp_free_diagnostics(CsLspDiagnosticRows* rows);

void cs_lsp_run_diagnostics(const CsParsedTree* tree, CsLspDiagnosticRows* rows);

enum {
    CS_LSP_DIAGNOSTIC_ERROR = 1,
    CS_LSP_DIAGNOSTIC_WARNING = 2,
    CS_LSP_DIAGNOSTIC_INFORMATION = 3,
    CS_LSP_DIAGNOSTIC_HINT = 4
};

void cs_lsp_diagnostic_message(uint16_t code, StrView argument, Str* output);
void cs_lsp_unused_hint_message(StrView name, bool parameter, Str* output);
void cs_lsp_render_diagnostic(StrView path, int line, int column, int severity, StrView message, StrView code, Str* output);
bool cs_lsp_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
