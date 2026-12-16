#ifndef MEP_COLLAB_CRDT_H
#define MEP_COLLAB_CRDT_H

// A compact replicated growable array (RGA) for editor text. Each inserted
// byte has a stable actor/counter id, so concurrent inserts/deletes commute;
// a relay can therefore forward operations without interpreting document data.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "json.h"

typedef struct CrdtId {
    Str actor;
    uint64_t counter;
} CrdtId;

typedef enum CrdtKind { CRDT_INSERT, CRDT_DELETE } CrdtKind;

typedef struct CrdtOp {
    CrdtKind kind;
    CrdtId id;     // inserted byte, or byte being tombstoned
    CrdtId after;  // only used by insert
    unsigned char value;
} CrdtOp;

typedef struct CrdtOps {
    CrdtOp *items;
    size_t len, cap;
} CrdtOps;

/** @brief Ids order by actor (bytes), then counter. */
int crdt_id_cmp(const CrdtId *a, const CrdtId *b);
void crdt_op_free(CrdtOp *op);
void crdt_op_copy(CrdtOp *dst, const CrdtOp *src);
void crdt_ops_free(CrdtOps *ops);
/** @brief Appends a copy of `op`. */
void crdt_ops_push(CrdtOps *ops, const CrdtOp *op);

/** @brief Replaces `*out` with the operation's JSON form. */
void crdt_op_to_json(const CrdtOp *op, JsonValue *out);
/** @brief Parses an operation (replacing `*op`'s contents only on success). */
bool crdt_op_from_json(const JsonValue *json, CrdtOp *op);

typedef struct Crdt Crdt;

/** @brief A new empty document for `actor_id` (a random "mep-..." id when empty). */
Crdt *crdt_new(StrView actor_id);
void crdt_free(Crdt *c);
StrView crdt_actor_id(const Crdt *c);
uint64_t crdt_clock(const Crdt *c);
/** @brief Inserts `text` before visible offset `offset` (clamped); appends the operations to `out`. */
void crdt_insert(Crdt *c, size_t offset, StrView text, CrdtOps *out);
/** @brief Deletes `count` visible bytes from `offset` (clamped); appends the operations to `out`. */
void crdt_erase(Crdt *c, size_t offset, size_t count, CrdtOps *out);
/** @brief Integrates a (local or remote) operation; false when it changed nothing (a duplicate). */
bool crdt_apply(Crdt *c, const CrdtOp *op);
void crdt_apply_all(Crdt *c, const CrdtOps *ops);
/** @brief Replaces `*out` with the visible text. */
void crdt_text(const Crdt *c, Str *out);
size_t crdt_visible_size(const Crdt *c);
/** @brief Replaces `*out` with a snapshot every replica can restore from. */
void crdt_snapshot(const Crdt *c, JsonValue *out);
/** @brief Replaces the document with `snapshot`'s; false (document unchanged) when it is malformed. */
bool crdt_restore(Crdt *c, const JsonValue *snapshot);

#endif  // MEP_COLLAB_CRDT_H
