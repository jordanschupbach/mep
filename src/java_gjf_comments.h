#ifndef MEP_JAVA_GJF_COMMENTS_H
#define MEP_JAVA_GJF_COMMENTS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str java_gjf_parameter_comment(StrView text, StrView original);
Str java_gjf_rewrite_comment(StrView text, StrView original, StrView separator, int column, bool format_javadoc);

#ifdef __cplusplus
}
#endif
#endif
