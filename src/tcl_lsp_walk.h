#ifndef MEP_TCL_LSP_WALK_H
#define MEP_TCL_LSP_WALK_H

#include "tcl_parse_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclLspWord {
    size_t token, next;
    int start, end, content_start, content_end;
    bool braced, quoted, expand, literal;
} TclLspWord;

bool tcl_lsp_walk_word(StrView source, const TclParseToken *tokens, size_t count,
                       size_t index, TclLspWord *out, Str *value);

typedef void (*TclLspSubstitutionFn)(void *context, int start, int end);

void tcl_lsp_walk_substitutions(const TclParseToken *tokens, size_t count, size_t from, size_t to,
                                void *context, TclLspSubstitutionFn variable, TclLspSubstitutionFn script);

bool tcl_lsp_walk_single_substitution(const TclParseToken *tokens, size_t count, size_t word);

bool tcl_lsp_walk_script(StrView source, int start, int end, bool nested, int depth,
                         const char *kind, Str *report, TclParseScript *out);
bool tcl_lsp_walk_expr(StrView source, int start, int end, int depth,
                       Str *report, TclParseExpr *out);

typedef struct {
    StrView value;
    bool literal, braced, quoted;
    int start, end;
} TclLspArgument;

typedef enum {
    TCL_WALK_IGNORE, TCL_WALK_SCRIPT, TCL_WALK_EXPR, TCL_WALK_LIST_DEFS,
    TCL_WALK_VAR_DEF, TCL_WALK_VAR_USE, TCL_WALK_DYNAMIC, TCL_WALK_SWITCH_LIST,
    TCL_WALK_PLAIN_DEF, TCL_WALK_LINK_GLOBAL, TCL_WALK_LINK_LOCAL, TCL_WALK_NAMESPACE,
    TCL_WALK_LINK_NAMESPACE, TCL_WALK_VAR_SYMBOL, TCL_WALK_SHADOW, TCL_WALK_SUBSTS,
    TCL_WALK_UNBRACED_EXPR, TCL_WALK_DETACHED, TCL_WALK_NAMESPACE_BODY, TCL_WALK_EXTEND, TCL_WALK_EXTEND_TAIL
} TclLspArgumentAction;

typedef struct {
    size_t word;
    TclLspArgumentAction action;
} TclLspArgumentStep;

typedef ARRAY(TclLspArgumentStep) TclLspArgumentPlan;

void tcl_lsp_walk_control(StrView command, StrView subcommand, const TclLspArgument *args,
                          size_t count, bool procedure, TclLspArgumentPlan *plan);
bool tcl_lsp_walk_switch_bodies(StrView source, int start, int end, TclParseListElements *out);

typedef struct {
    Str name;
    int start, end;
    bool optional;
} TclLspParameter;

typedef ARRAY(TclLspParameter) TclLspParameters;

void tcl_lsp_walk_params(StrView source, int start, int end, TclLspParameters *params, Str *label);
void tcl_lsp_walk_params_free(TclLspParameters *params);
void tcl_lsp_walk_class(StrView source, int start, int end, StrList *supers, StrList *variables);
void tcl_lsp_walk_comment(StrView source, const int *starts, size_t count, int offset, Str *out);
void tcl_lsp_walk_qualify(StrView ns, StrView name, Str *out);

typedef enum {
    TCL_DECL_NONE, TCL_DECL_SKIP, TCL_DECL_PROC, TCL_DECL_METHOD, TCL_DECL_OO_CLASS,
    TCL_DECL_LEGACY_CLASS, TCL_DECL_OO_BODY, TCL_DECL_OO_METHOD, TCL_DECL_APPLY
} TclLspDeclarationKind;

typedef struct {
    TclLspDeclarationKind kind;
    size_t name, params, body, first_handled;
    const char *label;
} TclLspDeclaration;

void tcl_lsp_walk_declaration(StrView command, const TclLspArgument *args, size_t count,
                              int class_context, TclLspDeclaration *out);
bool tcl_lsp_walk_lambda(StrView source, int start, int end, TclParseListElement *params,
                         TclParseListElement *body);

#ifdef __cplusplus
}
#endif

#endif
