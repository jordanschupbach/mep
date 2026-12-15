#ifndef MEP_JAVA_JAVADOC_INDEX_H
#define MEP_JAVA_JAVADOC_INDEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JavaDocDecl {
    const char *kind;
    Str name, owner, package, signature, doc, file;
    int line;  /* One-based. */
} JavaDocDecl;

typedef ARRAY(JavaDocDecl) JavaDocDecls;

JavaDocDecls java_javadoc_index(StrView text, StrView file);
void java_javadoc_decl_free(JavaDocDecl *decl);
void java_javadoc_decls_free(JavaDocDecls *decls);
Str java_javadoc_package(StrView text);

#ifdef __cplusplus
}
#endif
#endif
