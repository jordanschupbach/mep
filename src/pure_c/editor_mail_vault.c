#include "editor_mail_internal.h"
#include "mail_crypto.h"

// Prompts can be cancelled, replaced, or continued on a background job.
// Each owner holds one reference until its callback is released.
static void free_flow(void *ctx) {
    MailFlow *f = ctx;
    editor_mail_job_result_unref(f->result);
    editor_mail_job_result_unref(f->vault);
    str_free(&f->key);
    str_free(&f->client);
    str_free(&f->question);
    free(f);
}
MailFlow *mail_ui_flow(EditorState *e) {
    MailFlow *f = xcalloc(1, sizeof *f);
    f->ref = editor_mail_job_result_new(f, free_flow);
    f->e = e;
    f->id = ed_current_buffer_id(e);
    return f;
}
void mail_ui_release(void *ctx) {
    MailFlow *f = ctx;
    editor_mail_job_result_unref(f->ref);
}
void mail_ui_prompt(MailFlow *f, StrView title, StrView initial, bool masked, void (*fn)(void *, StrView)) {
    editor_mail_job_result_ref(f->ref);
    ed_begin_prompt_native(f->e, title, initial, (EditorPromptCallback){fn, f, mail_ui_release}, masked);
}
void mail_ui_confirm(MailFlow *f, StrView question, bool danger, void (*fn)(void *, bool)) {
    editor_mail_job_result_ref(f->ref);
    ed_begin_confirm_native(f->e, question, !danger, (EditorConfirmCallback){fn, f, mail_ui_release}, danger);
}
static void migrate(EditorState *e) {
    StrList errors = {0};
    bool saved = false;
    size_t moved = editor_mail_migrate_plain_secrets(e, &errors, &saved);
    for (size_t i = 0; i < errors.len; i++)
        ed_notify(e, str_view(&errors.items[i]), EDITOR_NOTIFY_ERROR);
    strlist_free(&errors);
    if (!saved) ed_notify(e, SV_LIT("Mail: could not write the accounts file"), EDITOR_NOTIFY_ERROR);
    if (moved)
        mail_ui_notify(e, EDITOR_NOTIFY_INFO,
                       "Mail: moved %zu saved password%s out of plain files into the encrypted vault", moved,
                       moved == 1 ? "" : "s");
}
static void ask_passphrase(MailFlow *f, bool create);
static int unlock_worker(MailWork *w, const MailCancel *cancel) {
    (void)cancel;
    editor_mail_vault_job_run(w->data);
    return 0;
}
static void unlock_done(MailWork *w, MailSession *s, int code) {
    (void)s;
    (void)code;
    MailFlow *f = editor_mail_job_result_payload(w->continuation);
    EditorMailVaultJob *job = w->data;
    EditorState *e = w->editor;
    if (!editor_mail_vault_job_finish(e, job)) return;
    if (!job->unlocked) {
        mail_ui_error(e, str_view(&job->error));
        if (job->retry) ask_passphrase(f, false);
        return;
    }
    ed_set_status_message(e, job->create ? SV_LIT("Mail: vault created") : SV_LIT("Mail: vault unlocked"));
    migrate(e);
    f->ready(f);
}
static void unlock(MailFlow *f) {
    EditorMailVaultJob *job = editor_mail_job_result_payload(f->vault);
    editor_mail_vault_job_start(f->e, job);
    ed_set_status_message(f->e,
                          job->create ? SV_LIT("Mail: creating the vault...") : SV_LIT("Mail: unlocking the vault..."));
    MailWork *w = mail_ui_work(f->e, NULL, -1, f->vault);
    f->vault = NULL;
    w->continuation = editor_mail_job_result_ref(f->ref);
    mail_ui_spawn(w, "mail: vault", unlock_worker, unlock_done);
}
static void repeat_passphrase(void *ctx, StrView input) {
    MailFlow *f = ctx;
    EditorMailVaultJob *job = editor_mail_job_result_payload(f->vault);
    bool same = sv_eq(input, str_view(&job->passphrase));
    mail_wipe(&f->e->prompt_input_);
    if (same) {
        unlock(f);
        return;
    }
    ed_notify(f->e, SV_LIT("Mail: the passphrases differ -- try again"), EDITOR_NOTIFY_WARN);
    ask_passphrase(f, true);
}
static void passphrase(void *ctx, StrView input) {
    MailFlow *f = ctx;
    f->vault = editor_mail_vault_job_new(input, f->create_vault);
    mail_wipe(&f->e->prompt_input_);
    EditorMailVaultJob *job = editor_mail_job_result_payload(f->vault);
    if (!job->passphrase.len) return;
    if (!job->create) {
        unlock(f);
        return;
    }
    if (mail_display_width(str_view(&job->passphrase)) < 8) {
        ed_notify(f->e, SV_LIT("Mail: the passphrase needs at least 8 characters"), EDITOR_NOTIFY_WARN);
        ask_passphrase(f, true);
        return;
    }
    mail_ui_prompt(f, SV_LIT("Type the vault passphrase again"), SV_LIT(""), true, repeat_passphrase);
}
static void ask_passphrase(MailFlow *f, bool create) {
    editor_mail_job_result_unref(f->vault);
    f->vault = NULL;
    f->create_vault = create;
    mail_ui_prompt(f,
                   create ? SV_LIT("New mail vault passphrase (8+ characters, never stored -- keep it safe)")
                          : SV_LIT("Mail vault passphrase"),
                   SV_LIT(""), true, passphrase);
}
void mail_ui_secrets(MailFlow *f, bool vault, void (*ready)(MailFlow *)) {
    EditorState *e = f->e;
    if (!vault && !editor_mail_needs_vault(e)) {
        ready(f);
        return;
    }
    if (editor_mail_vault_unlocking(e)) {
        ed_notify(e, SV_LIT("Mail: still unlocking the vault"), EDITOR_NOTIFY_INFO);
        return;
    }
    if (mail_vault_unlocked()) {
        migrate(e);
        ready(f);
        return;
    }
    f->ready = ready;
    ask_passphrase(f, !mail_vault_exists());
}
static void open_now(MailFlow *f) {
    ed_open_mail_now(f->e, str_view(&f->key));
}
void mail_ui_open_ready(EditorState *e, StrView args) {
    MailFlow *f = mail_ui_flow(e);
    f->key = str_from(args);
    mail_ui_secrets(f, false, open_now);
    mail_ui_release(f);
}
