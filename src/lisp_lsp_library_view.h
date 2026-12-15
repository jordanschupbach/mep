#ifndef MEP_LISP_LSP_LIBRARY_VIEW_H
#define MEP_LISP_LSP_LIBRARY_VIEW_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLibView LispLibView;
typedef struct LispLibViewDefs {
    const void *const *items;
    size_t count;
} LispLibViewDefs;

/** @brief The view borrows identities and primary package names from its source indexes. */
LispLibView *lisp_lib_view_new(void);
void lisp_lib_view_free(LispLibView *view);
void lisp_lib_view_add_package(LispLibView *view, StrView name, const void *package, const void *file);
/** @brief Add nicknames after all primary packages have been registered. */
void lisp_lib_view_add_nickname(LispLibView *view, StrView name, StrView primary, const void *package);
void lisp_lib_view_add_def(LispLibView *view, StrView package, StrView symbol, const void *def, const void *file);

const void *lisp_lib_view_package(const LispLibView *view, StrView name);
const void *lisp_lib_view_package_file(const LispLibView *view, const void *package);
const void *lisp_lib_view_def_file(const LispLibView *view, const void *def);
/** @brief Borrows source-order matches until the view is mutated or freed. */
LispLibViewDefs lisp_lib_view_defs(const LispLibView *view, StrView package, StrView symbol);
/** @brief Returns owned symbol names in bytewise order. */
StrList lisp_lib_view_symbols(const LispLibView *view, StrView package);

#ifdef __cplusplus
}
#endif
#endif
