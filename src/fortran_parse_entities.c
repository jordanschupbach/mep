#include "fortran_parse_entities.h"

static void entity_free(FortranParsedEntity *entity) {
    str_free(&entity->name);
    str_free(&entity->spelling);
    str_free(&entity->rename);
}

void fortran_entities_add(FortranParsedEntities *entities, FortranExprToken token, bool array, bool initialized,
                          bool alternate_return, StrView rename) {
    FortranParsedEntity entity = {
        str_from(alternate_return ? SV_LIT("*") : token.lower), str_from(token.text), str_from(rename),
        token.pos, token.end, array, initialized,
    };
    array_push(entities, entity);
}

void fortran_entities_unique_positions(FortranParsedEntities *entities) {
    if (!entities->len) return;
    size_t out = 1;
    for (size_t i = 1; i < entities->len; i++) {
        FortranParsedEntity *entity = &entities->items[i];
        FortranSourcePos previous = entities->items[out - 1].pos;
        if (previous.line == entity->pos.line && previous.col == entity->pos.col) {
            entity_free(entity);
        } else {
            if (out != i) entities->items[out] = *entity;
            out++;
        }
    }
    entities->len = out;
}

void fortran_entities_to_refs(FortranParsedEntities *entities, FortranParsedReferences *refs) {
    for (size_t i = 0; i < entities->len; i++) {
        FortranParsedEntity *entity = &entities->items[i];
        FortranExprRef ref = {str_view(&entity->name), entity->pos, entity->end, FORTRAN_REF_READ, -1, false};
        fortran_refs_add(refs, ref);
        entity_free(entity);
    }
    array_clear(entities);
}

void fortran_entities_free(FortranParsedEntities *entities) {
    for (size_t i = 0; i < entities->len; i++) entity_free(&entities->items[i]);
    array_free(entities);
}
