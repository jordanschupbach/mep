#include "editor.h"
#include "editor_mail.h"

static void unavailable(EditorState *e) { ed_set_status_message(e, SV_LIT("Mail is not in the pure-C build yet")); }

bool ed_is_mail_buffer(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return false;
}
bool ed_run_mail_command(EditorState *e, StrView name, StrView args) {
    (void)args;
    if (editor_mail_command(name) == EDITOR_MAIL_COMMAND_NONE)
        return false;
    unavailable(e);
    return true;
}
void ed_open_mail_in_place(EditorState *e, StrView args) {
    (void)args;
    unavailable(e);
}
void ed_open_mail_now(EditorState *e, StrView args) {
    (void)args;
    unavailable(e);
}
void ed_mail_show_log(EditorState *e) { unavailable(e); }
void ed_mail_lock(EditorState *e) { unavailable(e); }
void ed_mail_setup(EditorState *e, StrView args) {
    (void)args;
    unavailable(e);
}
void ed_mail_sign_in(EditorState *e, StrView args) {
    (void)args;
    unavailable(e);
}
void ed_mail_compose_command(EditorState *e, StrView args) {
    (void)args;
    unavailable(e);
}
void ed_mail_send_current(EditorState *e, bool no_confirm) {
    (void)no_confirm;
    unavailable(e);
}
void ed_mail_attach(EditorState *e, StrView path) {
    (void)path;
    unavailable(e);
}
void ed_mail_discard(EditorState *e) { unavailable(e); }
void ed_mail_tick(EditorState *e) { (void)e; }
void ed_mail_teardown(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
}
Str ed_mail_pane_title(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return (Str){0};
}
Str ed_mail_display_title(EditorState *e, int buffer_id, bool short_title) {
    (void)e;
    (void)buffer_id;
    (void)short_title;
    return (Str){0};
}
bool ed_mail_activate(EditorState *e) {
    (void)e;
    return false;
}
bool ed_mail_handle_key(EditorState *e, int cp, int count) {
    (void)e;
    (void)cp;
    (void)count;
    return false;
}
bool ed_mail_html_key(EditorState *e, int cp) {
    (void)e;
    (void)cp;
    return false;
}
bool ed_mail_follow_link(EditorState *e, int buffer_id, StrView href) {
    (void)e;
    (void)buffer_id;
    (void)href;
    return false;
}
