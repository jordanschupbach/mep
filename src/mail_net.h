#ifndef MEP_MAIL_NET_H
#define MEP_MAIL_NET_H

// The email client's network half: IMAP and SMTP over a `curl`
// subprocess, plus the OS credential store. Every function here BLOCKS --
// editor_mail.cpp calls them from JobManager tasks (background threads),
// never from the frame loop.
//
// Why curl: mail needs TLS, and mep deliberately has no TLS stack of its
// own (http_client.h; WEBKIT_PARITY_PLAN.md). curl ships with macOS,
// Windows 10+ and every Linux distribution, and speaks IMAP(S)/SMTP(S)
// with certificate checking, STARTTLS, PLAIN/LOGIN/XOAUTH2 auth and
// connection reuse across the transfers of one invocation. Two details
// shape how it is driven:
//
//   * Secrets never reach argv (where `ps` would show them): every
//     invocation reads its URLs, requests and credentials as a config
//     file on stdin (`-K -`).
//   * curl prints nothing for most custom IMAP commands (FETCH, SEARCH,
//     STORE...), so those run under `--trace -`, whose hex dump of the
//     received protocol bytes is exact (literals and 8-bit data
//     included) and is parsed by mail_parse_curl_trace. Whole messages
//     come through curl's own `;UID=n` fetch instead, which frames the
//     literal by its byte count and writes it to stdout verbatim.
//
// Error strings: a `Str *error` is written only when the call fails.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "mail.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A cancel flag to poll: `cancelled(ctx)` turns true once the work should stop. NULL means never. */
typedef struct MailCancel {
    bool (*cancelled)(void *ctx);
    void *ctx;
} MailCancel;

/** @brief Whether `c` (may be NULL) says to stop. */
bool mail_cancel_requested(const MailCancel *c);

typedef struct MailProcResult {
    bool spawned;
    bool timed_out;
    bool cancelled;
    int exit_code;  // -1 until the child exits normally
    Str out;
    Str err;
} MailProcResult;

void mail_proc_result_init(MailProcResult *r);
void mail_proc_result_free(MailProcResult *r);

/**
 * @brief Runs `argv` (PATH lookup, no shell), feeding `stdin_data` and collecting stdout/stderr into `*r`
 *        (initialised). The child is killed after `timeout_ms`, or once `cancel` says so.
 */
void mail_run_process(const StrView *argv, size_t argc, StrView stdin_data, int timeout_ms, const MailCancel *cancel,
                      MailProcResult *r);

/** @brief mep's mail directory (accounts.json, drafts/, secrets/), created on demand; empty if unknown. */
Str mail_data_dir(void);
/** @brief The accounts file path ("" without a data directory). */
Str mail_accounts_path(void);
/** @brief Whether curl is runnable. */
bool mail_curl_available(void);

/** @brief An account plus its resolved password/token, as handed to a worker. */
typedef struct MailLogin {
    MailAccount account;
    Str secret;
} MailLogin;

/**
 * @brief Looks up the account's password (or OAuth2 token) per its `secret` field.
 * @return The secret; empty with `*error` set when there is none.
 */
Str mail_resolve_secret(const MailAccount *a, Str *error);
/** @brief Saves `secret` for `a` in the store its `secret` field names ("command" accounts store nothing).
 *  `interactive`: the user is at hand (setup, sign-in), so macOS may ask permission -- a background save
 *  never shows a dialog and just fails instead. */
bool mail_store_secret(const MailAccount *a, StrView secret, Str *error, bool interactive);

/** @brief Overwrites and removes a legacy plain credential file. */
void mail_remove_plain_secret_file(const MailAccount *account);

// --- The vault -----------------------------------------------------------
//
// secret == "vault": the secret lives in mail_data_dir()/vault.json,
// encrypted with ChaCha20-Poly1305 under a key derived from the user's
// master passphrase (PBKDF2-HMAC-SHA256, 600k iterations). The key is held
// in memory only while the vault is unlocked; mep never writes it, or the
// passphrase, anywhere. Used where the OS has no credential store (Linux
// without a Secret Service keyring), and the destination for secrets that
// older versions kept in plain files.

/** @brief Whether a vault file exists yet. */
bool mail_vault_exists(void);
/** @brief Whether the vault's key is in memory. */
bool mail_vault_unlocked(void);
/**
 * @brief Derives the key from `passphrase` and opens the vault -- or, with `create` and no vault yet, makes an
 *        empty one. Slow on purpose (the key derivation): call from a worker thread.
 * @return False with `*error` set for a wrong passphrase or an unreadable/tampered file.
 */
bool mail_vault_unlock(StrView passphrase, bool create, Str *error);
/** @brief Forgets the key and the decrypted secrets. */
void mail_vault_lock(void);

/**
 * @brief Downloads each (key = url, value = path) pair -- http(s) only, no redirects elsewhere, size- and
 * time-capped, in parallel through one curl. For a message's remote images, once asked for. The pairs that
 * arrived are appended to `got`.
 */
void mail_download_files(const MailQueryList *files, const MailCancel *cancel, MailQueryList *got);

/**
 * @brief The message count last seen in a mailbox (key: "email|mailbox"), 0 if unknown -- kept in
 * mail_data_dir()/counts.json so even the first open after a restart can SELECT and FETCH in one go.
 */
uint32_t mail_load_mailbox_count(StrView key);
void mail_save_mailbox_count(StrView key, uint32_t count);

// Snapshots in mail_data_dir()/cache (private files): a mailbox's newest page
// of summaries and an account's folder list, so :Mail shows them at once
// and the server's answer replaces them when it comes.
/** @brief The saved newest page of a mailbox (key: "email|mailbox"); false (nothing touched) when there is none.
 *  On success `*msgs` is emptied first. */
bool mail_load_list_snapshot(StrView key, MailSummaryList *msgs, uint32_t *exists);
void mail_save_list_snapshot(StrView key, const MailSummary *msgs, size_t n, uint32_t exists);
/** @brief The saved folder list of the account with this email; `*saved_at` is when (Unix time). */
bool mail_load_folder_snapshot(StrView email, MailFolderList *folders, long long *saved_at);
void mail_save_folder_snapshot(StrView email, const MailFolder *folders, size_t n);

// Raw messages in mail_data_dir()/cache/messages (private files, capped in
// size). `key` is the in-memory cache's ("account id|mailbox|uid"); the
// Message-ID (when known on both sides) catches a UID that names another
// message now.
bool mail_have_cached_message(StrView key);
/** @brief Replaces `*raw` on success. */
bool mail_load_cached_message(StrView key, StrView message_id, Str *raw);
void mail_save_cached_message(StrView key, StrView message_id, StrView raw);

/** @brief Drops every cached access token and Keychain password (with mail_vault_lock, :MailLock). */
void mail_forget_all_access_tokens(void);
/** @brief Removes a stored secret (best effort). */
void mail_forget_secret(const MailAccount *a);
/** @brief Where secret == "keychain" actually puts things on this platform, for messages. */
Str mail_keychain_name(void);

/**
 * @brief One IMAP transfer of an invocation: `request` is a custom command run after curl SELECTs `mailbox`
 * (when non-empty); with an empty request the URL itself is fetched (`url_suffix` like ";UID=42").
 */
typedef struct MailImapStep {
    StrView mailbox;  // raw (modified UTF-7) name; empty = no SELECT
    StrView request;
    StrView url_suffix;
} MailImapStep;

typedef struct MailImapResult {
    bool ok;
    Str error;
    MailCurlTrace trace;
    MailImapResponseList responses;
    Str body;  // stdout of a plain URL fetch
} MailImapResult;

void mail_imap_result_free(MailImapResult *r);

/**
 * @brief Runs several IMAP steps over one connection into `*r` (zeroed). Traced (custom-command) or plain
 * (fetch) -- not both. `timeout_ms` was 120000 by default.
 */
void mail_run_imap(const MailLogin *s, const MailImapStep *steps, size_t n, bool traced, const MailCancel *cancel,
                   int timeout_ms, MailImapResult *r);

bool mail_list_folders(const MailLogin *s, MailFolderList *out, Str *error, const MailCancel *cancel);
bool mail_select_mailbox(const MailLogin *s, StrView mailbox, MailSelectInfo *out, Str *error,
                         const MailCancel *cancel);
/** @brief LIST plus selecting `mailbox`, over one connection (one login instead of two). */
bool mail_list_folders_and_select(const MailLogin *s, StrView mailbox, MailFolderList *folders, MailSelectInfo *sel,
                                  Str *error, const MailCancel *cancel);
/**
 * @brief FETCHes summaries for `set` -- sequence numbers, or UIDs when `by_uid`. `sel`, when not NULL, gets what
 * the SELECT before the FETCH said (EXISTS etc.), so a caller that guessed the range can check its guess.
 */
bool mail_fetch_summaries(const MailLogin *s, StrView mailbox, StrView set, bool by_uid, MailSummaryList *out,
                          Str *error, const MailCancel *cancel, MailSelectInfo *sel);
/** @brief Several whole raw messages by UID with BODY.PEEK[] -- they stay unread (a prefetch). */
bool mail_peek_messages(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, MailUidBodyList *out,
                        Str *error, const MailCancel *cancel);
/** @brief The whole raw message into `*raw` (marks it \\Seen on the server, as reading it should). */
bool mail_fetch_message(const MailLogin *s, StrView mailbox, uint32_t uid, Str *raw, Str *error,
                        const MailCancel *cancel);
/** @brief UID STORE: `op` is "+FLAGS" or "-FLAGS", `flags` like "(\\Seen)". */
bool mail_store_flags(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, StrView op, StrView flags,
                      Str *error, const MailCancel *cancel);
/** @brief Moves messages (UID MOVE; COPY + \\Deleted + EXPUNGE where MOVE is missing). */
bool mail_move_messages(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, StrView dest,
                        Str *error, const MailCancel *cancel);
/** @brief UID SEARCH with a free-text query (Gmail: X-GM-RAW, i.e. the web search syntax). */
bool mail_search_mailbox(const MailLogin *s, StrView mailbox, StrView query, MailU32List *uids, Str *error,
                         const MailCancel *cancel);
/** @brief Sends `message` (CRLF RFC 5322) from `from_email` to `recipients` over SMTP. */
bool mail_send(const MailLogin *s, StrView from_email, const StrView *recipients, size_t n, StrView message,
               Str *error, const MailCancel *cancel);
/** @brief APPENDs `message` to `mailbox` (marked \\Seen) -- the Sent copy on servers that do not keep one. */
bool mail_append_message(const MailLogin *s, StrView mailbox, StrView message, Str *error, const MailCancel *cancel);

// --- OAuth2 browser sign-in (mail.h's MailOAuthProvider) -------------------

/** @brief Opens `url` in the user's browser: $BROWSER if set, else the platform's opener. */
bool mail_open_in_browser(StrView url, Str *error);

/** @brief A one-shot HTTP listener on 127.0.0.1 for the sign-in redirect. */
typedef struct MailOAuthListener {
    long long fd;  // -1 when closed
    int port;
} MailOAuthListener;

void mail_oauth_listener_init(MailOAuthListener *l);
/** @brief Closes the socket (if open). */
void mail_oauth_listener_close(MailOAuthListener *l);
/** @brief Binds an OS-chosen port on 127.0.0.1. */
bool mail_oauth_listener_listen(MailOAuthListener *l, Str *error);
/**
 * @brief Serves requests until one carries `code` (or `error`) with the expected `state`.
 * @return The code; empty with `*error` set on refusal, timeout or cancel.
 */
Str mail_oauth_listener_await_code(MailOAuthListener *l, StrView state, int timeout_ms, const MailCancel *cancel,
                                   Str *error);

/** @brief Trades an authorization code for tokens at the provider's token endpoint, into `*out` (zeroed). */
void mail_oauth_exchange_code(const MailOAuthProvider *p, const MailAccount *a, StrView code, StrView verifier,
                              StrView redirect_uri, const MailCancel *cancel, MailOAuthTokens *out);
/** @brief Mints an access token from a refresh token, into `*out` (zeroed). */
void mail_oauth_refresh(const MailOAuthProvider *p, const MailAccount *a, StrView refresh_token,
                        const MailCancel *cancel, MailOAuthTokens *out);

/**
 * @brief What an account logs in with, from its stored secret: the password itself, or -- for browser
 * sign-in -- a fresh access token minted from the stored refresh token (cached until shortly before it
 * expires). When the provider rotated the refresh token, the new one is stored and set in `*new_stored`.
 */
Str mail_login_secret(const MailAccount *a, StrView stored, Str *new_stored, Str *error, const MailCancel *cancel);

// --- OAuth clients ---------------------------------------------------------
//
// The client a browser sign-in presents is looked up in order: the
// account's own (oauth_client_id in accounts.json), then the one saved for
// the provider in mail_data_dir()/oauth_clients.json, then the one built
// into this mep (CMake / environment, mail_has_builtin_oauth_client).

typedef struct MailOAuthClient {
    Str id;
    Str secret;
} MailOAuthClient;

void mail_oauth_client_free(MailOAuthClient *c);
/** @brief The client saved for `provider_id`; false when none is. (`*out` may be set even then.) */
bool mail_load_saved_oauth_client(StrView provider_id, MailOAuthClient *out);
/** @brief Saves the client for `provider_id` (owner-only file). */
bool mail_save_oauth_client(StrView provider_id, const MailOAuthClient *client, Str *error);
/** @brief Whether any client (saved or built in) exists for `provider_id`. */
bool mail_have_oauth_client(StrView provider_id);
/** @brief Fills an account's empty client from the saved one, else the built-in one. */
void mail_fill_oauth_client(MailAccount *a);
/** @brief Reads the JSON Google's console downloads for a client ({"installed": {...}}). */
bool mail_parse_google_client_json(StrView text, MailOAuthClient *out, Str *error);
/** @brief The newest client_secret_*.json in ~/Downloads, or "". */
Str mail_find_google_client_json(void);

/** @brief Appends a line to mail_data_dir()/mail.log (owner-only, kept small). Never pass a secret. */
void mail_log(StrView line);
/** @brief The log's path. */
Str mail_log_path(void);

/** @brief Drops a cached access token (after the server refused it). */
void mail_forget_access_token(const MailAccount *a);

/** @brief A readable reason for a curl exit code (plus the server's own words when the trace has them). */
Str mail_describe_curl_failure(int exit_code, StrView stderr_text, const MailAccount *a);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "mail_crypto.h"  // mail_wipe

namespace mail {

struct ProcResult {
    bool spawned = false;
    bool timed_out = false;
    bool cancelled = false;
    int exit_code = -1;
    std::string out;
    std::string err;
};

// An account plus its resolved password/token, as handed to a worker.
struct Session {
    Account account;
    std::string secret;
};

// One IMAP transfer of an invocation (mail_net.h's MailImapStep).
struct ImapStep {
    std::string mailbox;  // raw (modified UTF-7) name; empty = no SELECT
    std::string request;
    std::string url_suffix;
};

struct ImapResult {
    bool ok = false;
    std::string error;
    CurlTrace trace;
    std::vector<ImapResponse> responses;
    std::string body;  // stdout of a plain URL fetch
};

struct OAuthClient {
    std::string id;
    std::string secret;
};

namespace detail {

inline bool AtomicCancelled(void *ctx) { return static_cast<const std::atomic<bool> *>(ctx)->load(); }

/** @brief A MailCancel polling a std::atomic<bool> (or nothing). */
class CancelOf {
public:
    explicit CancelOf(const std::atomic<bool> *a) : c_{&AtomicCancelled, const_cast<std::atomic<bool> *>(a)} {}
    const MailCancel *get() const { return c_.ctx ? &c_ : nullptr; }

private:
    MailCancel c_;
};

/** @brief A C session (account copy + secret); frees itself. */
class SessionC {
public:
    explicit SessionC(const Session &s) : s_{ToC(s.account), Dup(s.secret)} {}
    ~SessionC() {
        mail_account_free(&s_.account);
        mail_wipe(&s_.secret);
        str_free(&s_.secret);
    }
    SessionC(const SessionC &) = delete;
    SessionC &operator=(const SessionC &) = delete;
    const MailLogin *get() const { return &s_; }

private:
    MailLogin s_;
};

/** @brief A C account copy that frees itself. */
class AccountC {
public:
    explicit AccountC(const Account &a) : a_(ToC(a)) {}
    ~AccountC() { mail_account_free(&a_); }
    AccountC(const AccountC &) = delete;
    AccountC &operator=(const AccountC &) = delete;
    const MailAccount *get() const { return &a_; }

private:
    MailAccount a_;
};

inline ImapResult FromC(const MailImapResult &c) {
    ImapResult r;
    r.ok = c.ok;
    r.error = mepc::to_std(c.error);
    r.trace = FromC(c.trace);
    r.responses = FromC(c.responses);
    r.body = mepc::to_std(c.body);
    return r;
}

/** @brief A C query list of (first, second) pairs; the caller frees it with mail_query_list_free. */
inline MailQueryList ToC(const std::vector<std::pair<std::string, std::string>> &v) {
    MailQueryList l{nullptr, 0, 0};
    l.items = static_cast<MailQueryPair *>(xcalloc(v.empty() ? 1 : v.size(), sizeof(MailQueryPair)));
    l.cap = v.size();
    for (const auto &p : v) l.items[l.len++] = {Dup(p.first), Dup(p.second)};
    return l;
}

}  // namespace detail

inline ProcResult RunProcess(const std::vector<std::string> &argv, const std::string &stdin_data, int timeout_ms,
                             const std::atomic<bool> *cancel) {
    const std::vector<StrView> views = mepc::views(argv);
    detail::CancelOf c(cancel);
    MailProcResult r;
    mail_proc_result_init(&r);
    mail_run_process(views.data(), views.size(), mepc::sv(stdin_data), timeout_ms, c.get(), &r);
    ProcResult out;
    out.spawned = r.spawned;
    out.timed_out = r.timed_out;
    out.cancelled = r.cancelled;
    out.exit_code = r.exit_code;
    out.out = mepc::to_std(r.out);
    out.err = mepc::to_std(r.err);
    mail_proc_result_free(&r);
    return out;
}

inline std::string MailDataDir() { return detail::Take(mail_data_dir()); }
inline std::string AccountsPath() { return detail::Take(mail_accounts_path()); }
inline bool CurlAvailable() { return mail_curl_available(); }

inline std::string ResolveSecret(const Account &a, std::string *error) {
    detail::AccountC c(a);
    detail::ErrOut err(error);
    return detail::Take(mail_resolve_secret(c.get(), err.get()));
}

inline bool StoreSecret(const Account &a, const std::string &secret, std::string *error, bool interactive = true) {
    detail::AccountC c(a);
    detail::ErrOut err(error);
    return mail_store_secret(c.get(), mepc::sv(secret), err.get(), interactive);
}

inline bool VaultExists() { return mail_vault_exists(); }
inline bool VaultUnlocked() { return mail_vault_unlocked(); }

inline bool VaultUnlock(const std::string &passphrase, bool create, std::string *error) {
    detail::ErrOut err(error);
    return mail_vault_unlock(mepc::sv(passphrase), create, err.get());
}

inline void VaultLock() { mail_vault_lock(); }

inline std::vector<std::pair<std::string, std::string>> DownloadFiles(
    const std::vector<std::pair<std::string, std::string>> &files, const std::atomic<bool> *cancel) {
    MailQueryList in = detail::ToC(files);
    MailQueryList got{nullptr, 0, 0};
    detail::CancelOf c(cancel);
    mail_download_files(&in, c.get(), &got);
    std::vector<std::pair<std::string, std::string>> v = detail::FromC(got);
    mail_query_list_free(&got);
    mail_query_list_free(&in);
    return v;
}

inline uint32_t LoadMailboxCount(const std::string &key) { return mail_load_mailbox_count(mepc::sv(key)); }
inline void SaveMailboxCount(const std::string &key, uint32_t count) { mail_save_mailbox_count(mepc::sv(key), count); }

inline bool LoadListSnapshot(const std::string &key, std::vector<MessageSummary> *msgs, uint32_t *exists) {
    MailSummaryList l{nullptr, 0, 0};
    const bool ok = mail_load_list_snapshot(mepc::sv(key), &l, exists);
    if (ok) *msgs = detail::FromC(l);
    mail_summary_list_free(&l);
    return ok;
}

inline void SaveListSnapshot(const std::string &key, const std::vector<MessageSummary> &msgs, uint32_t exists) {
    MailSummaryList l = detail::ToC(msgs);
    mail_save_list_snapshot(mepc::sv(key), l.items, l.len, exists);
    mail_summary_list_free(&l);
}

inline bool LoadFolderSnapshot(const std::string &email, std::vector<Folder> *folders, long long *saved_at) {
    // Seeded with the caller's list: a snapshot that reads replaces it (even with nothing), one that does not
    // leaves it as it was.
    MailFolderList l = detail::ToC(*folders);
    const bool ok = mail_load_folder_snapshot(mepc::sv(email), &l, saved_at);
    *folders = detail::FromC(l);
    mail_folder_list_free(&l);
    return ok;
}

inline void SaveFolderSnapshot(const std::string &email, const std::vector<Folder> &folders) {
    MailFolderList l = detail::ToC(folders);
    mail_save_folder_snapshot(mepc::sv(email), l.items, l.len);
    mail_folder_list_free(&l);
}

inline bool HaveCachedMessage(const std::string &key) { return mail_have_cached_message(mepc::sv(key)); }

inline bool LoadCachedMessage(const std::string &key, const std::string &message_id, std::string *raw) {
    detail::ErrOut out(raw);  // seeded: untouched unless the file's key matched
    return mail_load_cached_message(mepc::sv(key), mepc::sv(message_id), out.get());
}

inline void SaveCachedMessage(const std::string &key, const std::string &message_id, const std::string &raw) {
    mail_save_cached_message(mepc::sv(key), mepc::sv(message_id), mepc::sv(raw));
}

inline void ForgetAllAccessTokens() { mail_forget_all_access_tokens(); }

inline void ForgetSecret(const Account &a) {
    detail::AccountC c(a);
    mail_forget_secret(c.get());
}

inline std::string KeychainName() { return detail::Take(mail_keychain_name()); }

inline ImapResult RunImap(const Session &s, const std::vector<ImapStep> &steps, bool traced, const std::atomic<bool> *cancel,
                          int timeout_ms = 120000) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    std::vector<MailImapStep> cs;
    cs.reserve(steps.size());
    for (const ImapStep &st : steps) cs.push_back({mepc::sv(st.mailbox), mepc::sv(st.request), mepc::sv(st.url_suffix)});
    MailImapResult r{};
    mail_run_imap(sc.get(), cs.data(), cs.size(), traced, c.get(), timeout_ms, &r);
    ImapResult out = detail::FromC(r);
    mail_imap_result_free(&r);
    return out;
}

inline bool ListFolders(const Session &s, std::vector<Folder> *out, std::string *error, const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailFolderList l{nullptr, 0, 0};
    const bool ok = mail_list_folders(sc.get(), &l, err.get(), c.get());
    if (ok) *out = detail::FromC(l);
    mail_folder_list_free(&l);
    return ok;
}

inline bool SelectMailbox(const Session &s, const std::string &mailbox, SelectInfo *out, std::string *error,
                          const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailSelectInfo sel{};
    const bool ok = mail_select_mailbox(sc.get(), mepc::sv(mailbox), &sel, err.get(), c.get());
    if (ok) *out = detail::FromC(sel);
    return ok;
}

inline bool ListFoldersAndSelect(const Session &s, const std::string &mailbox, std::vector<Folder> *folders,
                                 SelectInfo *sel, std::string *error, const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailFolderList l{nullptr, 0, 0};
    MailSelectInfo si{};
    const bool ok = mail_list_folders_and_select(sc.get(), mepc::sv(mailbox), &l, &si, err.get(), c.get());
    if (ok) {
        *folders = detail::FromC(l);
        *sel = detail::FromC(si);
    }
    mail_folder_list_free(&l);
    return ok;
}

inline bool FetchSummaries(const Session &s, const std::string &mailbox, const std::string &set, bool by_uid,
                           std::vector<MessageSummary> *out, std::string *error, const std::atomic<bool> *cancel,
                           SelectInfo *sel = nullptr) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailSummaryList l{nullptr, 0, 0};
    MailSelectInfo si{};
    const bool ok = mail_fetch_summaries(sc.get(), mepc::sv(mailbox), mepc::sv(set), by_uid, &l, err.get(), c.get(),
                                         sel ? &si : nullptr);
    if (sel) *sel = detail::FromC(si);
    if (ok) *out = detail::FromC(l);
    mail_summary_list_free(&l);
    return ok;
}

inline bool PeekMessages(const Session &s, const std::string &mailbox, const std::vector<uint32_t> &uids,
                         std::vector<std::pair<uint32_t, std::string>> *out, std::string *error,
                         const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailUidBodyList l{nullptr, 0, 0};
    const bool ok = mail_peek_messages(sc.get(), mepc::sv(mailbox), uids.data(), uids.size(), &l, err.get(), c.get());
    if (ok && !uids.empty()) *out = detail::FromC(l);
    mail_uid_body_list_free(&l);
    return ok;
}

inline bool FetchMessage(const Session &s, const std::string &mailbox, uint32_t uid, std::string *raw, std::string *error,
                         const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    detail::ErrOut out(raw);
    return mail_fetch_message(sc.get(), mepc::sv(mailbox), uid, out.get(), err.get(), c.get());
}

inline bool StoreFlags(const Session &s, const std::string &mailbox, const std::vector<uint32_t> &uids,
                       const std::string &op, const std::string &flags, std::string *error,
                       const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    return mail_store_flags(sc.get(), mepc::sv(mailbox), uids.data(), uids.size(), mepc::sv(op), mepc::sv(flags),
                            err.get(), c.get());
}

inline bool MoveMessages(const Session &s, const std::string &mailbox, const std::vector<uint32_t> &uids,
                         const std::string &dest, std::string *error, const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    return mail_move_messages(sc.get(), mepc::sv(mailbox), uids.data(), uids.size(), mepc::sv(dest), err.get(), c.get());
}

inline bool SearchMailbox(const Session &s, const std::string &mailbox, const std::string &query,
                          std::vector<uint32_t> *uids, std::string *error, const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    MailU32List l{nullptr, 0, 0};
    const bool ok = mail_search_mailbox(sc.get(), mepc::sv(mailbox), mepc::sv(query), &l, err.get(), c.get());
    if (ok) uids->assign(l.items, l.items + l.len);
    free(l.items);
    return ok;
}

inline bool SendMail(const Session &s, const std::string &from_email, const std::vector<std::string> &recipients,
                     const std::string &message, std::string *error, const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    const std::vector<StrView> rcpt = mepc::views(recipients);
    return mail_send(sc.get(), mepc::sv(from_email), rcpt.data(), rcpt.size(), mepc::sv(message), err.get(), c.get());
}

inline bool AppendMessage(const Session &s, const std::string &mailbox, const std::string &message, std::string *error,
                          const std::atomic<bool> *cancel) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    detail::ErrOut err(error);
    return mail_append_message(sc.get(), mepc::sv(mailbox), mepc::sv(message), err.get(), c.get());
}

inline bool OpenInBrowser(const std::string &url, std::string *error) {
    detail::ErrOut err(error);
    return mail_open_in_browser(mepc::sv(url), err.get());
}

// A one-shot HTTP listener on 127.0.0.1 for the sign-in redirect.
class OAuthRedirectListener {
public:
    OAuthRedirectListener() { mail_oauth_listener_init(&l_); }
    ~OAuthRedirectListener() { mail_oauth_listener_close(&l_); }
    OAuthRedirectListener(const OAuthRedirectListener &) = delete;
    OAuthRedirectListener &operator=(const OAuthRedirectListener &) = delete;
    /** @brief Binds an OS-chosen port on 127.0.0.1. */
    bool Listen(std::string *error) {
        detail::ErrOut err(error);
        return mail_oauth_listener_listen(&l_, err.get());
    }
    int Port() const { return l_.port; }
    /**
     * @brief Serves requests until one carries `code` (or `error`) with the expected `state`.
     * @return The code; empty with `*error` set on refusal, timeout or cancel.
     */
    std::string AwaitCode(const std::string &state, int timeout_ms, const std::atomic<bool> *cancel, std::string *error) {
        detail::CancelOf c(cancel);
        detail::ErrOut err(error);
        return detail::Take(mail_oauth_listener_await_code(&l_, mepc::sv(state), timeout_ms, c.get(), err.get()));
    }

private:
    MailOAuthListener l_;
};

inline OAuthTokens OAuthExchangeCode(const OAuthProvider &p, const Account &a, const std::string &code,
                                     const std::string &verifier, const std::string &redirect_uri,
                                     const std::atomic<bool> *cancel) {
    MailOAuthProvider cp = detail::ToC(p);
    detail::AccountC ca(a);
    detail::CancelOf c(cancel);
    MailOAuthTokens t{};
    mail_oauth_exchange_code(&cp, ca.get(), mepc::sv(code), mepc::sv(verifier), mepc::sv(redirect_uri), c.get(), &t);
    OAuthTokens out = detail::FromC(t);
    mail_oauth_tokens_free(&t);
    mail_oauth_provider_free(&cp);
    return out;
}

inline OAuthTokens OAuthRefresh(const OAuthProvider &p, const Account &a, const std::string &refresh_token,
                                const std::atomic<bool> *cancel) {
    MailOAuthProvider cp = detail::ToC(p);
    detail::AccountC ca(a);
    detail::CancelOf c(cancel);
    MailOAuthTokens t{};
    mail_oauth_refresh(&cp, ca.get(), mepc::sv(refresh_token), c.get(), &t);
    OAuthTokens out = detail::FromC(t);
    mail_oauth_tokens_free(&t);
    mail_oauth_provider_free(&cp);
    return out;
}

inline std::string LoginSecret(const Account &a, const std::string &stored, std::string *new_stored, std::string *error,
                               const std::atomic<bool> *cancel) {
    detail::AccountC ca(a);
    detail::CancelOf c(cancel);
    detail::ErrOut ns(new_stored);
    detail::ErrOut err(error);
    return detail::Take(mail_login_secret(ca.get(), mepc::sv(stored), ns.get(), err.get(), c.get()));
}

inline bool LoadSavedOAuthClient(const std::string &provider_id, OAuthClient *out) {
    MailOAuthClient c{detail::Dup(out->id), detail::Dup(out->secret)};
    const bool ok = mail_load_saved_oauth_client(mepc::sv(provider_id), &c);
    out->id = mepc::to_std(c.id);
    out->secret = mepc::to_std(c.secret);
    mail_oauth_client_free(&c);
    return ok;
}

inline bool SaveOAuthClient(const std::string &provider_id, const OAuthClient &client, std::string *error) {
    MailOAuthClient c{detail::Dup(client.id), detail::Dup(client.secret)};
    detail::ErrOut err(error);
    const bool ok = mail_save_oauth_client(mepc::sv(provider_id), &c, err.get());
    mail_oauth_client_free(&c);
    return ok;
}

inline bool HaveOAuthClient(const std::string &provider_id) { return mail_have_oauth_client(mepc::sv(provider_id)); }

inline void FillOAuthClient(Account *a) {
    MailAccount c = detail::ToC(*a);
    mail_fill_oauth_client(&c);
    detail::TakeAccount(&c, a);
}

inline bool ParseGoogleClientJson(const std::string &text, OAuthClient *out, std::string *error) {
    MailOAuthClient c{detail::Dup(out->id), detail::Dup(out->secret)};
    detail::ErrOut err(error);
    const bool ok = mail_parse_google_client_json(mepc::sv(text), &c, err.get());
    out->id = mepc::to_std(c.id);
    out->secret = mepc::to_std(c.secret);
    mail_oauth_client_free(&c);
    return ok;
}

inline std::string FindGoogleClientJson() { return detail::Take(mail_find_google_client_json()); }
inline void MailLog(const std::string &line) { mail_log(mepc::sv(line)); }
inline std::string MailLogPath() { return detail::Take(mail_log_path()); }

inline void ForgetAccessToken(const Account &a) {
    detail::AccountC c(a);
    mail_forget_access_token(c.get());
}

inline std::string DescribeCurlFailure(int exit_code, const std::string &stderr_text, const Account &a) {
    detail::AccountC c(a);
    return detail::Take(mail_describe_curl_failure(exit_code, mepc::sv(stderr_text), c.get()));
}

}  // namespace mail
#endif

#endif  // MEP_MAIL_NET_H
