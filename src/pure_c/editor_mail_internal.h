#ifndef MEP_EDITOR_MAIL_INTERNAL_H
#define MEP_EDITOR_MAIL_INTERNAL_H
#include "editor.h"
#include "editor_mail.h"
#include "editor_html.h"
#include "base/fs.h"
#include "base/mem.h"
#include "gfx/platform.h"
#include "job.h"
#include <time.h>
#include <stdlib.h>

// The worker owns snapshots only. The completion callback looks up the
// current session by id, since its pane can be closed while the job runs.
typedef struct MailWork MailWork;
struct MailWork {
    EditorState *editor;
    int id, job, generation;
    EditorMailJobResult *result, *credential, *continuation;
    void *data;
    EditorMailCredential *cred;
    int (*run)(MailWork *, const MailCancel *);
    void (*done)(MailWork *, MailSession *, int);
    Str mailbox, key, query;
    uint32_t first, last;
    EditorMailListFetch fetch;
    bool quiet;
    int index;
};
MailWork *mail_ui_work(EditorState *e, MailSession *s, int account, EditorMailJobResult *result);
int mail_ui_spawn(MailWork *work, const char *name, int (*run)(MailWork *, const MailCancel *),
                  void (*done)(MailWork *, MailSession *, int));
void mail_ui_error(EditorState *e, StrView error);
void mail_ui_notify(EditorState *e, EditorNotifyLevel level, const char *fmt, ...) MEP_PRINTF(3, 4);
void mail_ui_status(EditorState *e, const char *fmt, ...) MEP_PRINTF(2, 3);
void mail_ui_log(const char *fmt, ...) MEP_PRINTF(1, 2);
void mail_ui_accounts(EditorState *e);
int mail_ui_workspace_buffer(EditorState *e);
void mail_ui_show_buffer(EditorState *e, int id);
int mail_ui_row(EditorState *e, MailSession *s);
void mail_ui_set_row(EditorState *e, MailSession *s, int row);
void mail_ui_render(EditorState *e, MailSession *s);
void mail_ui_load_folders(EditorState *e, MailSession *s, int account, bool quiet);
void mail_ui_folders(EditorState *e, MailSession *s);
void mail_ui_mailbox(EditorState *e, MailSession *s, int account, StrView mailbox);
void mail_ui_refresh(EditorState *e, MailSession *s, bool quiet);
void mail_ui_older(EditorState *e, MailSession *s);
void mail_ui_search(EditorState *e, MailSession *s, StrView query);
void mail_ui_message(EditorState *e, MailSession *s, int index);
void mail_ui_images(EditorState *e, MailSession *s);
void mail_ui_flag_job(EditorState *e, MailSession *s, EditorMailJobResult *result, bool mark_read);
void mail_ui_open_ready(EditorState *e, StrView args);
void mail_ui_compose(EditorState *e, int account, EditorMailCompose action, bool body, StrView recipient,
                     const MailMessage *message, StrView mailbox, uint32_t uid);
void mail_ui_reply(EditorState *e, MailSession *s, EditorMailCompose action);
void mail_ui_open_draft(EditorState *e, MailSession *s, StrView path);
void mail_ui_save_attachment(EditorState *e, MailSession *s, int index);
typedef struct MailFlow MailFlow;
struct MailFlow {
    EditorState *e;
    EditorMailJobResult *ref, *result, *vault;
    EditorMailSetup *setup;
    Str key, client, question;
    int id;
    bool force, google_ready, create_vault;
    void (*ready)(MailFlow *);
};
MailFlow *mail_ui_flow(EditorState *e);
void mail_ui_release(void *ctx);
void mail_ui_prompt(MailFlow *f, StrView title, StrView initial, bool masked, void (*fn)(void *, StrView));
void mail_ui_confirm(MailFlow *f, StrView question, bool danger, void (*fn)(void *, bool));
void mail_ui_secrets(MailFlow *f, bool vault, void (*ready)(MailFlow *));
Str mail_ui_expand(StrView path);
#endif
