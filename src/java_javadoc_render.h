#ifndef MEP_JAVA_JAVADOC_RENDER_H
#define MEP_JAVA_JAVADOC_RENDER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str java_javadoc_render(StrView doc);
Str java_javadoc_render_decl(StrView signature, StrView kind, StrView package, StrView owner,
                             StrView doc, StrView file, int line);

#ifdef __cplusplus
}
#endif
#endif
