#include "editor_mail_internal.h"
static const char kHelpText[] = "Mail pane -- ordinary Vim motions work everywhere (j/k, gg/G, Ctrl-d/u,\n"
                                "/search, n/N, counts, marks, v/y to copy text). Mail keys:\n"
                                "\n"
                                "Folders\n"
                                "  Enter / l      open the folder (or draft) under the cursor\n"
                                "  $              reload the folder lists\n"
                                "  q              close the mail pane\n"
                                "\n"
                                "Message list\n"
                                "  Enter / l / o  read the message\n"
                                "  h / - / q      back to the folders\n"
                                "  c / m          compose a new message\n"
                                "  r / R / f      reply / reply to all / forward\n"
                                "  dd / x         delete (to Trash; in Trash: for good) -- 3dd deletes three\n"
                                "  a              archive          M  move to a folder (pick it, Enter)\n"
                                "  s              star / flag      U  mark read / unread\n"
                                "  $              refresh          +  load older messages\n"
                                "  S              search on the server (Gmail: Gmail's search syntax)\n"
                                "  A              next account\n"
                                "\n"
                                "Message\n"
                                "  q / -          back to the list\n"
                                "  J / K          next / previous message\n"
                                "  r R f dd x a M s U   as in the list\n"
                                "  Enter          on an Attach: line -- save it to Downloads and open it\n"
                                "  v              rendered HTML / plain text   i  load remote images\n"
                                "                 (HTML view: j/k scroll, links open in your browser)\n"
                                "\n"
                                "Composing (a plain text buffer: header lines, a blank line, the body)\n"
                                "  :MailSend               send it        :w saves the draft\n"
                                "  :MailAttach <file>      attach a file  :MailDiscard throws it away\n"
                                "\n"
                                ":Mail [account] [folder]  :MailCompose [to]  :MailSetup (add an account)";
static int images_run(MailWork *w, const MailCancel *cancel) {
    editor_mail_images_download(w->data, cancel);
    return 0;
}
static void images_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailImageJob *images = w->data;
    if (!editor_mail_images_complete(s, images)) return;
    mail_ui_status(w->editor, "Mail: loaded %zu of %zu image%s", images->downloaded.len, images->files.len,
                   images->files.len == 1 ? "" : "s");
    mail_ui_render(w->editor, s);
}
void mail_ui_images(EditorState *e, MailSession *s) {
    bool none = false;
    EditorMailJobResult *r = editor_mail_images_request(s, &none);
    if (!r) {
        if (none) {
            mail_ui_render(e, s);
            ed_set_status_message(e, SV_LIT("Mail: this message has no remote images"));
        }
        return;
    }
    EditorMailImageJob *job = editor_mail_job_result_payload(r);
    mail_ui_status(e, "Mail: loading %zu image%s...", job->files.len, job->files.len == 1 ? "" : "s");
    mail_ui_spawn(mail_ui_work(e, s, -1, r), "mail: images", images_run, images_done);
    mail_ui_render(e, s);
}
bool ed_mail_follow_link(EditorState *e, int id, StrView href) {
    MailSession *s = editor_mail_session_find(e, id);
    if (!s) return false;
    int attachment = -1;
    Str recipient = {0}, error = {0};
    switch (editor_mail_link_action(href, &attachment, &recipient)) {
        case EDITOR_MAIL_LINK_ATTACHMENT: mail_ui_save_attachment(e, s, attachment); break;
        case EDITOR_MAIL_LINK_IMAGES: mail_ui_images(e, s); break;
        case EDITOR_MAIL_LINK_COMPOSE:
            mail_ui_compose(e, s->account, EDITOR_MAIL_COMPOSE_NEW, false, str_view(&recipient), NULL, SV_LIT(""), 0);
            break;
        case EDITOR_MAIL_LINK_BROWSER:
            if (mail_open_in_browser(href, &error))
                mail_ui_status(e, "Mail: opened %.*s in your browser", (int)href.len, href.ptr);
            else
                mail_ui_error(e, str_view(&error));
            break;
        case EDITOR_MAIL_LINK_IGNORE: break;
    }
    str_free(&recipient);
    str_free(&error);
    return true;
}
static void back_to_list(EditorState *e, MailSession *s) {
    editor_mail_session_return_to_list(s);
    if (!s->list.loaded) {
        mail_ui_mailbox(e, s, s->account, str_view(&s->list.mailbox));
        return;
    }
    mail_ui_render(e, s);
    mail_ui_set_row(e, s, s->list_row);
}
static int flag_run(MailWork *w, const MailCancel *cancel) {
    editor_mail_flag_run(w->data, w->cred, cancel);
    return 0;
}
static void flag_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailFlagJob *job = w->data;
    editor_mail_credential_finish(w->editor, w->cred, str_view(&job->error));
    if (!job->error.len) return;
    mail_ui_error(w->editor, str_view(&job->error));
    if (!w->quiet && editor_mail_flag_finish(job, s)) mail_ui_render(w->editor, s);
}
void mail_ui_flag_job(EditorState *e, MailSession *s, EditorMailJobResult *r, bool mark_read) {
    MailWork *w = mail_ui_work(e, s, s->account, r);
    w->quiet = mark_read;
    if (!mark_read) ed_set_status_message(e, sv_from_cstr(editor_mail_flag_status(w->data)));
    mail_ui_spawn(w, mark_read ? "mail: mark read" : "mail: flag", flag_run, flag_done);
}
static int move_run(MailWork *w, const MailCancel *cancel) {
    editor_mail_move_run(w->data, w->cred, cancel);
    return 0;
}
static void move_done(MailWork *w, MailSession *s, int code) {
    (void)code;
    EditorMailMoveJob *job = w->data;
    EditorState *e = w->editor;
    editor_mail_credential_finish(e, w->cred, str_view(&job->error));
    Str status = {0};
    bool redraw = editor_mail_move_finish(e, job, s, &w->cred->login.account, &status);
    if (job->error.len)
        mail_ui_error(e, str_view(&job->error));
    else
        ed_set_status_message(e, str_view(&status));
    str_free(&status);
    if (redraw) mail_ui_render(e, s);
}
static void move_messages(EditorState *e, MailSession *s, MailPaneTargets targets, StrView role, StrView dest) {
    EditorMailJobResult *r = NULL;
    if (targets.len) {
        if (editor_mail_move_already_archived(e, s, role))
            ed_notify(e, SV_LIT("Mail: already in the archive"), EDITOR_NOTIFY_INFO);
        else
            r = editor_mail_move_prepare(e, s, targets.items, targets.len, role, dest);
    }
    array_free(&targets);
    if (!r) return;
    EditorMailMoveJob *job = editor_mail_job_result_payload(r);
    switch (editor_mail_move_view(job, s)) {
        case EDITOR_MAIL_MOVE_OPEN_NEXT: mail_ui_message(e, s, job->first_index); break;
        case EDITOR_MAIL_MOVE_BACK_TO_LIST: back_to_list(e, s); break;
        case EDITOR_MAIL_MOVE_KEEP_LIST: {
            int row = mail_ui_row(e, s);
            mail_ui_render(e, s);
            mail_ui_set_row(e, s, row);
            break;
        }
    }
    mail_ui_spawn(mail_ui_work(e, s, s->account, r), "mail: move", move_run, move_done);
}
bool ed_mail_activate(EditorState *e) {
    MailSession *s = editor_mail_session_find(e, ed_current_buffer_id(e));
    if (!s) return false;
    EditorMailSelection sel = editor_mail_activate_row(e, s, mail_ui_row(e, s));
    // The chosen row is regenerated by Render, so copy its value first.
    Str value = str_from(sel.value);
    switch (sel.action) {
        case EDITOR_MAIL_ACTIVATE_PASS: break;
        case EDITOR_MAIL_ACTIVATE_CONSUME: break;
        case EDITOR_MAIL_ACTIVATE_MAILBOX: mail_ui_mailbox(e, s, sel.account, str_view(&value)); break;
        case EDITOR_MAIL_ACTIVATE_MOVE: {
            bool same = false;
            MailPaneTargets targets = editor_mail_move_picker_choose(s, str_view(&value), &same);
            mail_ui_render(e, s);
            mail_ui_set_row(e, s, s->list_row);
            if (same) {
                array_free(&targets);
                ed_notify(e, SV_LIT("Mail: already in that folder"), EDITOR_NOTIFY_INFO);
            } else
                move_messages(e, s, targets, SV_LIT(""), str_view(&value));
            break;
        }
        case EDITOR_MAIL_ACTIVATE_DRAFT: mail_ui_open_draft(e, s, str_view(&value)); break;
        case EDITOR_MAIL_ACTIVATE_MESSAGE: mail_ui_message(e, s, sel.index); break;
        case EDITOR_MAIL_ACTIVATE_MORE: mail_ui_older(e, s); break;
        case EDITOR_MAIL_ACTIVATE_ATTACHMENT: mail_ui_save_attachment(e, s, sel.index); break;
    }
    str_free(&value);
    return sel.action != EDITOR_MAIL_ACTIVATE_PASS;
}
typedef struct SearchPrompt {
    EditorState *editor;
    int id;
} SearchPrompt;
static void search_prompt(void *ctx, StrView text) {
    SearchPrompt *p = ctx;
    MailSession *s = editor_mail_session_find(p->editor, p->id);
    text = sv_trim(text);
    if (s && text.len) mail_ui_search(p->editor, s, text);
}
static bool handle_key(EditorState *e, int cp, int count, bool html) {
    MailSession *s = editor_mail_session_find(e, ed_current_buffer_id(e));
    if (!s) return false;
    MailPaneKey key = editor_mail_pane_key(s, cp, count, html);
    switch (key.action) {
        case MAIL_PANE_PASS: return false;
        case MAIL_PANE_CONSUME: break;
        case MAIL_PANE_ACTIVATE: return ed_mail_activate(e);
        case MAIL_PANE_CANCEL_PICK:
            mail_ui_render(e, s);
            mail_ui_set_row(e, s, s->list_row);
            break;
        case MAIL_PANE_HELP: ed_begin_preview(e, SV_LIT("Mail keys"), sv_from_cstr(kHelpText)); break;
        case MAIL_PANE_COMPOSE:
            mail_ui_compose(e, s->account, EDITOR_MAIL_COMPOSE_NEW, false, SV_LIT(""), NULL, SV_LIT(""), 0);
            break;
        case MAIL_PANE_REFRESH: mail_ui_refresh(e, s, false); break;
        case MAIL_PANE_CLOSE:
            ed_buffer_delete_by_id(e, s->buffer_id, true);
            ed_sync_mode_to_active_pane_buffer(e);
            break;
        case MAIL_PANE_FOLDERS: mail_ui_folders(e, s); break;
        case MAIL_PANE_REPLY: mail_ui_reply(e, s, EDITOR_MAIL_COMPOSE_REPLY); break;
        case MAIL_PANE_REPLY_ALL: mail_ui_reply(e, s, EDITOR_MAIL_COMPOSE_REPLY_ALL); break;
        case MAIL_PANE_FORWARD: mail_ui_reply(e, s, EDITOR_MAIL_COMPOSE_FORWARD); break;
        case MAIL_PANE_TRASH:
        case MAIL_PANE_ARCHIVE:
            move_messages(e, s, editor_mail_targets(s, mail_ui_row(e, s), key.count),
                          key.action == MAIL_PANE_TRASH ? SV_LIT("trash") : SV_LIT("archive"), SV_LIT(""));
            break;
        case MAIL_PANE_MOVE: {
            MailMovePicker picker = editor_mail_move_picker_open(e, s, mail_ui_row(e, s), key.count);
            if (!picker.opened) break;
            if (picker.needs_folders) mail_ui_load_folders(e, s, s->account, false);
            mail_ui_render(e, s);
            mail_ui_set_row(e, s, picker.row);
            break;
        }
        case MAIL_PANE_FLAG:
        case MAIL_PANE_READ: {
            int row = -1;
            EditorMailJobResult *r =
                editor_mail_flag_at_cursor(s, mail_ui_row(e, s), key.count,
                                           key.action == MAIL_PANE_FLAG ? SV_LIT("\\Flagged") : SV_LIT("\\Seen"), &row);
            if (!r) break;
            if (row >= 0) {
                mail_ui_render(e, s);
                mail_ui_set_row(e, s, row);
            }
            mail_ui_flag_job(e, s, r, false);
            break;
        }
        case MAIL_PANE_OLDER: mail_ui_older(e, s); break;
        case MAIL_PANE_SEARCH: {
            SearchPrompt *p = xcalloc(1, sizeof *p);
            *p = (SearchPrompt){e, s->buffer_id};
            const MailAccount *a = editor_mail_account_at(e, s->account);
            bool gmail = a && sv_eq_cstr(str_view(&a->provider), "gmail");
            ed_begin_prompt_native(
                e, gmail ? SV_LIT("Search mail (Gmail syntax: from:x has:attachment ...)") : SV_LIT("Search mail"),
                str_view(&s->list.search), (EditorPromptCallback){search_prompt, p, free}, false);
            break;
        }
        case MAIL_PANE_NEXT_ACCOUNT: {
            int next = editor_mail_next_account(e, s);
            if (next < 0)
                ed_notify(e, SV_LIT("Mail: only one account (add more with :MailSetup)"), EDITOR_NOTIFY_INFO);
            else {
                mail_ui_mailbox(e, s, next, SV_LIT("INBOX"));
                mail_ui_status(e, "Mail: %s", str_cstr(&editor_mail_account_at(e, next)->email));
            }
            break;
        }
        case MAIL_PANE_BACK: back_to_list(e, s); break;
        case MAIL_PANE_NEXT:
        case MAIL_PANE_PREVIOUS: {
            int delta = key.action == MAIL_PANE_NEXT ? 1 : -1;
            int next = editor_mail_step_index(s, delta);
            if (next < 0)
                ed_notify(
                    e, delta > 0 ? SV_LIT("Mail: no older message loaded") : SV_LIT("Mail: this is the newest message"),
                    EDITOR_NOTIFY_INFO);
            else
                mail_ui_message(e, s, next);
            break;
        }
        case MAIL_PANE_TOGGLE_HTML:
            if (!s->msg.html.len)
                ed_set_status_message(e, SV_LIT("Mail: this message has no HTML version"));
            else {
                s->msg_html = !s->msg_html;
                mail_ui_render(e, s);
                mail_ui_set_row(e, s, 0);
                ed_set_status_message(e, s->msg_html ? SV_LIT("Mail: showing the HTML (v: text)")
                                                     : SV_LIT("Mail: showing text (v: HTML)"));
            }
            break;
        case MAIL_PANE_LOAD_IMAGES: mail_ui_images(e, s); break;
    }
    return true;
}
bool ed_mail_handle_key(EditorState *e, int cp, int count) {
    return handle_key(e, cp, count, false);
}
bool ed_mail_html_key(EditorState *e, int cp) {
    return handle_key(e, cp, 1, true);
}
