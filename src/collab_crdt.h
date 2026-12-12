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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdint>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace mep::collab {

struct CrdtId {
    std::string actor;
    uint64_t counter = 0;
    bool operator<(const CrdtId &other) const { return actor != other.actor ? actor < other.actor : counter < other.counter; }
    bool operator==(const CrdtId &other) const { return actor == other.actor && counter == other.counter; }
};

struct CrdtOperation {
    enum class Kind { Insert, Delete };
    Kind kind = Kind::Insert;
    CrdtId id;
    CrdtId after;
    unsigned char value = 0;
};

namespace crdt_shim {
// Views of the operation's strings: valid while `op` is.
inline CrdtOp View(const CrdtOperation &op) {
    CrdtOp c;
    c.kind = op.kind == CrdtOperation::Kind::Insert ? CRDT_INSERT : CRDT_DELETE;
    c.id.actor = Str{const_cast<char *>(op.id.actor.c_str()), op.id.actor.size(), 0};
    c.id.counter = op.id.counter;
    c.after.actor = Str{const_cast<char *>(op.after.actor.c_str()), op.after.actor.size(), 0};
    c.after.counter = op.after.counter;
    c.value = op.value;
    return c;
}
inline CrdtOperation FromC(const CrdtOp &c) {
    CrdtOperation op;
    op.kind = c.kind == CRDT_INSERT ? CrdtOperation::Kind::Insert : CrdtOperation::Kind::Delete;
    op.id = {mepc::to_std(c.id.actor), c.id.counter};
    op.after = {mepc::to_std(c.after.actor), c.after.counter};
    op.value = c.value;
    return op;
}
inline std::vector<CrdtOperation> Take(CrdtOps &ops) {
    std::vector<CrdtOperation> out;
    out.reserve(ops.len);
    for (size_t i = 0; i < ops.len; i++) out.push_back(FromC(ops.items[i]));
    crdt_ops_free(&ops);
    return out;
}
}  // namespace crdt_shim

inline Json CrdtOperationToJson(const CrdtOperation &operation) {
    const CrdtOp c = crdt_shim::View(operation);
    JsonValue v;
    json_init(&v);
    crdt_op_to_json(&c, &v);
    Json out = Json::FromC(v);
    json_free(&v);
    return out;
}

inline bool CrdtOperationFromJson(const Json &json, CrdtOperation *operation) {
    JsonValue v = json.ToC();
    CrdtOp c{};
    const bool ok = crdt_op_from_json(&v, &c);
    json_free(&v);
    if (ok) {
        // A delete carries no anchor or value: those stay as they were.
        const CrdtOperation parsed = crdt_shim::FromC(c);
        operation->kind = parsed.kind;
        operation->id = parsed.id;
        if (c.kind == CRDT_INSERT) {
            operation->after = parsed.after;
            operation->value = parsed.value;
        }
    }
    crdt_op_free(&c);
    return ok;
}

class TextCrdt {
public:
    explicit TextCrdt(std::string actor_id = "") : c_(crdt_new(mepc::sv(actor_id))) {}
    TextCrdt(const TextCrdt &) = delete;
    TextCrdt &operator=(const TextCrdt &) = delete;
    TextCrdt(TextCrdt &&other) noexcept : c_(other.c_) { other.c_ = nullptr; }
    TextCrdt &operator=(TextCrdt &&other) noexcept {
        if (this != &other) {
            crdt_free(c_);
            c_ = other.c_;
            other.c_ = nullptr;
        }
        return *this;
    }
    ~TextCrdt() { crdt_free(c_); }
    std::string actor_id() const { return mepc::to_std(crdt_actor_id(c_)); }
    uint64_t clock() const { return crdt_clock(c_); }
    std::vector<CrdtOperation> Insert(size_t offset, const std::string &text) {
        CrdtOps ops = {nullptr, 0, 0};
        crdt_insert(c_, offset, mepc::sv(text), &ops);
        return crdt_shim::Take(ops);
    }
    std::vector<CrdtOperation> Erase(size_t offset, size_t count) {
        CrdtOps ops = {nullptr, 0, 0};
        crdt_erase(c_, offset, count, &ops);
        return crdt_shim::Take(ops);
    }
    bool Apply(const CrdtOperation &operation) {
        const CrdtOp c = crdt_shim::View(operation);
        return crdt_apply(c_, &c);
    }
    void Apply(const std::vector<CrdtOperation> &operations) {
        for (const CrdtOperation &op : operations) Apply(op);
    }
    std::string Text() const {
        Str s = STR_INIT;
        crdt_text(c_, &s);
        return mepc::take_std(s);
    }
    size_t VisibleSize() const { return crdt_visible_size(c_); }
    Json Snapshot() const {
        JsonValue v;
        json_init(&v);
        crdt_snapshot(c_, &v);
        Json out = Json::FromC(v);
        json_free(&v);
        return out;
    }
    bool Restore(const Json &snapshot) {
        JsonValue v = snapshot.ToC();
        const bool ok = crdt_restore(c_, &v);
        json_free(&v);
        return ok;
    }
    Crdt *c() { return c_; }

private:
    Crdt *c_;
};

}  // namespace mep::collab
#endif

#endif  // MEP_COLLAB_CRDT_H
