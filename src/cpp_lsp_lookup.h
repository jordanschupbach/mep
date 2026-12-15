#ifndef MEP_CPP_LSP_LOOKUP_H
#define MEP_CPP_LSP_LOOKUP_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "cpp_ast_text.h"
#include "cpp_frontend.h"
#include "cpp_lsp_symbol_kind.h"
#include "cpp_lsp_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) CppScopeIds;
typedef struct CppScopeLists {
    CppScopeIds symbols, children;
    // Anonymous and inline namespaces are visible in the enclosing scope.
    CppScopeIds transparent_children;
    CppScopeIds bases;
    // Names as written. An unresolved base can suppress member diagnostics.
    StrList using_directives, unresolved_bases;
} CppScopeLists;

void cpp_index_append_scope_id(CppScopeIds *ids, int id);
typedef enum CppScopeKind {
    CPP_SCOPE_FILE, CPP_SCOPE_NAMESPACE, CPP_SCOPE_CLASS,
    CPP_SCOPE_FUNCTION, CPP_SCOPE_BLOCK, CPP_SCOPE_ENUM,
} CppScopeKind;

typedef struct CppScope {
    CppScopeKind kind;
    int parent;
    // Out-of-line definitions also see the scope in which they were written.
    int lexical_parent;
    Str name, qualified;
    CppScopeLists lists;
    CppPos start, end;
    bool has_node, lambda;
} CppScope;
typedef ARRAY(CppScope) CppScopes;

struct CppAstTreeNode;
typedef struct CppSymbol {
    Str name;
    Str qualified;  // "mep::Editor::DrawPane"
    CppSymbolKind kind;
    const struct CppAstTreeNode *node;  // null for a macro, which has no tree node
    CppPos pos;                     // the name's own span
    CppPos end;
    CppPos range_start;  // the whole declaration, for folding and symbol ranges
    CppPos range_end;
    Str type_text;  // the declared type, as written
    Str type_base;  // the bare name inside it ("std::vector", "Point")
    Str detail;     // what a completion list or hover shows
    Str doc;        // the comment block above the declaration
    Str access;     // "public"/"protected"/"private" for a member
    int ptr_depth;
    bool is_ref;
    bool is_static;
    bool is_const;
    bool is_constexpr;
    bool is_definition;
    bool is_template;
    bool node_templated;
    bool is_virtual;
    bool is_pure;
    bool is_extern;
    bool is_deleted;
    bool is_defaulted;
    bool is_function_like_macro;
    bool from_macro;  // the declaration came out of a macro expansion
    // Set for a declaration read out of an `#include`d header rather than
    // this document: `file` is that header's absolute path, and `pos` is
    // a position in it. Nothing reports diagnostics about these -- they
    // exist so a name from a project's own header resolves, and so go to
    // definition can jump there.
    bool external;
    Str file;
    int scope;            // the scope this symbol was declared in
    int child_scope;     // the scope it opens (namespace, class, function)
    int reads;            // how many times its value was read
    int writes;           // assignments after the declaration
    bool address_taken;
} CppSymbol;

typedef ARRAY(CppSymbol) CppSymbols;

typedef struct CppOccurrence {
    CppPos pos;
    int length, symbol, owner_type, scope;
    bool is_write, is_declaration, is_member;
    Str name;
} CppOccurrence;
typedef ARRAY(CppOccurrence) CppOccurrences;

typedef struct CppIndexData {
    CppFrontendResult frontend;
    CppScopes scopes;
    CppSymbols symbols;
    CppOccurrences occurrences;
    // An unresolved include or using-directive can make names unknowable.
    bool has_unresolved_include, has_unknown_using_directive;
    // Module imports can also hide declarations from local analysis.
    bool imports_module, file_is_header, truncated;
} CppIndexData;

void cpp_index_free(CppIndexData *index);
bool cpp_index_is_header(StrView file_name);

typedef ARRAY(int) CppIndexCompletionIds;

// For unqualified completion, also visits parent scopes and keeps the first symbol for each name.
void cpp_index_completion_ids(const CppIndexData *index, int scope, StrView prefix,
                              bool unqualified, CppIndexCompletionIds *out);

// Collects matching methods and, for hover, fields. The note describes the possible owners.
Str cpp_index_guess_members(const CppIndexData *index, StrView name, int method_kind, int field_kind,
                            bool hover, CppIndexCompletionIds *out);

// Use -1 as the parent for the root scope.
int cpp_index_append_scope(CppIndexData *index, CppScopeKind kind, int parent, StrView name,
                           CppPos start, CppPos end, bool has_node, bool lambda);
int cpp_index_find_namespace(const CppIndexData *index, int parent, StrView name);
// Takes ownership of the strings and adds the symbol to its declaring scope.
int cpp_index_append_symbol(CppIndexData *index, CppSymbol symbol);
// Source spans and names borrowed from the declaration's parse tree.
typedef struct CppIndexDecl {
    const struct CppAstTreeNode *node;
    StrView name;
    CppPos name_start, name_end, start, end;
    bool templated;
} CppIndexDecl;

int cpp_index_enter_namespace(CppIndexData *index, int scope, CppIndexDecl decl, bool transparent);
int cpp_index_enter_enum(CppIndexData *index, int scope, CppIndexDecl decl, StrView spelling,
                         StrView doc, bool definition);
void cpp_index_add_enumerator(CppIndexData *index, int scope, CppIndexDecl decl, StrView enum_name, StrView doc);
void cpp_index_add_template_param(CppIndexData *index, int scope, CppIndexDecl decl, bool type_parameter);
void cpp_index_add_label(CppIndexData *index, int scope, CppIndexDecl decl);

typedef enum CppIndexParamKind {
    CPP_INDEX_FUNCTION_PARAM, CPP_INDEX_LAMBDA_PARAM, CPP_INDEX_CATCH_PARAM,
} CppIndexParamKind;

void cpp_index_add_parameter(CppIndexData *index, int scope, CppIndexDecl decl, CppAstTypeView type,
                             CppIndexParamKind kind);

typedef struct CppIndexFunction {
    CppIndexDecl decl;
    CppAstTypeView result;
    StrView qualified, access, doc, params, qualifiers, return_suffix;
    bool has_result;
    bool is_static, is_virtual, is_pure, is_const, is_definition;
    bool is_extern, is_deleted, is_defaulted, is_constexpr;
} CppIndexFunction;

int cpp_index_enter_function(CppIndexData *index, int scope, const CppIndexFunction *function);
void cpp_index_record_member_initializer(CppIndexData *index, int owner_scope, CppIndexDecl decl);

void cpp_index_bind_simple_declaration(CppIndexData *index, int scope, CppIndexDecl decl,
                                       CppNodeKind kind, StrView spelling, StrView doc,
                                       CppAstTypeView type, CppPos type_pos);

void cpp_index_append_occurrence(CppIndexData *index, StrView name, CppPos start, CppPos end,
                                 int symbol, int owner, int scope, bool write, bool declaration,
                                 bool member, bool also_reads);
const CppOccurrence *cpp_index_occurrence_at(const CppOccurrences *occurrences, int line, int col);

void cpp_index_bind_forward_references(CppIndexData *index);
int cpp_index_resolve_base_scope(const CppIndexData *index, int scope, StrView name);

typedef struct CppIndexHeaderEntry {
    StrView spelling, resolved;
    bool angled;
} CppIndexHeaderEntry;

typedef struct CppIndexHeaderChildren {
    const void *context;
    size_t count;
    StrView (*read)(const void *context, size_t i);
} CppIndexHeaderChildren;

typedef CppIndexHeaderEntry (*CppIndexReadInclude)(const void *context, size_t i);
typedef bool (*CppIndexImportHeader)(void *context, StrView path, CppIndexHeaderChildren *children);

// Imports reachable headers. Returns true when a requested header could not be read or resolved.
bool cpp_index_import_headers(void *context, size_t count, bool check_files, CppIndexReadInclude read,
                               CppIndexImportHeader import_header);

typedef struct CppIndexHeaderCache {
    StrMap entries;
    void (*destroy)(void *header);
} CppIndexHeaderCache;

typedef void *(*CppIndexParseHeader)(void *context, StrView path, const StrList *lines);
void cpp_index_header_cache_init(CppIndexHeaderCache *cache, void (*destroy)(void *header));
void cpp_index_header_cache_free(CppIndexHeaderCache *cache);
// path must be backed by a NUL-terminated string.
const void *cpp_index_header_cache_load(CppIndexHeaderCache *cache, StrView path, void *context,
                                        CppIndexParseHeader parse);

typedef void (*CppIndexEmitMacro)(void *context, StrView name, const CppPpMacro *macro);
typedef void (*CppIndexVisitMacros)(const CppPpMacros *macros, void *context, CppIndexEmitMacro emit);

// Keeps the completion order of the former C++ symbol table.
void cpp_index_visit_macros_compat(const CppPpMacros *macros, void *context, CppIndexEmitMacro emit);

typedef struct CppIndexOptions {
    CppFrontendOptions frontend;
    StrView file_name;
    bool check_files;
    CppIndexHeaderCache *header_cache;
    Str (*parent_path)(StrView path);
    CppIndexVisitMacros visit_macros;
} CppIndexOptions;

// Builds into a zero-initialized index. Free it before reuse.
void cpp_index_build(CppIndexData *index, const StrView *lines, size_t count, const CppIndexOptions *options);
CppLspComments cpp_index_comments(const CppIndexData *index);
bool cpp_index_position_in_literal(const CppIndexData *index, int line, int col);
const CppPpMacro *cpp_index_source_macro(const CppIndexData *index, StrView name);

typedef struct CppPendingBase {
    Str name;
    int scope;
} CppPendingBase;
typedef ARRAY(CppPendingBase) CppPendingBases;

struct CppLspHeader;
void cpp_index_add_header_symbols(CppIndexData *index, StrMap *external_scopes, CppPendingBases *pending,
                                  const struct CppLspHeader *header, StrView path);

void cpp_index_add_macro_symbol(CppIndexData *index, StrView name, int line, StrView source_line,
                               bool function_like, const StrView *params, size_t param_count, CppLspTokens tokens);

int cpp_index_enter_class(CppIndexData *index, CppPendingBases *pending, int scope, CppIndexDecl decl,
                           StrView spelling, StrView doc, bool definition,
                           const CppIndexDecl *bases, size_t base_count);
void cpp_index_queue_base(CppPendingBases *pending, int scope, StrView name);
void cpp_index_apply_bases(CppIndexData *index, CppPendingBases *pending);
void cpp_index_free_pending_bases(CppPendingBases *pending);
typedef CppAstTypeView (*CppIndexReadType)(const void *node);

typedef enum CppIndexStatementListKind {
    CPP_INDEX_BODY, CPP_INDEX_ELSE, CPP_INDEX_HANDLERS,
    CPP_INDEX_PARAMS, CPP_INDEX_TEMPLATE_PARAMS, CPP_INDEX_BASES,
} CppIndexStatementListKind;

typedef struct CppIndexStatementList {
    const void *items;
    size_t count;
} CppIndexStatementList;

void cpp_index_walk_tree(CppIndexData *index, CppPendingBases *pending, const struct CppAstTreeNode *unit,
                         const StrView *lines, size_t line_count, CppLspComments comments);
extern const CppAstExprAccess cpp_index_tree_expression_access;

int cpp_index_scope_at(const CppIndexData *index, const CppPos *position);
int cpp_index_lookup_member(const CppIndexData *index, int scope, StrView name);
int cpp_index_lookup_name(const CppIndexData *index, int scope, StrView name, bool types_only);
typedef struct CppIndexVariable {
    CppIndexDecl decl;
    CppAstTypeView type;
    StrView qualified, access, doc;
    bool is_static, is_extern, is_constexpr, is_const;
} CppIndexVariable;

void cpp_index_add_variable(CppIndexData *index, int scope, CppIndexVariable variable,
                            CppAstExprAccess access, CppIndexReadType read_type, const void *initializer);
void cpp_index_record_type_use(CppIndexData *index, int scope, CppAstTypeView type,
                               CppPos pos, bool extra_occurrence);

int cpp_index_lookup_id(const CppIndexData *index, int scope, StrView name, StrView spelling);
StrView cpp_index_symbol_type(const CppIndexData *index, int symbol);
StrView cpp_index_expression_type(const CppIndexData *index, CppAstExprAccess access, const void *node, int scope);
int cpp_index_expression_member(const CppIndexData *index, CppAstExprAccess access, const void *node, int scope,
                                 int *owner_type);
int cpp_index_resolve_qualified(const CppIndexData *index, int scope, StrView qualified);
int cpp_index_resolve_member_type(const CppIndexData *index, int scope, StrView type, StrView name,
                                  int *owner_type);
int cpp_index_lookup_type(const CppIndexData *index, int scope, StrView name);
int cpp_index_resolve_type(const CppIndexData *index, int scope, StrView name);
// A negative scope searches the whole index, excluding exact matches.
StrView cpp_index_nearest_name(const CppIndexData *index, int scope, StrView name);
int cpp_index_call_diagnostic_target(const CppIndexData *index, CppPos pos, StrView name);
int cpp_index_initializer_scope(const CppIndexData *index, CppPos pos);
int cpp_index_symbol_at(const CppIndexData *index, CppPos pos);
int cpp_index_definition_target(const CppIndexData *index, int symbol);
int cpp_index_completion_owner(const CppIndexData *index, int scope, StrView qualified);
int cpp_index_constructor(const CppIndexData *index, int type_id);
int cpp_index_qualifier_scope(const CppIndexData *index, int symbol);

#ifdef __cplusplus
}
#endif
#endif
