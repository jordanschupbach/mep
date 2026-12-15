#ifndef MEP_LISP_LSP_CALL_H
#define MEP_LISP_LSP_CALL_H

#include "lisp_lsp_cl_names.h"
#include "lisp_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispCallSeverity {
    LISP_CALL_ERROR = 1,
    LISP_CALL_WARNING = 2,
    LISP_CALL_INFORMATION = 3,
    LISP_CALL_HINT = 4,
} LispCallSeverity;

typedef struct LispCallShape {
    int required, optional;
    bool rest, key, allow_other_keys;
    const StrView *keys;
    size_t key_count;
} LispCallShape;

/** @brief The diagnostic text is borrowed for the duration of the callback. */
typedef void (*LispCallReport)(void *context, LispReaderRange range, LispCallSeverity severity,
                               const char *code, StrView message);

bool lisp_lsp_uncertain_arguments(const LispReaderTree *tree, int form);
void lisp_lsp_check_call(const LispReaderTree *tree, int form, LispCallShape shape, StrView name, bool check_keys,
                         LispCallReport report, void *context);
void lisp_lsp_check_cl_call(const LispReaderTree *tree, int form, const LispClDecl *decl, StrView name,
                            LispCallReport report, void *context);
void lisp_lsp_check_special_call(const LispReaderTree *tree, int form, StrView operator_name,
                                 LispCallReport report, void *context);
/** @brief Returns a borrowed name from the standard declarations or the file's bindings. */
StrView lisp_lsp_closest_operator(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at, StrView name);

#ifdef __cplusplus
}
#endif
#endif
