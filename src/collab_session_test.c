#include "collab_session.h"
#include "json.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/thread.h"

// Always active regardless of NDEBUG -- this project's own default
// CMAKE_BUILD_TYPE is Release (see CMakeLists.txt), which defines NDEBUG,
// and NDEBUG compiles assert(...) to nothing at all, including any
// side-effecting call inside it. A plain assert() here would silently
// skip every convergence check in exactly that build, and this test
// would report success regardless of whether sync actually worked (see
// agent_rpc_test's own CHECK() for the same reasoning -- this
// mirrors it).
/**
 * @brief Prints a CHECK-failure message (with file/line) to stderr and aborts the process.
 * @param expr The source text of the failed condition.
 * @param file The source file the check ran in.
 * @param line The source line the check ran on.
 */
static void check_failed(const char *expr, const char *file, int line) {
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, file, line);
    fflush(stderr);
    abort();
}
#define CHECK(cond) ((cond) ? (void)0 : check_failed(#cond, __FILE__, __LINE__))

// The old Json accessors' fallbacks: a missing member is null, a non-bool
// reads false, a non-string "", a non-number 0.
static const JsonValue *member(const JsonValue *obj, const char *key) {
    return obj ? json_object_get(obj, sv_from_cstr(key)) : NULL;
}
static bool as_bool(const JsonValue *v) { return v && v->type == JSON_BOOL && v->boolean; }
static StrView as_string(const JsonValue *v) {
    return v && v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}
static int as_int(const JsonValue *v) { return v && v->type == JSON_NUMBER ? (int)v->number : 0; }

/**
 * @brief Collects the CRDT node ids covering visible positions [from, to) of `snapshot`, in document order --
 * used to check whether a span of text is still backed by its original nodes (vs. having been deleted and
 * reinserted as brand-new ones).
 * @param snapshot A crdt_snapshot() result.
 * @param from Start of the visible-position range, inclusive.
 * @param to End of the visible-position range, exclusive.
 * @param ids Receives one "actor:counter" string per visible node in the range, in document order.
 */
static void visible_ids_in_range(const JsonValue *snapshot, size_t from, size_t to, StrList *ids) {
    size_t pos = 0;
    const JsonValue *nodes = member(snapshot, "nodes");
    if (!nodes || nodes->type != JSON_ARRAY) return;
    for (size_t i = 0; i < nodes->len; ++i) {
        const JsonValue *node = &nodes->items[i];
        if (as_bool(member(node, "deleted"))) continue;
        if (pos >= from && pos < to) {
            const JsonValue *id = member(node, "id");
            const StrView actor = as_string(member(id, "actor"));
            Str s = STR_INIT;
            str_appendf(&s, "%.*s:%d", (int)actor.len, actor.ptr, as_int(member(id, "counter")));
            strlist_push(ids, str_view(&s));
            str_free(&s);
        }
        pos++;
    }
}

/** @brief visible_ids_in_range over a fresh snapshot of `document`. */
static void snapshot_ids(const Crdt *document, size_t from, size_t to, StrList *ids) {
    JsonValue snap;
    json_init(&snap);
    crdt_snapshot(document, &snap);
    visible_ids_in_range(&snap, from, to, ids);
    json_free(&snap);
}

static bool lists_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

// CRDT_PERFORMANCE_PLAN.md Phase 3 regression test: two disjoint edits to the same text between two
// collab_diff_into_crdt calls must each land as their own minimal splice, not get collapsed into one wide
// replace that needlessly deletes and reinserts the unchanged content sitting between them. Runs standalone --
// collab_diff_into_crdt only touches a local Crdt, no relay needed -- so it always executes under `just test`
// even though the rest of this binary's checks (in main(), below) require a live capability-link relay and are
// skipped without one.
/**
 * @brief Asserts that collab_diff_into_crdt applies two disjoint edits as independent splices, preserving the
 * CRDT node identity of the unchanged text sitting between them rather than replacing the whole span.
 */
static void test_disjoint_edits_preserve_unchanged_nodes(void) {
    // Two edits on different lines, with an unchanged line between them -- collab_diff_into_crdt localizes
    // changed regions by line (via text_diff_myers) before narrowing within each one, so this is the shape of
    // edit that distinguishes it from a single common-prefix/suffix diff: two edits on the *same* line still
    // collapse into one hunk (by design -- see collab_diff_into_crdt's doc comment), but edits on different
    // lines with an unchanged line between them must not disturb that unchanged line's node identity.
    Crdt *document = crdt_new(SV_LIT("tester"));
    CrdtOps ops = {NULL, 0, 0};
    const StrView old_text = SV_LIT("head line one\nunchanged middle line\ntail line three");
    crdt_insert(document, 0, old_text, &ops);
    const StrView unchanged = SV_LIT("unchanged middle line");
    const size_t old_from = sv_find(old_text, unchanged, 0);
    CHECK(old_from != SV_NPOS);
    StrList ids_before = STRLIST_INIT;
    snapshot_ids(document, old_from, old_from + unchanged.len, &ids_before);
    CHECK(ids_before.len == unchanged.len);

    const StrView new_text = SV_LIT("changed HEAD\nunchanged middle line\nchanged TAIL");
    collab_diff_into_crdt(document, old_text, new_text, &ops);
    Str text = STR_INIT;
    crdt_text(document, &text);
    CHECK(sv_eq(str_view(&text), new_text));
    str_free(&text);

    const size_t new_from = sv_find(new_text, unchanged, 0);
    CHECK(new_from != SV_NPOS);
    StrList ids_after = STRLIST_INIT;
    snapshot_ids(document, new_from, new_from + unchanged.len, &ids_after);
    // A single common-prefix/suffix diff would find no common prefix ('h' vs 'c') or suffix ('e' vs 'L') at
    // all here and replace the entire string, tombstoning and recreating the unchanged middle line's nodes
    // too -- which this asserts against by requiring the exact same ids to still cover it.
    CHECK(lists_equal(&ids_after, &ids_before));
    strlist_free(&ids_before);
    strlist_free(&ids_after);
    crdt_ops_free(&ops);
    crdt_free(document);
}

/** @brief collab_session_synchronize, writing the merged text into `*text` when it changed. */
static bool sync_into(CollabSess *s, Str *text) {
    Str merged = STR_INIT;
    const bool changed = collab_session_synchronize(s, str_view(text), &merged);
    if (changed) {
        str_free(text);
        *text = merged;
    } else {
        str_free(&merged);
    }
    return changed;
}

/** @brief collab_session_synchronize with the merged text discarded (the old loop wrote it to a scratch string). */
static void sync_discard(CollabSess *s, const Str *text) {
    Str merged = STR_INIT;
    collab_session_synchronize(s, str_view(text), &merged);
    str_free(&merged);
}

static bool contains(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }

// Invoked with one ws:// capability link by the local integration harness.
/**
 * @brief Integration test entry point: connects two collab sessions to the same room and checks that
 * initial text, presence, and a later edit all converge between them.
 * @param argc Argument count; must be 2 (program name plus the capability-link URL).
 * @param argv Argument vector; argv[1] is the ws:// capability-link URL to connect to.
 * @return 0 on success, 2 if the URL argument is missing.
 */
int main(int argc, char **argv) {
    test_disjoint_edits_preserve_unchanged_nodes();
    if (argc != 2) {
        fprintf(stderr, "usage: mep-collab-session-test ws://...\n");
        return 2;
    }
    CollabSess *alice = collab_session_new(argv[1], "Alice", SV_LIT("alpha"));
    CollabSess *bob = collab_session_new(argv[1], "Bob", SV_LIT(""));
    collab_session_start(alice);
    collab_session_start(bob);
    Str left = str_from_cstr("alpha"), right = STR_INIT;
    for (int i = 0; i < 100; ++i) {
        sync_into(alice, &left);
        sync_into(bob, &right);
        if (sv_eq(str_view(&left), str_view(&right)) && sv_eq_cstr(str_view(&left), "alpha") &&
            collab_session_connected(alice) && collab_session_connected(bob))
            break;
        thread_sleep_ms(20);
    }
    CHECK(sv_eq_cstr(str_view(&left), "alpha") && sv_eq_cstr(str_view(&right), "alpha"));
    collab_session_set_presence(alice, 4, 2);
    bool saw_alice = false;
    for (int i = 0; i < 100 && !saw_alice; ++i) {
        sync_discard(alice, &left);
        sync_discard(bob, &right);
        CollabPeers peers = {NULL, 0, 0};
        collab_session_collaborators(bob, &peers);
        for (size_t k = 0; k < peers.len; ++k) {
            const CollabPeer *peer = &peers.items[k];
            saw_alice = sv_eq_cstr(str_view(&peer->name), "Alice") && peer->has_location && peer->row == 4 &&
                        peer->col == 2;
        }
        collab_peers_free(&peers);
        thread_sleep_ms(20);
    }
    CHECK(saw_alice);
    str_append_cstr(&left, " A");
    for (int i = 0; i < 100; ++i) {
        sync_into(alice, &left);
        sync_into(bob, &right);
        if (sv_eq(str_view(&left), str_view(&right)) && contains(&left, " A")) break;
        thread_sleep_ms(20);
    }
    collab_session_stop(alice);
    collab_session_stop(bob);
    CHECK(sv_eq(str_view(&left), str_view(&right)) && contains(&left, " A"));
    printf("collab_session_test passed: %s\n", str_cstr(&left));
    collab_session_free(alice);
    collab_session_free(bob);
    str_free(&left);
    str_free(&right);
    return 0;
}
