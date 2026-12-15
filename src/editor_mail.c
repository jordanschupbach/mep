#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "editor_mail.h"

#include "editor_state.h"
#include "editor_buffer_core.h"
#include "editor_layout_state.h"
#include "html_doc.h"
#include "job.h"
#include "mail_crypto.h"
#include "mail_imap.h"
#include "mail_ui_core.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct EditorMailJobResult {
    AtomicInt refs;
    void *payload;
    void (*destroy)(void *);
};

EditorMailJobResult *editor_mail_job_result_new(void *payload, void (*destroy)(void *)) {
    EditorMailJobResult *result = xcalloc(1, sizeof(*result));
    atomic_int_store(&result->refs, 1);
    result->payload = payload;
    result->destroy = destroy;
    return result;
}

EditorMailJobResult *editor_mail_job_result_ref(EditorMailJobResult *result) {
    if (result) atomic_int_add(&result->refs, 1);
    return result;
}

void editor_mail_job_result_unref(EditorMailJobResult *result) {
    if (!result || atomic_int_add(&result->refs, -1) != 1) return;
    result->destroy(result->payload);
    free(result);
}

void *editor_mail_job_result_payload(const EditorMailJobResult *result) {
    return result->payload;
}

static void free_message_result(void *payload) {
    EditorMailMessageResult *result = payload;
    str_free(&result->error);
    mail_message_free(&result->message);
    free(result);
}

EditorMailJobResult *editor_mail_message_result_new(void) {
    EditorMailMessageResult *result = xcalloc(1, sizeof(*result));
    mail_message_init(&result->message);
    return editor_mail_job_result_new(result, free_message_result);
}

void editor_mail_message_fetch(EditorMailMessageResult *result, const MailLogin *login, StrView mailbox,
                               uint32_t uid, StrView cache_key, bool reject_empty, const MailCancel *cancel) {
    Str raw = STR_INIT;
    if (mail_fetch_message(login, mailbox, uid, &raw, &result->error, cancel)) {
        if (reject_empty && !raw.len) {
            str_set(&result->error, SV_LIT("the message is gone (moved or deleted elsewhere?)"));
        } else {
            mail_parse_message(str_view(&raw), &result->message);
            if (raw.len) mail_save_cached_message(cache_key, str_view(&result->message.message_id), str_view(&raw));
        }
    }
    str_free(&raw);
}

static void free_prefetch_result(void *payload) {
    EditorMailPrefetchResult *result = payload;
    for (size_t i = 0; i < result->len; ++i) {
        str_free(&result->items[i].key);
        mail_message_free(&result->items[i].message);
    }
    free(result->items);
    str_free(&result->error);
    array_free(&result->uids);
    strlist_free(&result->keys);
    str_free(&result->mailbox);
    str_free(&result->prefix);
    free(result);
}

EditorMailJobResult *editor_mail_prefetch_result_new(void) {
    return editor_mail_job_result_new(xcalloc(1, sizeof(EditorMailPrefetchResult)), free_prefetch_result);
}

void editor_mail_prefetch_fetch(EditorMailPrefetchResult *result, const MailLogin *login, StrView mailbox,
                               const uint32_t *uids, size_t count, StrView key_prefix, const MailCancel *cancel) {
    MailUidBodyList bodies = {0};
    if (mail_peek_messages(login, mailbox, uids, count, &bodies, &result->error, cancel)) {
        result->items = xcalloc(bodies.len, sizeof(*result->items));
        result->len = bodies.len;
        for (size_t i = 0; i < bodies.len; ++i) {
            const MailUidBody *body = &bodies.items[i];
            EditorMailPrefetched *item = &result->items[i];
            str_set(&item->key, key_prefix);
            str_appendf(&item->key, "%" PRIu32, body->uid);
            mail_message_init(&item->message);
            mail_parse_message(str_view(&body->raw), &item->message);
            mail_save_cached_message(str_view(&item->key), str_view(&item->message.message_id), str_view(&body->raw));
        }
    }
    mail_uid_body_list_free(&bodies);
}

enum { MAIL_CACHE_MAX = 40 };

typedef struct EditorMailCache {
    ARRAY(EditorMailPrefetched) messages; // Most recently used first.
    StrMap pending;
} EditorMailCache;

static EditorMailCache *ensure_cache(EditorState *editor) {
    if (!editor->mail_cache_) {
        editor->mail_cache_ = xcalloc(1, sizeof(*editor->mail_cache_));
        strmap_init(&editor->mail_cache_->pending, sizeof(bool));
    }
    return editor->mail_cache_;
}

static size_t cache_index(const EditorMailCache *cache, StrView key) {
    if (cache) {
        for (size_t i = 0; i < cache->messages.len; ++i)
            if (sv_eq(str_view(&cache->messages.items[i].key), key)) return i;
    }
    return SIZE_MAX;
}

static void cache_remove(EditorMailCache *cache, size_t index) {
    EditorMailPrefetched *entry = &cache->messages.items[index];
    str_free(&entry->key);
    mail_message_free(&entry->message);
    array_remove(&cache->messages, index);
}

void editor_mail_cache_free(EditorState *editor) {
    EditorMailCache *cache = editor->mail_cache_;
    if (!cache) return;
    while (cache->messages.len) cache_remove(cache, cache->messages.len - 1);
    array_free(&cache->messages);
    strmap_free(&cache->pending);
    free(cache);
    editor->mail_cache_ = NULL;
}

bool editor_mail_cache_has(const EditorState *editor, StrView key) {
    return cache_index(editor->mail_cache_, key) != SIZE_MAX;
}

const MailMessage *editor_mail_cache_get(EditorState *editor, StrView key) {
    EditorMailCache *cache = editor->mail_cache_;
    const size_t index = cache_index(cache, key);
    if (index == SIZE_MAX) return NULL;
    if (index) {
        const EditorMailPrefetched entry = cache->messages.items[index];
        array_remove(&cache->messages, index);
        array_insert(&cache->messages, 0, entry);
    }
    return &cache->messages.items[0].message;
}

void editor_mail_cache_store(EditorState *editor, StrView key, MailMessage *message) {
    EditorMailCache *cache = ensure_cache(editor);
    const size_t index = cache_index(cache, key);
    const EditorMailPrefetched entry = {str_from(key), *message};
    mail_message_init(message);
    if (index != SIZE_MAX) cache_remove(cache, index);
    else if (cache->messages.len == MAIL_CACHE_MAX) cache_remove(cache, MAIL_CACHE_MAX - 1);
    array_insert(&cache->messages, 0, entry);
}

const MailMessage *editor_mail_cache_load(EditorState *editor, StrView key, StrView message_id) {
    Str raw = STR_INIT;
    if (!mail_load_cached_message(key, message_id, &raw)) {
        str_free(&raw);
        return NULL;
    }
    MailMessage message;
    mail_message_init(&message);
    mail_parse_message(str_view(&raw), &message);
    str_free(&raw);
    editor_mail_cache_store(editor, key, &message);
    return &editor->mail_cache_->messages.items[0].message;
}

bool editor_mail_prefetch_pending(const EditorState *editor, StrView key) {
    return editor->mail_cache_ && strmap_has(&editor->mail_cache_->pending, key);
}

void editor_mail_prefetch_set_pending(EditorState *editor, StrView key, bool pending) {
    if (pending) *(bool *)strmap_put(&ensure_cache(editor)->pending, key, NULL) = true;
    else if (editor->mail_cache_) strmap_remove(&editor->mail_cache_->pending, key, NULL);
}

static void free_mail_list(MailListState *list) {
    str_free(&list->mailbox);
    str_free(&list->search);
    mail_summary_list_free(&list->msgs);
    intmap_free(&list->removed_uids);
}

void editor_mail_list_reset(MailListState *list, StrView mailbox, StrView search) {
    const Str name = str_from(mailbox);
    const Str query = str_from(search);
    free_mail_list(list);
    *list = (MailListState){.mailbox = name, .search = query};
}

static int newest_first(const void *left, const void *right) {
    const MailSummary *a = left, *b = right;
    return (a->uid < b->uid) - (a->uid > b->uid);
}

static void sort_mail_list(MailSummaryList *list) {
    if (list->len > 1) qsort(list->items, list->len, sizeof(*list->items), newest_first);
}

uint32_t editor_mail_list_min_seq(const MailListState *list) {
    uint32_t min_seq = 0;
    for (size_t i = 0; i < list->msgs.len; ++i) {
        const uint32_t seq = list->msgs.items[i].seq;
        if (min_seq == 0 || (seq > 0 && seq < min_seq)) min_seq = seq;
    }
    return min_seq;
}

bool editor_mail_list_load_snapshot(MailListState *list, StrView key) {
    if (!mail_load_list_snapshot(key, &list->msgs, &list->exists) || !list->msgs.len) {
        mail_summary_list_free(&list->msgs);
        return false;
    }
    sort_mail_list(&list->msgs);
    list->min_seq = editor_mail_list_min_seq(list);
    list->loaded = true;
    list->from_snapshot = true;
    return true;
}

int editor_mail_list_index(const MailListState *list, uint32_t uid) {
    for (size_t i = 0; i < list->msgs.len; ++i)
        if (list->msgs.items[i].uid == uid) return (int)i;
    return -1;
}

void editor_mail_list_replace(MailListState *list, MailSummaryList *messages) {
    mail_summary_list_free(&list->msgs);
    list->msgs = *messages;
    *messages = (MailSummaryList){0};
    sort_mail_list(&list->msgs);
}

void editor_mail_list_append(MailListState *list, MailSummaryList *messages) {
    for (size_t i = 0; i < messages->len; ++i) {
        MailSummary *message = &messages->items[i];
        if (editor_mail_list_index(list, message->uid) < 0) {
            array_push(&list->msgs, *message);
            mail_summary_init(message);
        }
    }
    mail_summary_list_free(messages);
    sort_mail_list(&list->msgs);
}

void editor_mail_list_filter_removed(MailListState *list) {
    if (!intmap_len(&list->removed_uids)) return;
    size_t kept = 0;
    for (size_t i = 0; i < list->msgs.len; ++i) {
        MailSummary *message = &list->msgs.items[i];
        if (intmap_has(&list->removed_uids, message->uid)) mail_summary_free(message);
        else list->msgs.items[kept++] = *message;
    }
    list->msgs.len = kept;
}

static MailSummary take_removed_summary(MailListState *list, size_t index) {
    const MailSummary message = list->msgs.items[index];
    if (!list->removed_uids.core.value_size) intmap_init(&list->removed_uids, sizeof(bool));
    *(bool *)intmap_put(&list->removed_uids, message.uid, NULL) = true;
    array_remove(&list->msgs, index);
    return message;
}

void editor_mail_list_erase(MailListState *list, size_t index) {
    MailSummary message = take_removed_summary(list, index);
    mail_summary_free(&message);
}

void editor_mail_list_restore(MailListState *list, MailSummaryList *messages) {
    for (size_t i = 0; i < messages->len; ++i)
        intmap_remove(&list->removed_uids, messages->items[i].uid, NULL);
    editor_mail_list_append(list, messages);
}

void editor_mail_session_init(MailSessionCore *session) {
    *session = (MailSessionCore){
        .buffer_id = -1,
        .view = MAIL_VIEW_LIST,
        .msg_html = true,
    };
    mail_message_init(&session->msg);
}

void editor_mail_session_cancel_jobs(MailSessionCore *session) {
    for (size_t i = 0; i < session->jobs.len; ++i) job_manager_kill(session->jobs.items[i]);
    array_free(&session->jobs);
}

void editor_mail_session_track_job(MailSessionCore *session, int job) {
    array_push(&session->jobs, job);
}

void editor_mail_session_finish_job(MailSessionCore *session, int job) {
    size_t kept = 0;
    for (size_t i = 0; i < session->jobs.len; ++i)
        if (session->jobs.items[i] != job) session->jobs.items[kept++] = session->jobs.items[i];
    session->jobs.len = kept;
}

MailSessionCore *editor_mail_session_find(const EditorState *editor, int buffer_id) {
    MailSessionCore **entry = intmap_get(&editor->mail_sessions_, (uint64_t)buffer_id);
    return entry ? *entry : NULL;
}

MailSessionCore *editor_mail_session_open(EditorState *editor, int buffer_id, int account) {
    IntMap *sessions = &editor->mail_sessions_;
    if (!sessions->core.value_size) intmap_init(sessions, sizeof(MailSessionCore *));
    MailSessionCore **entry = intmap_put(sessions, (uint64_t)buffer_id, NULL);
    if (!*entry) {
        MailSessionCore *session = xmalloc(sizeof(*session));
        editor_mail_session_init(session);
        session->buffer_id = buffer_id;
        session->account = account >= 0 ? account : 0;
        *entry = session;
    }
    return *entry;
}

bool editor_mail_session_close(EditorState *editor, int buffer_id) {
    MailSessionCore *session = NULL;
    if (!intmap_remove(&editor->mail_sessions_, (uint64_t)buffer_id, &session)) return false;
    editor_mail_session_free(session);
    free(session);
    return true;
}

MailSessionCore *editor_mail_session_at(const EditorState *editor, size_t index, int *buffer_id) {
    const IntMap *sessions = &editor->mail_sessions_;
    if (index >= intmap_len(sessions)) return NULL;
    if (buffer_id) *buffer_id = (int)intmap_key_at(sessions, index);
    return *(MailSessionCore **)intmap_value_at(sessions, index);
}

size_t editor_mail_session_count(const EditorState *editor) {
    return intmap_len(&editor->mail_sessions_);
}

void editor_mail_sessions_free(EditorState *editor) {
    const size_t count = editor_mail_session_count(editor);
    for (size_t i = 0; i < count; ++i) {
        MailSessionCore *session = editor_mail_session_at(editor, i, NULL);
        editor_mail_session_free(session);
        free(session);
    }
    intmap_free(&editor->mail_sessions_);
}

void editor_mail_rows_add(MailPaneRows *rows, MailRowKind kind, int account, int index, StrView path) {
    array_push(rows, ((MailPaneRow){kind, account, index, str_from(path)}));
}

void editor_mail_rows_free(MailPaneRows *rows) {
    for (size_t i = 0; i < rows->len; ++i) str_free(&rows->items[i].path);
    array_free(rows);
}

void editor_mail_session_take_rows(MailSessionCore *session, MailPaneRows *rows) {
    editor_mail_rows_free(&session->rows);
    session->rows = *rows;
    *rows = (MailPaneRows){0};
}

void editor_mail_session_set_title(MailSessionCore *session, StrView title, StrView rest, StrView status) {
    const size_t width = mail_display_width(title);
    str_free(&session->short_title);
    session->short_title = mail_fit_width(title, width < 32 ? width : 32);
    str_set(&session->title, title);
    if (rest.len) {
        str_append_cstr(&session->title, "  -  ");
        str_append(&session->title, rest);
    }
    if (status.len) {
        str_append_cstr(&session->title, "  -  ");
        str_append(&session->title, status);
    }
}

void editor_mail_session_display_title(const MailSessionCore *session, bool short_title, Str *out) {
    str_clear(out);
    if (!session) return;
    StrView title = str_view(short_title ? &session->short_title : &session->title);
    str_set(out, SV_LIT("Mail"));
    if (title.len) {
        str_append_cstr(out, ": ");
        str_append(out, title);
    }
}

void editor_mail_session_free(MailSessionCore *session) {
    editor_mail_session_cancel_jobs(session);
    editor_mail_rows_free(&session->rows);
    mail_message_free(&session->msg);
    editor_mail_images_reset(session);
    array_free(&session->pick_uids);
    free_mail_list(&session->list);
    str_free(&session->title);
    str_free(&session->short_title);
    str_free(&session->status);
}

void editor_mail_session_begin_message(MailSessionCore *session, uint32_t uid, int list_row) {
    session->list_row = list_row;
    session->view = MAIL_VIEW_MESSAGE;
    session->pending_d = false;
    session->msg_uid = uid;
    mail_message_free(&session->msg);
    session->msg_loaded = false;
    str_clear(&session->status);
    ++session->generation;
    ++session->loading;
}

void editor_mail_session_show_message(MailSessionCore *session, const MailMessage *message) {
    mail_message_copy(&session->msg, message);
    session->msg_loaded = true;
    if (session->loading > 0) --session->loading;
    ++session->generation;
}

bool editor_mail_session_shows_html(const MailSessionCore *session) {
    return session->view == MAIL_VIEW_MESSAGE && session->msg_loaded && session->msg_html && session->msg.html.len;
}

static void free_list_result(void *payload) {
    EditorMailListResult *result = payload;
    str_free(&result->error);
    mail_summary_list_free(&result->messages);
    free(result);
}

EditorMailJobResult *editor_mail_list_result_new(void) {
    return editor_mail_job_result_new(xcalloc(1, sizeof(EditorMailListResult)), free_list_result);
}

static uint32_t last_page_start(uint32_t exists) {
    return exists > EDITOR_MAIL_PAGE_SIZE ? exists - EDITOR_MAIL_PAGE_SIZE + 1u : 1u;
}

static bool fetch_range(const MailLogin *login, StrView mailbox, uint32_t from, uint32_t to, bool by_uid,
                        MailSummaryList *messages, Str *error, const MailCancel *cancel, MailSelectInfo *selected) {
    Str set = STR_INIT;
    if (to) str_appendf(&set, "%" PRIu32 ":%" PRIu32, from, to);
    else str_appendf(&set, "%" PRIu32 ":*", from);
    const bool fetched = mail_fetch_summaries(login, mailbox, str_view(&set), by_uid, messages, error, cancel, selected);
    str_free(&set);
    return fetched;
}

void editor_mail_fetch_open(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                            StrView count_key, const MailCancel *cancel,
                            void (*guess_failed)(StrView mailbox, StrView reason)) {
    const uint32_t hint = mail_load_mailbox_count(count_key);
    MailSelectInfo *selected = &result->selected;
    MailSummaryList *messages = &result->messages;
    Str *error = &result->error;
    bool done = false;
    if (hint) {
        const uint32_t from = last_page_start(hint);
        Str guess_error = STR_INIT;
        // Reuse the SELECT accompanying the guessed FETCH when possible.
        if (fetch_range(login, mailbox, from, 0, false, messages, &guess_error, cancel, selected) && selected->ok) {
            done = true;
            const uint32_t exists = selected->exists;
            const uint32_t want = last_page_start(exists);
            if (!exists) {
                mail_summary_list_free(messages);
            } else if (from > exists) {
                mail_summary_list_free(messages);
                done = fetch_range(login, mailbox, want, 0, false, messages, error, cancel, NULL);
            } else if (want < from) {
                MailSummaryList more = {0};
                if (fetch_range(login, mailbox, want, from - 1, false, &more, error, cancel, NULL)) {
                    for (size_t i = 0; i < more.len; ++i) {
                        array_push(messages, more.items[i]);
                        mail_summary_init(&more.items[i]);
                    }
                }
                mail_summary_list_free(&more);
            }
        } else if (sv_eq_cstr(str_view(&guess_error), "cancelled")) {
            str_free(error);
            *error = guess_error;
            return;
        } else {
            mail_summary_list_free(messages);
            if (guess_failed) guess_failed(mailbox, str_view(&guess_error));
        }
        str_free(&guess_error);
    }
    if (!done) {
        if (!mail_select_mailbox(login, mailbox, selected, error, cancel)) return;
        if (selected->exists)
            fetch_range(login, mailbox, last_page_start(selected->exists), 0, false, messages, error, cancel, NULL);
    }
    if (!error->len && selected->ok) {
        mail_save_mailbox_count(count_key, selected->exists);
        mail_save_list_snapshot(count_key, messages->items, messages->len, selected->exists);
    }
}

void editor_mail_fetch_refresh(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                               uint32_t min_uid, uint32_t max_uid, const MailCancel *cancel) {
    MailSummaryList *messages = &result->messages;
    if (!fetch_range(login, mailbox, min_uid, 0, true, messages, &result->error, cancel, NULL)) return;
    size_t kept = 0;
    for (size_t i = 0; i < messages->len; ++i) {
        MailSummary *message = &messages->items[i];
        // IMAP can return the newest message for "n:*" even when its UID is below n.
        if (message->uid < min_uid) {
            mail_summary_free(message);
            continue;
        }
        if (message->uid > max_uid && !mail_summary_has_flag(message, SV_LIT("\\Seen"))) ++result->arrived;
        if (message->seq > result->max_seq) result->max_seq = message->seq;
        messages->items[kept++] = *message;
    }
    messages->len = kept;
    Str key = mail_lower(str_view(&login->account.email));
    str_push(&key, '|');
    str_append(&key, mailbox);
    mail_save_list_snapshot(str_view(&key), messages->items, kept, result->max_seq);
    str_free(&key);
}

void editor_mail_fetch_older(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                             uint32_t from, uint32_t to, const MailCancel *cancel) {
    fetch_range(login, mailbox, from, to, false, &result->messages, &result->error, cancel, NULL);
}

static int compare_uid(const void *left, const void *right) {
    const uint32_t a = *(const uint32_t *)left, b = *(const uint32_t *)right;
    return (a > b) - (a < b);
}

void editor_mail_fetch_search(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                              StrView query, const MailCancel *cancel) {
    enum { SEARCH_LIMIT = 200 };
    MailU32List uids = {0};
    if (mail_search_mailbox(login, mailbox, query, &uids, &result->error, cancel) && uids.len) {
        qsort(uids.items, uids.len, sizeof(*uids.items), compare_uid);
        const size_t count = uids.len > SEARCH_LIMIT ? SEARCH_LIMIT : uids.len;
        Str set = mail_imap_set(uids.items + uids.len - count, count);
        mail_fetch_summaries(login, mailbox, str_view(&set), true, &result->messages, &result->error, cancel, NULL);
        str_free(&set);
    }
    array_free(&uids);
}

static void free_folder_result(void *payload) {
    EditorMailFolderResult *result = payload;
    mail_folder_list_free(&result->folders);
    str_free(&result->error);
    free(result);
}

EditorMailJobResult *editor_mail_folder_result_new(void) {
    return editor_mail_job_result_new(xcalloc(1, sizeof(EditorMailFolderResult)), free_folder_result);
}

void editor_mail_fetch_folders(EditorMailFolderResult *result, const MailLogin *login, const MailCancel *cancel) {
    if (!mail_list_folders(login, &result->folders, &result->error, cancel) && !result->error.len)
        str_set(&result->error, SV_LIT("could not list folders"));
}

typedef struct EditorMailFolderEntry {
    MailFolderList list;
    bool stale;
} EditorMailFolderEntry;

typedef struct EditorMailFolders {
    StrMap entries;
} EditorMailFolders;

static const EditorMailFolderEntry *folder_entry(const EditorState *editor, StrView account_id) {
    return editor->mail_folders_ ? strmap_get(&editor->mail_folders_->entries, account_id) : NULL;
}

const MailFolderList *editor_mail_folders_get(const EditorState *editor, StrView account_id) {
    const EditorMailFolderEntry *entry = folder_entry(editor, account_id);
    return entry ? &entry->list : NULL;
}

bool editor_mail_folders_need_refresh(const EditorState *editor, StrView account_id) {
    const EditorMailFolderEntry *entry = folder_entry(editor, account_id);
    return !entry || entry->stale;
}

static void set_folder_entry(EditorState *editor, StrView account_id, MailFolderList *list, bool stale) {
    if (!editor->mail_folders_) {
        editor->mail_folders_ = xcalloc(1, sizeof(*editor->mail_folders_));
        strmap_init(&editor->mail_folders_->entries, sizeof(EditorMailFolderEntry));
    }
    bool added = false;
    EditorMailFolderEntry *entry = strmap_put(&editor->mail_folders_->entries, account_id, &added);
    if (!added) mail_folder_list_free(&entry->list);
    *entry = (EditorMailFolderEntry){*list, stale};
    *list = (MailFolderList){0};
}

void editor_mail_folders_load_snapshot(EditorState *editor, StrView account_id, StrView email, long long now) {
    if (folder_entry(editor, account_id)) return;
    MailFolderList list = {0};
    long long saved_at = 0;
    if (mail_load_folder_snapshot(email, &list, &saved_at))
        set_folder_entry(editor, account_id, &list, (long double)now - (long double)saved_at > 24 * 3600);
    mail_folder_list_free(&list);
}

void editor_mail_folders_store(EditorState *editor, StrView account_id, StrView email, MailFolderList *folders) {
    if (!folders->len) return;
    mail_save_folder_snapshot(email, folders->items, folders->len);
    set_folder_entry(editor, account_id, folders, false);
}

void editor_mail_folders_remove(EditorState *editor, StrView account_id) {
    if (!editor->mail_folders_) return;
    EditorMailFolderEntry entry;
    if (strmap_remove(&editor->mail_folders_->entries, account_id, &entry)) mail_folder_list_free(&entry.list);
}

void editor_mail_folders_free(EditorState *editor) {
    EditorMailFolders *folders = editor->mail_folders_;
    if (!folders) return;
    for (size_t i = 0; i < strmap_len(&folders->entries); ++i) {
        EditorMailFolderEntry *entry = strmap_value_at(&folders->entries, i);
        mail_folder_list_free(&entry->list);
    }
    strmap_free(&folders->entries);
    free(folders);
    editor->mail_folders_ = NULL;
}

const MailFolder *editor_mail_folder_find(const MailFolderList *folders, StrView raw) {
    if (folders) {
        for (size_t i = 0; i < folders->len; ++i)
            if (sv_eq(str_view(&folders->items[i].raw), raw)) return &folders->items[i];
    }
    return NULL;
}

Str editor_mail_folder_resolve(const MailFolderList *folders, StrView name) {
    if (sv_eq_ignore_ascii_case(name, SV_LIT("inbox"))) return str_from(SV_LIT("INBOX"));
    if (folders) {
        // Preserve the last matching spelling when the server lists more than one.
        for (size_t i = folders->len; i > 0; --i) {
            const MailFolder *folder = &folders->items[i - 1];
            if (sv_eq_ignore_ascii_case(str_view(&folder->name), name)) return str_from(str_view(&folder->raw));
        }
    }
    return mail_encode_mailbox_name(name);
}

static void free_draft_context(EditorMailDraftContext *context) {
    str_free(&context->account_id);
    str_free(&context->mailbox);
    strlist_free(&context->temp_files);
}

const EditorMailDraftContext *editor_mail_draft_get(const EditorState *editor, StrView path) {
    return strmap_get(&editor->mail_drafts_, path);
}

static EditorMailDraftContext *ensure_draft_context(EditorState *editor, StrView path) {
    StrMap *drafts = &editor->mail_drafts_;
    if (!drafts->core.value_size) strmap_init(drafts, sizeof(EditorMailDraftContext));
    bool added = false;
    EditorMailDraftContext *context = strmap_put(drafts, path, &added);
    if (added) *context = (EditorMailDraftContext){.return_buffer = -1};
    return context;
}

void editor_mail_draft_record(EditorState *editor, StrView path, StrView account_id, StrView mailbox,
                              uint32_t reply_uid, int return_buffer, StrList *temp_files) {
    EditorMailDraftContext *context = ensure_draft_context(editor, path);
    str_set(&context->account_id, account_id);
    str_set(&context->mailbox, mailbox);
    context->reply_uid = reply_uid;
    context->return_buffer = return_buffer;
    strlist_free(&context->temp_files);
    context->temp_files = *temp_files;
    *temp_files = (StrList){0};
}

void editor_mail_draft_set_return(EditorState *editor, StrView path, int buffer_id) {
    ensure_draft_context(editor, path)->return_buffer = buffer_id;
}

void editor_mail_draft_discard(EditorState *editor, const char *path) {
    fs_remove(path);
    EditorMailDraftContext context;
    if (!strmap_remove(&editor->mail_drafts_, sv_from_cstr(path), &context)) return;
    for (size_t i = 0; i < context.temp_files.len; ++i)
        fs_remove(str_cstr(&context.temp_files.items[i]));
    free_draft_context(&context);
}

void editor_mail_drafts_free(EditorState *editor) {
    StrMap *drafts = &editor->mail_drafts_;
    // Keep draft and attachment files across editor restarts.
    for (size_t i = 0; i < strmap_len(drafts); ++i) free_draft_context(strmap_value_at(drafts, i));
    strmap_free(drafts);
}

bool editor_mail_write_draft_lines(const char *path, const StrList *lines) {
    Str data = STR_INIT;
    for (size_t i = 0; i < lines->len; ++i) {
        str_append(&data, str_view(&lines->items[i]));
        str_push(&data, '\n');
    }
    const bool written = fs_write_file(path, str_view(&data));
    str_free(&data);
    return written;
}

bool editor_mail_write_draft(const char *path, const MailDraft *draft) {
    StrList lines = {0};
    mail_draft_lines(draft, &lines);
    const bool written = editor_mail_write_draft_lines(path, &lines);
    strlist_free(&lines);
    return written;
}

Str editor_mail_drafts_dir(void) {
    Str dir = mail_data_dir();
    if (dir.len) {
        str_append_cstr(&dir, "/drafts");
        fs_mkdir_p(str_cstr(&dir));
    }
    return dir;
}

static bool compose_suffix(Str *out) {
    unsigned char random[8];
    if (!os_random_bytes(random, sizeof(random))) return false;
    for (size_t i = 0; i < sizeof(random); ++i) str_appendf(out, "%02x", (unsigned)random[i]);
    return true;
}

static Str forward_attachment_path(const Str *dir, StrView filename) {
    Str name = mail_safe_filename(filename);
    Str path = path_join(str_view(dir), str_view(&name));
    StrView extension = path_extension(str_view(&name));
    size_t stem = extension.len ? name.len - extension.len - 1 : name.len;
    for (int n = 1; fs_exists(str_cstr(&path)) && n < 1000; ++n) {
        str_set(&path, str_view(dir));
        str_push(&path, '/');
        str_append_n(&path, name.ptr, stem);
        str_appendf(&path, " (%d)", n);
        str_append(&path, sv_tail(str_view(&name), stem));
    }
    str_free(&name);
    return path;
}

static Str compose_forward_files(const MailMessage *message, MailDraft *draft, StrList *temp_files) {
    if (!message->attachments.len) return (Str){0};
    Str dir = mail_data_dir();
    if (!dir.len) return dir;
    str_append_cstr(&dir, "/tmp");
    if (!fs_mkdir_p(str_cstr(&dir))) {
        str_free(&dir);
        return dir;
    }
    str_append_cstr(&dir, "/fwd-");
    if (!compose_suffix(&dir) || !fs_mkdir(str_cstr(&dir))) {
        str_free(&dir);
        return dir;
    }
    for (size_t i = 0; i < message->attachments.len; ++i) {
        const MailAttachment *attachment = &message->attachments.items[i];
        Str path = forward_attachment_path(&dir, str_view(&attachment->filename));
        if (fs_write_file(str_cstr(&path), str_view(&attachment->data))) {
            strlist_push(&draft->attach, str_view(&path));
            array_push(temp_files, path);
        } else {
            fs_remove(str_cstr(&path));
            str_free(&path);
        }
    }
    return dir;
}

static void compose_signature(MailDraft *draft, StrView signature, bool forward, bool reply) {
    if (!signature.len) return;
    Str body = str_from_cstr(forward ? "\n-- \n" : "\n\n-- \n");
    str_append(&body, signature);
    str_push(&body, '\n');
    str_append(&body, sv_tail(str_view(&draft->body), reply ? 1 : 0));
    str_free(&draft->body);
    draft->body = body;
}

bool editor_mail_compose(const MailAccount *account, EditorMailCompose action, StrView recipient,
                         const MailMessage *message, Str *path, StrList *temp_files) {
    if (!account || (action != EDITOR_MAIL_COMPOSE_NEW && !message)) return false;
    Str dir = editor_mail_drafts_dir();
    if (!dir.len) return false;
    time_t now = time(NULL);
    struct tm local = {0};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[32] = {0};
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    str_set(path, str_view(&dir));
    str_free(&dir);
    str_appendf(path, "/%s-", stamp);
    if (!compose_suffix(path)) {
        str_clear(path);
        return false;
    }
    str_append_cstr(path, ".eml");
    MailDraft draft = {0};
    Str from = mail_account_from_line(account);
    bool forward = action == EDITOR_MAIL_COMPOSE_FORWARD;
    bool reply = action == EDITOR_MAIL_COMPOSE_REPLY || action == EDITOR_MAIL_COMPOSE_REPLY_ALL;
    Str attachments = {0};
    if (forward) {
        mail_make_forward_draft(message, str_view(&from), &draft);
        attachments = compose_forward_files(message, &draft, temp_files);
    } else if (reply) {
        mail_make_reply_draft(message, str_view(&from), str_view(&account->email),
                              action == EDITOR_MAIL_COMPOSE_REPLY_ALL, &draft);
    } else {
        str_set(&draft.from, str_view(&from));
        str_set(&draft.to, recipient);
    }
    compose_signature(&draft, str_view(&account->signature), forward, reply);
    bool written = editor_mail_write_draft(str_cstr(path), &draft);
    if (!written) {
        fs_remove(str_cstr(path));
        if (attachments.len) fs_remove_all(str_cstr(&attachments));
        strlist_free(temp_files);
    }
    str_free(&attachments);
    str_free(&from);
    mail_draft_free(&draft);
    return written;
}

typedef struct EditorMailAccounts {
    MailAccountList records;
    Str error;
    int64_t stamp;
    bool loaded;
} EditorMailAccounts;

static EditorMailAccounts *ensure_accounts(EditorState *editor) {
    if (!editor->mail_accounts_) editor->mail_accounts_ = xcalloc(1, sizeof(*editor->mail_accounts_));
    return editor->mail_accounts_;
}

static int64_t accounts_stamp(const Str *path) {
    int64_t stamp;
    return path->len && fs_mtime_ns(str_cstr(path), &stamp) ? stamp : -1;
}

bool editor_mail_accounts_reload(EditorState *editor, bool *first_load, long long now) {
    EditorMailAccounts *accounts = ensure_accounts(editor);
    *first_load = !accounts->loaded;
    Str path = mail_accounts_path();
    const int64_t stamp = accounts_stamp(&path);
    if (accounts->loaded && stamp == accounts->stamp) {
        str_free(&path);
        return false;
    }
    accounts->loaded = true;
    accounts->stamp = stamp;
    str_clear(&accounts->error);
    if (path.len) {
        mail_account_list_free(&accounts->records);
        mail_load_accounts(str_cstr(&path), &accounts->records, &accounts->error);
        for (size_t i = 0; i < accounts->records.len; ++i) {
            const MailAccount *record = &accounts->records.items[i];
            editor_mail_folders_load_snapshot(editor, str_view(&record->id), str_view(&record->email), now);
        }
    }
    str_free(&path);
    return true;
}

size_t editor_mail_account_count(const EditorState *editor) {
    return editor->mail_accounts_ ? editor->mail_accounts_->records.len : 0;
}

const MailAccount *editor_mail_account_at(const EditorState *editor, int index) {
    if (index < 0 || (size_t)index >= editor_mail_account_count(editor)) return NULL;
    return &editor->mail_accounts_->records.items[index];
}

StrView editor_mail_accounts_error(const EditorState *editor) {
    return editor->mail_accounts_ ? str_view(&editor->mail_accounts_->error) : SV_LIT("");
}

int editor_mail_account_find_id(const EditorState *editor, StrView id) {
    for (size_t i = 0; i < editor_mail_account_count(editor); ++i)
        if (sv_eq(str_view(&editor->mail_accounts_->records.items[i].id), id)) return (int)i;
    return -1;
}

int editor_mail_account_find_email(const EditorState *editor, StrView email) {
    email = sv_trim(email);
    for (size_t i = 0; i < editor_mail_account_count(editor); ++i)
        if (sv_eq_ignore_ascii_case(str_view(&editor->mail_accounts_->records.items[i].email), email)) return (int)i;
    return -1;
}

int editor_mail_account_match(const EditorState *editor, StrView selector) {
    int match = -1;
    for (size_t i = 0; i < editor_mail_account_count(editor); ++i) {
        const MailAccount *account = &editor->mail_accounts_->records.items[i];
        if (sv_eq(str_view(&account->id), selector) || sv_eq_ignore_ascii_case(str_view(&account->email), selector))
            match = (int)i;
    }
    return match;
}

int editor_mail_account_upsert(EditorState *editor, MailAccount *account) {
    MailAccountList *records = &ensure_accounts(editor)->records;
    const int index = editor_mail_account_find_email(editor, str_view(&account->email));
    if (index >= 0) {
        MailAccount *old = &records->items[index];
        str_set(&account->id, str_view(&old->id));
        if (!account->signature.len) str_set(&account->signature, str_view(&old->signature));
        if (!account->trash.len) str_set(&account->trash, str_view(&old->trash));
        if (!account->archive.len) str_set(&account->archive, str_view(&old->archive));
        if (!account->sent.len) str_set(&account->sent, str_view(&old->sent));
        if (!account->drafts.len) str_set(&account->drafts, str_view(&old->drafts));
        mail_account_copy(old, account);
        return index;
    }
    str_free(&account->id);
    account->id = mail_account_id_for(str_view(&account->email), records->items, records->len);
    MailAccount record;
    mail_account_init(&record);
    mail_account_copy(&record, account);
    array_push(records, record);
    return (int)(records->len - 1);
}

void editor_mail_account_set_secret_type(EditorState *editor, int index, StrView secret_type) {
    if (index >= 0 && (size_t)index < editor_mail_account_count(editor))
        str_set(&editor->mail_accounts_->records.items[index].secret, secret_type);
}

bool editor_mail_accounts_save(EditorState *editor) {
    EditorMailAccounts *accounts = ensure_accounts(editor);
    Str path = mail_accounts_path();
    const bool saved = path.len && mail_save_accounts(str_cstr(&path), accounts->records.items, accounts->records.len);
    accounts->stamp = accounts_stamp(&path);
    str_free(&path);
    return saved;
}

void editor_mail_accounts_free(EditorState *editor) {
    EditorMailAccounts *accounts = editor->mail_accounts_;
    if (!accounts) return;
    mail_account_list_free(&accounts->records);
    str_free(&accounts->error);
    free(accounts);
    editor->mail_accounts_ = NULL;
}

static void wipe_secret(Str *secret) {
    mail_wipe(secret);
    str_free(secret);
}

void editor_mail_secret_store(EditorState *editor, StrView account_id, StrView secret) {
    StrMap *secrets = &editor->mail_secrets_;
    if (!secrets->core.value_size) strmap_init(secrets, sizeof(Str));
    bool added = false;
    Str *entry = strmap_put(secrets, account_id, &added);
    Str copy = str_from(secret);
    if (!added) wipe_secret(entry);
    *entry = copy;
}

void editor_mail_secret_forget(EditorState *editor, StrView account_id) {
    Str secret;
    if (strmap_remove(&editor->mail_secrets_, account_id, &secret)) wipe_secret(&secret);
}

void editor_mail_secrets_clear(EditorState *editor) {
    StrMap *secrets = &editor->mail_secrets_;
    for (size_t i = 0; i < strmap_len(secrets); ++i) wipe_secret(strmap_value_at(secrets, i));
    strmap_free(secrets);
    ++editor->mail_secret_epoch_;
}

void editor_mail_lock(EditorState *editor) {
    mail_vault_lock();
    mail_forget_all_access_tokens();
    mail_close_imap_connections();
    editor_mail_secrets_clear(editor);
}

static void free_credential(void *payload) {
    EditorMailCredential *credential = payload;
    mail_account_free(&credential->login.account);
    wipe_secret(&credential->login.secret);
    wipe_secret(&credential->stored);
    str_free(&credential->error);
    free(credential);
}

EditorMailJobResult *editor_mail_credential_new(const EditorState *editor, int account_index) {
    EditorMailCredential *credential = xcalloc(1, sizeof(*credential));
    mail_account_init(&credential->login.account);
    credential->cache_epoch = editor->mail_secret_epoch_;
    const MailAccount *account = editor_mail_account_at(editor, account_index);
    if (account) {
        mail_account_copy(&credential->login.account, account);
        const Str *cached = strmap_get(&editor->mail_secrets_, str_view(&account->id));
        if (cached) str_set(&credential->stored, str_view(cached));
    }
    return editor_mail_job_result_new(credential, free_credential);
}

bool editor_mail_credential_resolve(EditorMailCredential *credential, const MailCancel *cancel) {
    const MailAccount *account = &credential->login.account;
    if (!credential->stored.len) {
        wipe_secret(&credential->stored);
        credential->stored = mail_resolve_secret(account, &credential->error);
        credential->resolved_here = credential->stored.len != 0;
        if (!credential->resolved_here) return false;
    }
    Str rotated = STR_INIT;
    wipe_secret(&credential->login.secret);
    credential->login.secret = mail_login_secret(account, str_view(&credential->stored), &rotated, &credential->error, cancel);
    if (rotated.len) {
        wipe_secret(&credential->stored);
        credential->stored = rotated;
        credential->resolved_here = true;
    } else {
        wipe_secret(&rotated);
    }
    return credential->login.secret.len != 0;
}

void editor_mail_credential_finish(EditorState *editor, const EditorMailCredential *credential, StrView error) {
    if (credential->cache_epoch != editor->mail_secret_epoch_) return;
    const MailAccount *account = &credential->login.account;
    StrView account_id = str_view(&account->id);
    if (sv_find(error, SV_LIT("login refused"), 0) != SV_NPOS) {
        editor_mail_secret_forget(editor, account_id);
        mail_forget_access_token(account);
    } else if (credential->resolved_here && credential->stored.len) {
        editor_mail_secret_store(editor, account_id, str_view(&credential->stored));
    }
}

static bool editing_key(int cp) {
    return cp > 0 && cp < 128 && strchr("iIaAoOsSCDxXrRpPJ~u.><=&", cp) != NULL;
}

static MailPaneAction cancel_destination(MailSessionCore *session) {
    session->picking = false;
    session->view = MAIL_VIEW_LIST;
    return MAIL_PANE_CANCEL_PICK;
}

static MailPaneAction folder_key(MailSessionCore *session, int cp) {
    switch (cp) {
        case 'l': case 'o': return MAIL_PANE_ACTIVATE;
        case '$': return MAIL_PANE_REFRESH;
        case 'q': case 'h': case '-':
            if (session->picking) return cancel_destination(session);
            return cp == 'q' ? MAIL_PANE_CLOSE : MAIL_PANE_CONSUME;
        default: return editing_key(cp) || cp == 'd' ? MAIL_PANE_CONSUME : MAIL_PANE_PASS;
    }
}

static MailPaneAction message_key(MailSessionCore *session, int cp, int *count) {
    const bool open = session->view == MAIL_VIEW_MESSAGE;
    switch (cp) {
        case 'r': return MAIL_PANE_REPLY;
        case 'R': return MAIL_PANE_REPLY_ALL;
        case 'f': return MAIL_PANE_FORWARD;
        case 'd':
            session->pending_d = true;
            if (!open) session->pending_d_count = *count;
            return MAIL_PANE_CONSUME;
        default: break;
    }
    if (open) *count = 1;
    switch (cp) {
        case 'x': return MAIL_PANE_TRASH;
        case 'a': return MAIL_PANE_ARCHIVE;
        case 'M': return MAIL_PANE_MOVE;
        case 's': return MAIL_PANE_FLAG;
        case 'U': return MAIL_PANE_READ;
        case 'q': case '-': return open ? MAIL_PANE_BACK : MAIL_PANE_FOLDERS;
        default: break;
    }
    if (open) {
        switch (cp) {
            case 'J': return MAIL_PANE_NEXT;
            case 'K': return MAIL_PANE_PREVIOUS;
            case 'v': return MAIL_PANE_TOGGLE_HTML;
            case 'i': return MAIL_PANE_LOAD_IMAGES;
            default: break;
        }
    } else {
        switch (cp) {
            case 'l': case 'o': return MAIL_PANE_ACTIVATE;
            case 'h': return MAIL_PANE_FOLDERS;
            case '$': return MAIL_PANE_REFRESH;
            case '+': return MAIL_PANE_OLDER;
            case 'S': return MAIL_PANE_SEARCH;
            case 'A': return MAIL_PANE_NEXT_ACCOUNT;
            default: break;
        }
    }
    return editing_key(cp) ? MAIL_PANE_CONSUME : MAIL_PANE_PASS;
}

MailPaneKey editor_mail_pane_key(MailSessionCore *session, int cp, int count, bool html) {
    if (!session) return (MailPaneKey){MAIL_PANE_PASS, count};
    if (html) {
        if (session->view != MAIL_VIEW_MESSAGE) return (MailPaneKey){MAIL_PANE_PASS, count};
        if (cp == 'v') return (MailPaneKey){MAIL_PANE_TOGGLE_HTML, 1};
        if (cp == 'i') return (MailPaneKey){MAIL_PANE_LOAD_IMAGES, 1};
        if (cp == 'o') return (MailPaneKey){MAIL_PANE_CONSUME, 1};
        if (!session->pending_d && !(cp > 0 && cp < 128 && strchr("q-JKrRfdxaMsUcm?", cp)))
            return (MailPaneKey){MAIL_PANE_PASS, 1};
        count = 1;
    }

    if (cp == 27) {
        if (session->pending_d) {
            session->pending_d = false;
            return (MailPaneKey){MAIL_PANE_CONSUME, count};
        }
        return (MailPaneKey){session->picking ? cancel_destination(session) : MAIL_PANE_PASS, count};
    }
    if (session->pending_d) {
        session->pending_d = false;
        if (cp == 'd') {
            const int repeated_count = session->pending_d_count;
            return (MailPaneKey){MAIL_PANE_TRASH, count > repeated_count ? count : repeated_count};
        }
    }
    if (cp == '?') return (MailPaneKey){MAIL_PANE_HELP, count};
    if (cp == '\r' || cp == '\n') return (MailPaneKey){MAIL_PANE_ACTIVATE, count};
    if (cp == 'c' || cp == 'm') return (MailPaneKey){MAIL_PANE_COMPOSE, count};

    const MailPaneAction action = session->view == MAIL_VIEW_FOLDERS ? folder_key(session, cp)
                                                                     : message_key(session, cp, &count);
    return (MailPaneKey){action, count};
}

const MailPaneRow *editor_mail_pane_row(const MailSessionCore *session, int row) {
    if (row < 0 || (size_t)row >= session->rows.len) return NULL;
    return &session->rows.items[row];
}

static void append_escaped_html(Str *out, StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        switch (text.ptr[i]) {
            case '&': str_append_cstr(out, "&amp;"); break;
            case '<': str_append_cstr(out, "&lt;"); break;
            case '>': str_append_cstr(out, "&gt;"); break;
            case '"': str_append_cstr(out, "&quot;"); break;
            default: str_push(out, text.ptr[i]); break;
        }
    }
}

Str editor_mail_display_addresses(const MailAddressList *addresses) {
    Str out = STR_INIT;
    for (size_t i = 0; i < addresses->len; ++i) {
        if (out.len) str_append_cstr(&out, ", ");
        Str display = mail_address_display(&addresses->items[i]);
        str_append(&out, str_view(&display));
        str_free(&display);
    }
    return out;
}

static void append_html_header_row(Str *out, const char *label, StrView value) {
    if (!value.len) return;
    str_append_cstr(out, "<div><b>");
    str_append_cstr(out, label);
    str_append_cstr(out, "</b> ");
    append_escaped_html(out, value);
    str_append_cstr(out, "</div>");
}

void editor_mail_html_header(const MailMessage *message, const bool *shown_inline, size_t blocked, Str *out) {
    str_set(out, SV_LIT("<div style=\"background:#f1f3f4;color:#202124;padding:10px 14px;margin:0 0 14px 0;"
                        "border-bottom:1px solid #dadce0\">"
                        "<div style=\"font-size:1.3em;font-weight:bold;margin-bottom:6px\">"));
    append_escaped_html(out, message->subject.len ? str_view(&message->subject) : SV_LIT("(no subject)"));
    str_append_cstr(out, "</div>");
    Str from = editor_mail_display_addresses(&message->from);
    Str reply = editor_mail_display_addresses(&message->reply_to);
    Str to = editor_mail_display_addresses(&message->to);
    Str cc = editor_mail_display_addresses(&message->cc);
    Str date = message->date >= 0 ? mail_format_long_date(message->date) : str_from(str_view(&message->date_raw));
    append_html_header_row(out, "From:", str_view(&from));
    if (!sv_eq(str_view(&reply), str_view(&from))) append_html_header_row(out, "Reply-To:", str_view(&reply));
    append_html_header_row(out, "To:", str_view(&to));
    append_html_header_row(out, "Cc:", str_view(&cc));
    append_html_header_row(out, "Date:", str_view(&date));
    str_free(&from);
    str_free(&reply);
    str_free(&to);
    str_free(&cc);
    str_free(&date);

    bool listed = false;
    for (size_t i = 0; i < message->attachments.len; ++i) {
        if (shown_inline && shown_inline[i]) continue;
        const MailAttachment *attachment = &message->attachments.items[i];
        str_append_cstr(out, listed ? " &nbsp; " : "<div><b>Attachments:</b> ");
        listed = true;
        str_appendf(out, "<a href=\"mep-mail:attachment/%zu\">", i);
        append_escaped_html(out, str_view(&attachment->filename));
        str_append_cstr(out, "</a> (");
        Str size = mail_human_size(attachment->data.len);
        append_escaped_html(out, str_view(&size));
        str_free(&size);
        str_push(out, ')');
    }
    if (listed) str_append_cstr(out, "</div>");

    str_append_cstr(out, "<div style=\"color:#5f6368;font-size:0.9em;margin-top:6px\">");
    if (blocked) {
        str_appendf(out, "%zu remote image%s", blocked, blocked == 1 ? "" : "s");
        str_append_cstr(out, " blocked \xe2\x80\x94 <a href=\"mep-mail:images\">load them</a> (i) &nbsp;\xc2\xb7&nbsp; ");
    }
    str_append_cstr(out, "v: plain text &nbsp;\xc2\xb7&nbsp; Ctrl-R: editor colours &nbsp;\xc2\xb7&nbsp; "
                         "links open in your browser</div></div>");
}

bool editor_mail_html_drop_element(StrView tag) {
    static const char *const dropped[] = {
        "script", "iframe", "frame", "frameset", "object", "embed",
        "applet", "link", "meta", "base", "audio", "video", "source",
    };
    for (size_t i = 0; i < sizeof(dropped) / sizeof(dropped[0]); ++i)
        if (sv_eq_cstr(tag, dropped[i])) return true;
    return false;
}

bool editor_mail_html_inline_attachment(const MailMessage *message, const MailAttachment *attachment) {
    if (!attachment->content_id.len || !sv_starts_with(str_view(&attachment->content_type), SV_LIT("image/")))
        return false;
    Str needle = str_from(SV_LIT("cid:"));
    str_append(&needle, str_view(&attachment->content_id));
    const bool found = sv_find(str_view(&message->html), str_view(&needle), 0) != SV_NPOS;
    str_free(&needle);
    return found;
}

EditorMailImageSource editor_mail_html_image_source(StrView source, Str *normalized) {
    str_free(normalized);
    *normalized = mail_trim(source);
    const StrView trimmed = str_view(normalized);
    Str lower = mail_lower(trimmed);
    const StrView prefix = str_view(&lower);
    EditorMailImageSource kind = EDITOR_MAIL_IMAGE_UNSUPPORTED;
    if (sv_starts_with(prefix, SV_LIT("data:image/"))) {
        kind = EDITOR_MAIL_IMAGE_DATA;
    } else if (sv_starts_with(prefix, SV_LIT("cid:"))) {
        Str decoded = mail_url_decode_component(sv_tail(trimmed, 4));
        str_free(normalized);
        *normalized = decoded;
        kind = EDITOR_MAIL_IMAGE_CID;
    } else if (sv_starts_with(prefix, SV_LIT("http://")) || sv_starts_with(prefix, SV_LIT("https://"))) {
        kind = EDITOR_MAIL_IMAGE_REMOTE;
    }
    str_free(&lower);
    return kind;
}

const char *editor_mail_image_directory(MailSessionCore *session) {
    if (session->msg_image_dir.len) return str_cstr(&session->msg_image_dir);
    Str dir = mail_data_dir();
    if (!dir.len) {
        str_free(&dir);
        return "";
    }
    Str random = STR_INIT;
    if (mail_secure_random(12, &random)) {
        static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        str_append_cstr(&dir, "/tmp/msg-");
        for (size_t i = 0; i < random.len; ++i)
            str_push(&dir, alphabet[(unsigned char)random.ptr[i] & 63u]);
        if (fs_mkdir_p(str_cstr(&dir))) {
            str_free(&session->msg_image_dir);
            session->msg_image_dir = dir;
            dir = (Str)STR_INIT;
        }
    }
    str_free(&random);
    str_free(&dir);
    return str_cstr(&session->msg_image_dir);
}

void editor_mail_images_reset(MailSessionCore *session) {
    if (session->msg_image_dir.len) fs_remove_all(str_cstr(&session->msg_image_dir));
    str_free(&session->msg_image_dir);
    strlist_free(&session->msg_remote_urls);
    for (size_t i = 0; i < strmap_len(&session->msg_remote_files); ++i)
        str_free(strmap_value_at(&session->msg_remote_files, i));
    strmap_free(&session->msg_remote_files);
    session->msg_images = false;
    session->html_rendered = false;
}

void editor_mail_images_begin_page(MailSessionCore *session) {
    strlist_free(&session->msg_remote_urls);
}

StrView editor_mail_images_note_remote(MailSessionCore *session, StrView url) {
    StrList *urls = &session->msg_remote_urls;
    size_t i = 0;
    while (i < urls->len && !sv_eq(str_view(&urls->items[i]), url)) ++i;
    if (i == urls->len) strlist_push(urls, url);
    const Str *file = session->msg_images ? strmap_get(&session->msg_remote_files, url) : NULL;
    return file ? str_view(file) : SV_LIT("");
}

static void free_image_job(void *payload) {
    EditorMailImageJob *job = payload;
    mail_query_list_free(&job->files);
    mail_query_list_free(&job->downloaded);
    str_free(&job->directory);
    free(job);
}

EditorMailJobResult *editor_mail_images_request(MailSessionCore *session, bool *no_images) {
    *no_images = false;
    if (session->view != MAIL_VIEW_MESSAGE || !session->msg_loaded || !session->msg.html.len) return NULL;
    session->msg_html = true;
    if (session->msg_images) return NULL;
    session->msg_images = true;
    if (!session->msg_remote_urls.len) {
        *no_images = true;
        return NULL;
    }
    const char *directory = editor_mail_image_directory(session);
    if (!*directory) return NULL;
    EditorMailImageJob *job = xcalloc(1, sizeof(*job));
    job->uid = session->msg_uid;
    job->directory = str_from(sv_from_cstr(directory));
    for (size_t i = 0; i < session->msg_remote_urls.len && i < 200; ++i) {
        Str url = str_from(str_view(&session->msg_remote_urls.items[i]));
        Str path = str_from(str_view(&job->directory));
        str_appendf(&path, "/remote-%zu", i);
        array_push(&job->files, ((MailQueryPair){url, path}));
    }
    return editor_mail_job_result_new(job, free_image_job);
}

void editor_mail_images_download(EditorMailImageJob *job, const MailCancel *cancel) {
    mail_download_files(&job->files, cancel, &job->downloaded);
}

bool editor_mail_images_complete(MailSessionCore *session, const EditorMailImageJob *job) {
    if (!session || session->msg_uid != job->uid || !session->msg_images ||
        !sv_eq(str_view(&session->msg_image_dir), str_view(&job->directory))) return false;
    StrMap *files = &session->msg_remote_files;
    if (!files->core.value_size) strmap_init(files, sizeof(Str));
    for (size_t i = 0; i < job->downloaded.len; ++i) {
        const MailQueryPair *pair = &job->downloaded.items[i];
        bool added = false;
        Str *file = strmap_put(files, str_view(&pair->key), &added);
        if (added) *file = (Str)STR_INIT;
        str_set(file, str_view(&pair->value));
    }
    return true;
}

bool editor_mail_html_page_current(const MailSessionCore *session) {
    return session->html_rendered && session->rendered_uid == session->msg_uid &&
           session->rendered_images == session->msg_images &&
           session->rendered_image_count == strmap_len(&session->msg_remote_files);
}

void editor_mail_html_page_record(MailSessionCore *session) {
    session->html_rendered = true;
    session->rendered_uid = session->msg_uid;
    session->rendered_images = session->msg_images;
    session->rendered_image_count = strmap_len(&session->msg_remote_files);
}

EditorMailLinkAction editor_mail_link_action(StrView href, int *attachment, Str *recipient) {
    Str lower = mail_lower(href);
    StrView name = str_view(&lower);
    EditorMailLinkAction action = EDITOR_MAIL_LINK_IGNORE;
    const StrView attachment_prefix = SV_LIT("mep-mail:attachment/");
    if (sv_starts_with(name, attachment_prefix)) {
        long index = strtol(str_cstr(&lower) + attachment_prefix.len, NULL, 10);
        *attachment = index >= 0 && index <= INT_MAX ? (int)index : -1;
        action = EDITOR_MAIL_LINK_ATTACHMENT;
    } else if (sv_eq_cstr(name, "mep-mail:images")) {
        action = EDITOR_MAIL_LINK_IMAGES;
    } else if (sv_starts_with(name, SV_LIT("mailto:"))) {
        StrView address = sv_tail(href, 7);
        size_t query = sv_find_char(address, '?', 0);
        if (query != SV_NPOS) address.len = query;
        str_free(recipient);
        *recipient = mail_url_decode_component(address);
        action = EDITOR_MAIL_LINK_COMPOSE;
    } else if (sv_starts_with(name, SV_LIT("http://")) || sv_starts_with(name, SV_LIT("https://"))) {
        action = EDITOR_MAIL_LINK_BROWSER;
    }
    str_free(&lower);
    return action;
}

static void free_send_job(void *payload) {
    EditorMailSendJob *job = payload;
    mail_draft_free(&job->draft);
    strlist_free(&job->recipients);
    strlist_free(&job->files);
    mail_folder_list_free(&job->folders);
    str_free(&job->reply_mailbox);
    str_free(&job->error);
    str_free(&job->warning);
    free(job);
}

static void parse_draft_lines(const StrList *lines, MailDraft *draft) {
    StrView *views = xcalloc(lines->len, sizeof(*views));
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    mail_parse_draft(views, lines->len, draft);
    free(views);
}

EditorMailJobResult *editor_mail_send_prepare(const EditorState *editor, const StrList *lines, StrView key) {
    EditorMailSendJob *job = xcalloc(1, sizeof(*job));
    parse_draft_lines(lines, &job->draft);
    mail_draft_recipients(&job->draft, &job->recipients);
    job->account = -1;

    const EditorMailDraftContext *context = editor_mail_draft_get(editor, key);
    MailAddressList from = {0};
    mail_parse_address_list(str_view(&job->draft.from), &from);
    if (from.len) job->account = editor_mail_account_find_email(editor, str_view(&from.items[0].email));
    if (job->account < 0 && context) job->account = editor_mail_account_find_id(editor, str_view(&context->account_id));
    if (job->account < 0 && !from.len && editor_mail_account_count(editor)) job->account = 0;
    mail_address_list_free(&from);

    if (context) {
        job->reply_uid = context->reply_uid;
        str_set(&job->reply_mailbox, str_view(&context->mailbox));
    }
    for (size_t i = 0; i < job->draft.attach.len; ++i)
        strlist_push(&job->files, str_view(&job->draft.attach.items[i]));
    return editor_mail_job_result_new(job, free_send_job);
}

void editor_mail_send_question(const EditorMailSendJob *job, Str *out) {
    str_set(out, SV_LIT("Send "));
    if (job->draft.subject.len) {
        str_push(out, '"');
        str_append(out, str_view(&job->draft.subject));
        str_push(out, '"');
    } else {
        str_append_cstr(out, "this message (no subject!)");
    }
    str_append_cstr(out, " to ");
    for (size_t i = 0; i < job->recipients.len && i < 3; ++i) {
        if (i) str_append_cstr(out, ", ");
        str_append(out, str_view(&job->recipients.items[i]));
    }
    if (job->recipients.len > 3) str_appendf(out, " and %zu more", job->recipients.len - 3);
    if (job->files.len) str_appendf(out, " with %zu attachment%s", job->files.len, job->files.len == 1 ? "" : "s");
    str_push(out, '?');
}

static void capture_folder_roles(MailFolderList *copy, const EditorState *editor, StrView account_id) {
    mail_folder_list_free(copy);
    const MailFolderList *folders = editor_mail_folders_get(editor, account_id);
    if (!folders) return;
    for (size_t i = 0; i < folders->len; ++i) {
        const MailFolder *source = &folders->items[i];
        MailFolder folder = {
            .raw = str_from(str_view(&source->raw)),
            .delim = source->delim,
            .selectable = source->selectable,
            .role = str_from(str_view(&source->role)),
        };
        array_push(copy, folder);
    }
}

void editor_mail_send_capture_folders(EditorMailSendJob *job, const EditorState *editor, StrView account_id) {
    capture_folder_roles(&job->folders, editor, account_id);
}

static StrView folder_for_role(const MailAccount *account, const MailFolderList *folders, StrView role) {
    const Str *override = NULL;
    if (sv_eq_cstr(role, "trash")) override = &account->trash;
    else if (sv_eq_cstr(role, "archive")) override = &account->archive;
    else if (sv_eq_cstr(role, "sent")) override = &account->sent;
    else if (sv_eq_cstr(role, "drafts")) override = &account->drafts;
    if (override && override->len) return str_view(override);
    for (size_t i = 0; i < folders->len; ++i)
        if (sv_eq(str_view(&folders->items[i].role), role)) return str_view(&folders->items[i].raw);
    if (sv_eq_cstr(role, "archive")) {
        // Gmail's archive removes the Inbox label, leaving the message in All Mail.
        for (size_t i = 0; i < folders->len; ++i)
            if (sv_eq_cstr(str_view(&folders->items[i].role), "all")) return str_view(&folders->items[i].raw);
    }
    return SV_LIT("");
}

static void file_sent_copy(EditorMailSendJob *job, const MailLogin *login, StrView message, const MailCancel *cancel) {
    MailFolderList fetched = {0};
    StrView dest = folder_for_role(&login->account, &job->folders, SV_LIT("sent"));
    if (!dest.len && !job->folders.len) {
        mail_list_folders(login, &fetched, NULL, cancel);
        dest = folder_for_role(&login->account, &fetched, SV_LIT("sent"));
    }
    Str error = STR_INIT;
    if (!dest.len) {
        str_set(&job->warning, SV_LIT("sent, but no Sent folder was found to keep a copy in"));
    } else if (!mail_append_message(login, dest, message, &error, cancel)) {
        str_set(&job->warning, SV_LIT("sent, but the copy to "));
        str_append(&job->warning, dest);
        str_append_cstr(&job->warning, " failed: ");
        str_append(&job->warning, str_view(&error));
    }
    str_free(&error);
    mail_folder_list_free(&fetched);
}

typedef struct SendAttachment {
    Str type, data;
} SendAttachment;

static bool send_message(EditorMailSendJob *job, const MailLogin *login, long long now, const MailCancel *cancel) {
    const size_t n = job->files.len;
    MailOutgoingFile *files = xcalloc(n, sizeof(*files));
    SendAttachment *storage = xcalloc(n, sizeof(*storage));
    bool ready = true;
    for (size_t i = 0; i < n; ++i) {
        const Str *path = &job->files.items[i];
        if (!fs_read_file(str_cstr(path), &storage[i].data)) {
            str_set(&job->error, SV_LIT("cannot read "));
            str_append(&job->error, str_view(path));
            ready = false;
            break;
        }
        const StrView filename = path_basename(str_view(path));
        storage[i].type = mail_guess_content_type(filename);
        files[i] = (MailOutgoingFile){filename, str_view(&storage[i].type), str_view(&storage[i].data)};
    }

    bool sent = false;
    if (ready) {
        Str trimmed_from = mail_trim(str_view(&job->draft.from));
        if (!trimmed_from.len) {
            str_free(&job->draft.from);
            job->draft.from = mail_account_from_line(&login->account);
        }
        str_free(&trimmed_from);
        StrView email = str_view(&login->account.email);
        Str message_id = mail_new_message_id(email, now);
        Str message = mail_build_message(&job->draft, files, n, now, str_view(&message_id));
        StrView *recipients = xcalloc(job->recipients.len, sizeof(*recipients));
        for (size_t i = 0; i < job->recipients.len; ++i) recipients[i] = str_view(&job->recipients.items[i]);
        sent = mail_send(login, email, recipients, job->recipients.len, str_view(&message), &job->error, cancel);
        if (sent && !login->account.server_saves_sent) file_sent_copy(job, login, str_view(&message), cancel);
        free(recipients);
        str_free(&message_id);
        str_free(&message);
    }
    for (size_t i = 0; i < n; ++i) {
        str_free(&storage[i].type);
        str_free(&storage[i].data);
    }
    free(files);
    free(storage);
    return sent;
}

bool editor_mail_send_run(EditorMailSendJob *job, EditorMailCredential *credential, long long now,
                          const MailCancel *cancel) {
    if (!editor_mail_credential_resolve(credential, cancel)) {
        str_set(&job->error, str_view(&credential->error));
        return false;
    }
    if (!send_message(job, &credential->login, now, cancel)) return false;
    if (job->reply_uid) {
        mail_store_flags(&credential->login, str_view(&job->reply_mailbox), &job->reply_uid, 1,
                         SV_LIT("+FLAGS"), SV_LIT("(\\Answered)"), NULL, cancel);
    }
    return true;
}

static void free_move_job(void *payload) {
    EditorMailMoveJob *job = payload;
    str_free(&job->error);
    str_free(&job->destination);
    str_free(&job->mailbox);
    str_free(&job->search);
    str_free(&job->role);
    array_free(&job->uids);
    mail_summary_list_free(&job->removed);
    mail_folder_list_free(&job->cached_folders);
    mail_folder_list_free(&job->discovered_folders);
    free(job);
}

static int descending_index(const void *left, const void *right) {
    const int a = *(const int *)left, b = *(const int *)right;
    return (a < b) - (a > b);
}

EditorMailJobResult *editor_mail_move_prepare(const EditorState *editor, MailSessionCore *session,
                                              const int *indexes, size_t count, StrView role, StrView destination) {
    const MailAccount *account = editor_mail_account_at(editor, session->account);
    if (!account || !count) return NULL;
    EditorMailMoveJob *job = xcalloc(1, sizeof(*job));
    job->account = session->account;
    job->mailbox = str_from(str_view(&session->list.mailbox));
    job->search = str_from(str_view(&session->list.search));
    job->role = str_from(role);
    job->destination = str_from(destination);
    capture_folder_roles(&job->cached_folders, editor, str_view(&account->id));

    int *sorted = xmalloc(xmul(count, sizeof(*sorted)));
    memcpy(sorted, indexes, count * sizeof(*sorted));
    qsort(sorted, count, sizeof(*sorted), descending_index);
    for (size_t i = 0; i < count; ++i) {
        const int index = sorted[i];
        if (index < 0 || (size_t)index >= session->list.msgs.len || (i > 0 && sorted[i - 1] == index)) continue;
        MailSummary message = take_removed_summary(&session->list, (size_t)index);
        array_push(&job->uids, message.uid);
        array_push(&job->removed, message);
        job->first_index = index;
    }
    free(sorted);
    if (!job->uids.len) {
        free_move_job(job);
        return NULL;
    }
    if (session->list.exists >= job->removed.len) session->list.exists -= (uint32_t)job->removed.len;
    return editor_mail_job_result_new(job, free_move_job);
}

static void delete_from_trash(EditorMailMoveJob *job, const MailLogin *login, const MailCancel *cancel) {
    Str set = mail_imap_set(job->uids.items, job->uids.len);
    Str mark = STR_INIT, expunge = STR_INIT;
    str_appendf(&mark, "UID STORE %s +FLAGS.SILENT (\\Deleted)", str_cstr(&set));
    str_appendf(&expunge, "UID EXPUNGE %s", str_cstr(&set));
    StrView mailbox = str_view(&job->mailbox);
    const MailImapStep steps[] = {
        {mailbox, str_view(&mark), SV_LIT("")}, {mailbox, str_view(&expunge), SV_LIT("")},
    };
    MailImapResult result = {0};
    mail_run_imap(login, steps, 2, true, cancel, 120000, &result);
    if (!result.ok) {
        const MailImapStep fallback = {mailbox, SV_LIT("EXPUNGE"), SV_LIT("")};
        MailImapResult retry = {0};
        mail_run_imap(login, &fallback, 1, true, cancel, 120000, &retry);
        if (!retry.ok) str_set(&job->error, str_view(&result.error));
        mail_imap_result_free(&retry);
    }
    mail_imap_result_free(&result);
    str_free(&expunge);
    str_free(&mark);
    str_free(&set);
}

void editor_mail_move_run(EditorMailMoveJob *job, EditorMailCredential *credential, const MailCancel *cancel) {
    if (!editor_mail_credential_resolve(credential, cancel)) {
        str_set(&job->error, str_view(&credential->error));
        return;
    }
    const MailLogin *login = &credential->login;
    const StrView role = str_view(&job->role);
    if (!job->destination.len) {
        StrView dest = folder_for_role(&login->account, &job->cached_folders, role);
        if (!dest.len && !job->cached_folders.len) {
            mail_list_folders(login, &job->discovered_folders, NULL, cancel);
            dest = folder_for_role(&login->account, &job->discovered_folders, role);
        }
        if (!dest.len) {
            Str path = mail_accounts_path();
            str_appendf(&job->error, "no %s folder found -- set \"%s\" for this account in %s",
                        str_cstr(&job->role), str_cstr(&job->role), str_cstr(&path));
            str_free(&path);
            return;
        }
        str_set(&job->destination, dest);
    }
    const StrView mailbox = str_view(&job->mailbox);
    const StrView destination = str_view(&job->destination);
    if (sv_eq(mailbox, destination)) {
        if (sv_eq_cstr(role, "trash")) delete_from_trash(job, login, cancel);
        else str_set(&job->error, SV_LIT("already in that folder"));
        return;
    }
    mail_move_messages(login, mailbox, job->uids.items, job->uids.len, destination, &job->error, cancel);
}

bool editor_mail_move_restore(EditorMailMoveJob *job, MailSessionCore *session) {
    if (!session || job->account != session->account ||
        !sv_eq(str_view(&job->mailbox), str_view(&session->list.mailbox)) ||
        !sv_eq(str_view(&job->search), str_view(&session->list.search))) return false;
    editor_mail_list_restore(&session->list, &job->removed);
    return true;
}

MailPaneTargets editor_mail_targets(const MailSessionCore *session, int row, int count) {
    MailPaneTargets targets = {0};
    if (session->view == MAIL_VIEW_MESSAGE) {
        const int index = editor_mail_list_index(&session->list, session->msg_uid);
        if (index >= 0) array_push(&targets, index);
    } else if (session->view == MAIL_VIEW_LIST && row >= 0) {
        const size_t limit = count > 0 ? (size_t)count : 1;
        for (size_t i = (size_t)row; i < session->rows.len && targets.len < limit; ++i) {
            const MailPaneRow *entry = &session->rows.items[i];
            if (entry->kind != MAIL_ROW_MESSAGE || entry->index < 0 || (size_t)entry->index >= session->list.msgs.len) break;
            array_push(&targets, entry->index);
        }
    }
    return targets;
}

void editor_mail_move_pick_begin(MailSessionCore *session, const MailPaneTargets *targets, int row) {
    if (!targets->len) return;
    session->pick_uids.len = 0;
    for (size_t i = 0; i < targets->len; ++i)
        array_push(&session->pick_uids, session->list.msgs.items[targets->items[i]].uid);
    session->list_row = session->view == MAIL_VIEW_MESSAGE ? targets->items[0] : row;
    session->picking = true;
    session->view = MAIL_VIEW_FOLDERS;
}

MailPaneTargets editor_mail_move_pick_finish(MailSessionCore *session) {
    MailPaneTargets targets = {0};
    for (size_t i = 0; i < session->pick_uids.len; ++i) {
        const int found = editor_mail_list_index(&session->list, session->pick_uids.items[i]);
        if (found >= 0) array_push(&targets, found);
    }
    session->pick_uids.len = 0;
    session->picking = false;
    session->view = MAIL_VIEW_LIST;
    return targets;
}

MailMovePicker editor_mail_move_picker_open(const EditorState *editor, MailSessionCore *session,
                                             int row, int count) {
    MailMovePicker picker = {0};
    MailPaneTargets targets = editor_mail_targets(session, row, count);
    if (targets.len) {
        editor_mail_move_pick_begin(session, &targets, row);
        const MailAccount *account = editor_mail_account_at(editor, session->account);
        picker.opened = true;
        picker.needs_folders = account && !editor_mail_folders_get(editor, str_view(&account->id));
        picker.row = 1;  // The account header precedes its INBOX row.
    }
    array_free(&targets);
    return picker;
}

MailPaneTargets editor_mail_move_picker_choose(MailSessionCore *session, StrView destination, bool *same_folder) {
    MailPaneTargets targets = editor_mail_move_pick_finish(session);
    *same_folder = sv_eq(destination, str_view(&session->list.mailbox));
    return targets;
}

int editor_mail_next_account(const EditorState *editor, const MailSessionCore *session) {
    const size_t count = editor_mail_account_count(editor);
    return count < 2 ? -1 : (session->account + 1) % (int)count;
}

static void free_flag_job(void *payload) {
    EditorMailFlagJob *job = payload;
    str_free(&job->error);
    str_free(&job->mailbox);
    str_free(&job->search);
    str_free(&job->flag);
    array_free(&job->uids);
    free(job->previous);
    free(job);
}

EditorMailJobResult *editor_mail_flag_prepare(MailSessionCore *session, const int *indexes,
                                             size_t count, StrView flag, bool toggle) {
    if (!count) return NULL;
    EditorMailFlagJob *job = xcalloc(1, sizeof(*job));
    job->flag = str_from(flag);
    job->mailbox = str_from(str_view(&session->list.mailbox));
    job->search = str_from(str_view(&session->list.search));
    job->account = session->account;
    job->report_credential_error = toggle;
    job->on = !toggle;
    job->previous = xcalloc(count, sizeof(*job->previous));
    for (size_t i = 0; i < count; ++i) {
        const MailSummary *message = &session->list.msgs.items[indexes[i]];
        const bool was_set = mail_summary_has_flag(message, flag);
        job->previous[i] = was_set;
        if (!was_set) job->on = true;
        array_push(&job->uids, message->uid);
    }
    for (size_t i = 0; i < count; ++i)
        mail_summary_set_flag(&session->list.msgs.items[indexes[i]], flag, job->on);
    return editor_mail_job_result_new(job, free_flag_job);
}

void editor_mail_flag_run(EditorMailFlagJob *job, EditorMailCredential *credential, const MailCancel *cancel) {
    if (!editor_mail_credential_resolve(credential, cancel)) {
        if (job->report_credential_error) str_set(&job->error, str_view(&credential->error));
        return;
    }
    Str expression = str_from(SV_LIT("("));
    str_append(&expression, str_view(&job->flag));
    str_push(&expression, ')');
    mail_store_flags(&credential->login, str_view(&job->mailbox), job->uids.items, job->uids.len,
                     job->on ? SV_LIT("+FLAGS") : SV_LIT("-FLAGS"), str_view(&expression), &job->error, cancel);
    str_free(&expression);
}

bool editor_mail_flag_restore(const EditorMailFlagJob *job, MailSessionCore *session) {
    if (!session || session->account != job->account ||
        !sv_eq(str_view(&session->list.mailbox), str_view(&job->mailbox)) ||
        !sv_eq(str_view(&session->list.search), str_view(&job->search))) return false;
    const StrView flag = str_view(&job->flag);
    for (size_t i = 0; i < job->uids.len; ++i) {
        const int index = editor_mail_list_index(&session->list, job->uids.items[i]);
        if (index >= 0) {
            MailSummary *message = &session->list.msgs.items[index];
            if (mail_summary_has_flag(message, flag) == job->on) mail_summary_set_flag(message, flag, job->previous[i]);
        }
    }
    return true;
}

EditorMailOpenState editor_mail_open_state(const EditorState *editor) {
    if (editor_mail_accounts_error(editor).len) return EDITOR_MAIL_OPEN_ACCOUNTS_ERROR;
    if (!editor_mail_account_count(editor)) return EDITOR_MAIL_OPEN_SETUP;
    if (!mail_curl_available()) return EDITOR_MAIL_OPEN_NO_CURL;
    return EDITOR_MAIL_OPEN_READY;
}

static bool mail_argument_space(char byte) {
    return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n' || byte == '\v' || byte == '\f';
}

int editor_mail_open_arguments(const EditorState *editor, StrView args, Str *folder) {
    str_clear(folder);
    int account = -1;
    bool first = true;
    size_t i = 0;
    while (i < args.len) {
        while (i < args.len && mail_argument_space(args.ptr[i])) ++i;
        const size_t start = i;
        while (i < args.len && !mail_argument_space(args.ptr[i])) ++i;
        if (i == start) break;
        const StrView word = sv_sub(args, start, i - start);
        if (first) {
            account = editor_mail_account_match(editor, word);
            first = false;
            if (account >= 0) continue;
        }
        if (folder->len) str_push(folder, ' ');
        str_append(folder, word);
    }
    return account;
}

bool editor_mail_open_target(const EditorState *editor, const MailSessionCore *session,
                             bool fresh, StrView folder, int *account, Str *mailbox) {
    if (*account < 0) *account = session->account;
    if (folder.len) {
        const MailAccount *selected = editor_mail_account_at(editor, *account);
        const MailFolderList *folders = selected ? editor_mail_folders_get(editor, str_view(&selected->id)) : NULL;
        str_free(mailbox);
        *mailbox = editor_mail_folder_resolve(folders, folder);
        return true;
    }
    if (!fresh && *account == session->account) return false;
    str_set(mailbox, SV_LIT("INBOX"));
    return true;
}

void editor_mail_session_open_list(MailSessionCore *session, int account, StrView mailbox, int current_row) {
    if (session->view == MAIL_VIEW_FOLDERS) session->folders_row = current_row;
    session->view = MAIL_VIEW_LIST;
    session->account = account;
    session->picking = false;
    session->pending_d = false;
    editor_mail_list_reset(&session->list, mailbox, SV_LIT(""));
    ++session->generation;
    ++session->loading;
    session->list_row = 0;
    str_clear(&session->status);
}

void editor_mail_session_begin_search(MailSessionCore *session, StrView mailbox, StrView query) {
    session->view = MAIL_VIEW_LIST;
    editor_mail_list_reset(&session->list, mailbox, query);
    ++session->generation;
    ++session->loading;
    str_clear(&session->status);
}

void editor_mail_session_return_to_list(MailSessionCore *session) {
    session->view = MAIL_VIEW_LIST;
    editor_mail_images_reset(session);
    session->pending_d = false;
    str_clear(&session->status);
    ++session->generation;
    session->loading = 0;
}

EditorMailRefreshAction editor_mail_session_refresh_action(const MailSessionCore *session) {
    if (session->view == MAIL_VIEW_FOLDERS) return EDITOR_MAIL_REFRESH_FOLDERS;
    if (session->list.search.len) return EDITOR_MAIL_REFRESH_SEARCH;
    if (!session->list.loaded || !session->list.msgs.len)
        return session->view == MAIL_VIEW_LIST ? EDITOR_MAIL_REFRESH_REOPEN : EDITOR_MAIL_REFRESH_NONE;
    return EDITOR_MAIL_REFRESH_FETCH;
}

bool editor_mail_session_refresh_due(const MailSessionCore *session, double now) {
    return session->view == MAIL_VIEW_LIST && session->list.loaded && session->loading <= 0 &&
           !session->list.search.len && now - session->last_refresh >= 180.0;
}

void editor_mail_list_uid_range(const MailListState *list, uint32_t *first_uid, uint32_t *last_uid) {
    *first_uid = list->msgs.len ? list->msgs.items[0].uid : 0;
    *last_uid = *first_uid;
    for (size_t i = 1; i < list->msgs.len; ++i) {
        const uint32_t uid = list->msgs.items[i].uid;
        if (uid < *first_uid) *first_uid = uid;
        if (uid > *last_uid) *last_uid = uid;
    }
}

static void free_setup(void *payload) {
    EditorMailSetup *setup = payload;
    wipe_secret(&setup->account.oauth_client_secret);
    mail_account_free(&setup->account);
    wipe_secret(&setup->password);
    str_free(&setup->error);
    str_free(&setup->store_error);
    mail_folder_list_free(&setup->folders);
    free(setup);
}

EditorMailJobResult *editor_mail_setup_new(void) {
    EditorMailSetup *setup = xcalloc(1, sizeof(*setup));
    mail_account_init(&setup->account);
    return editor_mail_job_result_new(setup, free_setup);
}

EditorMailSetupEmail editor_mail_setup_email(EditorMailSetup *setup, const EditorState *editor,
                                           StrView input, bool google_ready, Str *email) {
    str_free(email);
    *email = mail_trim(input);
    const StrView address = str_view(email);
    if (!address.len && google_ready) return EDITOR_MAIL_SETUP_BROWSER;
    if (!mail_is_plain_email(address)) return EDITOR_MAIL_SETUP_INVALID;
    MailAccount *account = &setup->account;
    const MailAccount *existing = editor_mail_account_at(editor, editor_mail_account_find_email(editor, address));
    if (existing) mail_account_copy(account, existing);
    str_set(&account->email, address);
    const MailProvider *provider = mail_provider_for_email(address);
    if (!provider) {
        str_set(&account->provider, SV_LIT("custom"));
        return EDITOR_MAIL_SETUP_CUSTOM;
    }
    str_set(&account->provider, str_view(&provider->id));
    str_clear(&account->imap_host);
    str_clear(&account->smtp_host);
    mail_apply_provider_defaults(account);
    return EDITOR_MAIL_SETUP_PRESET;
}

void editor_mail_setup_host(StrView input, Str *host, int *port, int default_port) {
    Str name = mail_trim(input);
    const size_t colon = sv_rfind_char(str_view(&name), ':');
    *port = default_port;
    if (colon != SV_NPOS && colon + 1 < name.len) {
        const long parsed = strtol(str_cstr(&name) + colon + 1, NULL, 10);
        *port = parsed < INT_MIN || parsed > INT_MAX ? 0 : (int)parsed;
        str_truncate(&name, colon);
    }
    str_free(host);
    *host = name;
}

StrView editor_mail_setup_command(StrView args, Str *client_path) {
    Str trimmed = mail_trim(args);
    const StrView input = str_view(&trimmed);
    const size_t space = sv_find_char(input, ' ', 0);
    const StrView first = space == SV_NPOS ? input : sv_make(input.ptr, space);
    StrView provider = SV_LIT("");
    if (sv_eq_ignore_ascii_case(first, SV_LIT("google")) || sv_eq_ignore_ascii_case(first, SV_LIT("gmail"))) {
        provider = SV_LIT("google");
        if (space != SV_NPOS) {
            Str path = mail_trim(sv_make(input.ptr + space + 1, input.len - space - 1));
            str_free(client_path);
            *client_path = path;
        }
    } else if (sv_eq_ignore_ascii_case(first, SV_LIT("microsoft")) ||
               sv_eq_ignore_ascii_case(first, SV_LIT("outlook"))) {
        provider = SV_LIT("microsoft");
    }
    str_free(&trimmed);
    return provider;
}

void editor_mail_setup_provider(EditorMailSetup *setup, StrView provider) {
    str_set(&setup->account.oauth_provider, provider);
    Str preset = mail_preset_for_oauth(provider);
    str_free(&setup->account.provider);
    setup->account.provider = preset;
    mail_apply_provider_defaults(&setup->account);
    setup->browser = true;
}

EditorMailSetupStep editor_mail_setup_name_step(const EditorMailSetup *setup, bool submitting_name) {
    if (!submitting_name) {
        return setup->browser && mail_have_oauth_client(str_view(&setup->account.oauth_provider))
                   ? EDITOR_MAIL_SETUP_SIGN_IN : EDITOR_MAIL_SETUP_NAME;
    }
    return setup->browser ? EDITOR_MAIL_SETUP_OAUTH_CLIENT : EDITOR_MAIL_SETUP_PASSWORD;
}

Str editor_mail_setup_server_prompt(const EditorMailSetup *setup, bool smtp) {
    const MailAccount *account = &setup->account;
    const Str *host = smtp ? &account->smtp_host : &account->imap_host;
    Str initial = STR_INIT;
    if (host->len) {
        str_appendf(&initial, "%s:%d", str_cstr(host), smtp ? account->smtp_port : account->imap_port);
    } else {
        StrView domain = str_view(&account->email);
        const size_t at = sv_find_char(domain, '@', 0);
        if (at != SV_NPOS) domain = sv_make(domain.ptr + at + 1, domain.len - at - 1);
        str_append_cstr(&initial, smtp ? "smtp." : "imap.");
        str_append(&initial, domain);
        if (smtp) str_append_cstr(&initial, ":465");
    }
    return initial;
}

void editor_mail_setup_set_server(EditorMailSetup *setup, StrView input, bool smtp) {
    MailAccount *account = &setup->account;
    if (smtp) editor_mail_setup_host(input, &account->smtp_host, &account->smtp_port, 465);
    else editor_mail_setup_host(input, &account->imap_host, &account->imap_port, 993);
}

Str editor_mail_setup_password_title(const EditorMailSetup *setup) {
    const MailAccount *account = &setup->account;
    const MailProvider *provider = mail_provider_by_id(str_view(&account->provider));
    Str title = STR_INIT;
    if (provider) {
        str_appendf(&title, "%s app password for %s  (%s)", str_cstr(&provider->label), str_cstr(&account->email),
                    str_cstr(&provider->password_help));
    } else {
        str_appendf(&title, "Password for %s", str_cstr(&account->email));
    }
    return title;
}

void editor_mail_setup_name(EditorMailSetup *setup, StrView input) {
    Str name = mail_trim(input);
    str_free(&setup->account.name);
    setup->account.name = name;
}

void editor_mail_setup_method(EditorMailSetup *setup, bool browser, StrView provider) {
    setup->browser = browser;
    if (browser) {
        str_set(&setup->account.oauth_provider, provider);
        setup->account.oauth2 = false;
    } else {
        str_clear(&setup->account.oauth_provider);
    }
}

bool editor_mail_setup_password(EditorMailSetup *setup, StrView input) {
    wipe_secret(&setup->password);
    const bool gmail = sv_eq_cstr(str_view(&setup->account.provider), "gmail");
    for (size_t i = 0; i < input.len; ++i)
        if (!gmail || input.ptr[i] != ' ') str_push(&setup->password, input.ptr[i]);
    return setup->password.len != 0;
}

void editor_mail_choose_secret_store(MailAccount *account) {
    str_set(&account->secret, SV_LIT("keychain"));
    str_clear(&account->secret_command);
#if !defined(__APPLE__) && !defined(_WIN32)
    Str name = mail_keychain_name();
    if (sv_eq_cstr(str_view(&name), "a private file")) str_set(&account->secret, SV_LIT("vault"));
    str_free(&name);
#endif
}

bool editor_mail_setup_choose_store(EditorMailSetup *setup) {
    MailAccount *account = &setup->account;
    StrView type = str_view(&account->secret);
    if (!type.len || sv_eq_cstr(type, "keychain") || sv_eq_cstr(type, "file"))
        editor_mail_choose_secret_store(account);
    return sv_eq_cstr(str_view(&account->secret), "vault");
}

bool editor_mail_setup_commit(EditorMailSetup *setup, EditorState *editor) {
    MailAccount *account = &setup->account;
    str_clear(&account->oauth_provider);
    editor_mail_account_upsert(editor, account);
    const bool saved = editor_mail_accounts_save(editor);
    mail_forget_access_token(account);
    editor_mail_secret_store(editor, str_view(&account->id), str_view(&setup->password));
    editor_mail_folders_remove(editor, str_view(&account->id));
    setup->cache_epoch = editor->mail_secret_epoch_;
    return saved;
}

void editor_mail_setup_probe(EditorMailSetup *setup, const MailCancel *cancel) {
    const MailLogin login = {setup->account, setup->password};
    setup->stored = mail_store_secret(&setup->account, str_view(&setup->password), &setup->store_error, true);
    mail_list_folders(&login, &setup->folders, &setup->error, cancel);
    wipe_secret(&setup->password);
}

size_t editor_mail_setup_complete(EditorMailSetup *setup, EditorState *editor) {
    const StrView id = str_view(&setup->account.id);
    if (setup->error.len) {
        if (setup->cache_epoch == editor->mail_secret_epoch_) editor_mail_secret_forget(editor, id);
        return 0;
    }
    const size_t found = setup->folders.len;
    editor_mail_folders_store(editor, id, str_view(&setup->account.email), &setup->folders);
    return found;
}

static void free_oauth_job(void *payload) {
    EditorMailOAuthJob *job = payload;
    mail_oauth_listener_close(&job->listener);
    wipe_secret(&job->account.oauth_client_secret);
    wipe_secret(&job->client.oauth_client_secret);
    mail_account_free(&job->account);
    mail_account_free(&job->client);
    mail_oauth_provider_free(&job->provider);
    mail_folder_list_free(&job->folders);
    str_free(&job->error);
    str_free(&job->warning);
    wipe_secret(&job->refresh_token);
    str_free(&job->url);
    str_free(&job->redirect);
    wipe_secret(&job->verifier);
    wipe_secret(&job->state);
    free(job);
}

EditorMailJobResult *editor_mail_oauth_prepare(const MailAccount *account) {
    EditorMailOAuthJob *job = xcalloc(1, sizeof(*job));
    mail_account_init(&job->account);
    mail_account_init(&job->client);
    mail_oauth_listener_init(&job->listener);
    mail_account_copy(&job->account, account);
    if (!mail_account_oauth_provider(account, &job->provider)) {
        str_appendf(&job->error, "no browser sign-in is known for %s", str_cstr(&account->email));
    } else {
        mail_account_copy(&job->client, account);
        mail_fill_oauth_client(&job->client);
        if (!job->client.oauth_client_id.len)
            str_appendf(&job->error, "%s sign-in needs a client ID (see :help mail)", str_cstr(&job->provider.label));
        else if (!mail_is_safe_auth_url(str_view(&job->provider.auth_url)) ||
                 !mail_is_safe_auth_url(str_view(&job->provider.token_url)))
            str_set(&job->error, SV_LIT("sign-in addresses must be https:// -- check oauth_auth_url / oauth_token_url"));
    }
    return editor_mail_job_result_new(job, free_oauth_job);
}

static bool fill_oauth_random(size_t count, Str *token) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (!mail_secure_random(count, token)) return false;
    for (size_t i = 0; i < token->len; ++i)
        token->ptr[i] = alphabet[(unsigned char)token->ptr[i] & 63u];
    return true;
}

bool editor_mail_oauth_listen(EditorMailOAuthJob *job) {
    if (job->error.len || !mail_oauth_listener_listen(&job->listener, &job->error)) return false;
    if (!fill_oauth_random(64, &job->verifier) || !fill_oauth_random(24, &job->state)) {
        str_set(&job->error, SV_LIT("no secure random source for sign-in"));
        return false;
    }
    str_appendf(&job->redirect, "http://%s:%d", str_cstr(&job->provider.redirect_host), job->listener.port);
    Str challenge = mail_pkce_challenge(str_view(&job->verifier));
    job->url = mail_oauth_authorize_url(&job->provider, str_view(&job->client.oauth_client_id),
                                       str_view(&job->redirect), str_view(&job->state), str_view(&challenge),
                                       str_view(&job->account.email));
    str_free(&challenge);
    return true;
}

static void oauth_log(StrView message) {
    mail_log(message);
    const char *debug = getenv("MEP_MAIL_DEBUG");
    if (debug && *debug && strcmp(debug, "0") != 0) fprintf(stderr, "mep mail: %.*s\n", (int)message.len, message.ptr);
}

static void oauth_check_tokens(EditorMailOAuthJob *job, const MailOAuthTokens *tokens, const MailCancel *cancel) {
    if (tokens->error.len) {
        str_appendf(&job->error, "%s sign-in failed: %s", str_cstr(&job->provider.label), str_cstr(&tokens->error));
        return;
    }
    Str missing = mail_missing_mail_scope(&job->provider, str_view(&tokens->scope));
    const bool granted = !missing.len;
    str_free(&missing);
    if (!granted) {
        str_set(&job->error, SV_LIT("mail access not granted"));
        return;
    }
    MailAccount *account = &job->account;
    MailAccount *client = &job->client;
    if (tokens->email.len) {
        StrView actual = str_view(&tokens->email);
        if (account->email.len && !sv_eq_ignore_ascii_case(str_view(&account->email), actual)) {
            str_clear(&job->warning);
            str_appendf(&job->warning, "you signed in as %s, not %s -- set up %s",
                        str_cstr(&tokens->email), str_cstr(&account->email), str_cstr(&tokens->email));
        }
        str_set(&account->email, actual);
        str_set(&client->email, actual);
    }
    if (!account->name.len) str_set(&account->name, str_view(&tokens->name));
    if (!account->email.len || !mail_is_plain_email(str_view(&account->email))) {
        str_appendf(&job->error, "%s did not say which account signed in", str_cstr(&job->provider.label));
        return;
    }
    if (!account->provider.len || !account->imap_host.len) {
        str_free(&account->provider);
        account->provider = mail_preset_for_oauth(str_view(&job->provider.id));
        str_clear(&account->imap_host);
        str_clear(&account->smtp_host);
        mail_apply_provider_defaults(account);
        str_set(&client->provider, str_view(&account->provider));
        str_set(&client->imap_host, str_view(&account->imap_host));
        client->imap_port = account->imap_port;
        str_set(&client->smtp_host, str_view(&account->smtp_host));
        client->smtp_port = account->smtp_port;
        client->server_saves_sent = account->server_saves_sent;
    }
    str_set(&client->name, str_view(&account->name));
    str_set(&job->refresh_token, str_view(&tokens->refresh_token));
    Str error = STR_INIT;
    if (!mail_store_secret(account, str_view(&tokens->refresh_token), &error, true)) {
        str_clear(&job->warning);
        str_appendf(&job->warning, "the sign-in was not saved (%s) -- it lasts until mep exits", str_cstr(&error));
    }
    oauth_log(SV_LIT("sign-in tokens received; checking the mail server"));
    str_clear(&error);
    const MailLogin login = {*client, tokens->access_token};
    if (!mail_list_folders(&login, &job->folders, &error, cancel))
        str_appendf(&job->error, "signed in, but the mail server refused: %s", str_cstr(&error));
    str_free(&error);
}

void editor_mail_oauth_run(EditorMailOAuthJob *job, const MailCancel *cancel) {
    Str browser_error = STR_INIT;
    if (!mail_open_in_browser(str_view(&job->url), &browser_error)) {
        str_set(&job->warning, str_view(&browser_error));
        str_append_cstr(&job->warning, " -- paste the address from the clipboard into a browser");
    }
    str_free(&browser_error);
    oauth_log(SV_LIT("waiting for the browser sign-in redirect"));
    Str code = mail_oauth_listener_await_code(&job->listener, str_view(&job->state), 5 * 60 * 1000, cancel, &job->error);
    if (!code.len) {
        wipe_secret(&code);
        return;
    }
    oauth_log(SV_LIT("sign-in redirect received; exchanging the code"));
    MailOAuthTokens tokens = {0};
    mail_oauth_exchange_code(&job->provider, &job->client, str_view(&code), str_view(&job->verifier),
                             str_view(&job->redirect), cancel, &tokens);
    wipe_secret(&code);
    wipe_secret(&job->verifier);
    oauth_check_tokens(job, &tokens, cancel);
    wipe_secret(&tokens.access_token);
    wipe_secret(&tokens.refresh_token);
    mail_oauth_tokens_free(&tokens);
}

bool editor_mail_oauth_cancel(EditorState *editor) {
    const int job_id = editor->mail_signin_job_;
    if (job_id <= 0) return false;
    editor->mail_signin_job_ = 0;
    job_manager_kill(job_id);
    return true;
}

void editor_mail_oauth_track(EditorState *editor, EditorMailOAuthJob *job, int job_id) {
    editor->mail_signin_job_ = job_id;
    job->job_id = job_id;
    job->cache_epoch = editor->mail_secret_epoch_;
}

bool editor_mail_oauth_finish(EditorState *editor, const EditorMailOAuthJob *job) {
    if (editor->mail_signin_job_ != job->job_id) return false;
    editor->mail_signin_job_ = 0;
    return true;
}

bool editor_mail_oauth_commit(EditorState *editor, EditorMailOAuthJob *job, size_t *folders) {
    editor_mail_account_upsert(editor, &job->account);
    const bool saved = editor_mail_accounts_save(editor);
    const StrView id = str_view(&job->account.id);
    if (job->cache_epoch == editor->mail_secret_epoch_)
        editor_mail_secret_store(editor, id, str_view(&job->refresh_token));
    *folders = job->folders.len;
    editor_mail_folders_store(editor, id, str_view(&job->account.email), &job->folders);
    return saved;
}

Str editor_mail_folder_display(const EditorState *editor, int index, StrView raw) {
    const MailAccount *account = editor_mail_account_at(editor, index);
    const MailFolder *folder = account ?
        editor_mail_folder_find(editor_mail_folders_get(editor, str_view(&account->id)), raw) : NULL;
    return folder ? str_from(str_view(&folder->name)) : mail_decode_mailbox_name(raw);
}

StrView editor_mail_folder_role(const EditorState *editor, int index, StrView raw) {
    const MailAccount *account = editor_mail_account_at(editor, index);
    if (!account) return (StrView){0};
    if (account->trash.len && sv_eq(str_view(&account->trash), raw)) return SV_LIT("trash");
    if (account->archive.len && sv_eq(str_view(&account->archive), raw)) return SV_LIT("archive");
    const MailFolder *folder = editor_mail_folder_find(editor_mail_folders_get(editor, str_view(&account->id)), raw);
    return folder ? str_view(&folder->role) : (StrView){0};
}

static void mail_html_extract_inline(MailSessionCore *session, UMap *files, bool *shown_inline) {
    const MailMessage *message = &session->msg;
    for (size_t i = 0; i < message->attachments.len; ++i) {
        const MailAttachment *attachment = &message->attachments.items[i];
        if (!editor_mail_html_inline_attachment(message, attachment)) continue;
        const char *dir = editor_mail_image_directory(session);
        if (!*dir) break;
        Str path = str_printf("%s/cid-%zu", dir, i);
        if (fs_exists(str_cstr(&path)) || fs_write_file(str_cstr(&path), str_view(&attachment->data))) {
            umap_set(files, str_view(&attachment->content_id), str_view(&path));
            shown_inline[i] = true;
        } else {
            fs_remove(str_cstr(&path));
        }
        str_free(&path);
    }
}

static bool mail_html_fix_image(MailSessionCore *session, DomNode *image, const UMap *files, size_t *blocked) {
    umap_erase(&image->attrs, SV_LIT("srcset"));
    Str normalized = {0};
    EditorMailImageSource kind = editor_mail_html_image_source(umap_get_view(&image->attrs, SV_LIT("src")), &normalized);
    StrView local = {0};
    if (kind == EDITOR_MAIL_IMAGE_CID) {
        local = umap_get_view(files, str_view(&normalized));
    } else if (kind == EDITOR_MAIL_IMAGE_REMOTE) {
        local = editor_mail_images_note_remote(session, str_view(&normalized));
        if (!session->msg_images) ++*blocked;
    }
    str_free(&normalized);
    if (kind == EDITOR_MAIL_IMAGE_DATA) return true;
    umap_set(&image->attrs, SV_LIT("src"), local);
    // Keep descriptive alt text when the source is unavailable.
    return local.len || sv_trim(umap_get_view(&image->attrs, SV_LIT("alt"))).len;
}

static void mail_html_filter(MailSessionCore *session, DomNode *parent, const UMap *files, size_t *blocked) {
    for (size_t i = 0; i < parent->children.len;) {
        DomNode *node = parent->children.items[i];
        if (node->type == DOM_ELEMENT) {
            StrView tag = str_view(&node->tag);
            if (editor_mail_html_drop_element(tag) ||
                (sv_eq_cstr(tag, "img") && !mail_html_fix_image(session, node, files, blocked))) {
                dom_node_free(dom_node_list_take(&parent->children, i));
                continue;
            }
        }
        mail_html_filter(session, node, files, blocked);
        ++i;
    }
}

static void mail_html_insert_header(HtmlDoc *doc, HtmlDoc *header) {
    DomNode *top = doc->root;
    if (!top) return;
    for (size_t i = 0; i < top->children.len; ++i) {
        DomNode *child = top->children.items[i];
        if (sv_eq_cstr(str_view(&child->tag), "html")) {
            top = child;
            break;
        }
    }
    // Put the mail header beside the sender's body so its layout does not affect the header.
    size_t at = 0;
    for (size_t i = 0; top != doc->root && i < top->children.len; ++i) {
        if (sv_eq_cstr(str_view(&top->children.items[i]->tag), "body")) {
            at = i;
            break;
        }
    }
    if (header->root) {
        DomNodeList *children = &header->root->children;
        while (children->len) {
            DomNode *node = dom_node_list_take(children, children->len - 1);
            node->parent = top;
            dom_node_list_insert(&top->children, at, node);
        }
    }
    // The sender's styles come later in the cascade.
    DomNode *style = dom_node_new_element(SV_LIT("style"));
    DomNode *text = dom_node_new_text(SV_LIT(
        "html, body { background: #ffffff; color: #202124; } body { padding: 0 16px 16px 16px; }"));
    text->parent = style;
    style->parent = top;
    dom_node_list_push(&style->children, text);
    dom_node_list_insert(&top->children, 0, style);
}

void editor_mail_html_build(MailSessionCore *session, HtmlDoc *doc) {
    doc->extract_math = false;
    html_parse(str_view(&session->msg.html), doc, true, false);
    UMap files = {0};
    size_t count = session->msg.attachments.len;
    bool *shown_inline = count ? xcalloc(count, sizeof(*shown_inline)) : NULL;
    mail_html_extract_inline(session, &files, shown_inline);
    editor_mail_images_begin_page(session);
    size_t blocked = 0;
    if (doc->root) mail_html_filter(session, doc->root, &files, &blocked);
    umap_free(&files);
    strlist_free(&doc->scripts);

    Str markup = {0};
    editor_mail_html_header(&session->msg, shown_inline, blocked, &markup);
    free(shown_inline);
    HtmlDoc header;
    html_doc_init(&header);
    header.extract_math = false;
    html_parse(str_view(&markup), &header, false, false);
    str_free(&markup);
    mail_html_insert_header(doc, &header);
    html_doc_free(&header);
    html_compute_styles(doc);
}

bool editor_mail_needs_vault(const EditorState *editor) {
    for (size_t i = 0; i < editor_mail_account_count(editor); ++i) {
        StrView type = str_view(&editor_mail_account_at(editor, (int)i)->secret);
        if (sv_eq_cstr(type, "vault") || sv_eq_cstr(type, "file")) return true;
    }
    return false;
}

bool editor_mail_vault_unlocking(const EditorState *editor) {
    return editor->mail_vault_unlocking_;
}

static void vault_job_free(void *payload) {
    EditorMailVaultJob *job = payload;
    wipe_secret(&job->passphrase);
    str_free(&job->error);
    free(job);
}

EditorMailJobResult *editor_mail_vault_job_new(StrView passphrase, bool create) {
    EditorMailVaultJob *job = xcalloc(1, sizeof(*job));
    job->passphrase = str_from(passphrase);
    job->create = create;
    return editor_mail_job_result_new(job, vault_job_free);
}

void editor_mail_vault_job_start(EditorState *editor, EditorMailVaultJob *job) {
    editor->mail_vault_unlocking_ = true;
    job->cache_epoch = editor->mail_secret_epoch_;
}

void editor_mail_vault_job_run(EditorMailVaultJob *job) {
    job->unlocked = mail_vault_unlock(str_view(&job->passphrase), job->create, &job->error);
    wipe_secret(&job->passphrase);
    job->retry = !job->create && sv_starts_with(str_view(&job->error), SV_LIT("wrong passphrase"));
}

bool editor_mail_vault_job_finish(EditorState *editor, const EditorMailVaultJob *job) {
    editor->mail_vault_unlocking_ = false;
    if (job->cache_epoch == editor->mail_secret_epoch_) return true;
    if (job->unlocked) mail_vault_lock();
    return false;
}

size_t editor_mail_migrate_plain_secrets(EditorState *editor, StrList *errors, bool *saved) {
    ARRAY(int) moved = {0};
    for (size_t i = 0; i < editor_mail_account_count(editor); ++i) {
        const MailAccount *account = editor_mail_account_at(editor, (int)i);
        if (!sv_eq_cstr(str_view(&account->secret), "file")) continue;
        Str error = {0};
        Str secret = mail_resolve_secret(account, &error);
        MailAccount target = *account;  // Only the storage type changes for this write.
        target.secret = str_from_cstr("vault");
        bool stored = !secret.len || mail_store_secret(&target, str_view(&secret), &error, true);
        wipe_secret(&secret);
        str_free(&target.secret);
        if (stored) {
            array_push(&moved, (int)i);
            editor_mail_account_set_secret_type(editor, (int)i, SV_LIT("vault"));
        } else {
            Str notice = str_printf("Mail: could not move %s's password into the vault: %s",
                                    str_cstr(&account->email), str_cstr(&error));
            array_push(errors, notice);
        }
        str_free(&error);
    }

    // Keep the old files until the persisted accounts point to the vault.
    *saved = !moved.len || editor_mail_accounts_save(editor);
    for (size_t i = 0; i < moved.len; ++i) {
        int index = moved.items[i];
        if (*saved) mail_remove_plain_secret_file(editor_mail_account_at(editor, index));
        else editor_mail_account_set_secret_type(editor, index, SV_LIT("file"));
    }
    size_t count = *saved ? moved.len : 0;
    array_free(&moved);
    return count;
}

typedef struct MailRenderSpan {
    int row, start, end;
    const char *highlight;
    bool bold;
} MailRenderSpan;

typedef ARRAY(MailRenderSpan) MailRenderSpans;

typedef struct MailRender {
    StrList lines;
    MailRenderSpans spans;
    MailPaneRows rows;
    const char *footer;
} MailRender;

static void render_row(MailRender *out, Str line, MailRowKind kind, int account, int index, StrView path) {
    array_push(&out->lines, line);
    editor_mail_rows_add(&out->rows, kind, account, index, path);
}

static void render_text(MailRender *out, const char *line) {
    render_row(out, str_from_cstr(line), MAIL_ROW_NONE, -1, -1, (StrView){0});
}

static void render_span(MailRender *out, int start, int end, const char *highlight, bool bold) {
    array_push(&out->spans, ((MailRenderSpan){(int)out->lines.len - 1, start, end, highlight, bold}));
}

static void render_line_style(MailRender *out, const char *highlight) {
    size_t len = out->lines.items[out->lines.len - 1].len;
    if (len) render_span(out, 0, (int)len, highlight, false);
}

static void append_count(Str *text, size_t count, const char *word) {
    str_appendf(text, "%zu %s%s", count, word, count == 1 ? "" : "s");
}

static void sanitize_controls(Str *text, size_t start) {
    for (size_t i = start; i < text->len; ++i) {
        if ((unsigned char)text->ptr[i] < 0x20) text->ptr[i] = ' ';
    }
}

static void mail_text_lines(StrList *out, StrView text) {
    Str line = {0};
    size_t col = 0;
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (c == '\r') continue;
        if (c == '\n') {
            array_push(out, line);
            line = (Str){0};
            col = 0;
        } else if (c == '\t') {
            size_t spaces = 4 - col % 4;
            str_append_n(&line, "    ", spaces);
            col += spaces;
        } else {
            str_push(&line, c < 0x20 ? ' ' : (char)c);
            if ((c & 0xC0) != 0x80) ++col;
        }
    }
    array_push(out, line);
}

typedef struct MailDraftFile {
    Str path;
    int64_t modified;
} MailDraftFile;

static int draft_newest_first(const void *a, const void *b) {
    int64_t x = ((const MailDraftFile *)a)->modified;
    int64_t y = ((const MailDraftFile *)b)->modified;
    return (x < y) - (x > y);
}

static void render_drafts(MailRender *out, const char *dir) {
    if (!dir || !*dir) return;
    StrList names = {0};
    ARRAY(MailDraftFile) drafts = {0};
    fs_list_dir_native_order(dir, &names, SIZE_MAX);
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        if (!sv_eq_cstr(path_extension(name), "eml")) continue;
        MailDraftFile file = {.path = path_join(sv_from_cstr(dir), name), .modified = INT64_MIN};
        fs_mtime_ns(str_cstr(&file.path), &file.modified);
        array_push(&drafts, file);
    }
    strlist_free(&names);
    if (drafts.len) {
        qsort(drafts.items, drafts.len, sizeof(*drafts.items), draft_newest_first);
        render_text(out, "  Drafts on this computer");
        render_span(out, 2, 26, "MailSender", true);
    }
    for (size_t i = 0; i < drafts.len; ++i) {
        Str *path = &drafts.items[i].path;
        Str text = {0};
        StrList lines = {0};
        fs_read_file(str_cstr(path), &text);
        mail_text_lines(&lines, str_view(&text));
        MailDraft draft = {0};
        parse_draft_lines(&lines, &draft);
        Str line = str_from_cstr("      ");
        str_append(&line, draft.subject.len ? str_view(&draft.subject) : SV_LIT("(no subject)"));
        if (draft.to.len) {
            str_append_cstr(&line, "  ->  ");
            str_append(&line, str_view(&draft.to));
        }
        render_row(out, line, MAIL_ROW_DRAFT, -1, -1, str_view(path));
        mail_draft_free(&draft);
        strlist_free(&lines);
        str_free(&text);
        str_free(path);
    }
    array_free(&drafts);
}

static bool is_inbox(const MailFolder *folder) {
    return sv_eq_cstr(str_view(&folder->raw), "INBOX");
}

static void render_folder(MailRender *out, const MailFolder *folder, int account, size_t index) {
    Str line = str_from_cstr("      ");
    StrView leaf = str_view(&folder->name);
    for (size_t i = 0; i < folder->name.len; ++i) {
        if (folder->name.ptr[i] == folder->delim) {
            str_append_cstr(&line, "  ");
            leaf = sv_tail(str_view(&folder->name), i + 1);
        }
    }
    str_append(&line, leaf);
    render_row(out, line, folder->selectable ? MAIL_ROW_FOLDER : MAIL_ROW_NONE, account, (int)index, (StrView){0});
    if (!folder->selectable) render_line_style(out, "MailDate");
}

static void render_folders(const EditorState *editor, MailSessionCore *s, const char *draft_dir, MailRender *out) {
    StrView status = s->loading > 0 && !s->status.len ? SV_LIT("loading...") : str_view(&s->status);
    if (s->picking) {
        Str title = str_from_cstr("Move ");
        append_count(&title, s->pick_uids.len, "message");
        str_append_cstr(&title, " to...");
        editor_mail_session_set_title(s, str_view(&title), SV_LIT("Enter picks a folder, q cancels"), status);
        str_free(&title);
    } else {
        editor_mail_session_set_title(s, SV_LIT("Folders"), (StrView){0}, status);
    }
    size_t accounts = editor_mail_account_count(editor);
    for (size_t i = 0; i < accounts; ++i) {
        int index = (int)i;
        if (s->picking && index != s->account) continue;
        const MailAccount *account = editor_mail_account_at(editor, index);
        Str head = str_from_cstr("  ");
        if (account->name.len) {
            str_append(&head, str_view(&account->name));
            str_append_cstr(&head, " <");
        }
        str_append(&head, str_view(&account->email));
        if (account->name.len) str_push(&head, '>');
        render_row(out, head, MAIL_ROW_ACCOUNT, index, -1, (StrView){0});
        render_span(out, 2, (int)head.len, "MailSender", true);
        const MailFolderList *folders = editor_mail_folders_get(editor, str_view(&account->id));
        if (!folders) {
            render_row(out, str_from_cstr("      INBOX"), MAIL_ROW_FOLDER, index, -1, (StrView){0});
            render_text(out, "      (listing folders...)");
            render_line_style(out, "MailDate");
        } else {
            for (size_t j = folders->len; j > 0; --j)
                if (is_inbox(&folders->items[j - 1])) render_folder(out, &folders->items[j - 1], index, j - 1);
            for (size_t j = 0; j < folders->len; ++j)
                if (!is_inbox(&folders->items[j])) render_folder(out, &folders->items[j], index, j);
        }
        render_text(out, "");
    }
    if (!s->picking) render_drafts(out, draft_dir);
}

static void render_summary(MailRender *out, const MailSummary *summary, int account, int index, bool sent,
                           long long now) {
    bool unseen = !mail_summary_has_flag(summary, SV_LIT("\\Seen"));
    bool flagged = mail_summary_has_flag(summary, SV_LIT("\\Flagged"));
    Str who = {0};
    if (sent && summary->to.len) {
        Str address = mail_address_short(&summary->to.items[0]);
        str_append_cstr(&who, "To: ");
        str_append(&who, str_view(&address));
        str_free(&address);
    } else if (summary->from.len) {
        who = mail_address_short(&summary->from.items[0]);
    }
    Str raw_date = mail_format_list_date(summary->date, now);
    Str date = mail_fit_width(str_view(&raw_date), 10);
    Str sender = mail_fit_width(str_view(&who), 24);
    Str line = str_printf(" %c%c%c%c  ", unseen ? 'N' : ' ', flagged ? '*' : ' ',
                          mail_summary_has_flag(summary, SV_LIT("\\Answered")) ? 'r' : ' ',
                          summary->has_attachment ? '@' : ' ');
    str_append(&line, str_view(&date));
    str_append_cstr(&line, "  ");
    int sender_col = (int)line.len;
    str_append(&line, str_view(&sender));
    str_append_cstr(&line, "  ");
    size_t subject_col = line.len;
    str_append(&line, summary->subject.len ? str_view(&summary->subject) : SV_LIT("(no subject)"));
    sanitize_controls(&line, subject_col);
    render_row(out, line, MAIL_ROW_MESSAGE, account, index, (StrView){0});
    if (unseen) render_span(out, 1, 2, "MailNew", true);
    if (flagged) render_span(out, 2, 3, "MailFlagged", true);
    render_span(out, 7, 7 + (int)date.len, "MailDate", false);
    if (unseen) render_span(out, sender_col, (int)line.len, "MailUnread", true);
    render_span(out, sender_col, sender_col + (int)mail_display_width(str_view(&sender)), "MailSender", unseen);
    str_free(&sender);
    str_free(&date);
    str_free(&raw_date);
    str_free(&who);
}

static void render_list(const EditorState *editor, MailSessionCore *s, long long now, MailRender *out) {
    const MailAccount *account = editor_mail_account_at(editor, s->account);
    MailListState *list = &s->list;
    StrView raw = str_view(&list->mailbox);
    Str folder = editor_mail_folder_display(editor, s->account, raw);
    Str title = {0};
    if (list->search.len) {
        str_append_cstr(&title, "Search \"");
        str_append(&title, str_view(&list->search));
        str_append_cstr(&title, "\" in ");
    }
    str_append(&title, str_view(&folder));
    Str rest = account ? str_from(str_view(&account->email)) : (Str){0};
    bool failed = list->loaded && !list->msgs.len && s->status.len;
    if (list->loaded && !failed) {
        size_t unread = 0;
        for (size_t i = 0; i < list->msgs.len; ++i)
            if (!mail_summary_has_flag(&list->msgs.items[i], SV_LIT("\\Seen"))) ++unread;
        size_t total = !list->search.len && list->exists ? list->exists : list->msgs.len;
        str_append_cstr(&rest, "   ");
        append_count(&rest, total, list->search.len ? "match" : "message");
        if (unread) str_appendf(&rest, ", %zu unread", unread);
    }
    StrView status = str_view(&s->status);
    if (s->loading > 0 && !status.len) status = sv_from_cstr(list->loaded ? "syncing..." : "loading...");
    editor_mail_session_set_title(s, str_view(&title), str_view(&rest), status);
    str_free(&rest);
    str_free(&title);
    str_free(&folder);
    if (!list->loaded && s->loading > 0) {
        render_text(out, "  Loading...");
        render_line_style(out, "MailDate");
        return;
    }
    if (failed) {
        render_text(out, "  Could not load this folder (the reason is in the header). $ tries again.");
        render_line_style(out, "MailDate");
    } else if (list->loaded && !list->msgs.len) {
        render_text(out, list->search.len ? "  Nothing matched." : "  This folder is empty.");
        render_line_style(out, "MailDate");
    }
    bool sent = sv_eq_cstr(editor_mail_folder_role(editor, s->account, raw), "sent");
    for (size_t i = 0; i < list->msgs.len; ++i)
        render_summary(out, &list->msgs.items[i], s->account, (int)i, sent, now);
    if (!list->search.len && list->min_seq > 1) {
        uint32_t older = list->min_seq - 1;
        uint32_t count = older < EDITOR_MAIL_PAGE_SIZE ? older : EDITOR_MAIL_PAGE_SIZE;
        Str line = str_from_cstr("  ... ");
        append_count(&line, older, "older message");
        str_appendf(&line, " -- Enter or + loads %" PRIu32 " more", count);
        render_text(out, "");
        render_row(out, line, MAIL_ROW_LOAD_MORE, s->account, -1, (StrView){0});
        render_line_style(out, "MailDate");
    }
}

static void render_message_header(MailRender *out, StrView label, StrView value) {
    if (!value.len) return;
    Str line = str_from(label);
    str_append(&line, value);
    sanitize_controls(&line, label.len);
    render_row(out, line, MAIL_ROW_NONE, -1, -1, (StrView){0});
    render_span(out, 0, (int)label.len, "MailHeader", true);
}

static void render_message(MailSessionCore *s, MailRender *out) {
    const MailMessage *message = &s->msg;
    StrView status = str_view(&s->status);
    if (!s->msg_loaded) {
        int index = editor_mail_list_index(&s->list, s->msg_uid);
        StrView subject = index >= 0 ? str_view(&s->list.msgs.items[index].subject) : (StrView){0};
        editor_mail_session_set_title(s, subject.len ? subject : SV_LIT("(no subject)"), (StrView){0},
                                      status.len ? status : SV_LIT("loading..."));
        render_text(out, status.len ? str_cstr(&s->status) : "Loading message...");
        render_line_style(out, "MailDate");
        return;
    }
    StrView subject = message->subject.len ? str_view(&message->subject) : SV_LIT("(no subject)");
    editor_mail_session_set_title(s, subject, (StrView){0}, status);
    Str line = str_from_cstr("Subject: ");
    str_append(&line, subject);
    render_row(out, line, MAIL_ROW_NONE, -1, -1, (StrView){0});
    render_span(out, 0, 8, "MailHeader", true);
    render_span(out, 9, 9 + (int)mail_display_width(subject), "MailTitle", true);
    Str from = editor_mail_display_addresses(&message->from);
    Str reply = editor_mail_display_addresses(&message->reply_to);
    Str to = editor_mail_display_addresses(&message->to);
    Str cc = editor_mail_display_addresses(&message->cc);
    Str date = message->date >= 0 ? mail_format_long_date(message->date) : str_from(str_view(&message->date_raw));
    render_message_header(out, SV_LIT("From:    "), str_view(&from));
    if (message->reply_to.len && !sv_eq(str_view(&reply), str_view(&from))) {
        Str value = str_from_cstr(" ");
        str_append(&value, str_view(&reply));
        render_message_header(out, SV_LIT("Reply-To:"), str_view(&value));
        str_free(&value);
    }
    render_message_header(out, SV_LIT("To:      "), str_view(&to));
    render_message_header(out, SV_LIT("Cc:      "), str_view(&cc));
    render_message_header(out, SV_LIT("Date:    "), str_view(&date));
    str_free(&from);
    str_free(&reply);
    str_free(&to);
    str_free(&cc);
    str_free(&date);
    for (size_t i = 0; i < message->attachments.len; ++i) {
        const MailAttachment *att = &message->attachments.items[i];
        Str size = mail_human_size(att->data.len);
        Str attachment = str_printf("Attach:  [%zu] ", i + 1);
        str_append(&attachment, str_view(&att->filename));
        str_append_cstr(&attachment, "  (");
        str_append(&attachment, str_view(&att->content_type));
        str_append_cstr(&attachment, ", ");
        str_append(&attachment, str_view(&size));
        str_push(&attachment, ')');
        render_row(out, attachment, MAIL_ROW_ATTACHMENT, s->account, (int)i, (StrView){0});
        render_span(out, 0, 7, "MailHeader", true);
        render_span(out, 9, (int)attachment.len, "MailNew", false);
        str_free(&size);
    }
    if (message->html.len) {
        render_text(out, message->text_from_html ? "         (text from the message's HTML -- v shows it rendered)"
                                                 : "         (v shows the HTML version)");
        render_line_style(out, "MailDate");
    }
    render_text(out, "----------------------------------------");
    render_line_style(out, "MailDate");
    render_text(out, "");
    StrList lines = {0};
    mail_text_lines(&lines, str_view(&message->text));
    bool in_signature = false;
    for (size_t i = 0; i < lines.len; ++i) {
        Str body = lines.items[i];
        if (sv_eq_cstr(str_view(&body), "-- ")) in_signature = true;
        render_row(out, body, MAIL_ROW_NONE, -1, -1, (StrView){0});
        if (body.len && body.ptr[0] == '>') render_line_style(out, "MailQuote");
        else if (in_signature) render_line_style(out, "MailRead");
    }
    array_free(&lines);
}

static void render_mail_view(const EditorState *editor, MailSessionCore *session,
                        const char *draft_dir, long long now, MailRender *out) {
    switch (session->view) {
        case MAIL_VIEW_FOLDERS:
            out->footer = session->picking ? "Enter move here  q cancel"
                                          : "Enter open  c compose  $ reload  q close  ? help";
            render_folders(editor, session, draft_dir, out);
            break;
        case MAIL_VIEW_LIST:
            out->footer = "Enter read  c new  r/R/f reply/all/fwd  dd delete  a archive  M move  s star  "
                          "U unread  $ refresh  S search  - folders  ? help";
            render_list(editor, session, now, out);
            break;
        case MAIL_VIEW_MESSAGE:
            out->footer = "q back  J/K next/prev  r/R/f reply/all/fwd  dd delete  a archive  M move  s star  "
                          "U unread  ? help";
            render_message(session, out);
            break;
    }
}

static void free_mail_render(MailRender *out) {
    strlist_free(&out->lines);
    array_free(&out->spans);
    editor_mail_rows_free(&out->rows);
}

const char *editor_mail_render_buffer(EditorState *editor, MailSessionCore *session,
                                      BufferCore *buffer, Pane *pane, int ns, long long now) {
    MailRender output = {0};
    Str drafts = {0};
    if (session->view == MAIL_VIEW_FOLDERS && !session->picking) drafts = editor_mail_drafts_dir();
    render_mail_view(editor, session, str_cstr(&drafts), now, &output);
    str_free(&drafts);

    if (!output.lines.len) strlist_push_cstr(&output.lines, "");
    strlist_free(&buffer->lines);
    buffer->lines = output.lines;
    output.lines = (StrList){0};
    buffer->modified = false;
    editor_buffer_undo_reset(buffer, false);
    folds_list_free(&buffer->folds);
    buffer->hide_line_numbers = true;
    const bool message = session->view == MAIL_VIEW_MESSAGE;
    buffer->row_cursor = !message;
    buffer->no_wrap = !message;
    editor_mail_session_take_rows(session, &output.rows);

    editor_decorations_remove(&buffer->decorations, ns);
    for (size_t i = 0; i < output.spans.len; ++i) {
        const MailRenderSpan *span = &output.spans.items[i];
        Decoration decoration;
        editor_decoration_init(&decoration);
        decoration.row = span->row;
        decoration.col_start = span->start;
        decoration.col_end = span->end;
        str_set(&decoration.hl_group, sv_from_cstr(span->highlight));
        decoration.bold = span->bold;
        editor_buffer_add_decoration(buffer, ns, &decoration);
    }
    const char *footer = output.footer;
    free_mail_render(&output);
    ++editor->change_epoch_;

    if (pane) {
        const int last = (int)buffer->lines.len - 1;
        if (pane->cursor.row < 0) pane->cursor.row = 0;
        if (pane->cursor.row > last) pane->cursor.row = last;
        if (!message) pane->cursor.col = 0;
    }
    return footer;
}

size_t editor_mail_draft_attachment_row(const BufferCore *buffer) {
    size_t row = 0;
    while (row < buffer->lines.len &&
           sv_find_char(str_view(&buffer->lines.items[row]), ':', 0) != SV_NPOS)
        ++row;
    return row;
}

void editor_mail_draft_insert_attachment(BufferCore *buffer, size_t row, StrView path) {
    Str line = str_from_cstr("Attach: ");
    str_append(&line, path);
    array_insert(&buffer->lines, row, line);
    buffer->modified = true;
}

void editor_mail_draft_place_cursor(const BufferCore *buffer, Pane *pane, bool in_body) {
    if (!buffer->lines.len) return;
    size_t row = 1;
    if (in_body) {
        for (size_t i = 0; i < buffer->lines.len; ++i) {
            if (!buffer->lines.items[i].len) {
                row = i + 1;
                break;
            }
        }
    }
    if (row >= buffer->lines.len) row = buffer->lines.len - 1;
    pane->cursor.row = (int)row;
    pane->cursor.col = in_body ? 0 : (int)buffer->lines.items[row].len;
}

Pane *editor_mail_pane_showing(EditorState *editor, int buffer_id) {
    if (editor->float_node_ && editor->float_node_->pane.buffer_id == buffer_id)
        return &editor->float_node_->pane;
    if (!editor->projects_.len) return NULL;
    Project *project = &editor->projects_.items[editor->active_project_];
    if (!project->workspaces.len) return NULL;
    Workspace *workspace = &project->workspaces.items[project->active_workspace];
    if (!workspace->tabs.len) return NULL;
    Tab *tab = &workspace->tabs.items[workspace->active_tab];
    if (!editor->float_node_) {
        SplitNode *active = editor_split_find(tab->root, tab->active_pane_id);
        if (active && active->pane.buffer_id == buffer_id) return &active->pane;
    }
    int id = editor_split_find_buffer(tab->root, buffer_id);
    SplitNode *node = id >= 0 ? editor_split_find(tab->root, id) : NULL;
    return node ? &node->pane : NULL;
}

void editor_mail_set_cursor(Pane *pane, const BufferCore *buffer, int row) {
    if (!pane) return;
    int last = buffer->lines.len ? (int)buffer->lines.len - 1 : 0;
    pane->cursor.row = row < 0 ? 0 : row > last ? last : row;
    pane->cursor.col = 0;
    if (pane->cursor.row < pane->scroll_row)
        pane->scroll_row = pane->cursor.row > 2 ? pane->cursor.row - 2 : 0;
}

uint32_t editor_mail_cursor_uid(const MailSessionCore *session, int row) {
    if (session->view != MAIL_VIEW_LIST) return 0;
    const MailPaneRow *entry = editor_mail_pane_row(session, row);
    if (!entry || entry->kind != MAIL_ROW_MESSAGE || entry->index < 0 ||
        (size_t)entry->index >= session->list.msgs.len) return 0;
    return session->list.msgs.items[entry->index].uid;
}

int editor_mail_step_index(const MailSessionCore *session, int delta) {
    int index = editor_mail_list_index(&session->list, session->msg_uid);
    int64_t next = (int64_t)index + delta;
    return index >= 0 && next >= 0 && (uint64_t)next < session->list.msgs.len && next <= INT_MAX ? (int)next : -1;
}

void editor_mail_show_folders(MailSessionCore *session, int row) {
    if (session->view == MAIL_VIEW_LIST) session->list_row = row;
    session->view = MAIL_VIEW_FOLDERS;
    str_clear(&session->status);
    session->pending_d = false;
}

EditorMailSelection editor_mail_activate_row(const EditorState *editor, MailSessionCore *session, int row) {
    EditorMailSelection selection = {
        .action = session->view == MAIL_VIEW_MESSAGE ? EDITOR_MAIL_ACTIVATE_PASS : EDITOR_MAIL_ACTIVATE_CONSUME
    };
    const MailPaneRow *entry = editor_mail_pane_row(session, row);
    if (!entry) return selection;
    selection.account = entry->account;
    selection.index = entry->index;
    switch (entry->kind) {
        case MAIL_ROW_ACCOUNT:
            selection.action = session->picking ? EDITOR_MAIL_ACTIVATE_CONSUME : EDITOR_MAIL_ACTIVATE_MAILBOX;
            selection.value = SV_LIT("INBOX");
            break;
        case MAIL_ROW_FOLDER: {
            const MailAccount *account = editor_mail_account_at(editor, entry->account);
            const MailFolderList *folders = account ? editor_mail_folders_get(editor, str_view(&account->id)) : NULL;
            selection.value = SV_LIT("INBOX");
            if (folders && entry->index >= 0 && (size_t)entry->index < folders->len)
                selection.value = str_view(&folders->items[entry->index].raw);
            session->folders_row = row;
            selection.action = session->picking ? EDITOR_MAIL_ACTIVATE_MOVE : EDITOR_MAIL_ACTIVATE_MAILBOX;
            break;
        }
        case MAIL_ROW_DRAFT:
            session->folders_row = row;
            selection.value = str_view(&entry->path);
            selection.action = EDITOR_MAIL_ACTIVATE_DRAFT;
            break;
        case MAIL_ROW_MESSAGE: selection.action = EDITOR_MAIL_ACTIVATE_MESSAGE; break;
        case MAIL_ROW_LOAD_MORE: selection.action = EDITOR_MAIL_ACTIVATE_MORE; break;
        case MAIL_ROW_ATTACHMENT: selection.action = EDITOR_MAIL_ACTIVATE_ATTACHMENT; break;
        case MAIL_ROW_NONE: break;
    }
    return selection;
}

bool editor_mail_move_already_archived(const EditorState *editor, const MailSessionCore *session, StrView role) {
    return sv_eq_cstr(role, "archive") &&
           sv_eq_cstr(editor_mail_folder_role(editor, session->account, str_view(&session->list.mailbox)), "archive");
}

EditorMailMoveView editor_mail_move_view(const EditorMailMoveJob *job, const MailSessionCore *session) {
    if (session->view != MAIL_VIEW_MESSAGE) return EDITOR_MAIL_MOVE_KEEP_LIST;
    return (size_t)job->first_index < session->list.msgs.len
               ? EDITOR_MAIL_MOVE_OPEN_NEXT : EDITOR_MAIL_MOVE_BACK_TO_LIST;
}

bool editor_mail_move_finish(EditorState *editor, EditorMailMoveJob *job, MailSessionCore *session,
                             const MailAccount *account, Str *status) {
    editor_mail_folders_store(editor, str_view(&account->id), str_view(&account->email), &job->discovered_folders);
    if (job->error.len) {
        return editor_mail_move_restore(job, session) && session->view != MAIL_VIEW_MESSAGE;
    }
    const StrView role = str_view(&job->role);
    const char *verb = sv_eq_cstr(role, "trash") ? "Deleted" : sv_eq_cstr(role, "archive") ? "Archived" : "Moved";
    str_appendf(status, "Mail: %s %zu message%s", verb, job->uids.len, job->uids.len == 1 ? "" : "s");
    if (!role.len && session) {
        Str folder = editor_mail_folder_display(editor, session->account, str_view(&job->destination));
        str_append_cstr(status, " to ");
        str_append(status, str_view(&folder));
        str_free(&folder);
    }
    return false;
}

EditorMailJobResult *editor_mail_flag_at_cursor(MailSessionCore *session, int row, int count,
                                                StrView flag, int *list_row) {
    MailPaneTargets targets = editor_mail_targets(session, row, count);
    EditorMailJobResult *job = targets.len ? editor_mail_flag_prepare(session, targets.items, targets.len, flag, true)
                                           : NULL;
    *list_row = session->view == MAIL_VIEW_LIST ? row + (count > 1 ? (int)targets.len : 0) : -1;
    array_free(&targets);
    return job;
}

const char *editor_mail_flag_status(const EditorMailFlagJob *job) {
    if (sv_eq_cstr(str_view(&job->flag), "\\Seen")) return job->on ? "Mail: marked read" : "Mail: marked unread";
    return job->on ? "Mail: starred" : "Mail: unstarred";
}

bool editor_mail_flag_finish(const EditorMailFlagJob *job, MailSessionCore *session) {
    return job->error.len && editor_mail_flag_restore(job, session) && session->view == MAIL_VIEW_LIST;
}

Str editor_mail_list_snapshot_key(const MailAccount *account, StrView mailbox) {
    Str key = mail_lower(str_view(&account->email));
    str_push(&key, '|');
    str_append(&key, mailbox);
    return key;
}

const char *editor_mail_begin_older(MailSessionCore *session, uint32_t *from, uint32_t *to) {
    if (session->list.from_snapshot) return "Mail: still syncing this folder -- try again in a moment";
    if (session->list.search.len || session->list.min_seq <= 1) return "Mail: no older messages";
    *to = session->list.min_seq - 1;
    *from = *to > EDITOR_MAIL_PAGE_SIZE ? *to - EDITOR_MAIL_PAGE_SIZE + 1 : 1;
    ++session->loading;
    return NULL;
}

EditorMailFetchOutcome editor_mail_finish_list(MailSessionCore *session, EditorMailListResult *result,
    int generation, EditorMailListFetch fetch, bool quiet, uint32_t from, double now) {
    if (!session) return EDITOR_MAIL_FETCH_STALE;
    if (session->loading > 0) --session->loading;
    if (session->generation != generation) return EDITOR_MAIL_FETCH_STALE;
    if (result->error.len) {
        if (fetch != EDITOR_MAIL_FETCH_OLDER) str_set(&session->status, quiet ? SV_LIT("") : str_view(&result->error));
        if (fetch == EDITOR_MAIL_FETCH_OPEN) session->list.loaded = true;
        if (fetch == EDITOR_MAIL_FETCH_SEARCH) {
            editor_mail_list_replace(&session->list, &result->messages);
            session->list.loaded = true;
        }
        return EDITOR_MAIL_FETCH_ERROR;
    }
    if (fetch == EDITOR_MAIL_FETCH_OLDER) {
        editor_mail_list_append(&session->list, &result->messages);
        session->list.min_seq = from;
        return EDITOR_MAIL_FETCH_READY;
    }
    editor_mail_list_replace(&session->list, &result->messages);
    if (fetch == EDITOR_MAIL_FETCH_SEARCH) {
        session->list.loaded = true;
        return EDITOR_MAIL_FETCH_READY;
    }
    editor_mail_list_filter_removed(&session->list);
    session->list.min_seq = editor_mail_list_min_seq(&session->list);
    session->list.from_snapshot = false;
    if (fetch == EDITOR_MAIL_FETCH_OPEN) {
        session->list.exists = result->selected.exists;
        session->list.loaded = true;
        session->last_refresh = now;
    } else {
        if (result->max_seq > 0) session->list.exists = result->max_seq;
        str_clear(&session->status);
    }
    return EDITOR_MAIL_FETCH_READY;
}

Str editor_mail_message_key(const EditorState *editor, const MailSessionCore *session, uint32_t uid) {
    const MailAccount *account = editor_mail_account_at(editor, session->account);
    Str key = account ? str_from(str_view(&account->id)) : (Str)STR_INIT;
    str_push(&key, '|');
    str_append(&key, str_view(&session->list.mailbox));
    str_appendf(&key, "|%" PRIu32, uid);
    return key;
}

const MailMessage *editor_mail_stored_message(EditorState *editor, const MailSessionCore *session, uint32_t uid) {
    Str key = editor_mail_message_key(editor, session, uid);
    const MailMessage *message = editor_mail_cache_get(editor, str_view(&key));
    if (!message) {
        const int index = editor_mail_list_index(&session->list, uid);
        const StrView id = index >= 0 ? str_view(&session->list.msgs.items[index].message_id) : SV_LIT("");
        message = editor_mail_cache_load(editor, str_view(&key), id);
    }
    str_free(&key);
    return message;
}

EditorMailFetchOutcome editor_mail_finish_message(EditorState *editor, MailSessionCore *session,
    EditorMailMessageResult *result, int generation, StrView key, const MailMessage **message) {
    if (!result->error.len) editor_mail_cache_store(editor, key, &result->message);
    if (!session || session->generation != generation) return EDITOR_MAIL_FETCH_STALE;
    if (result->error.len) {
        if (session->loading > 0) --session->loading;
        str_set(&session->status, str_view(&result->error));
        return EDITOR_MAIL_FETCH_ERROR;
    }
    *message = editor_mail_cache_get(editor, key);
    return EDITOR_MAIL_FETCH_READY;
}

EditorMailJobResult *editor_mail_prefetch_prepare(EditorState *editor, const MailSessionCore *session,
                                                  int first, int count) {
    EditorMailJobResult *job = editor_mail_prefetch_result_new();
    EditorMailPrefetchResult *result = editor_mail_job_result_payload(job);
    const int64_t end = (int64_t)first + count;
    for (size_t i = first < 0 ? 0 : (size_t)first; end > 0 && i < (uint64_t)end && i < session->list.msgs.len; ++i) {
        const MailSummary *summary = &session->list.msgs.items[i];
        if (summary->size > (2u << 20)) continue;
        Str key = editor_mail_message_key(editor, session, summary->uid);
        const StrView view = str_view(&key);
        if (!editor_mail_prefetch_pending(editor, view) && !editor_mail_cache_has(editor, view) &&
            !mail_have_cached_message(view)) {
            array_push(&result->uids, summary->uid);
            strlist_push(&result->keys, view);
            editor_mail_prefetch_set_pending(editor, view, true);
        }
        str_free(&key);
    }
    if (!result->uids.len) {
        editor_mail_job_result_unref(job);
        return NULL;
    }
    result->mailbox = str_from(str_view(&session->list.mailbox));
    result->prefix = editor_mail_message_key(editor, session, 0);
    str_truncate(&result->prefix, result->prefix.len - 1);  // Remove the zero UID.
    return job;
}

const MailMessage *editor_mail_prefetch_finish(EditorState *editor, MailSessionCore *session,
                                              EditorMailPrefetchResult *result, int *retry_index) {
    *retry_index = -1;
    for (size_t i = 0; i < result->keys.len; ++i) {
        editor_mail_prefetch_set_pending(editor, str_view(&result->keys.items[i]), false);
    }
    for (size_t i = 0; i < result->len; ++i) {
        EditorMailPrefetched *item = &result->items[i];
        editor_mail_cache_store(editor, str_view(&item->key), &item->message);
    }
    if (!session || session->view != MAIL_VIEW_MESSAGE || session->msg_loaded) return NULL;
    const MailMessage *hit = editor_mail_stored_message(editor, session, session->msg_uid);
    if (hit) return hit;
    Str waiting = str_from(str_view(&result->prefix));
    str_appendf(&waiting, "%" PRIu32, session->msg_uid);
    for (size_t i = 0; i < result->keys.len; ++i) {
        if (!sv_eq(str_view(&waiting), str_view(&result->keys.items[i]))) continue;
        if (session->loading > 0) --session->loading;
        *retry_index = editor_mail_list_index(&session->list, session->msg_uid);
        break;
    }
    str_free(&waiting);
    return NULL;
}

bool editor_mail_begin_message(MailSessionCore *session, int index, int cursor_row) {
    if (index < 0 || (size_t)index >= session->list.msgs.len) return false;
    const int list_row = session->view == MAIL_VIEW_LIST ? cursor_row : index;
    editor_mail_session_begin_message(session, session->list.msgs.items[index].uid, list_row);
    editor_mail_images_reset(session);
    return true;
}

EditorMailJobResult *editor_mail_show_message(MailSessionCore *session, const MailMessage *message,
                                             bool fetched_read, int *index) {
    editor_mail_session_show_message(session, message);
    *index = editor_mail_list_index(&session->list, session->msg_uid);
    if (*index < 0) return NULL;
    MailSummary *summary = &session->list.msgs.items[*index];
    const StrView seen = SV_LIT("\\Seen");
    EditorMailJobResult *job = NULL;
    if (!fetched_read && !mail_summary_has_flag(summary, seen)) {
        job = editor_mail_flag_prepare(session, index, 1, seen, false);
    }
    mail_summary_set_flag(summary, seen, true);
    return job;
}

EditorMailCommand editor_mail_command(StrView name) {
    static const struct {
        const char *name;
        EditorMailCommand command;
    } commands[] = {
        {"", EDITOR_MAIL_COMMAND_OPEN},
        {"Setup", EDITOR_MAIL_COMMAND_SETUP},
        {"SignIn", EDITOR_MAIL_COMMAND_SIGN_IN},
        {"Lock", EDITOR_MAIL_COMMAND_LOCK},
        {"Log", EDITOR_MAIL_COMMAND_LOG},
        {"Compose", EDITOR_MAIL_COMMAND_COMPOSE},
        {"Send", EDITOR_MAIL_COMMAND_SEND},
        {"Send!", EDITOR_MAIL_COMMAND_SEND_FORCE},
        {"Attach", EDITOR_MAIL_COMMAND_ATTACH},
        {"Discard", EDITOR_MAIL_COMMAND_DISCARD},
    };
    if (!sv_starts_with(name, SV_LIT("Mail"))) return EDITOR_MAIL_COMMAND_NONE;
    const StrView suffix = sv_make(name.ptr + 4, name.len - 4);
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        if (sv_eq_cstr(suffix, commands[i].name)) return commands[i].command;
    }
    return EDITOR_MAIL_COMMAND_NONE;
}

const char *editor_mail_send_blocked(const EditorState *editor, int buffer_id) {
    if (editor_mail_session_find(editor, buffer_id)) {
        return "Mail: :MailSend sends the draft you are editing -- press c to start one";
    }
    return editor->mail_sending_ ? "Mail: still sending the previous message" : NULL;
}

bool editor_mail_send_validate(const EditorState *editor, EditorMailSendJob *job,
                               Str (*attachment_path)(void *context, StrView path, bool *regular),
                               void *context, Str *error, bool *warning) {
    *warning = false;
    if (!job->recipients.len) {
        *warning = true;
        str_set(error, SV_LIT("Mail: no recipients -- fill in the To: line"));
        return false;
    }
    if (job->account < 0) {
        str_set(error, editor_mail_account_count(editor) == 0 ? SV_LIT("Mail: set up an account first (:MailSetup)")
                                                              : SV_LIT("Mail: the From: address is not one of your accounts"));
        return false;
    }
    for (size_t i = 0; i < job->files.len; ++i) {
        Str *file = &job->files.items[i];
        bool regular = false;
        Str expanded = attachment_path(context, str_view(file), &regular);
        if (!regular) {
            str_appendf(error, "Mail: attachment not found: %s", str_cstr(&expanded));
            str_free(&expanded);
            return false;
        }
        str_free(file);
        *file = expanded;
    }
    return true;
}

void editor_mail_send_start(EditorState *editor, EditorMailSendJob *job, StrView account_id) {
    editor_mail_send_capture_folders(job, editor, account_id);
    editor->mail_sending_ = true;
}

bool editor_mail_send_finish(EditorState *editor, const EditorMailSendJob *job, int code, Str *error) {
    editor->mail_sending_ = false;
    if (code != 0 || job->error.len) {
        const char *reason = job->error.len ? str_cstr(&job->error) : "send failed";
        str_appendf(error, "Mail: not sent -- %s (the draft is kept)", reason);
        return false;
    }
    if (job->reply_uid) {
        const size_t count = editor_mail_session_count(editor);
        for (size_t i = 0; i < count; ++i) {
            MailSessionCore *session = editor_mail_session_at(editor, i, NULL);
            const int index = editor_mail_list_index(&session->list, job->reply_uid);
            if (index >= 0 && sv_eq(str_view(&session->list.mailbox), str_view(&job->reply_mailbox))) {
                mail_summary_set_flag(&session->list.msgs.items[index], SV_LIT("\\Answered"), true);
            }
        }
    }
    return true;
}

bool editor_mail_draft_in_directory(StrView path, StrView directory) {
    return path.len && directory.len && sv_starts_with(path, directory);
}

Str editor_mail_attachment_status(StrView path, uint64_t bytes) {
    Str status = str_from(SV_LIT("Attached "));
    Str size = mail_human_size(bytes);
    str_append(&status, path);
    str_append_cstr(&status, " (");
    str_append(&status, str_view(&size));
    str_push(&status, ')');
    str_free(&size);
    return status;
}
