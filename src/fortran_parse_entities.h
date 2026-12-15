#ifndef MEP_FORTRAN_PARSE_ENTITIES_H
#define MEP_FORTRAN_PARSE_ENTITIES_H

#include "fortran_parse_references.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranParsedEntity {
    Str name, spelling, rename;
    FortranSourcePos pos, end;
    bool array, initialized;
} FortranParsedEntity;

typedef ARRAY(FortranParsedEntity) FortranParsedEntities;

void fortran_entities_add(FortranParsedEntities *entities, FortranExprToken token, bool array, bool initialized,
                          bool alternate_return, StrView rename);
void fortran_entities_unique_positions(FortranParsedEntities *entities);
void fortran_entities_to_refs(FortranParsedEntities *entities, FortranParsedReferences *refs);
void fortran_entities_free(FortranParsedEntities *entities);

#ifdef __cplusplus
}
#endif
#endif
