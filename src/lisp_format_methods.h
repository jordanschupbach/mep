#ifndef MEP_LISP_FORMAT_METHODS_H
#define MEP_LISP_FORMAT_METHODS_H

#include "base/array.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispFormatMethodKind {
    LISP_FMT_METHOD_NIL,
    LISP_FMT_METHOD_INT,
    LISP_FMT_METHOD_SYMBOL,
    LISP_FMT_METHOD_LIST,
} LispFormatMethodKind;

typedef struct LispFormatMethod LispFormatMethod;
typedef ARRAY(LispFormatMethod) LispFormatMethodList;

struct LispFormatMethod {
    LispFormatMethodKind kind;
    int indent;
    Str name;
    LispFormatMethodList items;
};

typedef struct LispFormatMethods {
    StrMap overrides;
} LispFormatMethods;

/** @brief Parses a single rule into an empty method, leaving it empty on failure. */
bool lisp_format_method_parse(StrView input, LispFormatMethod *method);
void lisp_format_method_free(LispFormatMethod *method);

void lisp_format_methods_init(LispFormatMethods *methods);
void lisp_format_methods_free(LispFormatMethods *methods);
/** @brief Installs a rule or removes the built-in rule if spec is empty. */
void lisp_format_methods_set(LispFormatMethods *methods, StrView name, StrView spec);
/** @brief Returns the custom or default rule, or NULL if absent. */
const LispFormatMethod *lisp_format_methods_find(const LispFormatMethods *methods, StrView name);
const LispFormatMethod *lisp_format_defun_method(void);

#ifdef __cplusplus
}
#endif

#endif
