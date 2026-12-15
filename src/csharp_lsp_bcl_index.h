#ifndef MEP_CSHARP_LSP_BCL_INDEX_H
#define MEP_CSHARP_LSP_BCL_INDEX_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t first;
    size_t end;
} CsBclRange;

size_t cs_bcl_type_by_full_name(StrView name);
CsBclRange cs_bcl_types_by_simple_name(StrView name);
size_t cs_bcl_simple_type_at(size_t position);
StrView cs_bcl_normalized_type_name(size_t index);
CsBclRange cs_bcl_members_by_owner(StrView name);
CsBclRange cs_bcl_extensions(StrView name);
size_t cs_bcl_extension_at(size_t position);
size_t cs_bcl_namespace_count(void);
StrView cs_bcl_namespace_at(size_t position);
bool cs_bcl_namespace_exists(StrView name);

#ifdef __cplusplus
}
#endif

#endif
