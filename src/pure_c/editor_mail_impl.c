#include "editor_mail_internal.h"
#include "frame_activity.h"
#include <stdio.h>
#include <string.h>

void mail_ui_notify(EditorState *e, EditorNotifyLevel level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    Str text = {0};
    str_vappendf(&text, fmt, ap);
    va_end(ap);
    ed_notify(e, str_view(&text), level);
    str_free(&text);
}
void mail_ui_status(EditorState *e, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    Str text = {0};
    str_vappendf(&text, fmt, ap);
    va_end(ap);
    ed_set_status_message(e, str_view(&text));
    str_free(&text);
}
void mail_ui_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    Str text = {0};
    str_vappendf(&text, fmt, ap);
    va_end(ap);
    mail_log(str_view(&text));
    const char *debug = getenv("MEP_MAIL_DEBUG");
    if (debug && *debug && strcmp(debug, "0")) fprintf(stderr, "mep mail: %s\n", str_cstr(&text));
    str_free(&text);
}
void mail_ui_error(EditorState *e, StrView error) {
    if (!error.len || sv_eq_cstr(error, "cancelled")) return;
    mail_ui_log("error: %.*s", (int)error.len, error.ptr);
    mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: %.*s", (int)error.len, error.ptr);
}

static void free_work(void *payload) {
    MailWork *w = payload;
    editor_mail_job_result_unref(w->result);
    editor_mail_job_result_unref(w->credential);
    editor_mail_job_result_unref(w->continuation);
    str_free(&w->mailbox);
    str_free(&w->key);
    str_free(&w->query);
    free(w);
}
static void release_work(void *p) {
    editor_mail_job_result_unref(p);
}
static bool cancelled(void *job) {
    return job_task_cancelled(job);
}
static int run_work(void *ctx, MepJob *job) {
    MailWork *w = editor_mail_job_result_payload(ctx);
    MailCancel cancel = {cancelled, job};
    return w->run(w, &cancel);
}
static void finish_work(void *ctx, int code) {
    MailWork *w = editor_mail_job_result_payload(ctx);
    MailSession *s = w->id < 0 ? NULL : editor_mail_session_find(w->editor, w->id);
    if (s) editor_mail_session_finish_job(s, w->job);
    w->done(w, s, code);
    activity_note();
}
MailWork *mail_ui_work(EditorState *e, MailSession *s, int account, EditorMailJobResult *result) {
    MailWork *w = xcalloc(1, sizeof *w);
    w->editor = e;
    w->id = s ? s->buffer_id : -1;
    if (s) {
        w->generation = s->generation;
        w->mailbox = str_from(str_view(&s->list.mailbox));
    }
    w->result = result;
    if (result) w->data = editor_mail_job_result_payload(result);
    if (account >= 0) {
        w->credential = editor_mail_credential_new(e, account);
        w->cred = editor_mail_job_result_payload(w->credential);
    }
    return w;
}
int mail_ui_spawn(MailWork *w, const char *name, int (*run)(MailWork *, const MailCancel *),
                  void (*done)(MailWork *, MailSession *, int)) {
    w->run = run;
    w->done = done;
    // The job can outlive its manager entry during cancellation.
    EditorMailJobResult *ref = editor_mail_job_result_new(w, free_work);
    JobCallbacks cb = {.ctx = ref, .ctx_free = release_work, .on_exit = finish_work};
    JobTask task = {.run = run_work, .ctx = editor_mail_job_result_ref(ref), .free = release_work};
    w->job = job_manager_spawn_task(task, &cb, name);
    MailSession *s = w->id < 0 ? NULL : editor_mail_session_find(w->editor, w->id);
    if (s) editor_mail_session_track_job(s, w->job);
    return w->job;
}

static void purge_stale_temp(long long now) {
    Str dir = mail_data_dir();
    if (!dir.len) {
        str_free(&dir);
        return;
    }
    str_append(&dir, SV_LIT("/tmp"));
    StrList files = {0};
    fs_list_dir(str_cstr(&dir), &files);
    for (size_t i = 0; i < files.len; i++) {
        Str file = path_join(str_view(&dir), str_view(&files.items[i]));
        int64_t ns;
        if (fs_mtime_ns(str_cstr(&file), &ns) && ns / 1000000000 < now - 86400) fs_remove_all(str_cstr(&file));
        str_free(&file);
    }
    strlist_free(&files);
    str_free(&dir);
}
void mail_ui_accounts(EditorState *e) {
    if (e->mail_namespace_ < 0) e->mail_namespace_ = ed_create_namespace(e, SV_LIT("mail"));
    bool first = false;
    long long now = (long long)time(NULL);
    if (!editor_mail_accounts_reload(e, &first, now)) return;
    if (first) purge_stale_temp(now);
    for (size_t i = 0; i < editor_mail_session_count(e); i++) {
        MailSession *s = editor_mail_session_at(e, i, NULL);
        if (s->account >= (int)editor_mail_account_count(e)) s->account = 0;
    }
}
int mail_ui_workspace_buffer(EditorState *e) {
    for (size_t i = 0; i < editor_mail_session_count(e); i++) {
        int id;
        editor_mail_session_at(e, i, &id);
        if (id >= 0 && (size_t)id < e->buffers_.len && !ed_buffer_at(e, (size_t)id)->deleted &&
            ed_buffer_in_active_workspace(e, id))
            return id;
    }
    return -1;
}
void mail_ui_show_buffer(EditorState *e, int id) {
    Pane *pane = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, pane);
    if (pane->buffer_tabs.len) pane->buffer_tabs.items[pane->buffer_tab_index] = id;
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    ed_sync_mode_to_active_pane_buffer(e);
}
int mail_ui_row(EditorState *e, MailSession *s) {
    Pane *p = editor_mail_pane_showing(e, s->buffer_id);
    return p ? p->cursor.row : 0;
}
void mail_ui_set_row(EditorState *e, MailSession *s, int row) {
    editor_mail_set_cursor(editor_mail_pane_showing(e, s->buffer_id), ed_buffer_at(e, (size_t)s->buffer_id), row);
}

static void sync_message(EditorState *e, MailSession *s) {
    int id = s->buffer_id;
    if (!editor_mail_session_shows_html(s)) {
        s->html_rendered = false;
        if (editor_html_session_remove(e, id) && ed_current_buffer_id(e) == id) ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    HtmlSession *page = editor_html_find(e, id);
    if (page && editor_mail_html_page_current(s)) return;
    float scroll = page && s->html_rendered && s->rendered_uid == s->msg_uid ? page->scroll_y : 0;
    bool theme = page && page->theme_colors;
    float zoom = page ? page->zoom : 1;
    // Discard the previous message's DOM, scripts, search matches and input focus.
    if (page) editor_html_session_remove(e, id);
    page = editor_html_session_ensure(e, id);
    page->buffer_id = id;
    page->chrome = false;
    page->css_px_images = true;
    page->theme_colors = theme;
    page->zoom = zoom;
    str_appendf(&page->source, "mail-message-%d", id);
    str_set(&page->origin, str_view(&page->source));
    editor_mail_html_build(s, &page->doc);
    page->styled_media_w = -1;
    page->scroll_y = scroll;
    editor_mail_html_page_record(s);
    if (ed_current_buffer_id(e) == id) ed_sync_mode_to_active_pane_buffer(e);
}
void mail_ui_render(EditorState *e, MailSession *s) {
    if (s->buffer_id < 0 || (size_t)s->buffer_id >= e->buffers_.len) return;
    BufferCore *b = ed_buffer_at(e, (size_t)s->buffer_id);
    const char *hint = editor_mail_render_buffer(e, s, b, editor_mail_pane_showing(e, s->buffer_id), e->mail_namespace_,
                                                 (long long)time(NULL));
    str_set(&b->footer_hint, sv_from_cstr(hint));
    str_set(&b->footer_hint_hl, SV_LIT("Comment"));
    sync_message(e, s);
}
bool ed_is_mail_buffer(EditorState *e, int id) {
    return editor_mail_session_find(e, id) != NULL;
}
Str ed_mail_display_title(EditorState *e, int id, bool short_title) {
    Str title = {0};
    editor_mail_session_display_title(editor_mail_session_find(e, id), short_title, &title);
    return title;
}
Str ed_mail_pane_title(EditorState *e, int id) {
    return ed_mail_display_title(e, id, false);
}
bool ed_run_mail_command(EditorState *e, StrView name, StrView args) {
    switch (editor_mail_command(name)) {
        case EDITOR_MAIL_COMMAND_NONE: return false;
        case EDITOR_MAIL_COMMAND_OPEN:
            ed_open_mail_in_place(e, args);
            ed_sync_mode_to_active_pane_buffer(e);
            break;
        case EDITOR_MAIL_COMMAND_SETUP: ed_mail_setup(e, args); break;
        case EDITOR_MAIL_COMMAND_SIGN_IN: ed_mail_sign_in(e, args); break;
        case EDITOR_MAIL_COMMAND_LOCK: ed_mail_lock(e); break;
        case EDITOR_MAIL_COMMAND_LOG: ed_mail_show_log(e); break;
        case EDITOR_MAIL_COMMAND_COMPOSE: ed_mail_compose_command(e, args); break;
        case EDITOR_MAIL_COMMAND_SEND: ed_mail_send_current(e, false); break;
        case EDITOR_MAIL_COMMAND_SEND_FORCE: ed_mail_send_current(e, true); break;
        case EDITOR_MAIL_COMMAND_ATTACH: ed_mail_attach(e, args); break;
        case EDITOR_MAIL_COMMAND_DISCARD: ed_mail_discard(e); break;
    }
    return true;
}
void ed_open_mail_in_place(EditorState *e, StrView args) {
    mail_ui_accounts(e);
    if (editor_mail_open_state(e) == EDITOR_MAIL_OPEN_READY)
        mail_ui_open_ready(e, args);
    else
        ed_open_mail_now(e, args);
}
void ed_open_mail_now(EditorState *e, StrView args) {
    switch (editor_mail_open_state(e)) {
        case EDITOR_MAIL_OPEN_ACCOUNTS_ERROR: {
            mail_ui_error(e, editor_mail_accounts_error(e));
            Str path = mail_accounts_path();
            ed_load_file(e, str_view(&path), false);
            str_free(&path);
            return;
        }
        case EDITOR_MAIL_OPEN_SETUP:
            ed_notify(e, SV_LIT("Mail: no account yet -- let's add one"), EDITOR_NOTIFY_INFO);
            ed_mail_setup(e, SV_LIT(""));
            return;
        case EDITOR_MAIL_OPEN_NO_CURL:
            ed_notify(e, SV_LIT("Mail needs `curl` on PATH (it carries IMAP/SMTP over TLS)"), EDITOR_NOTIFY_ERROR);
            return;
        case EDITOR_MAIL_OPEN_READY: break;
    }
    if (e->mail_namespace_ < 0) e->mail_namespace_ = ed_create_namespace(e, SV_LIT("mail"));
    Str folder = {0}, mailbox = {0};
    int account = editor_mail_open_arguments(e, args, &folder), id = mail_ui_workspace_buffer(e);
    bool fresh = id < 0;
    if (fresh) {
        id = ed_create_empty_buffer(e);
        editor_mail_session_open(e, id, account);
    }
    mail_ui_show_buffer(e, id);
    MailSession *s = editor_mail_session_find(e, id);
    if (editor_mail_open_target(e, s, fresh, str_view(&folder), &account, &mailbox))
        mail_ui_mailbox(e, s, account, str_view(&mailbox));
    else {
        mail_ui_render(e, s);
        mail_ui_set_row(e, s, s->view == MAIL_VIEW_LIST ? s->list_row : 0);
    }
    str_free(&folder);
    str_free(&mailbox);
}
void ed_mail_show_log(EditorState *e) {
    Str path = mail_log_path();
    if (!path.len || !fs_exists(str_cstr(&path)))
        ed_notify(e, SV_LIT("Mail: nothing logged yet"), EDITOR_NOTIFY_INFO);
    else
        ed_split_current_pane(e, SPLIT_VERTICAL, str_view(&path), false);
    str_free(&path);
}
void ed_mail_lock(EditorState *e) {
    editor_mail_lock(e);
    mail_ui_status(e, "Mail: saved passwords forgotten for now%s",
                   editor_mail_needs_vault(e) ? " -- the vault is locked" : "");
}
void ed_mail_tick(EditorState *e) {
    if (!editor_mail_session_count(e)) return;
    double now = gfx_get_time();
    EdIntList due = {0};
    for (size_t i = 0; i < editor_mail_session_count(e); i++) {
        int id;
        MailSession *s = editor_mail_session_at(e, i, &id);
        if (editor_mail_session_refresh_due(s, now) && ed_is_buffer_on_screen(e, id)) array_push(&due, id);
    }
    for (size_t i = 0; i < due.len; i++) {
        MailSession *s = editor_mail_session_find(e, due.items[i]);
        if (s) mail_ui_refresh(e, s, true);
    }
    array_free(&due);
}
void ed_mail_teardown(EditorState *e, int id) {
    if (editor_mail_session_close(e, id)) editor_html_session_remove(e, id);
}
