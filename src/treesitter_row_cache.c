#include "base/tls.h"
#include "treesitter_row_cache.h"

#include <string.h>

#include "treesitter_parse_cache.h"
#include "base/mem.h"
#include "frame_activity.h"

enum { MAX_BUFFER_KEYS = 8 };

static Mutex cache_mutex;
static Once cache_mutex_once = ONCE_INIT;
MEP_TLS_DEFINE(static, bool, background_thread)
#ifdef __TINYC__
#define background_thread (*background_thread_slot())
#endif

static void init_cache_mutex(void) {
    mutex_init(&cache_mutex);
}

Mutex *mep_ts_cache_mutex(void) {
    once_run(&cache_mutex_once, init_cache_mutex);
    return &cache_mutex;
}

bool mep_ts_is_background_thread(void) {
    return background_thread;
}

void mep_ts_row_state_free(MepTsRowState *state) {
    if (state->tree) ts_tree_delete(state->tree);
    str_free(&state->text);
    str_free(&state->fallback_filetype);
    *state = (MepTsRowState){0};
}

bool mep_ts_row_state_matches_text(const MepTsRowState *state, StrView text) {
    return sv_eq(str_view(&state->text), text);
}

bool mep_ts_row_state_matches_fallback(const MepTsRowState *state, StrView filetype, StrView text) {
    return state->fallback_valid && sv_eq(str_view(&state->fallback_filetype), filetype) &&
        mep_ts_row_state_matches_text(state, text);
}

bool mep_ts_row_state_matches_query(const MepTsRowState *state, const TSLanguage *language,
                                    const TSQuery *query) {
    return state->tree && state->language == language && state->query == query;
}

void mep_ts_row_state_save_fallback(MepTsRowState *state, StrView filetype, StrView text) {
    str_set(&state->text, text);
    str_set(&state->fallback_filetype, filetype);
    state->fallback_valid = true;
    if (state->tree) ts_tree_delete(state->tree);
    state->tree = NULL;
}

void mep_ts_row_state_save_tree(MepTsRowState *state, const TSLanguage *language,
                               const TSQuery *query, const TSTree *tree, StrView text) {
    str_set(&state->text, text);
    state->language = language;
    state->query = query;
    if (state->tree) ts_tree_delete(state->tree);
    state->tree = ts_tree_copy(tree);
}

void mep_ts_highlight_rows_free(MepTsHighlightRows *rows) {
    for (size_t i = 0; i < rows->len; ++i) array_free(&rows->items[i]);
    array_free(rows);
}

typedef struct RowOutput {
    MepTsHighlightRows *rows;
    uint32_t first, end;
} RowOutput;

static void append_row_span(void *context, int row, int start, int end, StrView capture) {
    RowOutput *output = context;
    if (row < 0 || (uint32_t)row < output->first || (uint32_t)row >= output->end ||
        (size_t)row >= output->rows->len) return;
    MepTsHighlightSpan span = {row, start, end, capture};
    array_push(&output->rows->items[row], span);
}

static void collect_rows(MepTsHighlightRows *rows, TsResolvedHighlight highlight, TSNode root,
                         StrView text, uint32_t first, uint32_t end) {
    TsRawHighlights raw = ARRAY_INIT;
    RowOutput output = {rows, first, end};
    mep_ts_collect_highlight_window(highlight, root, text, first, end, &raw);
    ts_clip_highlights(&raw, text, append_row_span, &output);
    ts_raw_highlights_free(&raw);
}

static void update_rows(MepTsRowState *state, MepTsHighlightRows *rows, TsResolvedHighlight highlight,
                        const TSTree *tree, StrView text, bool same_query) {
    size_t count = mep_ts_count_lines(text);
    MepTsHighlightRows next = ARRAY_INIT;
    array_resize(&next, count);
    TSNode root = ts_tree_root_node(tree);
    if (!same_query) {
        collect_rows(&next, highlight, root, text, 0, UINT32_MAX);
    } else {
        TSInputEdit edit = mep_ts_compute_edit(str_view(&state->text), text);
        ts_tree_edit(state->tree, &edit);
        MepTsRowRanges changed = mep_ts_changed_rows(state->tree, tree, edit);
        const TSQuery *finder = highlight.markdown ? mep_ts_markdown_inline_finder() : NULL;
        if (finder) mep_ts_expand_query_rows(&changed, finder, root);
        if (mep_ts_merge_rows(&changed, count) > count / 2) {
            collect_rows(&next, highlight, root, text, 0, UINT32_MAX);
        } else {
            for (size_t row = 0; row < count; ++row) {
                size_t previous = mep_ts_previous_row(edit, row, rows->len);
                if (previous == SIZE_MAX) continue;
                next.items[row] = rows->items[previous];
                rows->items[previous] = (MepTsHighlightSpans)ARRAY_INIT;
                for (size_t i = 0; i < next.items[row].len; ++i)
                    next.items[row].items[i].row = (int)row;
            }
            for (size_t i = 0; i < changed.len; ++i) {
                MepTsRowRange range = changed.items[i];
                for (uint32_t row = range.first; row <= range.last; ++row)
                    array_clear(&next.items[row]);
                collect_rows(&next, highlight, root, text, range.first, range.last + 1);
            }
        }
        array_free(&changed);
    }
    mep_ts_highlight_rows_free(rows);
    *rows = next;
}

void mep_ts_highlight_rows_update(MepTsRowState *state, MepTsHighlightRows *rows,
                                  StrView filetype, StrView text, StrView key) {
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    TsResolvedHighlight highlight = mep_ts_resolve_highlight(filetype, true);
    mutex_unlock(mutex);
    if (!highlight.query) {
        if (mep_ts_row_state_matches_fallback(state, filetype, text)) return;
        ++state->generation;
        mep_ts_highlight_rows_free(rows);
        array_resize(rows, mep_ts_count_lines(text));
        mep_ts_row_state_save_fallback(state, filetype, text);
        return;
    }
    state->fallback_valid = false;
    const TSTree *tree = mep_ts_shared_parse(key, highlight.language, text);
    if (!tree) {
        ++state->generation;
        mep_ts_highlight_rows_free(rows);
        return;
    }
    bool same_query = mep_ts_row_state_matches_query(state, highlight.language, highlight.query);
    if (same_query && mep_ts_row_state_matches_text(state, text)) return;
    ++state->generation;
    update_rows(state, rows, highlight, tree, text, same_query);
    mep_ts_row_state_save_tree(state, highlight.language, highlight.query, tree, text);
}

void mep_ts_row_cache_init(MepTsRowCache *cache) {
    strmap_init(&cache->rows, sizeof(void *));
    strmap_init(&cache->in_use, sizeof(bool));
    strmap_init(&cache->last_use, sizeof(uint64_t));
    cache->tick = 0;
}

void mep_ts_row_cache_free(MepTsRowCache *cache, void (*destroy)(void *)) {
    for (size_t i = 0; i < strmap_len(&cache->rows); ++i)
        destroy(*(void **)strmap_value_at(&cache->rows, i));
    strmap_free(&cache->rows);
    strmap_free(&cache->in_use);
    strmap_free(&cache->last_use);
}

void *mep_ts_row_cache_find(const MepTsRowCache *cache, StrView key) {
    void **slot = strmap_get(&cache->rows, key);
    return slot ? *slot : NULL;
}

void *mep_ts_row_cache_get(MepTsRowCache *cache, StrView key, void *(*create)(void)) {
    bool added;
    void **slot = strmap_put(&cache->rows, key, &added);
    if (added) *slot = create();
    return *slot;
}

void mep_ts_row_cache_remove(MepTsRowCache *cache, StrView key, void (*destroy)(void *)) {
    void *row;
    if (strmap_remove(&cache->rows, key, &row)) destroy(row);
}

void mep_ts_row_cache_set_busy(MepTsRowCache *cache, StrView key, bool busy) {
    if (busy) strmap_put(&cache->in_use, key, NULL);
    else strmap_remove(&cache->in_use, key, NULL);
}

bool mep_ts_row_cache_busy(const MepTsRowCache *cache, StrView key) {
    return strmap_has(&cache->in_use, key);
}

void mep_ts_row_cache_touch(MepTsRowCache *cache, StrView key, bool background,
                            void (*forget)(StrView)) {
    if (key.len < 4 || memcmp(key.ptr, "buf:", 4) != 0) return;
    StrMap *last_use = &cache->last_use;
    *(uint64_t *)strmap_put(last_use, key, NULL) = ++cache->tick;
    if (background) return;

    while (strmap_len(last_use) > MAX_BUFFER_KEYS) {
        size_t oldest = 0;
        for (size_t i = 1; i < strmap_len(last_use); ++i) {
            if (*(uint64_t *)strmap_value_at(last_use, i) <
                *(uint64_t *)strmap_value_at(last_use, oldest))
                oldest = i;
        }
        StrView evicted = strmap_key_at(last_use, oldest);
        forget(evicted);
        strmap_remove(last_use, evicted, NULL);
    }
}

static MepTsRowCache shared_rows;
static Once shared_rows_once = ONCE_INIT;

static void *create_cached_rows(void) {
    return xcalloc(1, sizeof(MepTsCachedRows));
}

static void destroy_cached_rows(void *value) {
    MepTsCachedRows *entry = value;
    mep_ts_highlight_rows_free(&entry->rows);
    mep_ts_row_state_free(&entry->state);
    free(entry);
}

static void free_shared_rows(void) {
    mep_ts_row_cache_free(&shared_rows, destroy_cached_rows);
}

static void init_shared_rows(void) {
    mep_ts_row_cache_init(&shared_rows);
    atexit(free_shared_rows);
}

void mep_ts_shared_row_cache_init(void) {
    once_run(&shared_rows_once, init_shared_rows);
}

static void forget_cached_rows(StrView key) {
    if (mep_ts_row_cache_busy(&shared_rows, key)) return;
    mep_ts_shared_parse_forget(key);
    mep_ts_row_cache_remove(&shared_rows, key, destroy_cached_rows);
}

MepTsCachedRows *mep_ts_cached_rows_find(StrView key) {
    mep_ts_shared_row_cache_init();
    return mep_ts_row_cache_find(&shared_rows, key);
}

MepTsCachedRows *mep_ts_cached_rows_update(StrView filetype, StrView text, StrView key) {
    if (!key.len) key = filetype;
    mep_ts_shared_row_cache_init();
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    mep_ts_row_cache_touch(&shared_rows, key, mep_ts_is_background_thread(), forget_cached_rows);
    MepTsCachedRows *entry = mep_ts_row_cache_get(&shared_rows, key, create_cached_rows);
    mutex_unlock(mutex);
    mep_ts_highlight_rows_update(&entry->state, &entry->rows, filetype, text, key);
    return entry;
}

const MepTsHighlightRows *mep_ts_highlight_rows(StrView filetype, StrView text, StrView key) {
    return &mep_ts_cached_rows_update(filetype, text, key)->rows;
}

void mep_ts_highlight_rows_set_busy(StrView key, bool busy) {
    mep_ts_shared_row_cache_init();
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    mep_ts_row_cache_set_busy(&shared_rows, key, busy);
    mutex_unlock(mutex);
}

uint64_t mep_ts_highlight_rows_generation(StrView key) {
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    MepTsCachedRows *entry = mep_ts_cached_rows_find(key);
    uint64_t generation = entry ? entry->state.generation : 0;
    mutex_unlock(mutex);
    return generation;
}

void mep_ts_highlight_forget(StrView key) {
    mep_ts_shared_row_cache_init();
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    forget_cached_rows(key);
    mutex_unlock(mutex);
}

void mep_ts_async_schedule_init(MepTsAsyncSchedule *schedule) {
    *schedule = (MepTsAsyncSchedule){0};
    strmap_init(&schedule->cost_ms, sizeof(double));
    // Disjoint from ordinary row-cache generation counters.
    schedule->generation = UINT64_C(1) << 40;
}

void mep_ts_async_job_free(MepTsAsyncJob *job) {
    str_free(&job->filetype);
    str_free(&job->key);
    str_free(&job->text);
}

void mep_ts_async_schedule_free(MepTsAsyncSchedule *schedule) {
    mep_ts_async_job_free(&schedule->pending);
    str_free(&schedule->busy_key);
    strmap_free(&schedule->cost_ms);
}

void mep_ts_async_schedule_request(MepTsAsyncSchedule *schedule, StrView filetype, StrView key, StrView text) {
    str_set(&schedule->pending.filetype, filetype);
    str_set(&schedule->pending.key, key);
    str_set(&schedule->pending.text, text);
    schedule->has_job = true;
}

MepTsAsyncJob mep_ts_async_schedule_take(MepTsAsyncSchedule *schedule) {
    MepTsAsyncJob job = schedule->pending;
    schedule->pending = (MepTsAsyncJob){0};
    schedule->has_job = false;
    str_set(&schedule->busy_key, str_view(&job.key));
    schedule->busy = true;
    return job;
}

bool mep_ts_async_schedule_owns(const MepTsAsyncSchedule *schedule, StrView key) {
    return (schedule->busy && sv_eq(str_view(&schedule->busy_key), key)) ||
        (schedule->has_job && sv_eq(str_view(&schedule->pending.key), key));
}

bool mep_ts_async_schedule_slow(const MepTsAsyncSchedule *schedule, StrView key) {
    const double *cost = strmap_get(&schedule->cost_ms, key);
    return cost && *cost > 8.0;  // Half a 60 Hz frame.
}

// A document not highlighted yet has no measured cost. The first pass over a
// large one holds the window for up to half a second (60,000 lines), so it
// goes to the worker: its text is drawn plain until the colours arrive.
static bool first_pass_slow(const MepTsAsyncSchedule *schedule, StrView key, StrView text) {
    enum { FIRST_PASS_BYTES = 128 * 1024 };  // About 30 ms.
    return text.len > FIRST_PASS_BYTES && !strmap_has(&schedule->cost_ms, key);
}

void mep_ts_async_schedule_measure(MepTsAsyncSchedule *schedule, StrView key, double ms) {
    *(double *)strmap_put(&schedule->cost_ms, key, NULL) = ms;
}

uint64_t mep_ts_async_schedule_finish(MepTsAsyncSchedule *schedule) {
    schedule->busy = false;
    return ++schedule->generation;
}

void mep_ts_async_worker_init(MepTsAsyncWorker *worker,
                              void (*run_job)(void *, MepTsAsyncJob *),
                              void (*destroy_rows)(void *), void *context) {
    *worker = (MepTsAsyncWorker){0};
    mutex_init(&worker->mutex);
    cond_init(&worker->ready);
    mep_ts_async_schedule_init(&worker->schedule);
    strmap_init(&worker->results, sizeof(MepTsAsyncResult));
    worker->destroy_rows = destroy_rows;
    worker->run_job = run_job;
    worker->context = context;
}

static void free_async_result(MepTsAsyncWorker *worker, MepTsAsyncResult *result) {
    str_free(&result->text);
    if (result->rows) worker->destroy_rows(result->rows);
}

void mep_ts_async_worker_free(MepTsAsyncWorker *worker) {
    mutex_lock(&worker->mutex);
    worker->stop = true;
    cond_broadcast(&worker->ready);
    mutex_unlock(&worker->mutex);
    thread_join(&worker->thread);
    mep_ts_async_schedule_free(&worker->schedule);
    for (size_t i = 0; i < strmap_len(&worker->results); ++i)
        free_async_result(worker, strmap_value_at(&worker->results, i));
    strmap_free(&worker->results);
    cond_destroy(&worker->ready);
    mutex_destroy(&worker->mutex);
}

#if !defined(__EMSCRIPTEN__)
static void run_async_worker(void *context) {
    MepTsAsyncWorker *worker = context;
    background_thread = true;
    mutex_lock(&worker->mutex);
    while (!worker->stop) {
        if (!worker->schedule.has_job) {
            cond_wait(&worker->ready, &worker->mutex);
            continue;
        }
        MepTsAsyncJob job = mep_ts_async_schedule_take(&worker->schedule);
        mutex_unlock(&worker->mutex);
        worker->run_job(worker->context, &job);
        mep_ts_async_job_free(&job);
        mutex_lock(&worker->mutex);
    }
    mutex_unlock(&worker->mutex);
}
#endif

bool mep_ts_async_worker_request(MepTsAsyncWorker *worker, StrView filetype, StrView key, StrView text) {
#if defined(__EMSCRIPTEN__)
    (void)worker;
    (void)filetype;
    (void)key;
    (void)text;
    return false;
#else
    if (!worker->thread.started && !thread_start(&worker->thread, run_async_worker, worker)) return false;
    mep_ts_async_schedule_request(&worker->schedule, filetype, key, text);
    cond_signal(&worker->ready);
    return true;
#endif
}

size_t mep_ts_count_lines(StrView text) {
    size_t lines = 1;
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') ++lines;
    return lines;
}

void mep_ts_async_worker_publish(MepTsAsyncWorker *worker, StrView key, Str *text, void *rows) {
    MepTsAsyncResult *result = strmap_put(&worker->results, key, NULL);
    if (result->rows) worker->destroy_rows(result->rows);
    str_free(&result->text);
    result->text = *text;
    *text = (Str){0};
    result->lines = mep_ts_count_lines(str_view(&result->text));
    result->generation = mep_ts_async_schedule_finish(&worker->schedule);
    result->rows = rows;
    if (strmap_len(&worker->results) > MAX_BUFFER_KEYS) {
        size_t oldest = 0;
        for (size_t i = 1; i < strmap_len(&worker->results); ++i) {
            const MepTsAsyncResult *candidate = strmap_value_at(&worker->results, i);
            const MepTsAsyncResult *current = strmap_value_at(&worker->results, oldest);
            if (candidate->generation < current->generation) oldest = i;
        }
        free_async_result(worker, strmap_value_at(&worker->results, oldest));
        strmap_remove(&worker->results, strmap_key_at(&worker->results, oldest), NULL);
    }
    worker->result_waiting = true;
}

const MepTsAsyncResult *mep_ts_async_worker_result(const MepTsAsyncWorker *worker, StrView key) {
    return strmap_get(&worker->results, key);
}

bool mep_ts_async_worker_take_notification(MepTsAsyncWorker *worker) {
    bool waiting = worker->result_waiting;
    worker->result_waiting = false;
    return waiting;
}

typedef struct RowsSnapshot {
    AtomicInt references;
    MepTsHighlightRows rows;
} RowsSnapshot;

static void release_snapshot(void *value) {
    RowsSnapshot *snapshot = value;
    if (atomic_int_add(&snapshot->references, -1) == 1) {
        mep_ts_highlight_rows_free(&snapshot->rows);
        free(snapshot);
    }
}

static RowsSnapshot *copy_rows(const MepTsHighlightRows *source) {
    RowsSnapshot *snapshot = xcalloc(1, sizeof(*snapshot));
    atomic_int_store(&snapshot->references, 1);
    array_resize(&snapshot->rows, source->len);
    for (size_t row = 0; row < source->len; ++row) {
        const MepTsHighlightSpans *from = &source->items[row];
        if (!from->len) continue;
        MepTsHighlightSpans *to = &snapshot->rows.items[row];
        array_resize(to, from->len);
        memcpy(to->items, from->items, from->len * sizeof(*from->items));
    }
    return snapshot;
}

static MepTsAsyncWorker highlighter;
static Once highlighter_once = ONCE_INIT;

static double elapsed_ms(int64_t start) {
    return (double)(time_monotonic_ns() - start) / 1000000.0;
}

static void highlight_job(void *context, MepTsAsyncJob *job) {
    MepTsAsyncWorker *worker = context;
    StrView key = str_view(&job->key);
    int64_t start = time_monotonic_ns();
    mep_ts_highlight_rows_set_busy(key, true);
    uint64_t before = mep_ts_highlight_rows_generation(key);
    MepTsCachedRows *entry = mep_ts_cached_rows_update(str_view(&job->filetype), str_view(&job->text), key);
    uint64_t generation = entry->state.generation;
    RowsSnapshot *snapshot = copy_rows(&entry->rows);
    mep_ts_highlight_rows_set_busy(key, false);
    double ms = elapsed_ms(start);

    mutex_lock(&worker->mutex);
    if (generation != before) mep_ts_async_schedule_measure(&worker->schedule, key, ms);
    mep_ts_async_worker_publish(worker, key, &job->text, snapshot);
    mutex_unlock(&worker->mutex);
    activity_note();
    activity_wake_main_loop();
}

static void free_highlighter(void) {
    mep_ts_async_worker_free(&highlighter);
}

static void init_highlighter(void) {
    mep_ts_shared_parse_cache_init();
    mep_ts_shared_row_cache_init();
    mep_ts_async_worker_init(&highlighter, highlight_job, release_snapshot, &highlighter);
    atexit(free_highlighter);
}

#if !defined(__EMSCRIPTEN__)
static MepTsRowsAnswer snapshot_answer(const MepTsAsyncResult *done, bool pending) {
    RowsSnapshot *snapshot = done->rows;
    atomic_int_add(&snapshot->references, 1);
    return (MepTsRowsAnswer){&snapshot->rows, done->generation, pending, snapshot};
}
#endif

static MepTsRowsAnswer highlight_now(StrView filetype, StrView text, StrView key) {
    int64_t start = time_monotonic_ns();
    uint64_t before = mep_ts_highlight_rows_generation(key);
    MepTsCachedRows *entry = mep_ts_cached_rows_update(filetype, text, key);
    uint64_t generation = entry->state.generation;
    double ms = elapsed_ms(start);
    if (before && generation != before) {
        mutex_lock(&highlighter.mutex);
        mep_ts_async_schedule_measure(&highlighter.schedule, key, ms);
        mutex_unlock(&highlighter.mutex);
    }
    return (MepTsRowsAnswer){&entry->rows, generation, false, NULL};
}

MepTsRowsAnswer mep_ts_highlight_rows_maybe_async(StrView filetype, StrView text, StrView key) {
    if (!key.len) key = filetype;
    once_run(&highlighter_once, init_highlighter);
#if !defined(__EMSCRIPTEN__)
    mutex_lock(&highlighter.mutex);
    bool owned = mep_ts_async_schedule_owns(&highlighter.schedule, key);
    if (owned || mep_ts_async_schedule_slow(&highlighter.schedule, key) ||
        first_pass_slow(&highlighter.schedule, key, text)) {
        const MepTsAsyncResult *done = mep_ts_async_worker_result(&highlighter, key);
        MepTsRowsAnswer answer = {.pending = true};
        if (done && sv_eq(str_view(&done->text), text)) {
            answer = snapshot_answer(done, false);
        } else {
            if (!owned) {
                Mutex *row_mutex = mep_ts_cache_mutex();
                mutex_lock(row_mutex);
                MepTsCachedRows *entry = mep_ts_cached_rows_find(key);
                if (entry && entry->state.generation && mep_ts_row_state_matches_text(&entry->state, text))
                    answer = (MepTsRowsAnswer){&entry->rows, entry->state.generation, false, NULL};
                mutex_unlock(row_mutex);
            }
            if (answer.pending) {
                if (!mep_ts_async_worker_request(&highlighter, filetype, key, text)) {
                    mutex_unlock(&highlighter.mutex);
                    return highlight_now(filetype, text, key);
                }
                if (done && done->lines == mep_ts_count_lines(text)) answer = snapshot_answer(done, true);
            }
        }
        mutex_unlock(&highlighter.mutex);
        return answer;
    }
    mutex_unlock(&highlighter.mutex);
#endif
    return highlight_now(filetype, text, key);
}

void mep_ts_rows_answer_free(MepTsRowsAnswer *answer) {
    if (answer->snapshot) release_snapshot(answer->snapshot);
    *answer = (MepTsRowsAnswer){0};
}

bool mep_ts_async_result_waiting(void) {
    once_run(&highlighter_once, init_highlighter);
    mutex_lock(&highlighter.mutex);
    bool waiting = mep_ts_async_worker_take_notification(&highlighter);
    mutex_unlock(&highlighter.mutex);
    return waiting;
}
