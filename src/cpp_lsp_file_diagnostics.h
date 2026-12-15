#ifndef MEP_CPP_LSP_FILE_DIAGNOSTICS_H
#define MEP_CPP_LSP_FILE_DIAGNOSTICS_H

#include "base/map.h"
#include "cpp_ast_text.h"
#include "cpp_pp_directive.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CppDiagnosticSeverity {
    CPP_DIAG_ERROR = 1, CPP_DIAG_WARNING = 2, CPP_DIAG_HINT = 4,
} CppDiagnosticSeverity;

// Views passed to the reporter are valid only during that call.
typedef void (*CppDiagnosticReport)(void *context, const char *code, StrView message, CppPos pos,
                                    int length, CppDiagnosticSeverity severity);
typedef struct CppDiagnosticRecord {
    CppPos pos;
    int col_end;
    CppDiagnosticSeverity severity;
    Str code, message;
} CppDiagnosticRecord;

typedef ARRAY(CppDiagnosticRecord) CppDiagnosticRecords;

void cpp_lsp_append_diagnostic(CppDiagnosticRecords *out, StrView code, StrView message, CppPos pos,
                               int length, CppDiagnosticSeverity severity);
// Returns true when this error leaves the syntax tree usable for unresolved-name checks.
bool cpp_lsp_append_parse_error(CppDiagnosticRecords *out, StrView code, StrView message, CppPos start, CppPos end);
void cpp_lsp_sort_diagnostics(CppDiagnosticRecords *out);
void cpp_lsp_free_diagnostics(CppDiagnosticRecords *out);

typedef StrView (*CppDiagnosticSymbolName)(const void *symbols, size_t i);
void cpp_lsp_count_symbol_names(StrMap *out, const void *symbols, size_t count, CppDiagnosticSymbolName read);
size_t cpp_lsp_symbol_name_count(const StrMap *counts, StrView name);

typedef CppPpExpandToken (*CppDiagnosticToken)(const void *context, size_t i);

typedef struct CppIncludeDiagnosticView {
    StrView header;
    int line, start, end;
    bool angled, resolved;
} CppIncludeDiagnosticView;

typedef struct CppGuardDirectiveView {
    CppPpDirectiveKind kind;
    StrView name;
    int depth, end_directive_line;
} CppGuardDirectiveView;

typedef CppIncludeDiagnosticView (*CppDiagnosticInclude)(const void *context, size_t i);
typedef CppGuardDirectiveView (*CppDiagnosticDirective)(const void *context, size_t i);

void cpp_lsp_check_includes(const void *includes, size_t count, CppDiagnosticInclude read, bool configured,
                             void *context, CppDiagnosticReport report);
void cpp_lsp_check_include_guard(const void *directives, size_t count, CppDiagnosticDirective read,
                                  void *context, CppDiagnosticReport report);
void cpp_lsp_report_header_using(StrView name, CppPos pos, void *context, CppDiagnosticReport report);

typedef const void *(*CppDiagnosticStatement)(const void *body, size_t i);
typedef struct CppDiagnosticMethodView {
    StrView name, access;
    bool function, is_virtual, is_pure;
} CppDiagnosticMethodView;
typedef CppDiagnosticMethodView (*CppDiagnosticMethod)(const void *members, size_t i);
typedef StrView (*CppDiagnosticFieldName)(const void *fields, size_t i);

void cpp_lsp_check_destructor(StrView name, CppPos pos, const void *members, size_t count,
                               CppDiagnosticMethod read, void *context, CppDiagnosticReport report);
void cpp_lsp_check_init_order(const void *node, CppAstExprAccess access, const void *fields, size_t field_count,
                              CppDiagnosticFieldName read_field, void *context, CppDiagnosticReport report);
typedef enum CppDiagnosticBranch {
    CPP_DIAG_BODY, CPP_DIAG_ELSE, CPP_DIAG_HANDLERS,
} CppDiagnosticBranch;
typedef struct CppDiagnosticNodeList {
    const void *data;
    size_t count;
} CppDiagnosticNodeList;

typedef struct CppDiagnosticWalk {
    CppAstExprAccess expr;
    CppDiagnosticNodeList (*list)(const void *node, CppDiagnosticBranch branch);
    CppDiagnosticStatement statement;
    void *context;
    CppDiagnosticReport report;
    void (*check_class)(void *context, const void *node);
    void (*check_constructor)(void *context, const void *node);
    void (*check_call)(void *context, const void *node);
} CppDiagnosticWalk;

void cpp_lsp_walk_diagnostics(const void *unit, const CppDiagnosticWalk *walk);

void cpp_lsp_check_empty_body(CppNodeKind kind, const void *body, CppAstExprAccess access,
                               void *context, CppDiagnosticReport report);
void cpp_lsp_check_unreachable(const void *body, size_t count, CppDiagnosticStatement statement,
                               CppAstExprAccess access, void *context, CppDiagnosticReport report);
void cpp_lsp_check_condition_assignment(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report);
void cpp_lsp_check_duplicate_conditions(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report);
void cpp_lsp_check_expression_statement(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report);

typedef struct CppDiagnosticParameter {
    CppAstTypeView type;
    bool present, unnamed, variadic, has_default;
} CppDiagnosticParameter;
typedef CppDiagnosticParameter (*CppDiagnosticReadParameter)(const void *params, size_t i);
typedef bool (*CppDiagnosticKnownType)(const void *index, int scope, StrView name);

void cpp_lsp_check_call_arity(StrView name, CppPos pos, size_t given, const void *params, size_t count,
                              CppDiagnosticReadParameter read, const void *index, int scope,
                              CppDiagnosticKnownType known_type, void *context, CppDiagnosticReport report);

typedef struct CppNameOccurrence {
    StrView name;
    CppPos pos;
    int length, symbol, owner_type;
    bool member, declaration;
} CppNameOccurrence;

typedef struct CppMemberOwnerView {
    StrView name;
    int child_scope;
    bool complete;
} CppMemberOwnerView;

typedef struct CppNameDiagnosticView {
    const void *context;
    size_t count;
    CppNameOccurrence (*read)(const void *context, size_t i);
    bool (*is_macro)(const void *context, StrView name);
    Str (*suggest)(const void *context, int scope, StrView name);
    CppMemberOwnerView (*owner)(const void *context, int symbol);
} CppNameDiagnosticView;

void cpp_lsp_check_missing_members(CppNameDiagnosticView input, void *context, CppDiagnosticReport report);
void cpp_lsp_check_undefined_names(CppNameDiagnosticView input, void *context, CppDiagnosticReport report);

typedef struct CppBindingDiagnosticView {
    StrView name, type_base;
    CppPos pos;
    int scope, reads, writes, ptr_depth;
    bool variable, parameter, function, external, from_macro, address_taken, maybe_unused;
    bool is_static, is_extern, is_ref, definition, is_template;
} CppBindingDiagnosticView;

typedef struct CppBindingScopeView {
    int parent;
    bool local, anonymous_namespace, lambda;
    const int *symbols;
    size_t symbol_count;
} CppBindingScopeView;

typedef struct CppBindingDiagnosticInput {
    const void *context;
    size_t count;
    bool header;
    CppBindingDiagnosticView (*binding)(const void *context, size_t i);
    CppBindingScopeView (*scope)(const void *context, int scope);
    bool (*enum_type)(const void *context, int scope, StrView name);
    bool (*repeated)(const void *context, StrView name);
} CppBindingDiagnosticInput;

void cpp_lsp_check_shadowing(CppBindingDiagnosticInput input, void *context, CppDiagnosticReport report);
void cpp_lsp_check_unused_bindings(CppBindingDiagnosticInput input, void *context, CppDiagnosticReport report);

CppDiagnosticSeverity cpp_lsp_parse_severity(StrView code);
void cpp_lsp_check_nullptr(const void *tokens, size_t count, CppDiagnosticToken read,
                            void *context, CppDiagnosticReport report);
void cpp_lsp_check_line_length(const StrView *lines, size_t count, int max_columns,
                                void *context, CppDiagnosticReport report);

typedef struct CppDiagnosticParseError {
    StrView code, message;
    CppPos start, end;
} CppDiagnosticParseError;

typedef struct CppDiagnosticInput {
    CppDiagnosticNodeList parse_errors, includes, directives, tokens;
    CppDiagnosticParseError (*read_error)(const void *errors, size_t i);
    CppDiagnosticInclude read_include;
    CppDiagnosticDirective read_directive;
    CppDiagnosticToken read_token;
    CppBindingDiagnosticInput bindings;
    CppNameDiagnosticView names;
    CppDiagnosticWalk walk;
    const void *unit;
    const StrView *lines;
    size_t line_count;
    int max_line_length;
    bool check_includes, configured_includes, header, truncated, partial_context;
} CppDiagnosticInput;

// tree_is_sound is populated before visiting any rule that depends on it.
void cpp_lsp_run_diagnostics(const CppDiagnosticInput *input, CppDiagnosticRecords *out, bool *tree_is_sound);

struct CppIndexData;
CppDiagnosticRecords cpp_lsp_collect_index_diagnostics(const struct CppIndexData *index, const StrView *lines,
                                                       size_t count, int max_line_length, bool check_includes,
                                                       bool configured_includes);

#ifdef __cplusplus
}

#include <string>
#include <vector>

struct CppLspOptions;
CppDiagnosticRecords CppLspCollectDiagnostics(const std::vector<std::string> &lines, const CppLspOptions &opts);
#endif
#endif
