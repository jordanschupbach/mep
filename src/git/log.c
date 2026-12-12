// git log / git show: the revision walk (date order, and git's
// sort_in_topological_order for --graph/--topo-order), pretty formats,
// ref decorations, and a port of git's graph.c renderer.

#include "git/log.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "git/util.h"

void git_relative_date(Str *out, int64_t t) { git_format_date_relative(out, t, git_now_seconds()); }

void git_log_options_init(GitLogOptions *o) {
    memset(o, 0, sizeof *o);
    o->max_count = -1;
    o->format = GIT_LOG_FORMAT_MEDIUM;
    o->tformat = true;
    o->date = GIT_LOG_DATE_DEFAULT;
    o->decorate = -1;
}

void git_log_options_free(GitLogOptions *o) {
    strlist_free(&o->revs);
    str_free(&o->user_format);
    str_free(&o->reflog_ref);
}

// ------------------------------------------------------------ commit store

typedef struct IntList {
    int *items;
    size_t len, cap;
} IntList;

typedef struct Node {
    GitOid oid;
    int64_t date;
    IntList parents;
    bool parsed;
    bool ok;
    GitCommit commit;
} Node;

typedef struct Store {
    GitRepo *repo;
    Node *items;
    size_t len, cap;
    StrMap index;  // oid key -> int
} Store;

static void store_init(Store *st, GitRepo *repo) {
    memset(st, 0, sizeof *st);
    st->repo = repo;
    strmap_init(&st->index, sizeof(int));
}

static void store_free(Store *st) {
    for (size_t i = 0; i < st->len; i++) {
        array_free(&st->items[i].parents);
        git_commit_free(&st->items[i].commit);
    }
    array_free(st);
    strmap_free(&st->index);
}

static int store_get(Store *st, const GitOid *oid) {
    bool added = false;
    int *slot = (int *)strmap_put(&st->index, git_oid_key(oid), &added);
    if (!added) return *slot;
    const int i = (int)st->len;
    *slot = i;
    Node n;
    memset(&n, 0, sizeof n);
    n.oid = *oid;
    git_commit_init(&n.commit);
    array_push(st, n);
    return i;
}

static Node *store_at(Store *st, int i) { return &st->items[i]; }

static bool store_parse(Store *st, int i) {
    if (st->items[i].parsed) return st->items[i].ok;
    st->items[i].parsed = true;
    GitCommit c;
    git_commit_init(&c);
    const GitOid oid = st->items[i].oid;
    if (!git_repo_read_commit(st->repo, &oid, &c)) {
        git_commit_free(&c);
        return false;
    }
    st->items[i].ok = true;
    st->items[i].date = c.committer.time;
    IntList ps = {NULL, 0, 0};
    for (size_t k = 0; k < c.parents.len; k++) {
        const int p = store_get(st, &c.parents.items[k]);
        array_push(&ps, p);
    }
    Node *n2 = &st->items[i];  // store_get may have reallocated
    array_free(&n2->parents);
    n2->parents = ps;
    git_commit_free(&n2->commit);
    n2->commit = c;
    return true;
}

// The parents a walk follows (only the first with first_parent).
static size_t walk_parents(const Node *n, bool first_parent) {
    return first_parent && n->parents.len > 1 ? 1 : n->parents.len;
}

// ------------------------------------------------------------ walk

typedef struct WalkItem {
    int64_t date;
    uint64_t seq;
    int node;
} WalkItem;
typedef struct WalkHeap {
    WalkItem *items;
    size_t len, cap;
} WalkHeap;

// Max-heap: newest date first, then lowest sequence (a total order, so the
// pop order is what std::priority_queue gave).
static bool item_before(const WalkItem *a, const WalkItem *b) {
    if (a->date != b->date) return a->date > b->date;
    return a->seq < b->seq;
}

static void heap_push(WalkHeap *h, WalkItem it) {
    array_push(h, it);
    size_t i = h->len - 1;
    while (i > 0) {
        const size_t parent = (i - 1) / 2;
        if (!item_before(&h->items[i], &h->items[parent])) break;
        const WalkItem t = h->items[i];
        h->items[i] = h->items[parent];
        h->items[parent] = t;
        i = parent;
    }
}

static WalkItem heap_pop(WalkHeap *h) {
    const WalkItem top = h->items[0];
    h->items[0] = h->items[--h->len];
    size_t i = 0;
    for (;;) {
        const size_t l = 2 * i + 1, r = l + 1;
        size_t best = i;
        if (l < h->len && item_before(&h->items[l], &h->items[best])) best = l;
        if (r < h->len && item_before(&h->items[r], &h->items[best])) best = r;
        if (best == i) break;
        const WalkItem t = h->items[i];
        h->items[i] = h->items[best];
        h->items[best] = t;
        i = best;
    }
    return top;
}

typedef struct Seen {
    char *items;
    size_t len, cap;
} Seen;

static bool seen_mark(Seen *s, int i) {
    if ((size_t)i >= s->len) {
        const size_t want = (size_t)i + 1024;
        array_reserve(s, want);
        memset(s->items + s->len, 0, want - s->len);
        s->len = want;
    }
    if (s->items[i]) return false;
    s->items[i] = 1;
    return true;
}

static int date_desc_cmp(const void *a, const void *b, void *ctx) {
    Store *st = (Store *)ctx;
    const int64_t x = store_at(st, *(const int *)a)->date, y = store_at(st, *(const int *)b)->date;
    return (x < y) - (x > y);
}

static void date_walk(Store *st, const IntList *starts, bool first_parent, long stop_after, IntList *out) {
    IntList pending = {NULL, 0, 0};
    Seen seen = {NULL, 0, 0};
    for (size_t k = 0; k < starts->len; k++) {
        const int s = starts->items[k];
        if (!store_parse(st, s)) continue;
        if (seen_mark(&seen, s)) array_push(&pending, s);
    }
    sort_stable(pending.items, pending.len, sizeof *pending.items, date_desc_cmp, st);
    WalkHeap q = {NULL, 0, 0};
    uint64_t seq = 0;
    for (size_t k = 0; k < pending.len; k++) {
        const WalkItem it = {store_at(st, pending.items[k])->date, seq++, pending.items[k]};
        heap_push(&q, it);
    }
    out->len = 0;
    IntList parents = {NULL, 0, 0};
    while (q.len) {
        const int c = heap_pop(&q).node;
        array_push(out, c);
        if (stop_after >= 0 && (long)out->len >= stop_after) break;
        const Node *n = store_at(st, c);
        const size_t np = walk_parents(n, first_parent);
        parents.len = 0;
        for (size_t k = 0; k < np; k++) array_push(&parents, n->parents.items[k]);
        for (size_t k = 0; k < parents.len; k++) {
            const int p = parents.items[k];
            if (!seen_mark(&seen, p)) continue;
            if (!store_parse(st, p)) continue;
            const WalkItem it = {store_at(st, p)->date, seq++, p};
            heap_push(&q, it);
        }
    }
    array_free(&parents);
    array_free(&q);
    array_free(&seen);
    array_free(&pending);
}

#define INDEG_ABSENT INT_MIN

static void topo_sort(Store *st, const IntList *list, bool first_parent, IntList *out) {
    int *indeg = (int *)xmalloc((st->len + 1) * sizeof *indeg);
    for (size_t i = 0; i < st->len; i++) indeg[i] = INDEG_ABSENT;
    for (size_t k = 0; k < list->len; k++) indeg[list->items[k]] = 1;
    for (size_t k = 0; k < list->len; k++) {
        const Node *n = store_at(st, list->items[k]);
        const size_t np = walk_parents(n, first_parent);
        for (size_t j = 0; j < np; j++) {
            const int p = n->parents.items[j];
            if (indeg[p] != INDEG_ABSENT && indeg[p]) indeg[p]++;
        }
    }
    IntList stack = {NULL, 0, 0};
    for (size_t k = list->len; k-- > 0;)  // pushed in order, then reversed
        if (indeg[list->items[k]] == 1) array_push(&stack, list->items[k]);
    IntList res = {NULL, 0, 0};
    array_reserve(&res, list->len);
    while (stack.len) {
        const int c = stack.items[--stack.len];
        const Node *n = store_at(st, c);
        const size_t np = walk_parents(n, first_parent);
        for (size_t j = 0; j < np; j++) {
            const int p = n->parents.items[j];
            if (indeg[p] == INDEG_ABSENT || !indeg[p]) continue;
            if (--indeg[p] == 1) array_push(&stack, p);
        }
        indeg[c] = 0;
        array_push(&res, c);
    }
    array_free(&stack);
    free(indeg);
    array_free(out);
    *out = res;
}

// ------------------------------------------------------------ decorations

typedef enum DecoType { DECO_LOCAL, DECO_REMOTE, DECO_TAG, DECO_STASH, DECO_HEAD } DecoType;
typedef struct Deco {
    Str name;  // full ref name ("HEAD" for HEAD)
    DecoType type;
} Deco;
typedef struct DecoList {
    Deco *items;
    size_t len, cap;
} DecoList;

static void prettify_ref(Str *out, StrView name) {
    static const char *const kPrefixes[] = {"refs/heads/", "refs/tags/", "refs/remotes/"};
    for (size_t i = 0; i < 3; i++) {
        const StrView p = sv_from_cstr(kPrefixes[i]);
        if (sv_starts_with(name, p)) {
            str_append(out, sv_tail(name, p.len));
            return;
        }
    }
    str_append(out, name);
}

static void deco_add(StrMap *m, const GitOid *o, StrView name, DecoType t) {
    DecoList *v = (DecoList *)strmap_put(m, git_oid_key(o), NULL);
    const Deco d = {str_from(name), t};
    array_insert(v, 0, d);  // git prepends
}

static void load_decorations(GitRepo *repo, StrMap *m) {
    GitRefEntries refs = {NULL, 0, 0};
    git_repo_list_refs(repo, SV_LIT("refs/"), &refs);
    Str data = STR_INIT;
    for (size_t i = 0; i < refs.len; i++) {
        const GitRefEntry *r = &refs.items[i];
        const StrView name = str_view(&r->name);
        DecoType t;
        if (sv_starts_with(name, SV_LIT("refs/heads/"))) t = DECO_LOCAL;
        else if (sv_starts_with(name, SV_LIT("refs/remotes/"))) t = DECO_REMOTE;
        else if (sv_starts_with(name, SV_LIT("refs/tags/"))) t = DECO_TAG;
        else if (sv_eq_cstr(name, "refs/stash")) t = DECO_STASH;
        else continue;
        deco_add(m, &r->oid, name, t);
        // Peel annotated tags: the tagged commit gets a "tag: " decoration too.
        GitOid cur = r->oid;
        for (int depth = 0; depth < 10; depth++) {
            GitObjType type;
            if (!git_repo_read(repo, &cur, &type, &data) || type != GIT_OBJ_TAG) break;
            GitTag tag;
            memset(&tag, 0, sizeof tag);
            const bool ok = git_parse_tag(str_view(&data), &tag);
            if (ok) cur = tag.object;
            git_tag_free(&tag);
            if (!ok) break;
            deco_add(m, &cur, name, DECO_TAG);
        }
    }
    GitOid head;
    if (git_repo_resolve(repo, SV_LIT("HEAD"), &head, NULL)) deco_add(m, &head, SV_LIT("HEAD"), DECO_HEAD);
    str_free(&data);
    git_ref_entries_free(&refs);
}

static void free_decorations(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) {
        DecoList *v = (DecoList *)strmap_value_at(m, i);
        for (size_t k = 0; k < v->len; k++) str_free(&v->items[k].name);
        array_free(v);
    }
    strmap_free(m);
}

static void format_decorations(GitRepo *repo, const DecoList *list, const char *prefix, const char *suffix, Str *out) {
    if (!list || list->len == 0) return;
    long current = -1;
    bool has_head = false;
    for (size_t i = 0; i < list->len; i++)
        if (list->items[i].type == DECO_HEAD) has_head = true;
    if (has_head) {
        Str branch = STR_INIT;
        git_repo_head_ref(repo, &branch);
        if (sv_starts_with(str_view(&branch), SV_LIT("refs/")))
            for (size_t i = 0; i < list->len; i++)
                if (list->items[i].type == DECO_LOCAL && sv_eq(str_view(&list->items[i].name), str_view(&branch)))
                    current = (long)i;
        str_free(&branch);
    }
    str_append_cstr(out, prefix);
    bool first = true;
    for (size_t i = 0; i < list->len; i++) {
        const Deco *d = &list->items[i];
        if ((long)i == current) continue;
        if (!first) str_append(out, SV_LIT(", "));
        first = false;
        if (d->type == DECO_TAG) str_append(out, SV_LIT("tag: "));
        prettify_ref(out, str_view(&d->name));
        if (current >= 0 && d->type == DECO_HEAD) {
            str_append(out, SV_LIT(" -> "));
            prettify_ref(out, str_view(&list->items[current].name));
        }
    }
    str_append_cstr(out, suffix);
}

// ------------------------------------------------------------ graph

static const char *const kColumnColors[] = {"\033[31m",   "\033[32m",   "\033[33m",   "\033[34m",   "\033[35m",
                                            "\033[36m",   "\033[1;31m", "\033[1;32m", "\033[1;33m", "\033[1;34m",
                                            "\033[1;35m", "\033[1;36m", "\033[m"};
enum { kColorsMax = 12 };

typedef enum GraphState { GS_PADDING, GS_SKIP, GS_PRE_COMMIT, GS_COMMIT, GS_POST_MERGE, GS_COLLAPSING } GraphState;
typedef struct Column {
    int commit;
    unsigned short color;
} Column;
typedef struct Line {
    Str buf;
    int width;
} Line;

static void line_ch(Line *l, char c) {
    str_push(&l->buf, c);
    l->width++;
}
static void line_chars(Line *l, char c, int n) {
    if (n <= 0) return;
    for (int i = 0; i < n; i++) str_push(&l->buf, c);
    l->width += n;
}
static void line_str(Line *l, const char *s) {
    str_append_cstr(&l->buf, s);
    l->width += (int)strlen(s);
}

typedef struct Graph {
    Store *st;
    bool color;
    bool first_parent;
    int commit;
    IntList parents;  // interesting parents of `commit`
    int num_parents;
    int width;
    int expansion_row;
    GraphState state, prev_state;
    int commit_index, prev_commit_index;
    int merge_layout;
    int edges_added, prev_edges_added;
    int num_columns, num_new_columns;
    int mapping_size;
    Column *columns, *new_columns;
    size_t columns_size;
    int *mapping, *old_mapping;
    size_t mapping_cap;
    unsigned short default_column_color;
} Graph;

static void graph_init(Graph *g, Store *st, bool color, bool first_parent) {
    memset(g, 0, sizeof *g);
    g->st = st;
    g->color = color;
    g->first_parent = first_parent;
    g->commit = -1;
    g->state = g->prev_state = GS_PADDING;
    g->default_column_color = kColorsMax - 1;
}

static void graph_free(Graph *g) {
    array_free(&g->parents);
    free(g->columns);
    free(g->new_columns);
    free(g->mapping);
    free(g->old_mapping);
}

static void write_column(Line *line, const Column *c, char ch) {
    if (c->color < kColorsMax) str_append_cstr(&line->buf, kColumnColors[c->color]);
    line_ch(line, ch);
    if (c->color < kColorsMax) str_append_cstr(&line->buf, kColumnColors[kColorsMax]);
}
static unsigned short current_color(const Graph *g) { return g->color ? g->default_column_color : kColorsMax; }
static void increment_color(Graph *g) {
    g->default_column_color = (unsigned short)((g->default_column_color + 1) % kColorsMax);
}
static unsigned short find_commit_color(const Graph *g, int c) {
    for (int i = 0; i < g->num_columns; i++)
        if (g->columns[i].commit == c) return g->columns[i].color;
    return current_color(g);
}
static void ensure_capacity(Graph *g, int n) {
    const size_t need = (size_t)n + 1;
    if (g->columns_size < need) {
        g->columns = (Column *)xrealloc(g->columns, need * sizeof *g->columns);
        g->new_columns = (Column *)xrealloc(g->new_columns, need * sizeof *g->new_columns);
        for (size_t i = g->columns_size; i < need; i++) {
            g->columns[i].commit = g->new_columns[i].commit = -1;
            g->columns[i].color = g->new_columns[i].color = 0;
        }
        g->columns_size = need;
    }
    if (g->mapping_cap < 2 * need) {
        g->mapping = (int *)xrealloc(g->mapping, 2 * need * sizeof *g->mapping);
        g->old_mapping = (int *)xrealloc(g->old_mapping, 2 * need * sizeof *g->old_mapping);
        for (size_t i = g->mapping_cap; i < 2 * need; i++) g->mapping[i] = g->old_mapping[i] = -1;
        g->mapping_cap = 2 * need;
    }
}
static int find_new_column(const Graph *g, int c) {
    for (int i = 0; i < g->num_new_columns; i++)
        if (g->new_columns[i].commit == c) return i;
    return -1;
}
#define MAP(g, i) ((g)->mapping[(i)])

static void insert_into_new_columns(Graph *g, int c, int idx) {
    int i = find_new_column(g, c);
    int mapping_idx;
    if (i < 0) {
        i = g->num_new_columns++;
        g->new_columns[i].commit = c;
        g->new_columns[i].color = find_commit_color(g, c);
    }
    if (g->num_parents > 1 && idx > -1 && g->merge_layout == -1) {
        const int dist = idx - i;
        const int shift = (dist > 1) ? 2 * dist - 3 : 1;
        g->merge_layout = (dist > 0) ? 0 : 1;
        g->edges_added = g->num_parents + g->merge_layout - 2;
        mapping_idx = g->width + (g->merge_layout - 1) * shift;
        g->width += 2 * g->merge_layout;
    } else if (g->edges_added > 0 && g->width >= 2 && i == MAP(g, g->width - 2)) {
        mapping_idx = g->width - 2;
        g->edges_added = -1;
    } else {
        mapping_idx = g->width;
        g->width += 2;
    }
    MAP(g, mapping_idx) = i;
}

static void update_columns(Graph *g) {
    Column *t = g->columns;
    g->columns = g->new_columns;
    g->new_columns = t;
    g->num_columns = g->num_new_columns;
    g->num_new_columns = 0;
    const int max_new_columns = g->num_columns + g->num_parents;
    ensure_capacity(g, max_new_columns);
    g->mapping_size = 2 * max_new_columns;
    for (int i = 0; i < g->mapping_size; i++) MAP(g, i) = -1;
    g->width = 0;
    g->prev_edges_added = g->edges_added;
    g->edges_added = 0;
    bool seen_this = false;
    bool is_commit_in_columns = true;
    for (int i = 0; i <= g->num_columns; i++) {
        int col_commit;
        if (i == g->num_columns) {
            if (seen_this) break;
            is_commit_in_columns = false;
            col_commit = g->commit;
        } else {
            col_commit = g->columns[i].commit;
        }
        if (col_commit == g->commit) {
            seen_this = true;
            g->commit_index = i;
            g->merge_layout = -1;
            for (size_t k = 0; k < g->parents.len; k++) {
                if (g->num_parents > 1 || !is_commit_in_columns) increment_color(g);
                insert_into_new_columns(g, g->parents.items[k], i);
            }
            if (g->num_parents == 0) g->width += 2;
        } else {
            insert_into_new_columns(g, col_commit, -1);
        }
    }
    while (g->mapping_size > 1 && MAP(g, g->mapping_size - 1) < 0) g->mapping_size--;
}

static int num_expansion_rows(const Graph *g) { return (g->num_parents - 2) * 2; }
static bool needs_pre_commit_line(const Graph *g) {
    return g->num_parents >= 3 && g->commit_index < (g->num_columns - 1) && g->expansion_row < num_expansion_rows(g);
}
static void update_state(Graph *g, GraphState s) {
    g->prev_state = g->state;
    g->state = s;
}

static void graph_update(Graph *g, int c) {
    g->commit = c;
    const Node *n = store_at(g->st, c);
    const size_t np = walk_parents(n, g->first_parent);
    g->parents.len = 0;
    for (size_t k = 0; k < np; k++) array_push(&g->parents, n->parents.items[k]);
    // Duplicate parents are only interesting once.
    g->num_parents = (int)g->parents.len;
    g->prev_commit_index = g->commit_index;
    update_columns(g);
    g->expansion_row = 0;
    if (g->state != GS_PADDING) g->state = GS_SKIP;
    else if (needs_pre_commit_line(g)) g->state = GS_PRE_COMMIT;
    else g->state = GS_COMMIT;
}

static bool is_mapping_correct(const Graph *g) {
    for (int i = 0; i < g->mapping_size; i++) {
        const int target = MAP(g, i);
        if (target < 0) continue;
        if (target == i / 2) continue;
        return false;
    }
    return true;
}

static void padding_line(Graph *g, Line *line) {
    for (int i = 0; i < g->num_new_columns; i++) {
        write_column(line, &g->new_columns[i], '|');
        line_ch(line, ' ');
    }
}
static void skip_line(Graph *g, Line *line) {
    line_str(line, "...");
    update_state(g, needs_pre_commit_line(g) ? GS_PRE_COMMIT : GS_COMMIT);
}
static void pre_commit_line(Graph *g, Line *line) {
    bool seen_this = false;
    for (int i = 0; i < g->num_columns; i++) {
        const Column *col = &g->columns[i];
        if (col->commit == g->commit) {
            seen_this = true;
            write_column(line, col, '|');
            line_chars(line, ' ', g->expansion_row);
        } else if (seen_this && g->expansion_row == 0) {
            if (g->prev_state == GS_POST_MERGE && g->prev_commit_index < i) write_column(line, col, '\\');
            else write_column(line, col, '|');
        } else if (seen_this && g->expansion_row > 0) {
            write_column(line, col, '\\');
        } else {
            write_column(line, col, '|');
        }
        line_ch(line, ' ');
    }
    g->expansion_row++;
    if (!needs_pre_commit_line(g)) update_state(g, GS_COMMIT);
}
static int num_dashed_parents(const Graph *g) { return g->num_parents + g->merge_layout - 3; }
static void draw_octopus_merge(Graph *g, Line *line) {
    const int dashed = num_dashed_parents(g);
    for (int i = 0; i < dashed; i++) {
        const int j = MAP(g, (g->commit_index + i + 2) * 2);
        if (j < 0) continue;
        const Column *col = &g->new_columns[j];
        write_column(line, col, '-');
        write_column(line, col, (i == dashed - 1) ? '.' : '-');
    }
}
static void commit_line(Graph *g, Line *line) {
    bool seen_this = false;
    for (int i = 0; i <= g->num_columns; i++) {
        const Column *col = &g->columns[i];
        int col_commit;
        if (i == g->num_columns) {
            if (seen_this) break;
            col_commit = g->commit;
        } else {
            col_commit = col->commit;
        }
        if (col_commit == g->commit) {
            seen_this = true;
            line_ch(line, '*');
            if (g->num_parents > 2) draw_octopus_merge(g, line);
        } else if (seen_this && g->edges_added > 1) {
            write_column(line, col, '\\');
        } else if (seen_this && g->edges_added == 1) {
            if (g->prev_state == GS_POST_MERGE && g->prev_edges_added > 0 && g->prev_commit_index < i)
                write_column(line, col, '\\');
            else
                write_column(line, col, '|');
        } else if (g->prev_state == GS_COLLAPSING && g->old_mapping[2 * i + 1] == i && MAP(g, 2 * i) < i) {
            write_column(line, col, '/');
        } else {
            write_column(line, col, '|');
        }
        line_ch(line, ' ');
    }
    if (g->num_parents > 1) update_state(g, GS_POST_MERGE);
    else if (is_mapping_correct(g)) update_state(g, GS_PADDING);
    else update_state(g, GS_COLLAPSING);
}
static void post_merge_line(Graph *g, Line *line) {
    static const char kMergeChars[] = {'/', '|', '\\'};
    bool seen_this = false;
    for (int i = 0; i <= g->num_columns; i++) {
        const Column *col = &g->columns[i];
        int col_commit;
        if (i == g->num_columns) {
            if (seen_this) break;
            col_commit = g->commit;
        } else {
            col_commit = col->commit;
        }
        if (col_commit == g->commit) {
            int idx = g->merge_layout;
            seen_this = true;
            for (int j = 0; j < g->num_parents; j++) {
                int par_column = find_new_column(g, g->parents.items[j]);
                if (par_column < 0) par_column = 0;
                const char c = kMergeChars[idx];
                write_column(line, &g->new_columns[par_column], c);
                if (idx == 2) {
                    if (g->edges_added > 0 || j < g->num_parents - 1) line_ch(line, ' ');
                } else {
                    idx++;
                }
            }
            if (g->edges_added == 0) line_ch(line, ' ');
        } else if (seen_this) {
            if (g->edges_added > 0) write_column(line, col, '\\');
            else write_column(line, col, '|');
            line_ch(line, ' ');
        } else {
            write_column(line, col, '|');
            if (g->merge_layout != 0 || i != g->commit_index - 1) line_ch(line, ' ');
        }
    }
    if (is_mapping_correct(g)) update_state(g, GS_PADDING);
    else update_state(g, GS_COLLAPSING);
}
static void collapsing_line(Graph *g, Line *line) {
    bool used_horizontal = false;
    int horizontal_edge = -1;
    int horizontal_edge_target = -1;
    int *t = g->mapping;
    g->mapping = g->old_mapping;
    g->old_mapping = t;
    for (int i = 0; i < g->mapping_size; i++) MAP(g, i) = -1;
    for (int i = 0; i < g->mapping_size; i++) {
        const int target = g->old_mapping[i];
        if (target < 0) continue;
        if (target * 2 == i) {
            MAP(g, i) = target;
        } else if (MAP(g, i - 1) < 0) {
            MAP(g, i - 1) = target;
            if (horizontal_edge == -1) {
                horizontal_edge = i;
                horizontal_edge_target = target;
                for (int j = (target * 2) + 3; j < (i - 2); j += 2) MAP(g, j) = target;
            }
        } else if (MAP(g, i - 1) == target) {
        } else {
            if (i >= 2) MAP(g, i - 2) = target;
            if (horizontal_edge == -1) {
                horizontal_edge_target = target;
                horizontal_edge = i - 1;
                for (int j = (target * 2) + 3; j < (i - 2); j += 2) MAP(g, j) = target;
            }
        }
    }
    for (int i = 0; i < g->mapping_size; i++) g->old_mapping[i] = MAP(g, i);
    if (MAP(g, g->mapping_size - 1) < 0) g->mapping_size--;
    for (int i = 0; i < g->mapping_size; i++) {
        const int target = MAP(g, i);
        if (target < 0) {
            line_ch(line, ' ');
        } else if (target * 2 == i) {
            write_column(line, &g->new_columns[target], '|');
        } else if (target == horizontal_edge_target && i != horizontal_edge - 1) {
            if (i != (target * 2) + 3) MAP(g, i) = -1;
            used_horizontal = true;
            write_column(line, &g->new_columns[target], '_');
        } else {
            if (used_horizontal && i < horizontal_edge) MAP(g, i) = -1;
            write_column(line, &g->new_columns[target], '/');
        }
    }
    if (is_mapping_correct(g)) update_state(g, GS_PADDING);
}

// Replaces `out` with the next line; true when this was the commit line.
static bool graph_next_line(Graph *g, Str *out) {
    Line line = {STR_INIT, 0};
    bool shown = false;
    switch (g->state) {
        case GS_PADDING: padding_line(g, &line); break;
        case GS_SKIP: skip_line(g, &line); break;
        case GS_PRE_COMMIT: pre_commit_line(g, &line); break;
        case GS_COMMIT:
            commit_line(g, &line);
            shown = true;
            break;
        case GS_POST_MERGE: post_merge_line(g, &line); break;
        case GS_COLLAPSING: collapsing_line(g, &line); break;
    }
    if (line.width < g->width) line_chars(&line, ' ', g->width - line.width);
    str_free(out);
    *out = line.buf;
    return shown;
}
static bool graph_finished(const Graph *g) { return g->state == GS_PADDING; }

// ------------------------------------------------------------ formatting

// git log's --expand-tabs=8 (the default for the indented formats): each tab
// pads the text since the previous tab out to a multiple of 8 columns.
static void expand_tabs(Str *out, StrView line) {
    size_t pos = 0;
    for (;;) {
        const size_t tab = sv_find_char(line, '\t', pos);
        if (tab == SV_NPOS) break;
        const StrView seg = sv_make(line.ptr + pos, tab - pos);
        // Display width: count UTF-8 lead bytes, not continuation bytes.
        size_t width = 0;
        for (size_t i = 0; i < seg.len; i++)
            if (((unsigned char)seg.ptr[i] & 0xC0) != 0x80) width++;
        str_append(out, seg);
        for (size_t k = 8 - width % 8; k > 0; k--) str_push(out, ' ');
        pos = tab + 1;
    }
    str_append(out, sv_tail(line, pos));
}

typedef struct Formatter {
    GitRepo *repo;
    const GitLogOptions *opts;
    StrMap decos;  // oid key -> DecoList
    bool decos_loaded;
    int64_t now;
} Formatter;

static const DecoList *decos_of(Formatter *f, const GitOid *o) {
    if (!f->decos_loaded) {
        load_decorations(f->repo, &f->decos);
        f->decos_loaded = true;
    }
    return (const DecoList *)strmap_get(&f->decos, git_oid_key(o));
}

static void fmt_date(Formatter *f, Str *out, const GitSignature *s) {
    switch (f->opts->date) {
        case GIT_LOG_DATE_SHORT: git_format_date_short(out, s->time, s->tz); break;
        case GIT_LOG_DATE_RELATIVE: git_format_date_relative(out, s->time, f->now); break;
        case GIT_LOG_DATE_ISO: git_format_date_iso(out, s->time, s->tz); break;
        case GIT_LOG_DATE_UNIX: str_appendf(out, "%lld", (long long)s->time); break;
        case GIT_LOG_DATE_RAW:
            str_appendf(out, "%lld ", (long long)s->time);
            git_format_tz(out, s->tz);
            break;
        case GIT_LOG_DATE_DEFAULT:
        case GIT_LOG_DATE_ISO_STRICT:
        default: git_format_date_normal(out, s->time, s->tz); break;
    }
}

typedef struct ReflogCtx {
    Str selector;  // "stash@{0}"
    StrView message;
    const GitSignature *who;
} ReflogCtx;

static bool is_xdigit_c(char c) { return isxdigit((unsigned char)c) != 0; }

static void fmt_user(Formatter *f, Str *out, StrView fmt, const GitOid *oid, const GitCommit *c, const ReflogCtx *rl) {
    GitRepo *repo = f->repo;
    for (size_t i = 0; i < fmt.len; i++) {
        const char ch = fmt.ptr[i];
        if (ch != '%') {
            str_push(out, ch);
            continue;
        }
        if (i + 1 >= fmt.len) {
            str_push(out, '%');
            break;
        }
        const char p = fmt.ptr[++i];
        switch (p) {
            case '%': str_push(out, '%'); break;
            case 'n': str_push(out, '\n'); break;
            case 'H': git_oid_append_hex(out, oid); break;
            case 'h': git_repo_abbrev(repo, out, oid, -1); break;
            case 'T': git_oid_append_hex(out, &c->tree); break;
            case 't': git_repo_abbrev(repo, out, &c->tree, -1); break;
            case 'P':
            case 'p':
                for (size_t k = 0; k < c->parents.len; k++) {
                    if (k) str_push(out, ' ');
                    if (p == 'P') git_oid_append_hex(out, &c->parents.items[k]);
                    else git_repo_abbrev(repo, out, &c->parents.items[k], -1);
                }
                break;
            case 's': git_commit_subject(out, str_view(&c->message)); break;
            case 'b': git_commit_body(out, str_view(&c->message)); break;
            case 'B': str_append(out, str_view(&c->message)); break;
            case 'd': format_decorations(repo, decos_of(f, oid), " (", ")", out); break;
            case 'D': format_decorations(repo, decos_of(f, oid), "", "", out); break;
            case 'x':
                if (i + 2 < fmt.len && is_xdigit_c(fmt.ptr[i + 1]) && is_xdigit_c(fmt.ptr[i + 2])) {
                    const char hex[3] = {fmt.ptr[i + 1], fmt.ptr[i + 2], '\0'};
                    str_push(out, (char)strtol(hex, NULL, 16));
                    i += 2;
                }
                break;
            case 'a':
            case 'c': {
                const GitSignature *s = p == 'a' ? &c->author : &c->committer;
                if (i + 1 >= fmt.len) break;
                const char q = fmt.ptr[++i];
                switch (q) {
                    case 'n':
                    case 'N': str_append(out, str_view(&s->name)); break;
                    case 'e':
                    case 'E': str_append(out, str_view(&s->email)); break;
                    case 'l': {
                        const size_t at = sv_find_char(str_view(&s->email), '@', 0);
                        str_append(out, at == SV_NPOS ? str_view(&s->email) : sv_make(s->email.ptr, at));
                        break;
                    }
                    case 'd': fmt_date(f, out, s); break;
                    case 'r': git_format_date_relative(out, s->time, f->now); break;
                    case 't': str_appendf(out, "%lld", (long long)s->time); break;
                    case 'i': git_format_date_iso(out, s->time, s->tz); break;
                    case 's': git_format_date_short(out, s->time, s->tz); break;
                    case 'D': git_format_date_normal(out, s->time, s->tz); break;
                    default:
                        str_push(out, '%');
                        str_push(out, p);
                        str_push(out, q);
                        break;
                }
                break;
            }
            case 'g': {
                if (i + 1 >= fmt.len) break;
                const char q = fmt.ptr[++i];
                if (!rl) break;
                switch (q) {
                    case 'd':
                    case 'D': str_append(out, str_view(&rl->selector)); break;
                    case 's': str_append(out, rl->message); break;
                    case 'n': str_append(out, str_view(&rl->who->name)); break;
                    case 'e': str_append(out, str_view(&rl->who->email)); break;
                    default: break;
                }
                break;
            }
            case 'C':
                // Colors: %Cred, %Cgreen, %Cblue, %Creset, %C(...) -- not emitted.
                if (i + 1 < fmt.len && fmt.ptr[i + 1] == '(') {
                    const size_t close = sv_find_char(fmt, ')', i);
                    if (close != SV_NPOS) i = close;
                } else {
                    static const char *const kNames[] = {"reset", "green", "blue", "red"};
                    for (size_t k = 0; k < 4; k++) {
                        const StrView name = sv_from_cstr(kNames[k]);
                        if (sv_starts_with(sv_tail(fmt, i + 1), name)) {
                            i += name.len;
                            break;
                        }
                    }
                }
                break;
            default:
                str_push(out, '%');
                str_push(out, p);
                break;
        }
    }
}

static bool blank_line(StrView l) { return git_trim(l).len == 0; }

static void fmt_medium(Formatter *f, Str *out, const GitOid *oid, const GitCommit *c, bool decorate, bool full) {
    GitRepo *repo = f->repo;
    str_append(out, SV_LIT("commit "));
    git_oid_append_hex(out, oid);
    if (decorate) format_decorations(repo, decos_of(f, oid), " (", ")", out);
    str_push(out, '\n');
    if (c->parents.len > 1) {
        str_append(out, SV_LIT("Merge:"));
        for (size_t k = 0; k < c->parents.len; k++) {
            str_push(out, ' ');
            git_repo_abbrev(repo, out, &c->parents.items[k], -1);
        }
        str_push(out, '\n');
    }
    str_append(out, SV_LIT("Author: "));
    str_append(out, str_view(&c->author.name));
    str_append(out, SV_LIT(" <"));
    str_append(out, str_view(&c->author.email));
    str_append(out, SV_LIT(">\n"));
    if (full) {
        str_append(out, SV_LIT("Commit: "));
        str_append(out, str_view(&c->committer.name));
        str_append(out, SV_LIT(" <"));
        str_append(out, str_view(&c->committer.email));
        str_append(out, SV_LIT(">\n"));
    } else {
        str_append(out, SV_LIT("Date:   "));
        fmt_date(f, out, &c->author);
        str_push(out, '\n');
    }
    str_push(out, '\n');
    // Message, indented by 4; leading blank lines skipped, trailing dropped.
    GitLines lines = {NULL, 0, 0};
    const StrView m = str_view(&c->message);
    size_t pos = 0;
    while (pos < m.len) {
        size_t nl = sv_find_char(m, '\n', pos);
        if (nl == SV_NPOS) nl = m.len;
        array_push(&lines, sv_make(m.ptr + pos, nl - pos));
        pos = nl + 1;
    }
    size_t b = 0;
    while (b < lines.len && blank_line(lines.items[b])) b++;
    size_t e = lines.len;
    while (e > b && blank_line(lines.items[e - 1])) e--;
    for (size_t k = b; k < e; k++) {
        if (blank_line(lines.items[k])) {
            str_append(out, SV_LIT("    \n"));
        } else {
            str_append(out, SV_LIT("    "));
            expand_tabs(out, lines.items[k]);
            str_push(out, '\n');
        }
    }
    array_free(&lines);
}

static int dirent_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view(&((const GitDirEntry *)a)->name), str_view(&((const GitDirEntry *)b)->name));
}

static void add_start(GitRepo *repo, Store *st, IntList *starts, const GitOid *o) {
    GitOid c;
    if (!git_repo_peel_to_commit(repo, o, &c)) return;
    const int i = store_get(st, &c);
    array_push(starts, i);
}

static int run_reflog_walk(GitRepo *repo, const GitLogOptions *opts, Formatter *fmt, Str *out) {
    const StrView ref = opts->reflog_ref.len ? str_view(&opts->reflog_ref) : SV_LIT("HEAD");
    Str full = STR_INIT, shortname = STR_INIT;
    git_repo_dwim_ref(repo, ref, &full);
    if (full.len == 0) str_set(&full, ref);
    GitReflogEntries log = {NULL, 0, 0};
    git_repo_read_reflog(repo, str_view(&full), &log);
    if (sv_eq_cstr(str_view(&full), "HEAD")) str_set(&shortname, SV_LIT("HEAD"));
    else git_repo_shorten_ref(repo, str_view(&full), &shortname);
    long shown = 0;
    GitCommit c;
    git_commit_init(&c);
    for (size_t k = log.len; k-- > 0;) {
        if (opts->max_count >= 0 && shown >= opts->max_count) break;
        const GitReflogEntry *e = &log.items[k];
        git_commit_free(&c);
        git_commit_init(&c);
        if (!git_repo_read_commit(repo, &e->new_oid, &c)) continue;
        ReflogCtx rl;
        rl.selector = str_from(str_view(&shortname));
        str_appendf(&rl.selector, "@{%zu}", log.len - 1 - k);
        rl.message = str_view(&e->message);
        rl.who = &e->who;
        if (opts->format == GIT_LOG_FORMAT_USER) {
            fmt_user(fmt, out, str_view(&opts->user_format), &e->new_oid, &c, &rl);
            str_push(out, '\n');
        } else {
            git_repo_abbrev(repo, out, &e->new_oid, -1);
            str_push(out, ' ');
            str_append(out, str_view(&rl.selector));
            str_append(out, SV_LIT(": "));
            str_append(out, str_view(&e->message));
            str_push(out, '\n');
        }
        str_free(&rl.selector);
        shown++;
    }
    git_commit_free(&c);
    git_reflog_entries_free(&log);
    str_free(&full);
    str_free(&shortname);
    return 0;
}

static void commit_diff(GitRepo *repo, const GitLogOptions *opts, const GitCommit *commit, Str *diff, bool *is_merge) {
    GitDiffPairs pairs = {NULL, 0, 0};
    GitOid parent_tree;
    memset(&parent_tree, 0, sizeof parent_tree);
    if (commit->parents.len) {
        GitCommit pc;
        git_commit_init(&pc);
        if (git_repo_read_commit(repo, &commit->parents.items[0], &pc)) parent_tree = pc.tree;
        git_commit_free(&pc);
    }
    GitDiffOptions dopt;
    git_diff_options_init(&dopt);
    if (commit->parents.len <= 1) {
        git_diff_trees(repo, &parent_tree, &commit->tree, NULL, &pairs);
        if (git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)) git_detect_renames(repo, &pairs, 50);
        if (opts->stat && pairs.len) git_format_stat(repo, &pairs, &dopt, diff);
        if (opts->patch && pairs.len) {
            if (opts->stat) str_push(diff, '\n');
            git_format_patch(repo, &pairs, &dopt, diff);
        }
    } else if (opts->combined_merges) {
        // A merge: the stat is against the first parent, the patch is git's
        // dense combined diff (`--cc`) against all parents.
        *is_merge = true;
        if (opts->stat) {
            git_diff_trees(repo, &parent_tree, &commit->tree, NULL, &pairs);
            if (git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)) git_detect_renames(repo, &pairs, 50);
            git_format_stat(repo, &pairs, &dopt, diff);
        }
        if (opts->patch) {
            int num_paths = 0;
            Str cc = STR_INIT;
            git_format_combined(repo, commit, &num_paths, &cc);
            if (num_paths > 0) {
                if (opts->stat) str_push(diff, '\n');
                str_append(diff, str_view(&cc));
            }
            str_free(&cc);
        }
    }
    git_diff_pairs_free(&pairs);
}

int git_run_log(GitRepo *repo, const GitLogOptions *opts, Str *out, Str *err) {
    Formatter fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.repo = repo;
    fmt.opts = opts;
    strmap_init(&fmt.decos, sizeof(DecoList));
    fmt.now = git_now_seconds();

    // Reflog walk (git log -g / git stash list).
    if (opts->reflog_walk) {
        const int rc = run_reflog_walk(repo, opts, &fmt, out);
        free_decorations(&fmt.decos);
        return rc;
    }

    Store st;
    store_init(&st, repo);
    IntList starts = {NULL, 0, 0}, list = {NULL, 0, 0};
    Graph graph;
    graph_init(&graph, &st, opts->color, opts->first_parent);
    int rc = 0;
    Str text = STR_INIT, diff = STR_INIT, line = STR_INIT, msg = STR_INIT;

    // Start points.
    if (opts->all) {
        GitRefEntries refs = {NULL, 0, 0};
        git_repo_list_refs(repo, SV_LIT("refs/"), &refs);
        for (size_t i = 0; i < refs.len; i++) add_start(repo, &st, &starts, &refs.items[i].oid);
        git_ref_entries_free(&refs);
        GitOid h;
        if (git_repo_resolve(repo, SV_LIT("HEAD"), &h, NULL)) add_start(repo, &st, &starts, &h);
        // Other worktrees' HEADs.
        GitDirEntries wts = {NULL, 0, 0};
        Str wdir = str_from(str_view(&repo->common_dir));
        str_append(&wdir, SV_LIT("/worktrees"));
        git_list_dir(str_cstr(&wdir), &wts);
        sort_stable(wts.items, wts.len, sizeof *wts.items, dirent_cmp, NULL);
        Str textf = STR_INIT;
        for (size_t i = 0; i < wts.len; i++) {
            Str hp = str_from(str_view(&wdir));
            str_push(&hp, '/');
            str_append(&hp, str_view(&wts.items[i].name));
            str_append(&hp, SV_LIT("/HEAD"));
            const bool read = git_read_file(str_cstr(&hp), &textf);
            str_free(&hp);
            if (!read) continue;
            const StrView t = git_trim(str_view(&textf));
            GitOid o;
            if (sv_starts_with(t, SV_LIT("ref: "))) {
                if (git_repo_resolve(repo, sv_tail(t, 5), &o, NULL)) add_start(repo, &st, &starts, &o);
            } else if (git_oid_from_hex(t, &o)) {
                add_start(repo, &st, &starts, &o);
            }
        }
        str_free(&textf);
        str_free(&wdir);
        git_dir_entries_free(&wts);
    }
    for (size_t i = 0; i < opts->revs.len; i++) {
        const StrView r = str_view(&opts->revs.items[i]);
        GitOid o;
        Str e = STR_INIT;
        if (!git_repo_rev_parse(repo, r, &o, &e)) {
            if (e.len == 0) {
                str_set(err, SV_LIT("fatal: bad revision '"));
                str_append(err, r);
                str_push(err, '\'');
            } else {
                str_set(err, str_view(&e));
            }
            str_free(&e);
            rc = 128;
            goto done;
        }
        str_free(&e);
        add_start(repo, &st, &starts, &o);
    }
    if (!opts->all && opts->revs.len == 0) {
        GitOid h;
        if (!git_repo_resolve(repo, SV_LIT("HEAD"), &h, NULL)) {
            Str br = STR_INIT;
            git_repo_head_ref(repo, &br);
            StrView b = str_view(&br);
            if (sv_starts_with(b, SV_LIT("refs/heads/"))) b = sv_tail(b, 11);
            str_set(err, SV_LIT("fatal: your current branch '"));
            str_append(err, b);
            str_append(err, SV_LIT("' does not have any commits yet"));
            str_free(&br);
            rc = 128;
            goto done;
        }
        add_start(repo, &st, &starts, &h);
    }

    if (opts->no_walk) {
        for (size_t k = 0; k < starts.len; k++)
            if (store_parse(&st, starts.items[k])) array_push(&list, starts.items[k]);
    } else {
        const bool topo = opts->topo || opts->graph;
        date_walk(&st, &starts, opts->first_parent, topo ? -1 : opts->max_count, &list);
        if (topo) topo_sort(&st, &list, opts->first_parent, &list);
    }
    if (opts->max_count >= 0 && (long)list.len > opts->max_count) list.len = (size_t)opts->max_count;

    {
        const bool decorate = opts->decorate == 1;
        bool first = true;
        for (size_t li = 0; li < list.len; li++) {
            const int idx = list.items[li];
            if (!store_parse(&st, idx)) continue;
            const Node *n = store_at(&st, idx);
            str_clear(&text);
            switch (opts->format) {
                case GIT_LOG_FORMAT_USER: fmt_user(&fmt, &text, str_view(&opts->user_format), &n->oid, &n->commit, NULL); break;
                case GIT_LOG_FORMAT_ONELINE:
                    git_repo_abbrev(repo, &text, &n->oid, -1);
                    if (decorate) format_decorations(repo, decos_of(&fmt, &n->oid), " (", ")", &text);
                    str_push(&text, ' ');
                    git_commit_subject(&text, str_view(&n->commit.message));
                    break;
                case GIT_LOG_FORMAT_MEDIUM:
                case GIT_LOG_FORMAT_SHORT:
                case GIT_LOG_FORMAT_FULL:
                    fmt_medium(&fmt, &text, &n->oid, &n->commit, decorate, opts->format == GIT_LOG_FORMAT_FULL);
                    break;
            }
            // Diff output for `show` / log -p / --stat.
            str_clear(&diff);
            bool is_merge = false;
            if (opts->patch || opts->stat) commit_diff(repo, opts, &n->commit, &diff, &is_merge);
            const bool multiline = opts->format != GIT_LOG_FORMAT_USER && opts->format != GIT_LOG_FORMAT_ONELINE;
            if (!first && multiline && !opts->graph) str_push(out, '\n');
            first = false;
            if (opts->graph) {
                graph_update(&graph, idx);
                for (;;) {
                    const bool shown = graph_next_line(&graph, &line);
                    str_append(out, str_view(&line));
                    if (shown) break;
                    str_push(out, '\n');
                }
                // Message lines after the first get graph padding prefixes.
                str_set(&msg, str_view(&text));
                if (diff.len) {
                    str_push(&msg, '\n');
                    str_append(&msg, str_view(&diff));
                }
                const StrView mv = str_view(&msg);
                size_t pos = 0;
                bool first_line = true;
                while (pos <= mv.len) {
                    const size_t nl = sv_find_char(mv, '\n', pos);
                    const StrView l = nl == SV_NPOS ? sv_tail(mv, pos) : sv_make(mv.ptr + pos, nl - pos);
                    if (!first_line) {
                        graph_next_line(&graph, &line);
                        str_append(out, str_view(&line));
                    }
                    str_append(out, l);
                    first_line = false;
                    if (nl == SV_NPOS) break;
                    if (nl + 1 == mv.len) break;
                    str_push(out, '\n');
                    pos = nl + 1;
                }
                if (!graph_finished(&graph)) {
                    str_push(out, '\n');
                    for (;;) {
                        graph_next_line(&graph, &line);
                        str_append(out, str_view(&line));
                        if (graph_finished(&graph)) break;
                        str_push(out, '\n');
                    }
                }
                str_push(out, '\n');
                continue;
            }
            str_append(out, str_view(&text));
            if (opts->format == GIT_LOG_FORMAT_USER || opts->format == GIT_LOG_FORMAT_ONELINE) {
                if (opts->tformat || opts->format == GIT_LOG_FORMAT_ONELINE) str_push(out, '\n');
            }
            if (is_merge) {
                str_push(out, '\n');  // a combined diff always follows the log with a blank line
                str_append(out, str_view(&diff));
            } else if (diff.len) {
                if (opts->format != GIT_LOG_FORMAT_ONELINE) str_append_cstr(out, (opts->stat && opts->patch) ? "---\n" : "\n");
                str_append(out, str_view(&diff));
            }
        }
    }
done:
    str_free(&text);
    str_free(&diff);
    str_free(&line);
    str_free(&msg);
    graph_free(&graph);
    array_free(&starts);
    array_free(&list);
    store_free(&st);
    free_decorations(&fmt.decos);
    return rc;
}
