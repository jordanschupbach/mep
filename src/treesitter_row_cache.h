#ifndef MEP_TREESITTER_ROW_CACHE_H
#define MEP_TREESITTER_ROW_CACHE_H

#include "base/map.h"
#include "base/thread.h"
#include "treesitter_edit.h"
#include "treesitter_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(MepTsHighlightSpans) MepTsHighlightRows;

/* Owns a snapshot independent of the shared incremental parse cache. */
typedef struct MepTsRowState {
    Str text;
    TSTree *tree;
    const TSLanguage *language;
    const TSQuery *query;
    Str fallback_filetype;
    bool fallback_valid;
    uint64_t generation;
} MepTsRowState;

void mep_ts_row_state_free(MepTsRowState *state);
bool mep_ts_row_state_matches_text(const MepTsRowState *state, StrView text);
bool mep_ts_row_state_matches_fallback(const MepTsRowState *state, StrView filetype, StrView text);
bool mep_ts_row_state_matches_query(const MepTsRowState *state, const TSLanguage *language,
                                    const TSQuery *query);
void mep_ts_row_state_save_fallback(MepTsRowState *state, StrView filetype, StrView text);
void mep_ts_row_state_save_tree(MepTsRowState *state, const TSLanguage *language,
                               const TSQuery *query, const TSTree *tree, StrView text);

void mep_ts_highlight_rows_update(MepTsRowState *state, MepTsHighlightRows *rows,
                                  StrView filetype, StrView text, StrView key);
void mep_ts_highlight_rows_free(MepTsHighlightRows *rows);
/* Incremental spans in painting order, grouped by row and borrowed until key update or eviction. */
const MepTsHighlightRows *mep_ts_highlight_rows(StrView filetype, StrView text, StrView key);

typedef struct MepTsCachedRows {
    MepTsRowState state;
    MepTsHighlightRows rows;
} MepTsCachedRows;

void mep_ts_shared_row_cache_init(void);
MepTsCachedRows *mep_ts_cached_rows_update(StrView filetype, StrView text, StrView key);
/* Requires the shared cache mutex. */
MepTsCachedRows *mep_ts_cached_rows_find(StrView key);
void mep_ts_highlight_rows_set_busy(StrView key, bool busy);
uint64_t mep_ts_highlight_rows_generation(StrView key);
void mep_ts_highlight_forget(StrView key);

typedef struct MepTsRowCache {
    StrMap rows;
    StrMap in_use;
    StrMap last_use;
    uint64_t tick;
} MepTsRowCache;

/* Shared by the editor thread and the background highlight worker. */
Mutex *mep_ts_cache_mutex(void);
bool mep_ts_is_background_thread(void);

/* The caller serializes registry access and keeps borrowed rows alive. */
void mep_ts_row_cache_init(MepTsRowCache *cache);
void mep_ts_row_cache_free(MepTsRowCache *cache, void (*destroy)(void *));
void *mep_ts_row_cache_find(const MepTsRowCache *cache, StrView key);
void *mep_ts_row_cache_get(MepTsRowCache *cache, StrView key, void *(*create)(void));
void mep_ts_row_cache_remove(MepTsRowCache *cache, StrView key, void (*destroy)(void *));
void mep_ts_row_cache_set_busy(MepTsRowCache *cache, StrView key, bool busy);
bool mep_ts_row_cache_busy(const MepTsRowCache *cache, StrView key);
void mep_ts_row_cache_touch(MepTsRowCache *cache, StrView key, bool background,
                            void (*forget)(StrView));

typedef struct MepTsAsyncJob {
    Str filetype;
    Str key;
    Str text;
} MepTsAsyncJob;

typedef struct MepTsAsyncSchedule {
    StrMap cost_ms;
    MepTsAsyncJob pending;
    bool has_job;
    Str busy_key;
    bool busy;
    uint64_t generation;
} MepTsAsyncSchedule;

/* The worker and caller serialize access with the scheduler lock. */
void mep_ts_async_schedule_init(MepTsAsyncSchedule *schedule);
void mep_ts_async_schedule_free(MepTsAsyncSchedule *schedule);
void mep_ts_async_schedule_request(MepTsAsyncSchedule *schedule, StrView filetype, StrView key, StrView text);
MepTsAsyncJob mep_ts_async_schedule_take(MepTsAsyncSchedule *schedule);
void mep_ts_async_job_free(MepTsAsyncJob *job);
bool mep_ts_async_schedule_owns(const MepTsAsyncSchedule *schedule, StrView key);
bool mep_ts_async_schedule_slow(const MepTsAsyncSchedule *schedule, StrView key);
void mep_ts_async_schedule_measure(MepTsAsyncSchedule *schedule, StrView key, double ms);
uint64_t mep_ts_async_schedule_finish(MepTsAsyncSchedule *schedule);

typedef struct MepTsAsyncResult {
    Str text;
    size_t lines;
    uint64_t generation;
    void *rows;
} MepTsAsyncResult;

typedef struct MepTsAsyncWorker {
    Mutex mutex;
    Cond ready;
    Thread thread;
    bool stop;
    bool result_waiting;
    MepTsAsyncSchedule schedule;
    StrMap results;
    void (*destroy_rows)(void *);
    void (*run_job)(void *context, MepTsAsyncJob *job);
    void *context;
} MepTsAsyncWorker;

void mep_ts_async_worker_init(MepTsAsyncWorker *worker,
                              void (*run_job)(void *, MepTsAsyncJob *),
                              void (*destroy_rows)(void *), void *context);
void mep_ts_async_worker_free(MepTsAsyncWorker *worker);
/* Call with the worker mutex held. A failed start leaves the queue available for retry. */
bool mep_ts_async_worker_request(MepTsAsyncWorker *worker, StrView filetype, StrView key, StrView text);

/* Result access requires the worker mutex. Publish takes ownership of text and rows. */
void mep_ts_async_worker_publish(MepTsAsyncWorker *worker, StrView key, Str *text, void *rows);
const MepTsAsyncResult *mep_ts_async_worker_result(const MepTsAsyncWorker *worker, StrView key);
bool mep_ts_async_worker_take_notification(MepTsAsyncWorker *worker);
size_t mep_ts_count_lines(StrView text);

typedef struct MepTsRowsAnswer {
    const MepTsHighlightRows *rows;
    uint64_t generation;
    bool pending;
    void *snapshot;
} MepTsRowsAnswer;

/* Synchronous rows are borrowed. Release each answer after reading its rows. */
MepTsRowsAnswer mep_ts_highlight_rows_maybe_async(StrView filetype, StrView text, StrView key);
void mep_ts_rows_answer_free(MepTsRowsAnswer *answer);
bool mep_ts_async_result_waiting(void);

#ifdef __cplusplus
}
#endif
#endif
