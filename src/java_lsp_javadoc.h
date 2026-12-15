#ifndef MEP_JAVA_LSP_JAVADOC_H
#define MEP_JAVA_LSP_JAVADOC_H

// Javadoc for mep's Java server (java_lsp.c's hover, `mep-java-lsp --doc`)
// and the Java UI mode's Help tab (language_ui_java.h): the declarations of
// a Java source file with the /** */ comment above each, found without a
// compiler -- in the open document, in other files, and on a source path
// (MEP_JAVA_SOURCEPATH, `-sourcepath` in a `CMD:` header, the package root
// of a file). Rosetta's Java binding of datamunge ships its documentation
// this way, as Javadoc in generated .java files.
//
// The scanner knows Java's lexical structure (comments, strings, text
// blocks, char literals) and the shape of declarations in a type body; it
// does not type-check. Local classes inside method bodies are not indexed.

#include "java_javadoc_index.h"
#include "java_javadoc_render.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JavaDocSearchPath {
    const StrView *files;
    size_t file_count;
    const StrView *sourcepath;
    size_t sourcepath_count;
} JavaDocSearchPath;

Str java_javadoc_qualified(StrView package, StrView owner, StrView name);
bool java_javadoc_matches(StrView package, StrView owner, StrView declaration, StrView name);
Str java_javadoc_package_root(StrView file, StrView text);
StrList java_javadoc_split_path(StrView list);
JavaDocDecls java_javadoc_find(StrView name, JavaDocSearchPath where, size_t max_results);

#ifdef __cplusplus
}
#endif

#endif
