#ifndef MEP_OBJC_LSP_INDEX_H
#define MEP_OBJC_LSP_INDEX_H

#include "base/array.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) ObjcDeclIndices;

typedef struct ObjcDeclIndex {
    StrMap names, containers;
} ObjcDeclIndex;

void objc_decl_index_init(ObjcDeclIndex *index);
void objc_decl_index_free(ObjcDeclIndex *index);
// For a category declaration, pass an empty container. Its members use the class name.
void objc_decl_index_add(ObjcDeclIndex *index, int declaration, StrView name, StrView container);
// Borrowed lists are in declaration order and remain valid until mutation.
const ObjcDeclIndices *objc_decl_index_names(const ObjcDeclIndex *index, StrView name);
const ObjcDeclIndices *objc_decl_index_members(const ObjcDeclIndex *index, StrView container);

typedef struct ObjcMemberHit {
    const void *declaration;
    StrView path, kind, name;
    bool builtin, class_member, documented;
} ObjcMemberHit;

typedef ARRAY(ObjcMemberHit) ObjcMemberHits;
void objc_member_hits_add(ObjcMemberHits *hits, ObjcMemberHit hit);

typedef struct ObjcMemberLookup {
    void *context;
    // Append results in file order. Views must survive until the walk returns.
    void (*collect)(void *context, StrView container, ObjcMemberHits *hits);
    // Append protocols and superclass names in declaration order, returning whether the class is known.
    bool (*parents)(void *context, StrView container, StrList *names);
    void (*visit)(void *context, const ObjcMemberHit *hit);
} ObjcMemberLookup;

void objc_walk_members(StrView container, ObjcMemberLookup lookup);

#ifdef __cplusplus
}
#endif
#endif
