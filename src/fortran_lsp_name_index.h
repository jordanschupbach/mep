#ifndef MEP_FORTRAN_LSP_NAME_INDEX_H
#define MEP_FORTRAN_LSP_NAME_INDEX_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranNameIndex {
    StrMap entries;
    size_t *order;
} FortranNameIndex;

void fortran_name_index_init(FortranNameIndex *index);
void fortran_name_index_free(FortranNameIndex *index);
int fortran_name_index_get(const FortranNameIndex *index, StrView name);
void fortran_name_index_put(FortranNameIndex *index, StrView name, int value);
void fortran_name_index_seal(FortranNameIndex *index);
/* Seal after inserting names and before ordered iteration. */
StrView fortran_name_index_at(const FortranNameIndex *index, size_t position, int *value);

#ifdef __cplusplus
}
#endif
#endif
