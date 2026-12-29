#include "collab_crdt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"

// --- Ids and operations ---------------------------------------------------------------

int crdt_id_cmp(const CrdtId *a, const CrdtId *b) {
    const int c = sv_cmp(str_view(&a->actor), str_view(&b->actor));
    if (c) return c;
    return a->counter < b->counter ? -1 : a->counter > b->counter;
}

static void id_copy(CrdtId *dst, const CrdtId *src) {
    dst->actor = str_from(str_view(&src->actor));
    dst->counter = src->counter;
}

void crdt_op_free(CrdtOp *op) {
    str_free(&op->id.actor);
    str_free(&op->after.actor);
}

void crdt_op_copy(CrdtOp *dst, const CrdtOp *src) {
    dst->kind = src->kind;
    id_copy(&dst->id, &src->id);
    id_copy(&dst->after, &src->after);
    dst->value = src->value;
}

void crdt_ops_free(CrdtOps *ops) {
    for (size_t i = 0; i < ops->len; i++) crdt_op_free(&ops->items[i]);
    array_free(ops);
}

void crdt_ops_push(CrdtOps *ops, const CrdtOp *op) {
    CrdtOp copy;
    crdt_op_copy(&copy, op);
    array_push(ops, copy);
}

static void id_to_json(const CrdtId *id, JsonValue *out) {
    json_set_object(out);
    json_set_string(json_object_set(out, SV_LIT("actor")), str_view(&id->actor));
    json_set_number(json_object_set(out, SV_LIT("counter")), (double)(long long)id->counter);
}

static StrView json_string_or_empty(const JsonValue *v) {
    return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

static double json_number_or(const JsonValue *v, double fallback) {
    return v && v->type == JSON_NUMBER ? v->number : fallback;
}

// Parses a CrdtId, rejecting missing actors or non-integer/negative counters.
static bool id_from_json(const JsonValue *json, CrdtId *id) {
    if (!json || json->type != JSON_OBJECT) return false;
    const StrView actor = json_string_or_empty(json_object_get(json, SV_LIT("actor")));
    const double counter = json_number_or(json_object_get(json, SV_LIT("counter")), -1);
    // An empty actor is only valid for Root() ({"", 0}) -- the sentinel
    // used as an insert's `after` for the very first character in any
    // causal chain, and thus always present in a real snapshot's "after"
    // fields. Rejecting it unconditionally (as this used to) made every
    // snapshot containing that first character fail to round-trip through
    // crdt_restore: crdt_op_from_json would refuse to parse its `after`
    // field, well before it's caught by any error assert -- assert() is
    // compiled out under this project's default Release build's NDEBUG,
    // which is exactly why collab_crdt_test.cpp's crdt_restore coverage never
    // caught it (see that file's own CHECK() fix for the same reason).
    // A non-Root id must still have a non-empty actor and counter >= 1.
    const bool is_root = actor.len == 0 && counter == 0;
    if ((actor.len == 0 && !is_root) || counter < 0 || counter >= 18446744073709551616.0 || counter != (double)(uint64_t)counter)
        return false;
    str_set(&id->actor, actor);
    id->counter = (uint64_t)counter;
    return true;
}

void crdt_op_to_json(const CrdtOp *op, JsonValue *out) {
    json_set_object(out);
    json_set_string(json_object_set(out, SV_LIT("kind")), op->kind == CRDT_INSERT ? SV_LIT("insert") : SV_LIT("delete"));
    id_to_json(&op->id, json_object_set(out, SV_LIT("id")));
    if (op->kind == CRDT_INSERT) {
        id_to_json(&op->after, json_object_set(out, SV_LIT("after")));
        json_set_number(json_object_set(out, SV_LIT("value")), (double)op->value);
    }
}

bool crdt_op_from_json(const JsonValue *json, CrdtOp *op) {
    if (!json || json->type != JSON_OBJECT) return false;
    CrdtOp tmp;
    memset(&tmp, 0, sizeof tmp);
    bool ok = id_from_json(json_object_get(json, SV_LIT("id")), &tmp.id);
    const StrView kind = json_string_or_empty(json_object_get(json, SV_LIT("kind")));
    if (ok && sv_eq_cstr(kind, "delete")) {
        tmp.kind = CRDT_DELETE;
    } else if (ok && sv_eq_cstr(kind, "insert") && id_from_json(json_object_get(json, SV_LIT("after")), &tmp.after)) {
        // as_int(-1): a number truncated to int, anything else -1.
        const JsonValue *v = json_object_get(json, SV_LIT("value"));
        double d = v && v->type == JSON_NUMBER ? v->number : -1;
        const int value = d >= -2147483648.0 && d < 2147483648.0 ? (int)d : -1;
        ok = value >= 0 && value <= 255;
        tmp.kind = CRDT_INSERT;
        tmp.value = (unsigned char)value;
    } else {
        ok = false;
    }
    if (!ok) {
        crdt_op_free(&tmp);
        return false;
    }
    // (The C++ left `after` untouched for a delete; so does this.)
    if (tmp.kind == CRDT_DELETE) {
        str_free(&op->id.actor);
        op->id = tmp.id;
        op->kind = CRDT_DELETE;
    } else {
        crdt_op_free(op);
        *op = tmp;
    }
    return true;
}

// --- The document ---------------------------------------------------------------------

// ---------------------------------------------------------------------
// CRDT_PERFORMANCE_PLAN.md Phase 2: the document's visible+tombstoned
// sequence lives in one balanced, position-ordered *implicit treap*
// (random priorities, standard split/merge-by-size primitives -- the
// same family of data structure as a rope, just keyed by position
// instead of by contiguous string chunks). This replaced the original
// std::map<CrdtId,Node> + a `children` adjacency map walked via
// recursive DFS for every single Insert()/Erase() call
// (VisibleIds() used to be O(visible size) -- and, worse, that DFS
// recursed one call frame per character for a straight run of
// sequential inserts, so it didn't just get slow at realistic document
// sizes, it crashed with a stack overflow well under 100k characters,
// found live via mep-crdt-bench).
//
// `children` itself is UNCHANGED from the original design: it still
// answers "which existing child of X does a new concurrent sibling
// insert before/after" (sorted by CrdtId, exactly as before) -- that
// decision is local to however many concurrent edits happened at the
// very same anchor, which is bounded by actual concurrency, not
// document size, so keeping it as a small sorted list per anchor is
// still the right structure for it. What changed is how a decision
// made via `children` gets turned into an actual *position* in the
// document:
//
//   - The FAST, overwhelmingly common path (sequential typing, or any
//     insert whose anchor has no existing children yet -- true for
//     every keystroke with no concurrent edit at that exact spot) is
//     `PositionOf(after) + 1`: one O(log N) treap rank lookup, no scan
//     of any kind.
//   - The SLOW path (the new character has to slot in among existing
//     concurrent siblings of the same anchor) needs "the position right
//     after the previous sibling's own entire subtree" --
//     `EndOfSubtree()` -- which walks forward via in-order successors,
//     each O(log N), for as many steps as that one sibling's own
//     subtree is deep. This is bounded by the size of *that* concurrent
//     edit cluster, not by the document as a whole, so it stays cheap
//     for realistic collaboration (a handful of people editing near
//     each other), even though it isn't a strict worst-case O(log N)
//     guarantee the way a from-scratch algorithm like Fugue's would be.
//     That tradeoff -- much simpler to implement and verify correct,
//     in exchange for a bound on concurrent-cluster size rather than a
//     universal one -- is deliberate; see the plan doc's own Non-goals.
//
// Every node still carries a `depth` (its distance from Root() in the
// *semantic* children tree, not the treap's own balanced shape) --
// EndOfSubtree uses it to recognize where a subtree ends (the first
// successor whose depth drops back to the anchor's own level).
//
// Tombstones behave exactly as before: marked, never physically
// removed, still counted in `total_size` (the treap's structural size)
// but excluded from `visible_size` (a second, separately-maintained
// count per subtree) -- so VisibleSize() is now an O(1) root lookup
// instead of an O(N) walk, and deleting a node is an O(log N) walk up
// through its ancestors decrementing `visible_size`, not a full
// recompute.

typedef struct Node Node;
struct Node {
    uint32_t actor;  // index into the document's actor table
    uint64_t counter;
    uint32_t after_actor;
    uint64_t after_counter;
    unsigned char value;
    bool deleted;
    Node *left, *right, *parent;
    uint32_t priority;
    int total_size;    // this node + both subtrees, visible or tombstoned
    int visible_size;  // same, counting only non-deleted nodes
    int depth;         // distance from the root in the SEMANTIC (children) tree
};

// An id with its actor interned (actor 0 is "", the root's).
typedef struct Key {
    uint32_t actor;
    uint64_t counter;
} Key;

typedef struct Keys {
    Key *items;
    size_t len, cap;
} Keys;

typedef struct PendingOps {
    CrdtOp *items;
    size_t len, cap;
} PendingOps;

struct Crdt {
    Str actor_id;
    uint32_t self;  // actor_id's index
    uint64_t clock;
    Node *root;            // treap root; NULL means an empty document
    StrList actors;        // the actor table
    StrMap actor_index;    // actor -> uint32_t index
    StrMap index;          // key -> Node *
    StrMap children;       // key -> Keys, sorted ascending
    StrMap pending_inserts;  // key (the missing anchor) -> PendingOps
    StrMap pending_deletes;  // key -> (nothing)
    uint64_t rng;
};

static uint32_t intern(Crdt *c, StrView actor) {
    bool added = false;
    uint32_t *slot = (uint32_t *)strmap_put(&c->actor_index, actor, &added);
    if (added) {
        *slot = (uint32_t)c->actors.len;
        strlist_push(&c->actors, actor);
    }
    return *slot;
}

static StrView actor_name(const Crdt *c, uint32_t actor) { return str_view(&c->actors.items[actor]); }

// The map key of an id: its actor index and counter, as bytes.
static StrView key_bytes(Key k, char buf[12]) {
    memcpy(buf, &k.actor, 4);
    memcpy(buf + 4, &k.counter, 8);
    return sv_make(buf, 12);
}

static int key_cmp(const Crdt *c, Key a, Key b) {
    if (a.actor != b.actor) {
        const int r = sv_cmp(actor_name(c, a.actor), actor_name(c, b.actor));
        if (r) return r;
    }
    return a.counter < b.counter ? -1 : a.counter > b.counter;
}

static Node *find_node(const Crdt *c, Key k) {
    char buf[12];
    Node **slot = (Node **)strmap_get(&c->index, key_bytes(k, buf));
    return slot ? *slot : NULL;
}

static bool is_root_key(Key k) { return k.actor == 0 && k.counter == 0; }

// splitmix64: the treap priorities. Only the treap's shape depends on
// them, never the document's order, so any generator does; it is seeded
// from the actor id (below) so a replica's run is reproducible.
static uint32_t next_priority(Crdt *c) {
    uint64_t z = (c->rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return (uint32_t)((z ^ (z >> 31)) >> 32);
}

static void update(Node *n) {
    const int lt = n->left ? n->left->total_size : 0;
    const int rt = n->right ? n->right->total_size : 0;
    const int lv = n->left ? n->left->visible_size : 0;
    const int rv = n->right ? n->right->visible_size : 0;
    n->total_size = lt + rt + 1;
    n->visible_size = lv + rv + (n->deleted ? 0 : 1);
}

static Node *merge(Node *a, Node *b) {
    if (!a) return b;
    if (!b) return a;
    if (a->priority > b->priority) {
        Node *r = merge(a->right, b);
        a->right = r;
        if (r) r->parent = a;
        update(a);
        return a;
    }
    Node *l = merge(a, b->left);
    b->left = l;
    if (l) l->parent = b;
    update(b);
    return b;
}

static void split(Node *n, int pos, Node **out_left, Node **out_right) {
    if (!n) {
        *out_left = NULL;
        *out_right = NULL;
        return;
    }
    const int left_size = n->left ? n->left->total_size : 0;
    if (pos <= left_size) {
        Node *ll = NULL, *lr = NULL;
        split(n->left, pos, &ll, &lr);
        n->left = lr;
        if (lr) lr->parent = n;
        update(n);
        *out_left = ll;
        if (ll) ll->parent = NULL;
        *out_right = n;
    } else {
        Node *rl = NULL, *rr = NULL;
        split(n->right, pos - left_size - 1, &rl, &rr);
        n->right = rl;
        if (rl) rl->parent = n;
        update(n);
        *out_left = n;
        *out_right = rr;
        if (rr) rr->parent = NULL;
    }
    n->parent = NULL;
}

static int position_of(const Node *n) {
    int pos = n->left ? n->left->total_size : 0;
    const Node *cur = n;
    while (cur->parent) {
        const Node *p = cur->parent;
        if (p->right == cur) pos += (p->left ? p->left->total_size : 0) + 1;
        cur = p;
    }
    return pos;
}

static Node *select_visible(const Crdt *c, int k) {
    Node *cur = c->root;
    while (cur) {
        const int left_visible = cur->left ? cur->left->visible_size : 0;
        if (k < left_visible) {
            cur = cur->left;
            continue;
        }
        k -= left_visible;
        if (!cur->deleted) {
            if (k == 0) return cur;
            k -= 1;
        }
        cur = cur->right;
    }
    return NULL;
}

static Node *successor(Node *n) {
    if (n->right) {
        n = n->right;
        while (n->left) n = n->left;
        return n;
    }
    while (n->parent && n->parent->right == n) n = n->parent;
    return n->parent;
}

static int end_of_subtree(const Crdt *c, Node *n) {
    const int base_depth = n->depth;
    Node *cur = successor(n);
    while (cur && cur->depth > base_depth) cur = successor(cur);
    return cur ? position_of(cur) : (c->root ? c->root->total_size : 0);
}

static void insert_at(Crdt *c, int pos, Node *n) {
    Node *left = NULL, *right = NULL;
    split(c->root, pos, &left, &right);
    c->root = merge(merge(left, n), right);
    c->root->parent = NULL;
}

static void mark_deleted(Node *n) {
    if (n->deleted) return;
    n->deleted = true;
    for (Node *cur = n; cur; cur = cur->parent) cur->visible_size -= 1;
}

static void delete_subtree(Node *n) {
    if (!n) return;
    delete_subtree(n->left);
    delete_subtree(n->right);
    free(n);
}

// A random actor id of the form "mep-" followed by 16 alphanumerics.
static void default_actor(Str *out) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    uint64_t seed[16];
    if (!os_random_bytes(seed, sizeof seed))
        for (int i = 0; i < 16; i++) seed[i] = (uint64_t)time_monotonic_ns() * UINT64_C(6364136223846793005) + (uint64_t)i;
    str_set(out, SV_LIT("mep-"));
    for (int i = 0; i < 16; ++i) str_push(out, alphabet[seed[i] % (sizeof alphabet - 1)]);
}

// Seeded from the actor id's own hash, not the OS entropy source -- a
// deliberate choice, not a corner cut: it makes every replica's treap
// priority sequence fully reproducible from its (already-unique) actor
// id, which is what let a flaky-looking convergence failure in
// CRDT_PERFORMANCE_PLAN.md Phase 2's randomized stress testing turn
// into a reliably reproducible one instead of a hard-to-pin-down
// once-in-a-while failure (found and fixed a real bug this way -- see
// IntegrateInsert's own comment on newly-tombstoned nodes). Doesn't
// weaken real-world randomness either: default_actor() already
// generates a random actor id for every session that doesn't supply
// its own, so production priority sequences are still effectively
// random -- this only removes randomness ON TOP of an id that's
// already random.
static uint64_t fnv1a(StrView s) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < s.len; i++) h = (h ^ (unsigned char)s.ptr[i]) * 1099511628211ull;
    return h;
}

Crdt *crdt_new(StrView actor_id) {
    Crdt *c = (Crdt *)xcalloc(1, sizeof *c);
    if (actor_id.len) str_set(&c->actor_id, actor_id);
    else default_actor(&c->actor_id);
    strmap_init(&c->actor_index, sizeof(uint32_t));
    strmap_init(&c->index, sizeof(Node *));
    strmap_init(&c->children, sizeof(Keys));
    strmap_init(&c->pending_inserts, sizeof(PendingOps));
    strmap_init(&c->pending_deletes, 1);
    intern(c, SV_LIT(""));  // actor 0: the root's
    c->self = intern(c, str_view(&c->actor_id));
    c->rng = fnv1a(str_view(&c->actor_id));
    return c;
}

static void pending_free(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) {
        PendingOps *p = (PendingOps *)strmap_value_at(m, i);
        for (size_t k = 0; k < p->len; k++) crdt_op_free(&p->items[k]);
        array_free(p);
    }
    strmap_free(m);
}

static void crdt_release(Crdt *c) {
    delete_subtree(c->root);
    for (size_t i = 0; i < strmap_len(&c->children); i++) array_free((Keys *)strmap_value_at(&c->children, i));
    strmap_free(&c->children);
    pending_free(&c->pending_inserts);
    strmap_free(&c->pending_deletes);
    strmap_free(&c->index);
    strmap_free(&c->actor_index);
    strlist_free(&c->actors);
    str_free(&c->actor_id);
}

void crdt_free(Crdt *c) {
    if (!c) return;
    crdt_release(c);
    free(c);
}

StrView crdt_actor_id(const Crdt *c) { return str_view(&c->actor_id); }
uint64_t crdt_clock(const Crdt *c) { return c->clock; }

static bool has(const Crdt *c, Key k) { return is_root_key(k) || find_node(c, k) != NULL; }

static void integrate_insert(Crdt *c, const CrdtOp *op) {
    const Key id = {intern(c, str_view(&op->id.actor)), op->id.counter};
    const Key after = {intern(c, str_view(&op->after.actor)), op->after.counter};
    if (find_node(c, id)) return;

// RGA tie-break for multiple children of the same anchor: ordered by *descending* id, not ascending, so
// the most-recently-created sibling ends up closest to the anchor and older ones get pushed away -- not
// an arbitrary choice, this is what makes a second insert at an anchor already used by an older one (the
// overwhelmingly common non-concurrent case: e.g. two separate edits at buffer position 0) land where it
// was actually asked to, immediately after the anchor, instead of getting sequenced after that older
// sibling's *entire* subtree (which, for something like the very first character ever inserted, can be
// most of the document). Originally had this backwards (ascending order, i.e. newer same-anchor inserts
// kept getting pushed toward the end of whatever the earliest sibling's subtree had grown to) -- silently
// wrong (not a crash), invisible to every existing convergence test since those only check that replicas
// agree with each other, not that Insert(pos, ...) honors the requested position; found via
// CRDT_PERFORMANCE_PLAN.md Phase 3's own regression test, the first one to check positional fidelity
// directly (two disjoint edits between two collab_session_synchronize calls, one of them landing before
// an already-tombstoned first line -- the exact shape that exposes this).
    char abuf[12];
    Keys *siblings = (Keys *)strmap_put(&c->children, key_bytes(after, abuf), NULL);
    size_t sib = 0;  // first existing sibling with a larger id (upper_bound)
    {
        size_t lo = 0, hi = siblings->len;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (key_cmp(c, id, siblings->items[mid]) < 0) hi = mid;
            else lo = mid + 1;
        }
        sib = lo;
    }
    Node *after_node = is_root_key(after) ? NULL : find_node(c, after);
    int insert_pos;
    if (sib == siblings->len) {
        // No existing sibling outranks this one -- it becomes the new closest child of the anchor.
        insert_pos = after_node ? position_of(after_node) + 1 : 0;
    } else {
        // siblings[sib] is the smallest sibling that's still larger than
        // id -- i.e. the one immediately preceding it in descending
        // (position) order.
        insert_pos = end_of_subtree(c, find_node(c, siblings->items[sib]));
    }
    array_insert(siblings, sib, id);

    Node *node = (Node *)xcalloc(1, sizeof *node);
    node->actor = id.actor;
    node->counter = id.counter;
    node->after_actor = after.actor;
    node->after_counter = after.counter;
    node->value = op->value;
    // A delete for this id may have arrived (and been buffered in
    // pending_deletes) before this insert did -- out-of-order delivery
    // is normal (a relay/network gives no ordering guarantee). When
    // that happens the node must be born already tombstoned, AND
    // visible_size must reflect that from the start: a fresh node's
    // sizes (total_size=1, visible_size=1) assume a
    // freshly-integrated *visible* node, which is wrong here. Found
    // live via a randomized out-of-order-delivery stress test
    // (collab_crdt_test.cpp's TestOutOfOrderDelivery) -- without this,
    // a node born deleted still counted as +1 toward every ancestor's
    // visible_size, so VisibleSize()/Text() silently included bytes
    // that should have been tombstoned, whenever delete-before-insert
    // ordering happened to occur.
    char ibuf[12];
    node->deleted = strmap_remove(&c->pending_deletes, key_bytes(id, ibuf), NULL);
    node->total_size = 1;
    node->visible_size = node->deleted ? 0 : 1;
    node->priority = next_priority(c);
    node->depth = after_node ? after_node->depth + 1 : 0;

    insert_at(c, insert_pos, node);
    *(Node **)strmap_put(&c->index, key_bytes(id, ibuf), NULL) = node;

    PendingOps waiting;
    if (!strmap_remove(&c->pending_inserts, key_bytes(id, ibuf), &waiting)) return;
    for (size_t i = 0; i < waiting.len; i++) integrate_insert(c, &waiting.items[i]);
    for (size_t i = 0; i < waiting.len; i++) crdt_op_free(&waiting.items[i]);
    array_free(&waiting);
}

bool crdt_apply(Crdt *c, const CrdtOp *op) {
    if (op->id.counter > c->clock) c->clock = op->id.counter;
    const Key id = {intern(c, str_view(&op->id.actor)), op->id.counter};
    char buf[12];
    Node *existing = find_node(c, id);
    if (op->kind == CRDT_DELETE) {
        if (!existing) {
            bool added = false;
            strmap_put(&c->pending_deletes, key_bytes(id, buf), &added);
            return added;
        }
        if (existing->deleted) return false;
        mark_deleted(existing);
        return true;
    }
    if (existing) return false;
    const Key after = {intern(c, str_view(&op->after.actor)), op->after.counter};
    if (!has(c, after)) {
        PendingOps *p = (PendingOps *)strmap_put(&c->pending_inserts, key_bytes(after, buf), NULL);
        CrdtOp copy;
        crdt_op_copy(&copy, op);
        array_push(p, copy);
        return true;
    }
    integrate_insert(c, op);
    return true;
}

void crdt_apply_all(Crdt *c, const CrdtOps *ops) {
    for (size_t i = 0; i < ops->len; i++) crdt_apply(c, &ops->items[i]);
}

// In-order walk of the treap (document order), calling fn on each node.
static void walk(const Crdt *c, void (*fn)(const Crdt *, const Node *, void *), void *ctx) {
    Node **stack = NULL;
    size_t len = 0, cap = 0;
    Node *cur = c->root;
    while (cur || len) {
        while (cur) {
            stack = (Node **)array_grow_(stack, &cap, len + 1, sizeof *stack);
            stack[len++] = cur;
            cur = cur->left;
        }
        cur = stack[--len];
        fn(c, cur, ctx);
        cur = cur->right;
    }
    free(stack);
}

static void text_visit(const Crdt *c, const Node *n, void *ctx) {
    (void)c;
    if (!n->deleted) str_push((Str *)ctx, (char)n->value);
}

void crdt_text(const Crdt *c, Str *out) {
    str_clear(out);
    str_reserve(out, c->root ? (size_t)c->root->visible_size : 0);
    walk(c, text_visit, out);
}

size_t crdt_visible_size(const Crdt *c) { return c->root ? (size_t)c->root->visible_size : 0; }

static void op_for_insert(Crdt *c, CrdtOp *op, uint32_t actor, uint64_t counter, uint32_t after_actor,
                          uint64_t after_counter, unsigned char value) {
    op->kind = CRDT_INSERT;
    op->id.actor = str_from(actor_name(c, actor));
    op->id.counter = counter;
    op->after.actor = str_from(actor_name(c, after_actor));
    op->after.counter = after_counter;
    op->value = value;
}

void crdt_insert(Crdt *c, size_t offset, StrView text, CrdtOps *out) {
    const size_t visible = crdt_visible_size(c);
    const size_t clamped = offset < visible ? offset : visible;
    uint32_t after_actor = 0;
    uint64_t after_counter = 0;
    if (clamped > 0) {
        const Node *n = select_visible(c, (int)clamped - 1);
        after_actor = n->actor;
        after_counter = n->counter;
    }
    for (size_t i = 0; i < text.len; i++) {
        CrdtOp op;
        op_for_insert(c, &op, c->self, ++c->clock, after_actor, after_counter, (unsigned char)text.ptr[i]);
        crdt_apply(c, &op);
        array_push(out, op);
        after_actor = c->self;
        after_counter = op.id.counter;
    }
}

void crdt_erase(Crdt *c, size_t offset, size_t count, CrdtOps *out) {
    const size_t visible = crdt_visible_size(c);
    const size_t start = offset < visible ? offset : visible;
    const size_t end = offset + count < offset ? SIZE_MAX : offset + count;  // (the C++'s sum wrapped)
    const size_t last = visible < end ? visible : end;
    // Every delete shrinks the visible sequence, so the node that was at
    // `start+1` becomes the new occupant of position `start` -- re-select
    // at `start` each iteration rather than computing positions/ids up
    // front against a visible sequence that's changing underneath them.
    for (size_t i = start; i < last; ++i) {
        const Node *n = select_visible(c, (int)start);
        CrdtOp op;
        op.kind = CRDT_DELETE;
        op.id.actor = str_from(actor_name(c, n->actor));
        op.id.counter = n->counter;
        op.after.actor = (Str)STR_INIT;
        op.after.counter = 0;
        op.value = 0;
        crdt_apply(c, &op);
        array_push(out, op);
    }
}

static void snapshot_visit(const Crdt *c, const Node *n, void *ctx) {
    JsonValue *entries = (JsonValue *)ctx;
    CrdtOp op;
    op_for_insert((Crdt *)c, &op, n->actor, n->counter, n->after_actor, n->after_counter, n->value);
    JsonValue *entry = json_array_push(entries);
    crdt_op_to_json(&op, entry);
    json_set_bool(json_object_set(entry, SV_LIT("deleted")), n->deleted);
    crdt_op_free(&op);
}

void crdt_snapshot(const Crdt *c, JsonValue *out) {
    json_set_object(out);
    json_set_string(json_object_set(out, SV_LIT("actor")), str_view(&c->actor_id));
    json_set_number(json_object_set(out, SV_LIT("clock")), (double)(long long)c->clock);
    JsonValue *entries = json_object_set(out, SV_LIT("nodes"));
    json_set_array(entries);
    walk(c, snapshot_visit, entries);
}

bool crdt_restore(Crdt *c, const JsonValue *snapshot) {
    if (!snapshot || snapshot->type != JSON_OBJECT) return false;
    const StrView actor = json_string_or_empty(json_object_get(snapshot, SV_LIT("actor")));
    const JsonValue *nodes = json_object_get(snapshot, SV_LIT("nodes"));
    if (actor.len == 0 || !nodes || nodes->type != JSON_ARRAY) return false;
    Crdt *rebuilt = crdt_new(actor);
    // as_double(0), cast as the C++ did (a value out of range is the
    // caller's problem there too, but not UB here).
    const double clock = json_number_or(json_object_get(snapshot, SV_LIT("clock")), 0);
    rebuilt->clock = clock > 0 && clock < 18446744073709551616.0 ? (uint64_t)clock : 0;
    CrdtOps deletes = {NULL, 0, 0};
    bool ok = true;
    for (size_t i = 0; ok && i < nodes->len; i++) {
        const JsonValue *entry = &nodes->items[i];
        CrdtOp op;
        memset(&op, 0, sizeof op);
        if (!crdt_op_from_json(entry, &op) || op.kind != CRDT_INSERT) {
            crdt_op_free(&op);
            ok = false;
            break;
        }
        crdt_apply(rebuilt, &op);
        const JsonValue *del = json_object_get(entry, SV_LIT("deleted"));
        if (del && del->type == JSON_BOOL && del->boolean) {
            CrdtOp d;
            d.kind = CRDT_DELETE;
            id_copy(&d.id, &op.id);
            d.after.actor = (Str)STR_INIT;
            d.after.counter = 0;
            d.value = 0;
            array_push(&deletes, d);
        }
        crdt_op_free(&op);
    }
    if (ok) {
        crdt_apply_all(rebuilt, &deletes);
        ok = strmap_len(&rebuilt->pending_inserts) == 0;
    }
    crdt_ops_free(&deletes);
    if (!ok) {
        crdt_free(rebuilt);
        return false;
    }
    crdt_release(c);
    *c = *rebuilt;
    free(rebuilt);
    return true;
}
