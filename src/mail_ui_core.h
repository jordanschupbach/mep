#ifndef MEP_MAIL_UI_CORE_H
#define MEP_MAIL_UI_CORE_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "mail.h"

#include <stdbool.h>
#include <stdint.h>

struct EditorState;

#ifdef __cplusplus
#include "base/cxx_fields.h"
enum class MailView : int { Folders, List, Message };
enum class MailRowKind : int { None, Account, Folder, Draft, Message, LoadMore, Attachment };
#define MAIL_SESSION_TEXT mep_cxx::StrField
extern "C" {
#else
typedef enum MailView { MAIL_VIEW_FOLDERS, MAIL_VIEW_LIST, MAIL_VIEW_MESSAGE } MailView;
typedef enum MailRowKind {
    MAIL_ROW_NONE, MAIL_ROW_ACCOUNT, MAIL_ROW_FOLDER, MAIL_ROW_DRAFT,
    MAIL_ROW_MESSAGE, MAIL_ROW_LOAD_MORE, MAIL_ROW_ATTACHMENT
} MailRowKind;
#define MAIL_SESSION_TEXT Str
#endif

typedef struct MailPaneRow {
    MailRowKind kind;
    int account, index;
    Str path;
} MailPaneRow;

typedef ARRAY(MailPaneRow) MailPaneRows;

typedef ARRAY(int) MailSessionJobs;
typedef ARRAY(int) MailPaneTargets;

typedef struct MailListState {
    MAIL_SESSION_TEXT mailbox, search;
    MailSummaryList msgs;
    IntMap removed_uids;
    uint32_t exists, min_seq;
    bool loaded, from_snapshot;
} MailListState;

typedef struct MailSessionCore {
    int buffer_id;
    MailView view;
    int account;
    uint32_t msg_uid;
    MailMessage msg;
    MailListState list;
    bool msg_loaded, msg_html, msg_images;
    Str msg_image_dir;
    StrList msg_remote_urls;
    StrMap msg_remote_files;
    uint32_t rendered_uid;
    size_t rendered_image_count;
    bool html_rendered, rendered_images;
    bool picking;
    int generation, loading;
    MailSessionJobs jobs;
    MailU32List pick_uids;
    MailPaneRows rows;
    MAIL_SESSION_TEXT status, title, short_title;
    double last_refresh;
    int folders_row, list_row;
    bool pending_d;
    int pending_d_count;
} MailSessionCore;

#undef MAIL_SESSION_TEXT

void editor_mail_list_reset(MailListState *list, StrView mailbox, StrView search);
bool editor_mail_list_load_snapshot(MailListState *list, StrView key);
int editor_mail_list_index(const MailListState *list, uint32_t uid);
void editor_mail_list_replace(MailListState *list, MailSummaryList *messages);
void editor_mail_list_append(MailListState *list, MailSummaryList *messages);
void editor_mail_list_filter_removed(MailListState *list);
void editor_mail_list_erase(MailListState *list, size_t index);
void editor_mail_list_restore(MailListState *list, MailSummaryList *messages);
uint32_t editor_mail_list_min_seq(const MailListState *list);

typedef enum MailPaneAction {
    MAIL_PANE_PASS, MAIL_PANE_CONSUME, MAIL_PANE_ACTIVATE, MAIL_PANE_CANCEL_PICK,
    MAIL_PANE_HELP, MAIL_PANE_COMPOSE, MAIL_PANE_REFRESH, MAIL_PANE_CLOSE,
    MAIL_PANE_FOLDERS, MAIL_PANE_REPLY, MAIL_PANE_REPLY_ALL, MAIL_PANE_FORWARD,
    MAIL_PANE_TRASH, MAIL_PANE_ARCHIVE, MAIL_PANE_MOVE, MAIL_PANE_FLAG,
    MAIL_PANE_READ, MAIL_PANE_OLDER, MAIL_PANE_SEARCH, MAIL_PANE_NEXT_ACCOUNT,
    MAIL_PANE_BACK, MAIL_PANE_NEXT, MAIL_PANE_PREVIOUS, MAIL_PANE_TOGGLE_HTML,
    MAIL_PANE_LOAD_IMAGES
} MailPaneAction;

typedef struct MailPaneKey {
    MailPaneAction action;
    int count;
} MailPaneKey;

MailPaneKey editor_mail_pane_key(MailSessionCore *session, int cp, int count, bool html);
const MailPaneRow *editor_mail_pane_row(const MailSessionCore *session, int row);
MailPaneTargets editor_mail_targets(const MailSessionCore *session, int row, int count);
typedef struct MailMovePicker {
    bool opened, needs_folders;
    int row;
} MailMovePicker;

struct EditorState;
MailMovePicker editor_mail_move_picker_open(const struct EditorState *editor, MailSessionCore *session,
                                             int row, int count);
MailPaneTargets editor_mail_move_picker_choose(MailSessionCore *session, StrView destination, bool *same_folder);
int editor_mail_next_account(const struct EditorState *editor, const MailSessionCore *session);

void editor_mail_move_pick_begin(MailSessionCore *session, const MailPaneTargets *targets, int row);
MailPaneTargets editor_mail_move_pick_finish(MailSessionCore *session);

typedef enum EditorMailRefreshAction {
    EDITOR_MAIL_REFRESH_NONE, EDITOR_MAIL_REFRESH_FOLDERS, EDITOR_MAIL_REFRESH_SEARCH,
    EDITOR_MAIL_REFRESH_REOPEN, EDITOR_MAIL_REFRESH_FETCH
} EditorMailRefreshAction;

void editor_mail_session_open_list(MailSessionCore *session, int account, StrView mailbox, int current_row);
void editor_mail_session_begin_search(MailSessionCore *session, StrView mailbox, StrView query);
void editor_mail_session_return_to_list(MailSessionCore *session);
EditorMailRefreshAction editor_mail_session_refresh_action(const MailSessionCore *session);
bool editor_mail_session_refresh_due(const MailSessionCore *session, double now);
void editor_mail_list_uid_range(const MailListState *list, uint32_t *first_uid, uint32_t *last_uid);

void editor_mail_session_init(MailSessionCore *session);
void editor_mail_session_free(MailSessionCore *session);
void editor_mail_session_begin_message(MailSessionCore *session, uint32_t uid, int list_row);
void editor_mail_session_show_message(MailSessionCore *session, const MailMessage *message);
bool editor_mail_session_shows_html(const MailSessionCore *session);
void editor_mail_rows_add(MailPaneRows *rows, MailRowKind kind, int account, int index, StrView path);
void editor_mail_rows_free(MailPaneRows *rows);
void editor_mail_session_take_rows(MailSessionCore *session, MailPaneRows *rows);
void editor_mail_session_set_title(MailSessionCore *session, StrView title, StrView rest, StrView status);
void editor_mail_session_display_title(const MailSessionCore *session, bool short_title, Str *out);
void editor_mail_session_cancel_jobs(MailSessionCore *session);
void editor_mail_session_track_job(MailSessionCore *session, int job);
void editor_mail_session_finish_job(MailSessionCore *session, int job);

MailSessionCore *editor_mail_session_find(const struct EditorState *editor, int buffer_id);
MailSessionCore *editor_mail_session_open(struct EditorState *editor, int buffer_id, int account);
bool editor_mail_session_close(struct EditorState *editor, int buffer_id);
MailSessionCore *editor_mail_session_at(const struct EditorState *editor, size_t index, int *buffer_id);
size_t editor_mail_session_count(const struct EditorState *editor);
void editor_mail_sessions_free(struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif
