#ifndef MEP_OBJC_LSP_DOC_H
#define MEP_OBJC_LSP_DOC_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

StrView objc_trim_whitespace(StrView text);

// Each result is owned by the caller.
Str objc_collapse_whitespace(StrView text);
Str objc_doc_body(StrView comment);
Str objc_doc_markdown(StrView raw);
Str objc_doc_first_sentence(StrView raw);

#ifdef __cplusplus
}
#endif
#endif
