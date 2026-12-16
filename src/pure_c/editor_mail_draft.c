#include "editor_mail_internal.h"
#include <errno.h>
#include <stdio.h>

static Str absolute_key(StrView path) {
    if (!path.len) return (Str){0};
    Str cwd = {0};
    Str result = path_is_absolute(path) || !fs_cwd(&cwd) ? str_from(path) : path_join(str_view(&cwd), path);
    path_lexically_normal(&result);
    str_free(&cwd);
    return result;
}
Str mail_ui_expand(StrView path) {
    path = sv_trim(path);
    if (path.len >= 2 && (path.ptr[0] == '"' || path.ptr[0] == '\'') && path.ptr[0] == path.ptr[path.len - 1])
        path = sv_sub(path, 1, path.len - 2);
    if (!path.len || path.ptr[0] != '~') return absolute_key(path);
    Str home = {0};
    fs_home_dir(&home);
    str_append(&home, sv_tail(path, 1));
    Str result = absolute_key(str_view(&home));
    str_free(&home);
    return result;
}

static bool viewable(StrView path) {
    static const char *extensions[] = {".pdf", ".png",  ".jpg",  ".jpeg", ".gif", ".webp",  ".bmp",  ".txt", ".md",
                                       ".csv", ".docx", ".xlsx", ".pptx", ".odt", ".ods",   ".odp",  ".rtf", ".mp3",
                                       ".wav", ".flac", ".mp4",  ".mov",  ".eml", ".patch", ".diff", ".log"};
    Str ext = path_extension_lower(path);
    bool ok = false;
    for (size_t i = 0; i < sizeof extensions / sizeof *extensions; i++)
        if (sv_eq_cstr(str_view(&ext), extensions[i])) {
            ok = true;
            break;
        }
    str_free(&ext);
    return ok;
}
void mail_ui_save_attachment(EditorState *e, MailSession *s, int index) {
    if (!s->msg_loaded || index < 0 || (size_t)index >= s->msg.attachments.len) return;
    const MailAttachment *att = &s->msg.attachments.items[index];
    Str name = mail_safe_filename(str_view(&att->filename)), home = {0};
    if (!fs_home_dir(&home) || !home.len) str_set(&home, SV_LIT("."));
    Str dir = path_join(str_view(&home), SV_LIT("Downloads"));
    if (fs_kind(str_cstr(&dir), true) != FS_DIR) str_set(&dir, str_view(&home));
    StrView ext = path_extension(str_view(&name));
    Str path = path_join(str_view(&dir), str_view(&name));
    // Exclusive creation also protects an existing file if another message
    // has an attachment with the same name.
    FILE *fp = NULL;
    for (int n = 0; n < 1000; n++) {
        if (n) {
            Str next = str_printf("%.*s (%d)%.*s", (int)(name.len - ext.len), name.ptr, n, (int)ext.len,
                                  ext.len ? ext.ptr : "");
            str_free(&path);
            path = path_join(str_view(&dir), str_view(&next));
            str_free(&next);
        }
        fp = fopen(str_cstr(&path), "wbx");
        if (fp || errno != EEXIST) break;
    }
    bool ok = false;
    if (fp) {
        ok = !att->data.len || fwrite(att->data.ptr, 1, att->data.len, fp) == att->data.len;
        if (fclose(fp) != 0) ok = false;
        if (!ok) fs_remove(str_cstr(&path));
    }
    if (!ok)
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: cannot write %s", str_cstr(&path));
    else {
        bool open = viewable(str_view(&path));
        if (open) ed_split_current_pane(e, SPLIT_VERTICAL, str_view(&path), false);
        mail_ui_notify(e, EDITOR_NOTIFY_INFO, "Saved %s%s", str_cstr(&path),
                       open ? "" : " (mep has no viewer for this type)");
    }
    str_free(&path);
    str_free(&name);
    str_free(&home);
    str_free(&dir);
}
static void decorate(EditorState *e) {
    BufferCore *b = ed_buf(e);
    str_set(&b->footer_hint,
            SV_LIT(":MailSend send   :MailAttach <file> attach   :w save draft   :MailDiscard discard"));
    str_set(&b->footer_hint_hl, SV_LIT("Comment"));
}
void mail_ui_open_draft(EditorState *e, MailSession *s, StrView path) {
    Str key = absolute_key(path);
    editor_mail_draft_set_return(e, str_view(&key), s->buffer_id);
    ed_load_file(e, path, false);
    decorate(e);
    str_free(&key);
}
void mail_ui_compose(EditorState *e, int account, EditorMailCompose action, bool body, StrView recipient,
                     const MailMessage *message, StrView mailbox, uint32_t uid) {
    const MailAccount *a = editor_mail_account_at(e, account);
    Str path = {0};
    StrList temp = {0};
    if (!a || !editor_mail_compose(a, action, recipient, message, &path, &temp)) {
        if (path.len)
            mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: cannot write %s", str_cstr(&path));
        else
            ed_notify(e, SV_LIT("Mail: nowhere to keep the draft"), EDITOR_NOTIFY_ERROR);
    } else {
        int id = ed_current_buffer_id(e);
        Str key = absolute_key(str_view(&path));
        editor_mail_draft_record(e, str_view(&key), str_view(&a->id), mailbox, uid, ed_is_mail_buffer(e, id) ? id : -1,
                                 &temp);
        ed_load_file(e, str_view(&path), false);
        decorate(e);
        editor_mail_draft_place_cursor(ed_buf(e), ed_cur_pane(e), body);
        ed_clamp_cursor(e);
        str_free(&key);
    }
    strlist_free(&temp);
    str_free(&path);
}
void ed_mail_compose_command(EditorState *e, StrView args) {
    mail_ui_accounts(e);
    if (!editor_mail_account_count(e)) {
        ed_notify(e, SV_LIT("Mail: set up an account first (:MailSetup)"), EDITOR_NOTIFY_WARN);
        return;
    }
    MailSession *s = editor_mail_session_find(e, ed_current_buffer_id(e));
    StrView to = sv_trim(args);
    mail_ui_compose(e, s ? s->account : 0, EDITOR_MAIL_COMPOSE_NEW, to.len != 0, to, NULL, SV_LIT(""), 0);
}
static void reply(EditorState *e, MailSession *s, EditorMailCompose action, const MailMessage *m, uint32_t uid) {
    bool forward = action == EDITOR_MAIL_COMPOSE_FORWARD;
    mail_ui_compose(e, s->account, action, !forward, SV_LIT(""), m, forward ? SV_LIT("") : str_view(&s->list.mailbox),
                    forward ? 0 : uid);
}
static int reply_worker(MailWork *w, const MailCancel *cancel) {
    EditorMailMessageResult *r = w->data;
    if (editor_mail_credential_resolve(w->cred, cancel))
        editor_mail_message_fetch(r, &w->cred->login, str_view(&w->mailbox), w->first, str_view(&w->key), false,
                                  cancel);
    else
        str_set(&r->error, str_view(&w->cred->error));
    return 0;
}
static void reply_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailMessageResult *r = w->data;
    EditorState *e = w->editor;
    editor_mail_credential_finish(e, w->cred, str_view(&r->error));
    if (r->error.len) {
        mail_ui_error(e, str_view(&r->error));
        return;
    }
    if (!s || s->generation != w->generation) return;
    int i = editor_mail_list_index(&s->list, w->first);
    if (i >= 0) mail_summary_set_flag(&s->list.msgs.items[i], SV_LIT("\\Seen"), true);
    ed_set_status_message(e, SV_LIT(""));
    reply(e, s, (EditorMailCompose)w->index, &r->message, w->first);
}
void mail_ui_reply(EditorState *e, MailSession *s, EditorMailCompose action) {
    MailPaneTargets targets = editor_mail_targets(s, mail_ui_row(e, s), 1);
    int index = targets.len ? targets.items[0] : -1;
    array_free(&targets);
    if (index < 0 || (size_t)index >= s->list.msgs.len) return;
    uint32_t uid = s->list.msgs.items[index].uid;
    const MailMessage *m = s->view == MAIL_VIEW_MESSAGE && s->msg_loaded && s->msg_uid == uid
                               ? &s->msg
                               : editor_mail_stored_message(e, s, uid);
    if (m) {
        reply(e, s, action, m, uid);
        return;
    }
    ed_set_status_message(e, SV_LIT("Mail: fetching the message..."));
    MailWork *w = mail_ui_work(e, s, s->account, editor_mail_message_result_new());
    w->first = uid;
    w->index = (int)action;
    w->key = editor_mail_message_key(e, s, uid);
    mail_ui_spawn(w, "mail: fetch", reply_worker, reply_done);
}

static void attach_prompt(void *ctx, StrView path) {
    if (sv_trim(path).len) ed_mail_attach(ctx, path);
}
void ed_mail_attach(EditorState *e, StrView input) {
    if (!sv_trim(input).len) {
        ed_begin_prompt_native(e, SV_LIT("Attach file"), SV_LIT("~/"), (EditorPromptCallback){attach_prompt, e, NULL},
                               false);
        return;
    }
    Str path = mail_ui_expand(input);
    size_t at = editor_mail_draft_attachment_row(ed_buf(e));
    if (fs_kind(str_cstr(&path), true) != FS_FILE)
        mail_ui_notify(e, EDITOR_NOTIFY_ERROR, "Mail: no such file: %s", str_cstr(&path));
    else if (!at)
        ed_notify(e, SV_LIT("Mail: this buffer is not a draft (no From:/To: header lines)"), EDITOR_NOTIFY_WARN);
    else {
        ed_push_undo_for_buffer(e, ed_current_buffer_id(e));
        editor_mail_draft_insert_attachment(ed_buf(e), at, str_view(&path));
        uint64_t bytes = 0;
        fs_file_size(str_cstr(&path), &bytes);
        Str status = editor_mail_attachment_status(str_view(&path), bytes);
        ed_set_status_message(e, str_view(&status));
        str_free(&status);
    }
    str_free(&path);
}
static Str draft_key(EditorState *e, int id) {
    if (id < 0 || (size_t)id >= e->buffers_.len) return (Str){0};
    BufferCore *b = ed_buffer_at(e, (size_t)id);
    if (b->deleted || !b->filename.len) return (Str){0};
    Str path = ed_buffer_absolute_path(e, b);
    Str key = absolute_key(str_view(&path));
    str_free(&path);
    return key;
}
static bool is_draft(StrView key) {
    Str dir = editor_mail_drafts_dir();
    Str base = absolute_key(str_view(&dir));
    bool draft = base.len && sv_eq(path_dirname(key), str_view(&base));
    str_free(&base);
    str_free(&dir);
    return draft;
}
static void close_draft(EditorState *e, int id, StrView key) {
    // A file outside the managed drafts directory can also contain mail headers.
    if (!is_draft(key)) return;
    Str current = draft_key(e, id);
    bool same = sv_eq(str_view(&current), key);
    str_free(&current);
    const EditorMailDraftContext *context = editor_mail_draft_get(e, key);
    int back = context ? context->return_buffer : -1;
    if (!ed_is_mail_buffer(e, back)) back = mail_ui_workspace_buffer(e);
    if (same && ed_current_buffer_id(e) == id && back >= 0) {
        mail_ui_show_buffer(e, back);
        MailSession *s = editor_mail_session_find(e, back);
        mail_ui_render(e, s);
        mail_ui_set_row(e, s, s->view == MAIL_VIEW_LIST ? s->list_row : 0);
    }
    if (same) ed_buffer_delete_by_id(e, id, true);
    Str path = str_from(key);
    editor_mail_draft_discard(e, str_cstr(&path));
    str_free(&path);
    ed_sync_mode_to_active_pane_buffer(e);
}
static void discard(void *ctx, bool yes) {
    MailFlow *f = ctx;
    if (!yes) return;
    close_draft(f->e, f->id, str_view(&f->key));
    ed_set_status_message(f->e, SV_LIT("Draft discarded"));
}
void ed_mail_discard(EditorState *e) {
    MailFlow *f = mail_ui_flow(e);
    f->key = draft_key(e, f->id);
    if (!is_draft(str_view(&f->key)))
        ed_notify(e, SV_LIT("Mail: this buffer is not a mail draft"), EDITOR_NOTIFY_WARN);
    else
        mail_ui_confirm(f, SV_LIT("Discard this draft?"), true, discard);
    mail_ui_release(f);
}

static int send_worker(MailWork *w, const MailCancel *cancel) {
    return editor_mail_send_run(w->data, w->cred, (long long)time(NULL), cancel) ? 0 : 1;
}
static void send_done(MailWork *w, MailSession *s, int code) {
    (void)s;
    EditorState *e = w->editor;
    EditorMailSendJob *job = w->data;
    Str error = {0};
    bool sent = editor_mail_send_finish(e, job, code, &error);
    editor_mail_credential_finish(e, w->cred, str_view(&job->error));
    if (!sent)
        ed_notify(e, str_view(&error), EDITOR_NOTIFY_ERROR);
    else {
        ed_notify(e, SV_LIT("Mail: sent"), EDITOR_NOTIFY_INFO);
        if (job->warning.len) mail_ui_notify(e, EDITOR_NOTIFY_WARN, "Mail: %s", str_cstr(&job->warning));
        if (w->key.len && !ed_buffer_at(e, (size_t)w->index)->modified) close_draft(e, w->index, str_view(&w->key));
        ed_set_status_message(e, SV_LIT("Message sent"));
    }
    str_free(&error);
}
static void send_confirmed(void *ctx, bool yes) {
    MailFlow *f = ctx;
    if (!yes) return;
    EditorState *e = f->e;
    EditorMailSendJob *job = editor_mail_job_result_payload(f->result);
    MailWork *w = mail_ui_work(e, NULL, job->account, editor_mail_job_result_ref(f->result));
    w->index = f->id;
    w->key = str_from(str_view(&f->key));
    editor_mail_send_start(e, job, str_view(&w->cred->login.account.id));
    ed_set_status_message(e, SV_LIT("Mail: sending..."));
    mail_ui_spawn(w, "mail: send", send_worker, send_done);
}
static void send_ready(MailFlow *f) {
    if (f->force)
        send_confirmed(f, true);
    else
        mail_ui_confirm(f, str_view(&f->question), false, send_confirmed);
}
static Str attachment_path(void *ctx, StrView value, bool *regular) {
    (void)ctx;
    Str path = mail_ui_expand(value);
    *regular = fs_kind(str_cstr(&path), true) == FS_FILE;
    return path;
}
void ed_mail_send_current(EditorState *e, bool no_confirm) {
    mail_ui_accounts(e);
    const char *reason = editor_mail_send_blocked(e, ed_current_buffer_id(e));
    if (reason) {
        ed_notify(e, sv_from_cstr(reason), EDITOR_NOTIFY_WARN);
        return;
    }
    MailFlow *f = mail_ui_flow(e);
    f->force = no_confirm;
    f->key = draft_key(e, f->id);
    BufferCore *b = ed_buf(e);
    f->result = editor_mail_send_prepare(e, &b->lines, str_view(&f->key));
    EditorMailSendJob *job = editor_mail_job_result_payload(f->result);
    Str error = {0};
    bool warning = false;
    if (!editor_mail_send_validate(e, job, attachment_path, NULL, &error, &warning))
        ed_notify(e, str_view(&error), warning ? EDITOR_NOTIFY_WARN : EDITOR_NOTIFY_ERROR);
    else if (f->key.len && is_draft(str_view(&f->key)) && !editor_mail_write_draft_lines(str_cstr(&f->key), &b->lines))
        ed_notify(e, SV_LIT("Mail: could not save the draft"), EDITOR_NOTIFY_ERROR);
    else {
        if (is_draft(str_view(&f->key))) b->modified = false;
        editor_mail_send_question(job, &f->question);
        mail_ui_secrets(f, false, send_ready);
    }
    str_free(&error);
    mail_ui_release(f);
}
