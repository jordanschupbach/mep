#ifndef MEP_PERL_LSP_POD_H
#define MEP_PERL_LSP_POD_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str perl_pod_inline(StrView text, bool plain);
Str perl_pod_markdown(StrView pod);
Str perl_pod_summary(StrView pod);
Str perl_pod_heading_name(StrView title);
Str perl_pod_returns_package(StrView pod);
StrList perl_pod_usage_params(StrView pod, StrView name, bool *found);

#ifdef __cplusplus
}
#endif
#endif
