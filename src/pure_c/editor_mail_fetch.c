#include "editor_mail_internal.h"

static bool login(MailWork *w, const MailCancel *cancel, Str *error) {
    if (editor_mail_credential_resolve(w->cred, cancel)) return true;
    str_set(error, str_view(&w->cred->error));
    return false;
}

static int fetch_folders(MailWork *w, const MailCancel *cancel) {
    EditorMailFolderResult *r = w->data;
    if (login(w, cancel, &r->error)) editor_mail_fetch_folders(r, &w->cred->login, cancel);
    return 0;
}
static void folders_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorState *e = w->editor;
    EditorMailFolderResult *r = w->data;
    const MailAccount *a = &w->cred->login.account;
    editor_mail_credential_finish(e, w->cred, str_view(&r->error));
    if (!r->error.len)
        editor_mail_folders_store(e, str_view(&a->id), str_view(&a->email), &r->folders);
    else if (!w->quiet && !sv_eq_cstr(str_view(&r->error), "cancelled"))
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail (%s): %s", str_cstr(&a->email), str_cstr(&r->error));
    if (!s || w->quiet) return;
    if (s->loading > 0) s->loading--;
    if (s->view == MAIL_VIEW_FOLDERS) mail_ui_render(e, s);
}
void mail_ui_load_folders(EditorState *e, MailSession *s, int account, bool quiet) {
    MailWork *w = mail_ui_work(e, s, account, editor_mail_folder_result_new());
    w->quiet = quiet;
    if (!quiet) s->loading++;
    mail_ui_spawn(w, "mail: folders", fetch_folders, folders_done);
}
void mail_ui_folders(EditorState *e, MailSession *s) {
    editor_mail_show_folders(s, mail_ui_row(e, s));
    for (size_t i = 0; i < editor_mail_account_count(e); i++) {
        const MailAccount *a = editor_mail_account_at(e, (int)i);
        if (!editor_mail_folders_get(e, str_view(&a->id))) mail_ui_load_folders(e, s, (int)i, false);
    }
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, s->folders_row);
}

static void show_message(EditorState *e, MailSession *s, const MailMessage *message, bool read);
static int prefetch_worker(MailWork *w, const MailCancel *cancel) {
    EditorMailPrefetchResult *r = w->data;
    if (login(w, cancel, &r->error))
        editor_mail_prefetch_fetch(r, &w->cred->login, str_view(&r->mailbox), r->uids.items, r->uids.len,
                                   str_view(&r->prefix), cancel);
    return 0;
}
static void prefetch_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailPrefetchResult *r = w->data;
    editor_mail_credential_finish(w->editor, w->cred, str_view(&r->error));
    if (r->error.len && !sv_eq_cstr(str_view(&r->error), "cancelled")) mail_ui_log("prefetch: %s", str_cstr(&r->error));
    int retry = -1;
    const MailMessage *m = editor_mail_prefetch_finish(w->editor, s, r, &retry);
    if (m && s)
        show_message(w->editor, s, m, false);
    else if (s && retry >= 0)
        mail_ui_message(w->editor, s, retry);
}
static void prefetch(EditorState *e, MailSession *s, int first, int count) {
    EditorMailJobResult *r = editor_mail_prefetch_prepare(e, s, first, count);
    if (r) mail_ui_spawn(mail_ui_work(e, s, s->account, r), "mail: prefetch", prefetch_worker, prefetch_done);
}
static void show_message(EditorState *e, MailSession *s, const MailMessage *message, bool read) {
    int index = -1;
    EditorMailJobResult *r = editor_mail_show_message(s, message, read, &index);
    if (r) mail_ui_flag_job(e, s, r, true);
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, 0);
    // Keep two newer messages and eight older messages around the cursor.
    if (index >= 0) prefetch(e, s, index - 2, 11);
}
static int message_worker(MailWork *w, const MailCancel *cancel) {
    EditorMailMessageResult *r = w->data;
    if (login(w, cancel, &r->error))
        editor_mail_message_fetch(r, &w->cred->login, str_view(&w->mailbox), w->first, str_view(&w->key), true, cancel);
    return 0;
}
static void message_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailMessageResult *r = w->data;
    EditorState *e = w->editor;
    editor_mail_credential_finish(e, w->cred, str_view(&r->error));
    const MailMessage *message = NULL;
    switch (editor_mail_finish_message(e, s, r, w->generation, str_view(&w->key), &message)) {
        case EDITOR_MAIL_FETCH_STALE: return;
        case EDITOR_MAIL_FETCH_READY: show_message(e, s, message, true); break;
        case EDITOR_MAIL_FETCH_ERROR:
            mail_ui_error(e, str_view(&r->error));
            mail_ui_render(e, s);
            break;
    }
}
void mail_ui_message(EditorState *e, MailSession *s, int index) {
    if (!editor_mail_begin_message(s, index, mail_ui_row(e, s))) return;
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, 0);
    Pane *pane = editor_mail_pane_showing(e, s->buffer_id);
    if (pane) pane->scroll_row = 0;
    const MailMessage *hit = editor_mail_stored_message(e, s, s->msg_uid);
    if (hit) {
        show_message(e, s, hit, false);
        return;
    }
    Str key = editor_mail_message_key(e, s, s->msg_uid);
    if (editor_mail_prefetch_pending(e, str_view(&key))) {
        str_free(&key);
        return;
    }
    MailWork *w = mail_ui_work(e, s, s->account, editor_mail_message_result_new());
    w->key = key;
    w->first = s->msg_uid;
    mail_ui_spawn(w, "mail: message", message_worker, message_done);
}

static void guess_failed(StrView name, StrView reason) {
    mail_ui_log("open %.*s: guessed range failed (%.*s), selecting first", (int)name.len, name.ptr, (int)reason.len,
                reason.len ? reason.ptr : "");
}
static int list_worker(MailWork *w, const MailCancel *cancel) {
    EditorMailListResult *r = w->data;
    if (!login(w, cancel, &r->error)) return 0;
    MailLogin *account = &w->cred->login;
    StrView mailbox = str_view(&w->mailbox);
    switch (w->fetch) {
        case EDITOR_MAIL_FETCH_OPEN:
            editor_mail_fetch_open(r, account, mailbox, str_view(&w->key), cancel, guess_failed);
            break;
        case EDITOR_MAIL_FETCH_REFRESH:
            editor_mail_fetch_refresh(r, account, mailbox, w->first, w->last, cancel);
            break;
        case EDITOR_MAIL_FETCH_SEARCH:
            editor_mail_fetch_search(r, account, mailbox, str_view(&w->query), cancel);
            break;
        case EDITOR_MAIL_FETCH_OLDER: editor_mail_fetch_older(r, account, mailbox, w->first, w->last, cancel); break;
    }
    return 0;
}
static void list_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorState *e = w->editor;
    EditorMailListResult *r = w->data;
    editor_mail_credential_finish(e, w->cred, str_view(&r->error));
    uint32_t uid = s ? editor_mail_cursor_uid(s, mail_ui_row(e, s)) : 0;
    EditorMailFetchOutcome outcome =
        editor_mail_finish_list(s, r, w->generation, w->fetch, w->quiet, w->first, gfx_get_time());
    if (outcome == EDITOR_MAIL_FETCH_STALE) return;
    if (outcome == EDITOR_MAIL_FETCH_ERROR) {
        if (!w->quiet) mail_ui_error(e, str_view(&r->error));
        mail_ui_render(e, s);
        return;
    }
    mail_ui_render(e, s);
    if (uid && s->view == MAIL_VIEW_LIST) {
        int index = editor_mail_list_index(&s->list, uid);
        if (index >= 0) mail_ui_set_row(e, s, index);
    }
    if (w->fetch == EDITOR_MAIL_FETCH_OPEN) prefetch(e, s, 0, 25);
    if (w->fetch == EDITOR_MAIL_FETCH_REFRESH && r->arrived) {
        Str name = editor_mail_folder_display(e, s->account, str_view(&s->list.mailbox));
        mail_ui_notify(e, EDITOR_NOTIFY_INFO, "Mail: %zu new message%s in %s", r->arrived, r->arrived == 1 ? "" : "s",
                       str_cstr(&name));
        str_free(&name);
    }
}
static MailWork *list_request(EditorState *e, MailSession *s, EditorMailListFetch fetch) {
    MailWork *w = mail_ui_work(e, s, s->account, editor_mail_list_result_new());
    w->fetch = fetch;
    return w;
}
void mail_ui_mailbox(EditorState *e, MailSession *s, int account, StrView mailbox) {
    editor_mail_session_open_list(s, account, mailbox, s->view == MAIL_VIEW_FOLDERS ? mail_ui_row(e, s) : 0);
    MailWork *w = list_request(e, s, EDITOR_MAIL_FETCH_OPEN);
    const MailAccount *a = &w->cred->login.account;
    w->key = editor_mail_list_snapshot_key(a, str_view(&w->mailbox));
    editor_mail_list_load_snapshot(&s->list, str_view(&w->key));
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, 0);
    if (s->list.from_snapshot) prefetch(e, s, 0, 25);
    if (editor_mail_folders_need_refresh(e, str_view(&a->id))) mail_ui_load_folders(e, s, account, true);
    mail_ui_spawn(w, "mail: open", list_worker, list_done);
}
void mail_ui_search(EditorState *e, MailSession *s, StrView query) {
    Str q = str_from(query);
    editor_mail_session_begin_search(s, s->list.mailbox.len ? str_view(&s->list.mailbox) : SV_LIT("INBOX"),
                                     str_view(&q));
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, 0);
    MailWork *w = list_request(e, s, EDITOR_MAIL_FETCH_SEARCH);
    w->query = q;
    mail_ui_spawn(w, "mail: search", list_worker, list_done);
}
void mail_ui_refresh(EditorState *e, MailSession *s, bool quiet) {
    switch (editor_mail_session_refresh_action(s)) {
        case EDITOR_MAIL_REFRESH_NONE: return;
        case EDITOR_MAIL_REFRESH_FOLDERS:
            for (size_t i = 0; i < editor_mail_account_count(e); i++)
                editor_mail_folders_remove(e, str_view(&editor_mail_account_at(e, (int)i)->id));
            mail_ui_folders(e, s);
            return;
        case EDITOR_MAIL_REFRESH_SEARCH: mail_ui_search(e, s, str_view(&s->list.search)); return;
        case EDITOR_MAIL_REFRESH_REOPEN: mail_ui_mailbox(e, s, s->account, str_view(&s->list.mailbox)); return;
        case EDITOR_MAIL_REFRESH_FETCH: break;
    }
    MailWork *w = list_request(e, s, EDITOR_MAIL_FETCH_REFRESH);
    editor_mail_list_uid_range(&s->list, &w->first, &w->last);
    w->quiet = quiet;
    s->last_refresh = gfx_get_time();
    s->loading++;
    if (!quiet) mail_ui_render(e, s);
    mail_ui_spawn(w, "mail: refresh", list_worker, list_done);
}
void mail_ui_older(EditorState *e, MailSession *s) {
    uint32_t from, to;
    const char *reason = editor_mail_begin_older(s, &from, &to);
    if (reason) {
        ed_notify(e, sv_from_cstr(reason), EDITOR_NOTIFY_INFO);
        return;
    }
    mail_ui_render(e, s);
    MailWork *w = list_request(e, s, EDITOR_MAIL_FETCH_OLDER);
    w->first = from;
    w->last = to;
    mail_ui_spawn(w, "mail: older", list_worker, list_done);
}
