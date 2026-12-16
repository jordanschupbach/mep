// Offline only. Use real editor input, the mail cache and private temporary drafts.
#include "pure_c/tests/fixture.h"
#include "pure_c/editor_mail_internal.h"

static void setup_prompt(EditorState *e) {
    ed_run_command(e, SV_LIT("MailSetup"));
    expect(ed_current_mode(e) == EDITOR_MODE_PROMPT, "setup opens an address prompt");
    keys(e, "reader@example.test");
    press(e, GFX_KEY_ENTER);
    expect(sv_starts_with(ed_prompt_title(e), SV_LIT("IMAP server")), "custom account asks for IMAP");
    press(e, GFX_KEY_ENTER);
    expect(sv_starts_with(ed_prompt_title(e), SV_LIT("SMTP server")), "custom account asks for SMTP");
    press(e, GFX_KEY_ENTER);
    expect(sv_starts_with(ed_prompt_title(e), SV_LIT("Your name")), "setup requests sender name");
    press(e, GFX_KEY_ENTER);
    expect(ed_prompt_masked(e), "password input is masked");
    press(e, GFX_KEY_ESCAPE);
    expect(ed_current_mode(e) == EDITOR_MODE_NORMAL && !editor_mail_account_count(e),
           "cancelled setup stores no account");
}
static bool configure(EditorState *e) {
    MailAccount a;
    mail_account_init(&a);
    str_set(&a.id, SV_LIT("test"));
    str_set(&a.name, SV_LIT("Reader"));
    str_set(&a.email, SV_LIT("reader@example.test"));
    str_set(&a.provider, SV_LIT("custom"));
    str_set(&a.imap_host, SV_LIT("127.0.0.1"));
    str_set(&a.smtp_host, SV_LIT("127.0.0.1"));
    str_set(&a.secret, SV_LIT("command"));
    Str path = mail_accounts_path(), root = test_path("");
    bool saved = sv_starts_with(str_view(&path), str_view(&root)) && mail_save_accounts(str_cstr(&path), &a, 1);
    mail_account_free(&a);
    str_free(&path);
    str_free(&root);
    if (!saved) return false;
    mail_ui_accounts(e);
    return editor_mail_account_count(e) == 1;
}
static void draft(EditorState *e, int id) {
    ed_run_command(e, SV_LIT("MailCompose nobody@example.test"));
    int draft_id = ed_current_buffer_id(e);
    Str path = ed_buffer_absolute_path(e, ed_buf(e));
    expect(draft_id != id && fs_exists(str_cstr(&path)), "compose creates a local draft");
    Str file = test_path("sample.bin");
    expect(fs_write_file(str_cstr(&file), SV_LIT("a\0b")), "binary attachment fixture");
    size_t before = ed_buf(e)->lines.len;
    ed_mail_attach(e, str_view(&file));
    expect(ed_buf(e)->lines.len == before + 1 && ed_buf(e)->modified,
           "attach inserts a header and marks the draft modified");
    ed_run_command(e, SV_LIT("MailSend"));
    expect(ed_current_mode(e) == EDITOR_MODE_CONFIRM && ed_confirm_default_yes(e), "send asks for confirmation");
    press(e, GFX_KEY_ESCAPE);
    expect(!e->mail_sending_ && fs_exists(str_cstr(&path)), "cancelling send preserves the draft");
    ed_mail_discard(e);
    expect(ed_confirm_danger(e) && !ed_confirm_default_yes(e), "discard defaults to no");
    press(e, GFX_KEY_ENTER);
    expect(fs_exists(str_cstr(&path)) && ed_current_buffer_id(e) == draft_id, "declining discard retains the draft");
    ed_mail_discard(e);
    type_char(e, 'y');
    expect(!fs_exists(str_cstr(&path)) && ed_current_buffer_id(e) == id, "discard removes draft and returns to mail");
    expect(fs_exists(str_cstr(&file)), "discard leaves user's attachment intact");
    str_free(&file);
    str_free(&path);
}
int main(void) {
    test_setup();
    EditorState *e = editor_new();
    setup_prompt(e);
    bool ok = configure(e);
    expect(ok, "load private account fixture");
    if (ok) {
        int id = ed_create_empty_buffer(e);
        MailSession *s = editor_mail_session_open(e, id, 0);
        mail_ui_show_buffer(e, id);
        editor_mail_session_open_list(s, 0, SV_LIT("INBOX"), 0);
        s->list.loaded = true;
        s->loading = 0;
        MailSummary summary = {.uid = 42, .seq = 1, .subject = str_from_cstr("Offline message")};
        strlist_push(&summary.flags, SV_LIT("\\Seen"));
        array_push(&s->list.msgs, summary);
        MailMessage message = {.subject = str_from_cstr("Offline message"),
                               .text = str_from_cstr("Plain body"),
                               .html = str_from_cstr("<p>HTML body</p>")};
        Str key = editor_mail_message_key(e, s, 42);
        editor_mail_cache_store(e, str_view(&key), &message);
        mail_message_free(&message);
        str_free(&key);
        mail_ui_render(e, s);
        mail_ui_set_row(e, s, 0);
        expect(ed_is_mail_buffer(e, id) && ed_buf(e)->lines.len, "mailbox renders as text");
        expect(ed_mail_activate(e) && s->msg_loaded && s->msg_uid == 42, "activate reads the cached message");
        expect(ed_is_html_buffer(e, id) && !ed_get_html(e, id)->chrome, "HTML message has no browser chrome");
        expect(ed_mail_html_key(e, 'v') && !ed_is_html_buffer(e, id), "toggle returns to text");
        expect(ed_mail_handle_key(e, 'q', 1) && s->view == MAIL_VIEW_LIST, "return to list");
        draft(e, id);
        ed_buffer_delete_by_id(e, id, true);
        expect(!ed_is_mail_buffer(e, id) && !ed_is_html_buffer(e, id), "buffer close releases pane state");
    }
    editor_free(e);
    return test_finish();
}
