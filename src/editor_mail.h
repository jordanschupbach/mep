#ifndef MEP_EDITOR_MAIL_H
#define MEP_EDITOR_MAIL_H

#include "mail_net.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct MailSessionCore;

struct BufferCore;
struct Pane;

typedef enum EditorMailCommand {
    EDITOR_MAIL_COMMAND_NONE, EDITOR_MAIL_COMMAND_OPEN, EDITOR_MAIL_COMMAND_SETUP,
    EDITOR_MAIL_COMMAND_SIGN_IN, EDITOR_MAIL_COMMAND_LOCK, EDITOR_MAIL_COMMAND_LOG,
    EDITOR_MAIL_COMMAND_COMPOSE, EDITOR_MAIL_COMMAND_SEND, EDITOR_MAIL_COMMAND_SEND_FORCE,
    EDITOR_MAIL_COMMAND_ATTACH, EDITOR_MAIL_COMMAND_DISCARD,
} EditorMailCommand;

EditorMailCommand editor_mail_command(StrView name);

const char *editor_mail_render_buffer(struct EditorState *editor, struct MailSessionCore *session,
                                      struct BufferCore *buffer, struct Pane *pane, int ns, long long now);
size_t editor_mail_draft_attachment_row(const struct BufferCore *buffer);
void editor_mail_draft_insert_attachment(struct BufferCore *buffer, size_t row, StrView path);
void editor_mail_draft_place_cursor(const struct BufferCore *buffer, struct Pane *pane, bool in_body);

typedef enum EditorMailActivate {
    EDITOR_MAIL_ACTIVATE_PASS, EDITOR_MAIL_ACTIVATE_CONSUME, EDITOR_MAIL_ACTIVATE_MAILBOX,
    EDITOR_MAIL_ACTIVATE_MOVE, EDITOR_MAIL_ACTIVATE_DRAFT, EDITOR_MAIL_ACTIVATE_MESSAGE,
    EDITOR_MAIL_ACTIVATE_MORE, EDITOR_MAIL_ACTIVATE_ATTACHMENT
} EditorMailActivate;

typedef struct EditorMailSelection {
    EditorMailActivate action;
    int account, index;
    StrView value;
} EditorMailSelection;

struct Pane *editor_mail_pane_showing(struct EditorState *editor, int buffer_id);
void editor_mail_set_cursor(struct Pane *pane, const struct BufferCore *buffer, int row);
uint32_t editor_mail_cursor_uid(const struct MailSessionCore *session, int row);
int editor_mail_step_index(const struct MailSessionCore *session, int delta);
void editor_mail_show_folders(struct MailSessionCore *session, int row);
EditorMailSelection editor_mail_activate_row(const struct EditorState *editor, struct MailSessionCore *session, int row);

typedef struct EditorMailJobResult EditorMailJobResult;

EditorMailJobResult *editor_mail_job_result_new(void *payload, void (*destroy)(void *));
EditorMailJobResult *editor_mail_job_result_ref(EditorMailJobResult *result);
void editor_mail_job_result_unref(EditorMailJobResult *result);
void *editor_mail_job_result_payload(const EditorMailJobResult *result);

bool editor_mail_accounts_reload(struct EditorState *editor, bool *first_load, long long now);
size_t editor_mail_account_count(const struct EditorState *editor);
const MailAccount *editor_mail_account_at(const struct EditorState *editor, int index);
StrView editor_mail_accounts_error(const struct EditorState *editor);
int editor_mail_account_find_id(const struct EditorState *editor, StrView id);
int editor_mail_account_find_email(const struct EditorState *editor, StrView email);
int editor_mail_account_match(const struct EditorState *editor, StrView selector);
int editor_mail_account_upsert(struct EditorState *editor, MailAccount *account);
void editor_mail_account_set_secret_type(struct EditorState *editor, int index, StrView secret_type);
bool editor_mail_accounts_save(struct EditorState *editor);
void editor_mail_accounts_free(struct EditorState *editor);

typedef struct EditorMailCredential {
    MailLogin login;
    Str stored;
    Str error;
    uint64_t cache_epoch;
    bool resolved_here;
} EditorMailCredential;

EditorMailJobResult *editor_mail_credential_new(const struct EditorState *editor, int account_index);
bool editor_mail_credential_resolve(EditorMailCredential *credential, const MailCancel *cancel);
void editor_mail_credential_finish(struct EditorState *editor, const EditorMailCredential *credential, StrView error);
void editor_mail_secret_store(struct EditorState *editor, StrView account_id, StrView secret);
void editor_mail_secret_forget(struct EditorState *editor, StrView account_id);
void editor_mail_secrets_clear(struct EditorState *editor);
void editor_mail_lock(struct EditorState *editor);

typedef struct EditorMailVaultJob {
    Str passphrase, error;
    uint64_t cache_epoch;
    bool create, unlocked, retry;
} EditorMailVaultJob;

EditorMailJobResult *editor_mail_vault_job_new(StrView passphrase, bool create);
void editor_mail_vault_job_start(struct EditorState *editor, EditorMailVaultJob *job);
void editor_mail_vault_job_run(EditorMailVaultJob *job);
bool editor_mail_vault_job_finish(struct EditorState *editor, const EditorMailVaultJob *job);
bool editor_mail_needs_vault(const struct EditorState *editor);
bool editor_mail_vault_unlocking(const struct EditorState *editor);
size_t editor_mail_migrate_plain_secrets(struct EditorState *editor, StrList *errors, bool *saved);
void editor_mail_choose_secret_store(MailAccount *account);

typedef enum EditorMailOpenState {
    EDITOR_MAIL_OPEN_READY, EDITOR_MAIL_OPEN_ACCOUNTS_ERROR, EDITOR_MAIL_OPEN_SETUP, EDITOR_MAIL_OPEN_NO_CURL
} EditorMailOpenState;

EditorMailOpenState editor_mail_open_state(const struct EditorState *editor);
int editor_mail_open_arguments(const struct EditorState *editor, StrView args, Str *folder);
bool editor_mail_open_target(const struct EditorState *editor, const struct MailSessionCore *session,
                             bool fresh, StrView folder, int *account, Str *mailbox);

typedef struct EditorMailOAuthJob {
    MailAccount account, client;
    MailOAuthProvider provider;
    MailOAuthListener listener;
    Str error, warning, refresh_token, url, redirect, verifier, state;
    MailFolderList folders;
    int job_id;
    uint64_t cache_epoch;
} EditorMailOAuthJob;

EditorMailJobResult *editor_mail_oauth_prepare(const MailAccount *account);
bool editor_mail_oauth_listen(EditorMailOAuthJob *job);
void editor_mail_oauth_run(EditorMailOAuthJob *job, const MailCancel *cancel);
bool editor_mail_oauth_cancel(struct EditorState *editor);
void editor_mail_oauth_track(struct EditorState *editor, EditorMailOAuthJob *job, int job_id);
bool editor_mail_oauth_finish(struct EditorState *editor, const EditorMailOAuthJob *job);
bool editor_mail_oauth_commit(struct EditorState *editor, EditorMailOAuthJob *job, size_t *folders);

typedef struct EditorMailSetup {
    MailAccount account;
    Str password, error, store_error;
    MailFolderList folders;
    uint64_t cache_epoch;
    bool browser, stored;
} EditorMailSetup;

typedef enum EditorMailSetupEmail {
    EDITOR_MAIL_SETUP_INVALID, EDITOR_MAIL_SETUP_BROWSER, EDITOR_MAIL_SETUP_PRESET, EDITOR_MAIL_SETUP_CUSTOM
} EditorMailSetupEmail;

typedef enum EditorMailSetupStep {
    EDITOR_MAIL_SETUP_NAME,
    EDITOR_MAIL_SETUP_PASSWORD,
    EDITOR_MAIL_SETUP_OAUTH_CLIENT,
    EDITOR_MAIL_SETUP_SIGN_IN,
} EditorMailSetupStep;

StrView editor_mail_setup_command(StrView args, Str *client_path);
void editor_mail_setup_provider(EditorMailSetup *setup, StrView provider);
EditorMailSetupStep editor_mail_setup_name_step(const EditorMailSetup *setup, bool submitting_name);
Str editor_mail_setup_server_prompt(const EditorMailSetup *setup, bool smtp);
void editor_mail_setup_set_server(EditorMailSetup *setup, StrView input, bool smtp);
Str editor_mail_setup_password_title(const EditorMailSetup *setup);

EditorMailJobResult *editor_mail_setup_new(void);
EditorMailSetupEmail editor_mail_setup_email(EditorMailSetup *setup, const struct EditorState *editor,
                                           StrView input, bool google_ready, Str *email);
void editor_mail_setup_host(StrView input, Str *host, int *port, int default_port);
void editor_mail_setup_name(EditorMailSetup *setup, StrView input);
void editor_mail_setup_method(EditorMailSetup *setup, bool browser, StrView provider);
bool editor_mail_setup_password(EditorMailSetup *setup, StrView input);
bool editor_mail_setup_choose_store(EditorMailSetup *setup);
bool editor_mail_setup_commit(EditorMailSetup *setup, struct EditorState *editor);
void editor_mail_setup_probe(EditorMailSetup *setup, const MailCancel *cancel);
size_t editor_mail_setup_complete(EditorMailSetup *setup, struct EditorState *editor);

typedef struct EditorMailFolderResult {
    MailFolderList folders;
    Str error;
} EditorMailFolderResult;

EditorMailJobResult *editor_mail_folder_result_new(void);
void editor_mail_fetch_folders(EditorMailFolderResult *result, const MailLogin *login, const MailCancel *cancel);

const MailFolderList *editor_mail_folders_get(const struct EditorState *editor, StrView account_id);
bool editor_mail_folders_need_refresh(const struct EditorState *editor, StrView account_id);
void editor_mail_folders_load_snapshot(struct EditorState *editor, StrView account_id, StrView email, long long now);
void editor_mail_folders_store(struct EditorState *editor, StrView account_id, StrView email, MailFolderList *folders);
void editor_mail_folders_remove(struct EditorState *editor, StrView account_id);
void editor_mail_folders_free(struct EditorState *editor);
const MailFolder *editor_mail_folder_find(const MailFolderList *folders, StrView raw);
Str editor_mail_folder_resolve(const MailFolderList *folders, StrView name);

typedef enum EditorMailImageSource {
    EDITOR_MAIL_IMAGE_UNSUPPORTED, EDITOR_MAIL_IMAGE_DATA, EDITOR_MAIL_IMAGE_CID, EDITOR_MAIL_IMAGE_REMOTE
} EditorMailImageSource;

bool editor_mail_html_drop_element(StrView tag);
bool editor_mail_html_inline_attachment(const MailMessage *message, const MailAttachment *attachment);
EditorMailImageSource editor_mail_html_image_source(StrView source, Str *normalized);
Str editor_mail_folder_display(const struct EditorState *editor, int account, StrView raw);
StrView editor_mail_folder_role(const struct EditorState *editor, int account, StrView raw);
struct HtmlDoc;
void editor_mail_html_build(struct MailSessionCore *session, struct HtmlDoc *doc);
void editor_mail_html_header(const MailMessage *message, const bool *shown_inline, size_t blocked, Str *out);
Str editor_mail_display_addresses(const MailAddressList *addresses);

typedef struct EditorMailImageJob {
    MailQueryList files;
    MailQueryList downloaded;
    Str directory;
    uint32_t uid;
} EditorMailImageJob;

const char *editor_mail_image_directory(struct MailSessionCore *session);
void editor_mail_images_reset(struct MailSessionCore *session);
void editor_mail_images_begin_page(struct MailSessionCore *session);
StrView editor_mail_images_note_remote(struct MailSessionCore *session, StrView url);
EditorMailJobResult *editor_mail_images_request(struct MailSessionCore *session, bool *no_images);
void editor_mail_images_download(EditorMailImageJob *job, const MailCancel *cancel);
bool editor_mail_images_complete(struct MailSessionCore *session, const EditorMailImageJob *job);
bool editor_mail_html_page_current(const struct MailSessionCore *session);
void editor_mail_html_page_record(struct MailSessionCore *session);

typedef enum EditorMailLinkAction {
    EDITOR_MAIL_LINK_IGNORE, EDITOR_MAIL_LINK_ATTACHMENT, EDITOR_MAIL_LINK_IMAGES,
    EDITOR_MAIL_LINK_COMPOSE, EDITOR_MAIL_LINK_BROWSER
} EditorMailLinkAction;

EditorMailLinkAction editor_mail_link_action(StrView href, int *attachment, Str *recipient);

typedef struct EditorMailFlagJob {
    Str error, mailbox, search, flag;
    MailU32List uids;
    bool *previous;
    bool on, report_credential_error;
    int account;
} EditorMailFlagJob;

EditorMailJobResult *editor_mail_flag_prepare(struct MailSessionCore *session, const int *indexes,
                                             size_t count, StrView flag, bool toggle);
void editor_mail_flag_run(EditorMailFlagJob *job, EditorMailCredential *credential, const MailCancel *cancel);
bool editor_mail_flag_restore(const EditorMailFlagJob *job, struct MailSessionCore *session);

typedef struct EditorMailMoveJob {
    Str error, destination, mailbox, search, role;
    MailU32List uids;
    MailSummaryList removed;
    MailFolderList cached_folders, discovered_folders;
    int account, first_index;
} EditorMailMoveJob;

EditorMailJobResult *editor_mail_move_prepare(const struct EditorState *editor, struct MailSessionCore *session,
                                              const int *indexes, size_t count, StrView role, StrView destination);
void editor_mail_move_run(EditorMailMoveJob *job, EditorMailCredential *credential, const MailCancel *cancel);
bool editor_mail_move_restore(EditorMailMoveJob *job, struct MailSessionCore *session);

typedef enum EditorMailMoveView {
    EDITOR_MAIL_MOVE_KEEP_LIST,
    EDITOR_MAIL_MOVE_OPEN_NEXT,
    EDITOR_MAIL_MOVE_BACK_TO_LIST,
} EditorMailMoveView;

bool editor_mail_move_already_archived(const struct EditorState *editor, const struct MailSessionCore *session,
                                       StrView role);
EditorMailMoveView editor_mail_move_view(const EditorMailMoveJob *job, const struct MailSessionCore *session);
bool editor_mail_move_finish(struct EditorState *editor, EditorMailMoveJob *job, struct MailSessionCore *session,
                             const MailAccount *account, Str *status);
EditorMailJobResult *editor_mail_flag_at_cursor(struct MailSessionCore *session, int row, int count,
                                                StrView flag, int *list_row);
const char *editor_mail_flag_status(const EditorMailFlagJob *job);
bool editor_mail_flag_finish(const EditorMailFlagJob *job, struct MailSessionCore *session);

typedef struct EditorMailSendJob {
    MailDraft draft;
    StrList recipients;
    StrList files;
    MailFolderList folders;
    Str reply_mailbox;
    uint32_t reply_uid;
    int account;
    Str error, warning;
} EditorMailSendJob;

EditorMailJobResult *editor_mail_send_prepare(const struct EditorState *editor, const StrList *lines, StrView key);
void editor_mail_send_question(const EditorMailSendJob *job, Str *out);
void editor_mail_send_capture_folders(EditorMailSendJob *job, const struct EditorState *editor, StrView account_id);
bool editor_mail_send_run(EditorMailSendJob *job, EditorMailCredential *credential, long long now,
                          const MailCancel *cancel);

const char *editor_mail_send_blocked(const struct EditorState *editor, int buffer_id);
bool editor_mail_send_validate(const struct EditorState *editor, EditorMailSendJob *job,
                               Str (*attachment_path)(void *context, StrView path, bool *regular),
                               void *context, Str *error, bool *warning);
void editor_mail_send_start(struct EditorState *editor, EditorMailSendJob *job, StrView account_id);
bool editor_mail_send_finish(struct EditorState *editor, const EditorMailSendJob *job, int code, Str *error);
bool editor_mail_draft_in_directory(StrView path, StrView directory);
Str editor_mail_attachment_status(StrView path, uint64_t bytes);

typedef struct EditorMailDraftContext {
    Str account_id;
    Str mailbox;
    uint32_t reply_uid;
    int return_buffer;
    StrList temp_files;
} EditorMailDraftContext;

const EditorMailDraftContext *editor_mail_draft_get(const struct EditorState *editor, StrView path);
void editor_mail_draft_record(struct EditorState *editor, StrView path, StrView account_id, StrView mailbox,
                              uint32_t reply_uid, int return_buffer, StrList *temp_files);
void editor_mail_draft_set_return(struct EditorState *editor, StrView path, int buffer_id);
void editor_mail_draft_discard(struct EditorState *editor, const char *path);
void editor_mail_drafts_free(struct EditorState *editor);
typedef enum EditorMailCompose {
    EDITOR_MAIL_COMPOSE_NEW, EDITOR_MAIL_COMPOSE_REPLY, EDITOR_MAIL_COMPOSE_REPLY_ALL, EDITOR_MAIL_COMPOSE_FORWARD
} EditorMailCompose;

Str editor_mail_drafts_dir(void);
bool editor_mail_compose(const MailAccount *account, EditorMailCompose action, StrView recipient,
                         const MailMessage *message, Str *path, StrList *temp_files);

bool editor_mail_write_draft_lines(const char *path, const StrList *lines);
bool editor_mail_write_draft(const char *path, const MailDraft *draft);

typedef struct EditorMailMessageResult {
    Str error;
    MailMessage message;
} EditorMailMessageResult;

EditorMailJobResult *editor_mail_message_result_new(void);
void editor_mail_message_fetch(EditorMailMessageResult *result, const MailLogin *login, StrView mailbox,
                               uint32_t uid, StrView cache_key, bool reject_empty, const MailCancel *cancel);

enum { EDITOR_MAIL_PAGE_SIZE = 100 };

typedef struct EditorMailListResult {
    Str error;
    MailSelectInfo selected;
    MailSummaryList messages;
    size_t arrived;
    uint32_t max_seq;
} EditorMailListResult;

EditorMailJobResult *editor_mail_list_result_new(void);
void editor_mail_fetch_open(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                            StrView count_key, const MailCancel *cancel,
                            void (*guess_failed)(StrView mailbox, StrView reason));
void editor_mail_fetch_refresh(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                               uint32_t min_uid, uint32_t max_uid, const MailCancel *cancel);
void editor_mail_fetch_older(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                             uint32_t from, uint32_t to, const MailCancel *cancel);
void editor_mail_fetch_search(EditorMailListResult *result, const MailLogin *login, StrView mailbox,
                              StrView query, const MailCancel *cancel);

typedef enum EditorMailListFetch {
    EDITOR_MAIL_FETCH_OPEN, EDITOR_MAIL_FETCH_REFRESH, EDITOR_MAIL_FETCH_OLDER, EDITOR_MAIL_FETCH_SEARCH,
} EditorMailListFetch;
typedef enum EditorMailFetchOutcome {
    EDITOR_MAIL_FETCH_STALE, EDITOR_MAIL_FETCH_ERROR, EDITOR_MAIL_FETCH_READY,
} EditorMailFetchOutcome;

Str editor_mail_list_snapshot_key(const MailAccount *account, StrView mailbox);
const char *editor_mail_begin_older(struct MailSessionCore *session, uint32_t *from, uint32_t *to);
EditorMailFetchOutcome editor_mail_finish_list(struct MailSessionCore *session, EditorMailListResult *result,
    int generation, EditorMailListFetch fetch, bool quiet, uint32_t from, double now);
Str editor_mail_message_key(const struct EditorState *editor, const struct MailSessionCore *session, uint32_t uid);
const MailMessage *editor_mail_stored_message(struct EditorState *editor, const struct MailSessionCore *session,
                                              uint32_t uid);
EditorMailFetchOutcome editor_mail_finish_message(struct EditorState *editor, struct MailSessionCore *session,
    EditorMailMessageResult *result, int generation, StrView key, const MailMessage **message);

typedef struct EditorMailPrefetched {
    Str key;
    MailMessage message;
} EditorMailPrefetched;

typedef struct EditorMailPrefetchResult {
    Str error;
    EditorMailPrefetched *items;
    size_t len;
    MailU32List uids;
    StrList keys;
    Str mailbox, prefix;
} EditorMailPrefetchResult;

EditorMailJobResult *editor_mail_prefetch_result_new(void);
void editor_mail_prefetch_fetch(EditorMailPrefetchResult *result, const MailLogin *login, StrView mailbox,
                               const uint32_t *uids, size_t count, StrView key_prefix, const MailCancel *cancel);

EditorMailJobResult *editor_mail_prefetch_prepare(struct EditorState *editor, const struct MailSessionCore *session,
                                                  int first, int count);
const MailMessage *editor_mail_prefetch_finish(struct EditorState *editor, struct MailSessionCore *session,
                                              EditorMailPrefetchResult *result, int *retry_index);
bool editor_mail_begin_message(struct MailSessionCore *session, int index, int cursor_row);
EditorMailJobResult *editor_mail_show_message(struct MailSessionCore *session, const MailMessage *message,
                                             bool fetched_read, int *index);

void editor_mail_cache_free(struct EditorState *editor);
bool editor_mail_cache_has(const struct EditorState *editor, StrView key);
const MailMessage *editor_mail_cache_get(struct EditorState *editor, StrView key);
const MailMessage *editor_mail_cache_load(struct EditorState *editor, StrView key, StrView message_id);
// Moves the message into the cache and resets the supplied record.
void editor_mail_cache_store(struct EditorState *editor, StrView key, MailMessage *message);
bool editor_mail_prefetch_pending(const struct EditorState *editor, StrView key);
void editor_mail_prefetch_set_pending(struct EditorState *editor, StrView key, bool pending);

#ifdef __cplusplus
}
#endif
#endif
