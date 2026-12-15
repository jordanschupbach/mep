#ifndef MEP_CPP_LSP_TEXT_H
#define MEP_CPP_LSP_TEXT_H

#include "base/array.h"
#include "cpp_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppLspComments {
    const void *context;
    size_t count;
    void (*at)(const void *context, size_t i, CppLexComment *out);
} CppLspComments;

typedef struct CppLspSpan {
    CppPos start, end;
    bool active;
} CppLspSpan;

typedef struct CppLspSpans {
    const void *context;
    size_t count;
    void (*at)(const void *context, size_t i, CppLspSpan *out);
} CppLspSpans;

size_t cpp_lsp_occurrence_at(CppLspSpans spans, int line, int col);
bool cpp_lsp_position_in_literal(CppLspComments comments, CppLspSpans literals, int line, int col);
StrView cpp_lsp_word_at(StrView line, int col, int *start, int *end);
Str cpp_lsp_format_doc(StrView raw);
Str cpp_lsp_doc_above(CppLspComments comments, int line);

typedef struct CppLspOverloadSymbol {
    StrView name, detail, type_text;
    int scope;
    bool callable;
} CppLspOverloadSymbol;

typedef CppLspOverloadSymbol (*CppLspReadOverloadSymbol)(const void *context, size_t symbol);
typedef ARRAY(int) CppLspOverloadIds;

Str cpp_lsp_symbol_detail(StrView name, StrView detail, StrView type_text);
// Appends the first symbol for each distinct signature in index order.
void cpp_lsp_collect_overloads(CppLspOverloadIds *out, int symbol, size_t count,
                               const void *context, CppLspReadOverloadSymbol read_symbol);

typedef struct CppLspArity {
    int minimum, maximum;
} CppLspArity;
CppLspArity cpp_lsp_arity(StrView detail);
typedef CppLspArity (*CppLspReadArity)(const void *context, int symbol);
// Candidates are examined in input order when the preferred symbol does not fit.
int cpp_lsp_pick_overload(const int *ids, size_t count, int preferred, int args,
                          const void *context, CppLspReadArity read_arity);
int cpp_lsp_pick_signature_overload(const int *ids, size_t count, int preferred, int typed, int total,
                                    const void *context, CppLspReadArity read_arity);
void cpp_lsp_split_parameters(StrView label, StrList *out);
StrView cpp_lsp_parameter_name(StrView param);

typedef struct CppLspTokens {
    const void *context;
    size_t count;
    CppLexToken (*at)(const void *context, size_t i);
} CppLspTokens;

typedef struct CppLspHoverContext {
    StrView qualified;
    bool member, namespace_qualifier;
} CppLspHoverContext;

// The qualified spelling borrows the line.
CppLspHoverContext cpp_lsp_hover_context(StrView line, size_t start, size_t end);
int cpp_lsp_macro_name_column(StrView line, StrView name);
int cpp_lsp_occurrence_length(StrView name, CppPos start, CppPos end);
Str cpp_lsp_macro_definition(StrView name, bool function_like, const StrView *params, size_t param_count,
                             CppLspTokens tokens, size_t body_limit);
Str cpp_lsp_describe_macro(StrView name, bool function_like, const StrView *params, size_t param_count,
                           CppLspTokens tokens, int line, StrView doc);

typedef struct CppLspRefRange {
    int line, col_start, col_end;
    bool is_write;
} CppLspRefRange;

typedef ARRAY(CppLspRefRange) CppLspRefRanges;

typedef struct CppLspRefResult {
    Str name, blocked_reason;
    CppLspRefRanges ranges;
} CppLspRefResult;

void cpp_lsp_reference_result_free(CppLspRefResult *result);

typedef struct CppLspRefOccurrence {
    CppPos pos;
    int symbol, length;
    bool is_write, is_declaration;
} CppLspRefOccurrence;

typedef CppLspRefOccurrence (*CppLspReadRefOccurrence)(const void *context, size_t i);

// Both functions fill an empty output array. The caller frees it with array_free.
void cpp_lsp_symbol_references(CppLspRefRanges *out, int symbol, size_t count,
                               const void *context, CppLspReadRefOccurrence read_occurrence);
void cpp_lsp_macro_references(CppLspRefRanges *out, CppLspTokens tokens, StrView name, int declaration_line);

Str cpp_lsp_rename_block_reason(StrView word, bool external, StrView file_name, bool unresolved_member);
Str cpp_lsp_describe_symbol(StrView name, StrView detail, StrView qualified, StrView doc,
                            bool external, StrView file_name, int line);
void cpp_lsp_describe_overload_note(Str *description, size_t other_count);

typedef struct CppLspCallSite {
    int callee, active_param;
} CppLspCallSite;

CppLspCallSite cpp_lsp_call_site(CppLspTokens tokens, int line, int col);
Str cpp_lsp_spell_qualified(CppLspTokens tokens, int last);

int cpp_lsp_call_arg_count(const StrView *lines, size_t count, int line, int col);
// Writes the first paragraph and one documentation entry per parameter to initially empty outputs.
void cpp_lsp_signature_docs(StrView doc, const StrView *params, size_t count, Str *summary, StrList *param_docs);

typedef enum CppCompletionContext {
    CPP_COMPLETE_EXPRESSION, CPP_COMPLETE_QUALIFIED, CPP_COMPLETE_MEMBER, CPP_COMPLETE_DIRECTIVE,
    CPP_COMPLETE_INCLUDE_PATH,
} CppCompletionContext;

typedef struct CppCompletionRequest {
    CppCompletionContext context;
    StrView prefix, qualifier;
    int replace_start, replace_end;
    bool angled_include;
} CppCompletionRequest;

// The returned views borrow the supplied physical line.
CppCompletionRequest cpp_lsp_completion_request(StrView line, int col);
// Appends matching regular files from one include root in directory order.
void cpp_lsp_complete_headers(const char *root, StrView prefix, StrList *out);

#ifdef __cplusplus
}

#include <string>
#include <vector>

CppLspRefResult CppLspCollectReferences(const std::vector<std::string> &lines, int line, int col);
#endif
#endif
