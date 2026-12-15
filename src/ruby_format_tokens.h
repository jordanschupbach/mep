#ifndef MEP_RUBY_FORMAT_TOKENS_H
#define MEP_RUBY_FORMAT_TOKENS_H

#include "base/str.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

bool ruby_format_protected(TSNode node);
Str ruby_format_spacing(StrView source, TSNode root);
bool ruby_format_same_tree(TSNode left, StrView left_source, TSNode right, StrView right_source);
bool ruby_format_same_nonblank(StrView left, StrView right);

#ifdef __cplusplus
}
#endif
#endif
