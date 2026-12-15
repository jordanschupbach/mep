#ifndef MEP_VB_LSP_INDEX_H
#define MEP_VB_LSP_INDEX_H

#include "base/array.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) VbDeclIndices;

typedef struct VbDeclIndex {
    StrMap names, containers;
} VbDeclIndex;

void vb_decl_index_init(VbDeclIndex *index);
void vb_decl_index_free(VbDeclIndex *index);
/* Add declarations in source order. */
void vb_decl_index_add(VbDeclIndex *index, StrView name, StrView container, int position);
/* Borrowed indices in source order, valid until the next index mutation. */
const VbDeclIndices *vb_decl_index_find(const VbDeclIndex *index, bool by_container, StrView key);

#ifdef __cplusplus
}
#endif

#endif
