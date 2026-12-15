#ifndef MEP_MAIL_H
#define MEP_MAIL_H

// The email client's pure half (:Mail, editor_mail.cpp): everything that
// turns bytes into messages and messages into bytes, with no network, no
// editor and no display -- so all of it is unit-tested (mail_test.cpp).
//
//   * encodings: base64, quoted-printable, RFC 2047 encoded words, the
//     handful of single-byte charsets mail still arrives in, IMAP's
//     modified UTF-7 mailbox names;
//   * RFC 5322 / MIME: header blocks, address lists, dates, multipart
//     bodies (best text part, HTML rendered to text, attachments);
//   * composing: the draft buffer's text format, reply/forward drafts and
//     the outgoing MIME message;
//   * IMAP: the response grammar (literals included) and the readers for
//     LIST / SEARCH / SELECT / FETCH answers, plus the `curl --trace`
//     dump that carries them (see mail_net.h for why curl is the
//     transport);
//   * accounts: the provider presets (Gmail, Outlook, ...) and the
//     accounts file.
//
// Strings are bytes; anything meant for display comes out as UTF-8.
//
// Conventions of the C API: a function returning Str hands the caller a
// fresh string to str_free. An output list or struct parameter must be
// initialised (zeroed, or its *_init) by the caller; results are appended
// to a list, and a struct is filled in place. Every list type has the
// ARRAY layout (items/len/cap) and a *_free that frees what it holds.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// --- Small helpers ------------------------------------------------------

/** @brief ASCII-lower-cased copy (tolower per byte). */
Str mail_lower(StrView s);
/** @brief Copy without leading/trailing whitespace (isspace). */
Str mail_trim(StrView s);

// --- Encodings ----------------------------------------------------------

/** @brief Standard base64 (RFC 4648) with `=` padding; `wrap` > 0 breaks lines (CRLF) every `wrap` chars. */
Str mail_base64_encode(StrView in, size_t wrap);
/** @brief Decodes base64, skipping whitespace and any non-alphabet byte; stops at padding. */
Str mail_base64_decode(StrView in);
/** @brief Decodes quoted-printable; `header` also turns `_` into a space (RFC 2047 "Q"). */
Str mail_qp_decode(StrView in, bool header);
/** @brief Encodes text as quoted-printable (RFC 2045), CRLF line breaks, soft breaks at 76 columns. */
Str mail_qp_encode(StrView in);
/** @brief Converts `bytes` in `charset` to UTF-8 (UTF-8, ASCII, ISO-8859-1/15, Windows-1252; else best effort). */
Str mail_to_utf8(StrView bytes, StrView charset);
/** @brief Decodes RFC 2047 encoded words in a header value to UTF-8. */
Str mail_decode_header_words(StrView value);
/** @brief Encodes a header value as RFC 2047 words when it is not plain ASCII. */
Str mail_encode_header_words(StrView value);
/** @brief IMAP modified UTF-7 (RFC 3501 5.1.3) -> UTF-8. */
Str mail_decode_mailbox_name(StrView name);
/** @brief UTF-8 -> IMAP modified UTF-7. */
Str mail_encode_mailbox_name(StrView name);

// --- RFC 5322 -----------------------------------------------------------

typedef struct MailHeader {
    Str name;   // as written
    Str value;  // unfolded, still encoded
} MailHeader;

typedef struct MailHeaderList {
    MailHeader *items;
    size_t len, cap;
} MailHeaderList;

void mail_header_list_free(MailHeaderList *l);
/** @brief Parses a header block (up to the first empty line), unfolding continuation lines. */
void mail_parse_headers(StrView block, MailHeaderList *out);
/** @brief The first header named `name` (case-insensitive), or an empty view. Borrowed from `headers`. */
StrView mail_header_value(const MailHeaderList *headers, StrView name);

typedef struct MailAddress {
    Str name;   // decoded display name, may be empty
    Str email;  // addr-spec
} MailAddress;

typedef struct MailAddressList {
    MailAddress *items;
    size_t len, cap;
} MailAddressList;

void mail_address_free(MailAddress *a);
void mail_address_list_free(MailAddressList *l);
/** @brief Appends a copy of `name` / `email`. */
void mail_address_list_push(MailAddressList *l, StrView name, StrView email);
/** @brief "Name <email>", or whichever part exists. */
Str mail_address_display(const MailAddress *a);
/** @brief The name, else the email (list column). */
Str mail_address_short(const MailAddress *a);
/** @brief Parses an address-list header value (groups flattened, names decoded). */
void mail_parse_address_list(StrView value, MailAddressList *out);
/** @brief Formats addresses for a header (names quoted or encoded as needed). */
Str mail_format_address_list(const MailAddress *addrs, size_t n);

/** @brief RFC 5322 date -> Unix time; -1 when unparseable. */
long long mail_parse_date(StrView value);
/** @brief Unix time -> RFC 5322 date in local time ("Tue, 03 Mar 2026 14:05:00 +0100"). */
Str mail_format_rfc5322_date(long long t);
/** @brief Short form for the message list: "14:05" today, "Mar 03" this year, else "2025-03-03". */
Str mail_format_list_date(long long t, long long now);
/** @brief Long local form for the message view header. */
Str mail_format_long_date(long long t);

// --- MIME ---------------------------------------------------------------

typedef struct MailAttachment {
    Str filename;
    Str content_type;  // lower-cased "type/subtype"
    Str data;          // decoded bytes
    Str content_id;    // Content-ID without <>, for an HTML part's <img src="cid:...">
} MailAttachment;

typedef struct MailAttachmentList {
    MailAttachment *items;
    size_t len, cap;
} MailAttachmentList;

void mail_attachment_list_free(MailAttachmentList *l);

typedef struct MailMessage {
    MailHeaderList headers;
    Str subject;  // decoded
    MailAddressList from, to, cc, reply_to;
    long long date;  // -1 when unknown
    Str date_raw;
    Str message_id;  // with angle brackets
    Str in_reply_to;
    Str references;
    Str text;  // the body to read: text/plain, else HTML rendered as text
    bool text_from_html;
    Str html;  // the raw HTML part, when there was one
    MailAttachmentList attachments;
} MailMessage;

/** @brief An empty message (date -1). */
void mail_message_init(MailMessage *m);
void mail_message_free(MailMessage *m);
/** @brief Replaces the initialized destination with an owned copy. */
void mail_message_copy(MailMessage *dst, const MailMessage *src);
/** @brief Parses a whole raw RFC 5322 message into `*out` (initialised, empty). */
void mail_parse_message(StrView raw, MailMessage *out);
/** @brief Renders HTML as readable plain text (blocks, lists, links as [n] footnotes, entities). */
Str mail_html_to_text(StrView html);
/** @brief A MIME type for a file name, by extension ("application/octet-stream" otherwise). */
Str mail_guess_content_type(StrView filename);

// --- Composing ----------------------------------------------------------

typedef struct MailDraft {
    Str from, to, cc, bcc, subject;
    Str in_reply_to, references;
    StrList attach;  // file paths
    Str body;        // LF line breaks
} MailDraft;

void mail_draft_free(MailDraft *d);
/** @brief Reads the draft buffer's lines (header fields, a blank line, the body). */
void mail_parse_draft(const StrView *lines, size_t n, MailDraft *out);
/** @brief The draft buffer's lines for `d`, appended to `out`. */
void mail_draft_lines(const MailDraft *d, StrList *out);
/** @brief "Re: ..." unless it already is one. */
Str mail_reply_subject(StrView subject);
/** @brief "Fwd: ..." unless it already is one. */
Str mail_forward_subject(StrView subject);
/** @brief A reply (to the sender, or `all`) with the quoted body. */
void mail_make_reply_draft(const MailMessage *m, StrView from_line, StrView self_email, bool all, MailDraft *out);
/** @brief A forward with the original as an inline quoted block. */
void mail_make_forward_draft(const MailMessage *m, StrView from_line, MailDraft *out);

typedef struct MailOutgoingFile {
    StrView filename;
    StrView content_type;
    StrView data;
} MailOutgoingFile;

/** @brief The outgoing RFC 5322 message (CRLF) for a draft. */
Str mail_build_message(const MailDraft *d, const MailOutgoingFile *files, size_t nfiles, long long now,
                       StrView message_id);
/** @brief Every recipient address (To, Cc, Bcc), deduplicated, appended to `out`. */
void mail_draft_recipients(const MailDraft *d, StrList *out);
/** @brief A fresh "<random@domain>" Message-ID. */
Str mail_new_message_id(StrView from_email, long long now);

// --- IMAP response grammar ----------------------------------------------

typedef enum MailImapKind { MAIL_IMAP_ATOM, MAIL_IMAP_STRING, MAIL_IMAP_LIST, MAIL_IMAP_NIL } MailImapKind;

typedef struct MailImapValue MailImapValue;

typedef struct MailImapValueList {
    MailImapValue *items;
    size_t len, cap;
} MailImapValueList;

struct MailImapValue {
    MailImapKind kind;
    Str text;  // atom / string contents
    MailImapValueList items;
};

void mail_imap_value_free(MailImapValue *v);
void mail_imap_value_list_free(MailImapValueList *l);
/** @brief An atom equal to `a`, ignoring case. */
bool mail_imap_value_is_atom(const MailImapValue *v, StrView a);

typedef struct MailImapResponse {
    Str tag;                   // "*", "+", or the command's tag
    MailImapValueList values;  // everything after the tag
    Str line;                  // the first line, without CRLF (diagnostics)
} MailImapResponse;

typedef struct MailImapResponseList {
    MailImapResponse *items;
    size_t len, cap;
} MailImapResponseList;

void mail_imap_response_list_free(MailImapResponseList *l);
/** @brief Parses a stream of IMAP responses (literals included), appended to `out`. */
void mail_parse_imap_stream(StrView data, MailImapResponseList *out);

typedef struct MailFolder {
    Str raw;   // the server's (modified UTF-7) name, used on the wire
    Str name;  // decoded, for display
    char delim;
    StrList attrs;  // lower-cased: "\\noselect", "\\trash", ...
    bool selectable;
    Str role;  // "inbox", "sent", "drafts", "trash", "junk", "archive", "all", "flagged", "important" or ""
} MailFolder;

typedef struct MailFolderList {
    MailFolder *items;
    size_t len, cap;
} MailFolderList;

/** @brief An empty folder (delim '/', selectable). */
void mail_folder_init(MailFolder *f);
void mail_folder_free(MailFolder *f);
void mail_folder_list_free(MailFolderList *l);

typedef struct MailSummary {
    uint32_t uid;
    uint32_t seq;
    StrList flags;  // as sent ("\\Seen", "$Forwarded", ...)
    long long internal_date;  // -1 when unknown
    uint64_t size;
    Str subject;  // decoded
    MailAddressList from, to;
    long long date;  // header Date, else INTERNALDATE; -1 when unknown
    Str message_id;
    bool has_attachment;  // multipart/mixed (a cheap header-only guess)
} MailSummary;

typedef struct MailSummaryList {
    MailSummary *items;
    size_t len, cap;
} MailSummaryList;

/** @brief An empty summary (dates -1). */
void mail_summary_init(MailSummary *m);
void mail_summary_free(MailSummary *m);
void mail_summary_list_free(MailSummaryList *l);
/** @brief Whether `flag` is set, ignoring case. */
bool mail_summary_has_flag(const MailSummary *m, StrView flag);
void mail_summary_set_flag(MailSummary *m, StrView flag, bool on);

typedef struct MailSelectInfo {
    uint32_t exists;
    uint32_t uidvalidity;
    uint32_t uidnext;
    bool ok;
} MailSelectInfo;

typedef struct MailU32List {
    uint32_t *items;
    size_t len, cap;
} MailU32List;

typedef struct MailUidBody {
    uint32_t uid;
    Str raw;
} MailUidBody;

typedef struct MailUidBodyList {
    MailUidBody *items;
    size_t len, cap;
} MailUidBodyList;

void mail_uid_body_list_free(MailUidBodyList *l);

/** @brief Folders from LIST responses, appended to `out`. */
void mail_read_list_responses(const MailImapResponseList *rs, MailFolderList *out);
/** @brief Summaries from FETCH responses (UID, FLAGS, INTERNALDATE, RFC822.SIZE, BODY[HEADER.FIELDS ...]). */
void mail_read_fetch_summaries(const MailImapResponseList *rs, MailSummaryList *out);
/** @brief (uid, raw) of each FETCH carrying a whole message (BODY[] / BODY.PEEK[] / RFC822). */
void mail_read_fetch_bodies(const MailImapResponseList *rs, MailUidBodyList *out);
/** @brief The numbers of SEARCH responses. */
void mail_read_search(const MailImapResponseList *rs, MailU32List *out);
/** @brief EXISTS / UIDVALIDITY / UIDNEXT from a SELECT's responses. */
MailSelectInfo mail_read_select(const MailImapResponseList *rs);
/** @brief An IMAP quoted string. */
Str mail_imap_quote(StrView s);
/** @brief "1:3,7,9:10" for the numbers (sorted, duplicates dropped). */
Str mail_imap_set(const uint32_t *nums, size_t n);
/** @brief The FETCH items for a message list line. */
const char *mail_summary_fetch_items(void);

typedef struct MailCurlTrace {
    Str received;  // every byte the server sent
    StrList sent;  // "A004 UID FETCH ..." without CRLF
} MailCurlTrace;

void mail_curl_trace_free(MailCurlTrace *t);
/** @brief Reads `curl --trace -` output into `*out` (initialised, empty). */
void mail_parse_curl_trace(StrView trace, MailCurlTrace *out);
/** @brief The status text ("OK ...", "NO ...") of the last sent command starting with `command_prefix`, or "". */
Str mail_tagged_status(const MailCurlTrace *t, const MailImapResponseList *rs, StrView command_prefix);

// --- Accounts -----------------------------------------------------------

typedef struct MailProvider {
    Str id;     // "gmail"
    Str label;  // "Gmail"
    Str imap_host;
    int imap_port;
    Str smtp_host;
    int smtp_port;  // 465 = implicit TLS, 587 = STARTTLS
    bool server_saves_sent;  // Gmail files sent mail itself; others need an APPEND
    Str password_help;       // where an app password comes from
    StrList domains;
} MailProvider;

/** @brief The built-in presets (static; never freed). */
const MailProvider *mail_providers(size_t *count);
const MailProvider *mail_provider_for_email(StrView email);
const MailProvider *mail_provider_by_id(StrView id);

typedef struct MailAccount {
    Str id;        // short handle, unique ("personal", "work")
    Str name;      // display name for From:
    Str email;
    Str username;  // login; defaults to email
    Str provider;  // preset id, or "custom"
    Str imap_host;
    int imap_port;
    Str smtp_host;
    int smtp_port;
    Str secret;  // "keychain" (default), "vault", "file" or "command"
    Str secret_command;
    bool oauth2;         // the secret is an OAuth2 bearer token (XOAUTH2/OAUTHBEARER)
    Str oauth_provider;  // "google", "microsoft", or "" for none
    Str oauth_client_id;
    Str oauth_client_secret;
    Str oauth_auth_url, oauth_token_url, oauth_scope;
    bool server_saves_sent;
    bool insecure;  // plain imap:// / smtp:// -- localhost testing only
    Str signature;  // appended to new drafts after "-- "
    Str trash, archive, sent, drafts;
} MailAccount;

typedef struct MailAccountList {
    MailAccount *items;
    size_t len, cap;
} MailAccountList;

/** @brief An account with the defaults (ports 993/465, secret "keychain"). */
void mail_account_init(MailAccount *a);
void mail_account_free(MailAccount *a);
/** @brief `*dst` (initialised) becomes a deep copy of `*src`. */
void mail_account_copy(MailAccount *dst, const MailAccount *src);
void mail_account_list_free(MailAccountList *l);
/** @brief The login name: username, else email. Borrowed. */
StrView mail_account_login(const MailAccount *a);
bool mail_account_uses_oauth(const MailAccount *a);
/** @brief "Name <email>" for From:. */
Str mail_account_from_line(const MailAccount *a);

/**
 * @brief Reads the accounts file (JSON) into `out`; false with `*error` set when it is unreadable/invalid,
 *        true with nothing added when it does not exist. `error` may be NULL.
 */
bool mail_load_accounts(const char *path, MailAccountList *out, Str *error);
/** @brief Writes the accounts file (owner-only permissions). */
bool mail_save_accounts(const char *path, const MailAccount *accounts, size_t n);
/** @brief Fills empty server fields from the account's provider preset. */
void mail_apply_provider_defaults(MailAccount *a);
/** @brief A short unique id from the email's local part. */
Str mail_account_id_for(StrView email, const MailAccount *existing, size_t n);

// --- OAuth2 ---------------------------------------------------------------

typedef struct MailOAuthProvider {
    Str id;     // "google"
    Str label;  // "Google"
    Str auth_url;
    Str token_url;
    Str scope;
    Str redirect_host;  // "127.0.0.1" or "localhost"
    Str extra_params;   // appended to the authorize URL (already encoded)
    bool needs_secret;  // asks for a client secret at setup
    Str console_url;    // where to make a client ID
} MailOAuthProvider;

void mail_oauth_provider_free(MailOAuthProvider *p);
/** @brief `*dst` (zeroed) becomes a deep copy of `*src`. */
void mail_oauth_provider_copy(MailOAuthProvider *dst, const MailOAuthProvider *src);
/** @brief The built-in sign-in providers (static; never freed). */
const MailOAuthProvider *mail_oauth_providers(size_t *count);
const MailOAuthProvider *mail_oauth_provider_by_id(StrView id);
/** @brief The sign-in provider for a mail preset ("gmail" -> google), or NULL. */
const MailOAuthProvider *mail_oauth_provider_for_mail(StrView mail_provider);
/** @brief Whether this build (or the environment) carries a client for `provider_id`. */
bool mail_has_builtin_oauth_client(StrView provider_id);
/** @brief Fills an account's empty client id/secret from the built-in client. */
void mail_fill_builtin_oauth_client(MailAccount *a);
/** @brief The mail preset for a sign-in provider ("google" -> "gmail"), or "". */
Str mail_preset_for_oauth(StrView oauth_provider);
/** @brief The account's sign-in provider (preset plus the account's overrides) into `*out` (zeroed). */
bool mail_account_oauth_provider(const MailAccount *a, MailOAuthProvider *out);

/** @brief SHA-256 digest (32 raw bytes). */
Str mail_sha256(StrView data);
/** @brief base64url without padding. */
Str mail_base64_url(StrView in);
/** @brief PKCE S256 challenge for `verifier`. */
Str mail_pkce_challenge(StrView verifier);
Str mail_url_encode_component(StrView s);
/** @brief Decodes %XX and '+'. */
Str mail_url_decode_component(StrView s);

typedef struct MailQueryPair {
    Str key;
    Str value;
} MailQueryPair;

typedef struct MailQueryList {
    MailQueryPair *items;
    size_t len, cap;
} MailQueryList;

void mail_query_list_free(MailQueryList *l);
/** @brief "a=1&b=2" -> (a,1),(b,2), decoded, appended to `out`. */
void mail_parse_query(StrView query, MailQueryList *out);
/** @brief The provider's authorize URL for a PKCE sign-in. */
Str mail_oauth_authorize_url(const MailOAuthProvider *p, StrView client_id, StrView redirect_uri, StrView state,
                             StrView challenge, StrView login_hint);

typedef struct MailOAuthTokens {
    Str email;  // who signed in (the OpenID id_token's email claim)
    Str name;   // their display name, when shared
    Str access_token;
    Str refresh_token;  // empty when the provider did not send a new one
    long long expires_in;
    Str scope;  // what was granted (space-separated); "" when the provider did not say
    Str error;  // "invalid_grant: Token has been expired or revoked." etc.
} MailOAuthTokens;

void mail_oauth_tokens_free(MailOAuthTokens *t);
/** @brief The email and name claims of an OpenID id_token (unverified: it came straight from the provider). */
void mail_parse_id_token_claims(StrView jwt, Str *email, Str *name);
/** @brief A token endpoint's JSON answer into `*out` (zeroed). */
void mail_parse_token_response(StrView json, MailOAuthTokens *out);
/** @brief The mail scope the user left unticked at Google's consent screen, or "". */
Str mail_missing_mail_scope(const MailOAuthProvider *p, StrView granted);

// --- curl ---------------------------------------------------------------

/** @brief A double-quoted curl config value. */
Str mail_curl_config_quote(StrView s);
/** @brief Percent-encodes all but unreserved characters (and '/' when `keep_slash`). */
Str mail_url_encode_path(StrView s, bool keep_slash);
/** @brief imaps://host:port/<mailbox> (imap:// for STARTTLS or insecure). */
Str mail_imap_url(const MailAccount *a, StrView mailbox_raw);
Str mail_smtp_url(const MailAccount *a);

// --- Safety checks --------------------------------------------------------

/** @brief localhost, ::1 or 127.x.y.z. */
bool mail_is_loopback_host(StrView host);
/** @brief The host of a URL ("" when there is none). */
Str mail_url_host(StrView url);
/** @brief https:// anywhere, or http:// to this machine. */
bool mail_is_safe_auth_url(StrView url);
/** @brief A pasted value without surrounding whitespace and quotes. */
Str mail_clean_pasted_value(StrView s);
/** @brief The shape of a Google OAuth client ID ("123-abc.apps.googleusercontent.com"). */
bool mail_looks_like_google_client_id(StrView id);
/** @brief One '@', no whitespace or shell/header metacharacters. */
bool mail_is_plain_email(StrView email);

// --- Display helpers ----------------------------------------------------

/** @brief Terminal columns of UTF-8 text (wide CJK/emoji count 2). */
size_t mail_display_width(StrView s);
/** @brief Pads or truncates (with an ellipsis) to exactly `width` columns. */
Str mail_fit_width(StrView s, size_t width);
/** @brief "512 B", "14 KB", "2.3 MB". */
Str mail_human_size(uint64_t bytes);
/** @brief An attachment name safe to save (no path separators or control characters). */
Str mail_safe_filename(StrView name);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (editor_mail.cpp, mail_ui.h and mail_test.cpp
// hold and build them); every function converts to the C types above,
// calls the C function and converts back.
#ifdef __cplusplus
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

namespace mail {

// --- Value types (as before) ------------------------------------------------

struct Header {
    std::string name;   // as written
    std::string value;  // unfolded, still encoded
};

struct Address {
    std::string name;   // decoded display name, may be empty
    std::string email;  // addr-spec
    /** @brief "Name <email>", or whichever part exists. */
    std::string Display() const;
    /** @brief The name, else the email (list column). */
    std::string Short() const;
};

struct Attachment {
    std::string filename;
    std::string content_type;  // lower-cased "type/subtype"
    std::string data;          // decoded bytes
    std::string content_id;    // Content-ID without <>, for an HTML part's <img src="cid:...">
};

struct Message {
    std::vector<Header> headers;
    std::string subject;  // decoded
    std::vector<Address> from, to, cc, reply_to;
    long long date = -1;
    std::string date_raw;
    std::string message_id;  // with angle brackets
    std::string in_reply_to;
    std::string references;
    std::string text;  // the body to read: text/plain, else HTML rendered as text
    bool text_from_html = false;
    std::string html;  // the raw HTML part, when there was one
    std::vector<Attachment> attachments;
};

struct Draft {
    std::string from, to, cc, bcc, subject;
    std::string in_reply_to, references;
    std::vector<std::string> attach;  // file paths
    std::string body;                 // LF line breaks
};

struct OutgoingFile {
    std::string filename;
    std::string content_type;
    std::string data;
};

struct ImapValue {
    enum class Kind { Atom, String, List, Nil };
    Kind kind = Kind::Nil;
    std::string text;  // atom / string contents
    std::vector<ImapValue> items;
    /** @brief An atom equal to `a`, ignoring case. */
    bool IsAtom(std::string_view a) const;
    const std::string &Str() const { return text; }
};

struct ImapResponse {
    std::string tag;                // "*", "+", or the command's tag
    std::vector<ImapValue> values;  // everything after the tag
    std::string line;               // the first line, without CRLF (diagnostics)
};

struct Folder {
    std::string raw;   // the server's (modified UTF-7) name, used on the wire
    std::string name;  // decoded, for display
    char delim = '/';
    std::vector<std::string> attrs;  // lower-cased: "\\noselect", "\\trash", ...
    bool selectable = true;
    std::string role;
};

struct MessageSummary {
    uint32_t uid = 0;
    uint32_t seq = 0;
    std::vector<std::string> flags;  // as sent ("\\Seen", "$Forwarded", ...)
    long long internal_date = -1;
    uint64_t size = 0;
    std::string subject;  // decoded
    std::vector<Address> from, to;
    long long date = -1;  // header Date, else INTERNALDATE
    std::string message_id;
    bool has_attachment = false;  // multipart/mixed (a cheap header-only guess)

    bool Seen() const { return HasFlag("\\Seen"); }
    bool Flagged() const { return HasFlag("\\Flagged"); }
    bool Answered() const { return HasFlag("\\Answered"); }
    bool HasFlag(std::string_view flag) const;
    void SetFlag(std::string_view flag, bool on);
};

struct SelectInfo {
    uint32_t exists = 0;
    uint32_t uidvalidity = 0;
    uint32_t uidnext = 0;
    bool ok = false;
};

struct CurlTrace {
    std::string received;
    std::vector<std::string> sent;  // "A004 UID FETCH ..." without CRLF
};

struct Provider {
    std::string id;     // "gmail"
    std::string label;  // "Gmail"
    std::string imap_host;
    int imap_port = 993;
    std::string smtp_host;
    int smtp_port = 465;  // 465 = implicit TLS, 587 = STARTTLS
    bool server_saves_sent = false;
    std::string password_help;
    std::vector<std::string> domains;
};

struct Account {
    std::string id;
    std::string name;
    std::string email;
    std::string username;
    std::string provider;
    std::string imap_host;
    int imap_port = 993;
    std::string smtp_host;
    int smtp_port = 465;
    std::string secret = "keychain";
    std::string secret_command;
    bool oauth2 = false;
    std::string oauth_provider;
    std::string oauth_client_id;
    std::string oauth_client_secret;
    std::string oauth_auth_url, oauth_token_url, oauth_scope;
    bool server_saves_sent = false;
    bool insecure = false;
    std::string signature;
    std::string trash, archive, sent, drafts;

    std::string Login() const { return username.empty() ? email : username; }
    bool UsesOAuth() const { return oauth2 || !oauth_provider.empty(); }
    std::string FromLine() const;
};

struct OAuthProvider {
    std::string id;
    std::string label;
    std::string auth_url;
    std::string token_url;
    std::string scope;
    std::string redirect_host;
    std::string extra_params;
    bool needs_secret = false;
    std::string console_url;
};

struct OAuthTokens {
    std::string email;
    std::string name;
    std::string access_token;
    std::string refresh_token;
    long long expires_in = 0;
    std::string scope;
    std::string error;
};

// --- Conversions (shim plumbing; mail_net.h's shim uses them too) -----------

namespace detail {

inline std::string Take(::Str s) { return mepc::take_std(s); }
inline ::Str Dup(std::string_view s) { return str_from(mepc::sv(s)); }

/** @brief A `Str *error` seeded from the caller's string and copied back, so an untouched error stays as it was. */
class ErrOut {
public:
    explicit ErrOut(std::string *dst) : dst_(dst), s_(str_from(mepc::sv(dst ? std::string_view(*dst) : std::string_view()))) {}
    ~ErrOut() {
        if (dst_) *dst_ = mepc::to_std(s_);
        str_free(&s_);
    }
    ErrOut(const ErrOut &) = delete;
    ErrOut &operator=(const ErrOut &) = delete;
    ::Str *get() { return dst_ ? &s_ : nullptr; }

private:
    std::string *dst_;
    ::Str s_;
};

inline std::vector<Header> FromC(const MailHeaderList &l) {
    std::vector<Header> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.push_back({mepc::to_std(l.items[i].name), mepc::to_std(l.items[i].value)});
    return v;
}

/** @brief A C copy of `v`; the caller frees it with mail_header_list_free. */
inline MailHeaderList ToC(const std::vector<Header> &v) {
    MailHeaderList l{nullptr, 0, 0};
    l.items = static_cast<MailHeader *>(xcalloc(v.size() ? v.size() : 1, sizeof(MailHeader)));
    l.cap = v.size();
    for (const Header &h : v) l.items[l.len++] = {Dup(h.name), Dup(h.value)};
    return l;
}

inline std::vector<Address> FromC(const MailAddressList &l) {
    std::vector<Address> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.push_back({mepc::to_std(l.items[i].name), mepc::to_std(l.items[i].email)});
    return v;
}

inline void ToC(const std::vector<Address> &v, MailAddressList *l) {
    for (const Address &a : v) mail_address_list_push(l, mepc::sv(a.name), mepc::sv(a.email));
}

inline Message FromC(const MailMessage &c) {
    Message m;
    m.headers = FromC(c.headers);
    m.subject = mepc::to_std(c.subject);
    m.from = FromC(c.from);
    m.to = FromC(c.to);
    m.cc = FromC(c.cc);
    m.reply_to = FromC(c.reply_to);
    m.date = c.date;
    m.date_raw = mepc::to_std(c.date_raw);
    m.message_id = mepc::to_std(c.message_id);
    m.in_reply_to = mepc::to_std(c.in_reply_to);
    m.references = mepc::to_std(c.references);
    m.text = mepc::to_std(c.text);
    m.text_from_html = c.text_from_html;
    m.html = mepc::to_std(c.html);
    m.attachments.reserve(c.attachments.len);
    for (size_t i = 0; i < c.attachments.len; i++) {
        const MailAttachment &a = c.attachments.items[i];
        m.attachments.push_back(
            {mepc::to_std(a.filename), mepc::to_std(a.content_type), mepc::to_std(a.data), mepc::to_std(a.content_id)});
    }
    return m;
}

/** @brief `*c` (mail_message_init'ed) filled from `m`; the caller frees it with mail_message_free. */
inline void ToC(const Message &m, MailMessage *c) {
    mail_header_list_free(&c->headers);
    c->headers = ToC(m.headers);
    str_set(&c->subject, mepc::sv(m.subject));
    ToC(m.from, &c->from);
    ToC(m.to, &c->to);
    ToC(m.cc, &c->cc);
    ToC(m.reply_to, &c->reply_to);
    c->date = m.date;
    str_set(&c->date_raw, mepc::sv(m.date_raw));
    str_set(&c->message_id, mepc::sv(m.message_id));
    str_set(&c->in_reply_to, mepc::sv(m.in_reply_to));
    str_set(&c->references, mepc::sv(m.references));
    str_set(&c->text, mepc::sv(m.text));
    c->text_from_html = m.text_from_html;
    str_set(&c->html, mepc::sv(m.html));
    c->attachments.items = static_cast<MailAttachment *>(
        xcalloc(m.attachments.empty() ? 1 : m.attachments.size(), sizeof(MailAttachment)));
    c->attachments.cap = m.attachments.size();
    for (const Attachment &a : m.attachments)
        c->attachments.items[c->attachments.len++] = {Dup(a.filename), Dup(a.content_type), Dup(a.data), Dup(a.content_id)};
}

inline Draft FromC(const MailDraft &c) {
    Draft d;
    d.from = mepc::to_std(c.from);
    d.to = mepc::to_std(c.to);
    d.cc = mepc::to_std(c.cc);
    d.bcc = mepc::to_std(c.bcc);
    d.subject = mepc::to_std(c.subject);
    d.in_reply_to = mepc::to_std(c.in_reply_to);
    d.references = mepc::to_std(c.references);
    d.attach = mepc::to_std(c.attach);
    d.body = mepc::to_std(c.body);
    return d;
}

/** @brief A C copy of `d`; the caller frees it with mail_draft_free. */
inline MailDraft ToC(const Draft &d) {
    MailDraft c{};
    c.from = Dup(d.from);
    c.to = Dup(d.to);
    c.cc = Dup(d.cc);
    c.bcc = Dup(d.bcc);
    c.subject = Dup(d.subject);
    c.in_reply_to = Dup(d.in_reply_to);
    c.references = Dup(d.references);
    c.attach = mepc::to_strlist(d.attach);
    c.body = Dup(d.body);
    return c;
}

inline ImapValue FromC(const MailImapValue &c) {
    ImapValue v;
    v.kind = c.kind == MAIL_IMAP_ATOM     ? ImapValue::Kind::Atom
             : c.kind == MAIL_IMAP_STRING ? ImapValue::Kind::String
             : c.kind == MAIL_IMAP_LIST   ? ImapValue::Kind::List
                                          : ImapValue::Kind::Nil;
    v.text = mepc::to_std(c.text);
    v.items.reserve(c.items.len);
    for (size_t i = 0; i < c.items.len; i++) v.items.push_back(FromC(c.items.items[i]));
    return v;
}

inline void ToC(const ImapValue &v, MailImapValue *c) {
    c->kind = v.kind == ImapValue::Kind::Atom     ? MAIL_IMAP_ATOM
              : v.kind == ImapValue::Kind::String ? MAIL_IMAP_STRING
              : v.kind == ImapValue::Kind::List   ? MAIL_IMAP_LIST
                                                  : MAIL_IMAP_NIL;
    c->text = Dup(v.text);
    c->items = MailImapValueList{nullptr, 0, 0};
    if (v.items.empty()) return;
    c->items.items = static_cast<MailImapValue *>(xcalloc(v.items.size(), sizeof(MailImapValue)));
    c->items.cap = v.items.size();
    for (const ImapValue &item : v.items) ToC(item, &c->items.items[c->items.len++]);
}

inline std::vector<ImapResponse> FromC(const MailImapResponseList &l) {
    std::vector<ImapResponse> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) {
        const MailImapResponse &r = l.items[i];
        ImapResponse o;
        o.tag = mepc::to_std(r.tag);
        o.values.reserve(r.values.len);
        for (size_t k = 0; k < r.values.len; k++) o.values.push_back(FromC(r.values.items[k]));
        o.line = mepc::to_std(r.line);
        out.push_back(std::move(o));
    }
    return out;
}

/** @brief A C copy of `rs`; the caller frees it with mail_imap_response_list_free. */
inline MailImapResponseList ToC(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l{nullptr, 0, 0};
    l.items = static_cast<MailImapResponse *>(xcalloc(rs.empty() ? 1 : rs.size(), sizeof(MailImapResponse)));
    l.cap = rs.size();
    for (const ImapResponse &r : rs) {
        MailImapResponse &c = l.items[l.len++];
        c.tag = Dup(r.tag);
        c.line = Dup(r.line);
        c.values = MailImapValueList{nullptr, 0, 0};
        if (r.values.empty()) continue;
        c.values.items = static_cast<MailImapValue *>(xcalloc(r.values.size(), sizeof(MailImapValue)));
        c.values.cap = r.values.size();
        for (const ImapValue &v : r.values) ToC(v, &c.values.items[c.values.len++]);
    }
    return l;
}

inline Folder FromC(const MailFolder &c) {
    Folder f;
    f.raw = mepc::to_std(c.raw);
    f.name = mepc::to_std(c.name);
    f.delim = c.delim;
    f.attrs = mepc::to_std(c.attrs);
    f.selectable = c.selectable;
    f.role = mepc::to_std(c.role);
    return f;
}

inline std::vector<Folder> FromC(const MailFolderList &l) {
    std::vector<Folder> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.push_back(FromC(l.items[i]));
    return v;
}

/** @brief A C copy of `v`; the caller frees it with mail_folder_list_free. */
inline MailFolderList ToC(const std::vector<Folder> &v) {
    MailFolderList l{nullptr, 0, 0};
    l.items = static_cast<MailFolder *>(xcalloc(v.empty() ? 1 : v.size(), sizeof(MailFolder)));
    l.cap = v.size();
    for (const Folder &f : v) {
        MailFolder &c = l.items[l.len++];
        c.raw = Dup(f.raw);
        c.name = Dup(f.name);
        c.delim = f.delim;
        c.attrs = mepc::to_strlist(f.attrs);
        c.selectable = f.selectable;
        c.role = Dup(f.role);
    }
    return l;
}

inline MessageSummary FromC(const MailSummary &c) {
    MessageSummary m;
    m.uid = c.uid;
    m.seq = c.seq;
    m.flags = mepc::to_std(c.flags);
    m.internal_date = c.internal_date;
    m.size = c.size;
    m.subject = mepc::to_std(c.subject);
    m.from = FromC(c.from);
    m.to = FromC(c.to);
    m.date = c.date;
    m.message_id = mepc::to_std(c.message_id);
    m.has_attachment = c.has_attachment;
    return m;
}

inline std::vector<MessageSummary> FromC(const MailSummaryList &l) {
    std::vector<MessageSummary> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.push_back(FromC(l.items[i]));
    return v;
}

/** @brief A C copy of `v`; the caller frees it with mail_summary_list_free. */
inline MailSummaryList ToC(const std::vector<MessageSummary> &v) {
    MailSummaryList l{nullptr, 0, 0};
    l.items = static_cast<MailSummary *>(xcalloc(v.empty() ? 1 : v.size(), sizeof(MailSummary)));
    l.cap = v.size();
    for (const MessageSummary &m : v) {
        MailSummary &c = l.items[l.len++];
        mail_summary_init(&c);
        c.uid = m.uid;
        c.seq = m.seq;
        c.flags = mepc::to_strlist(m.flags);
        c.internal_date = m.internal_date;
        c.size = m.size;
        c.subject = Dup(m.subject);
        ToC(m.from, &c.from);
        ToC(m.to, &c.to);
        c.date = m.date;
        c.message_id = Dup(m.message_id);
        c.has_attachment = m.has_attachment;
    }
    return l;
}

inline SelectInfo FromC(const MailSelectInfo &c) { return SelectInfo{c.exists, c.uidvalidity, c.uidnext, c.ok}; }

inline CurlTrace FromC(const MailCurlTrace &c) { return CurlTrace{mepc::to_std(c.received), mepc::to_std(c.sent)}; }

/** @brief A C copy of `t`; the caller frees it with mail_curl_trace_free. */
inline MailCurlTrace ToC(const CurlTrace &t) { return MailCurlTrace{Dup(t.received), mepc::to_strlist(t.sent)}; }

inline Provider FromC(const MailProvider &c) {
    Provider p;
    p.id = mepc::to_std(c.id);
    p.label = mepc::to_std(c.label);
    p.imap_host = mepc::to_std(c.imap_host);
    p.imap_port = c.imap_port;
    p.smtp_host = mepc::to_std(c.smtp_host);
    p.smtp_port = c.smtp_port;
    p.server_saves_sent = c.server_saves_sent;
    p.password_help = mepc::to_std(c.password_help);
    p.domains = mepc::to_std(c.domains);
    return p;
}

inline Account FromC(const MailAccount &c) {
    Account a;
    a.id = mepc::to_std(c.id);
    a.name = mepc::to_std(c.name);
    a.email = mepc::to_std(c.email);
    a.username = mepc::to_std(c.username);
    a.provider = mepc::to_std(c.provider);
    a.imap_host = mepc::to_std(c.imap_host);
    a.imap_port = c.imap_port;
    a.smtp_host = mepc::to_std(c.smtp_host);
    a.smtp_port = c.smtp_port;
    a.secret = mepc::to_std(c.secret);
    a.secret_command = mepc::to_std(c.secret_command);
    a.oauth2 = c.oauth2;
    a.oauth_provider = mepc::to_std(c.oauth_provider);
    a.oauth_client_id = mepc::to_std(c.oauth_client_id);
    a.oauth_client_secret = mepc::to_std(c.oauth_client_secret);
    a.oauth_auth_url = mepc::to_std(c.oauth_auth_url);
    a.oauth_token_url = mepc::to_std(c.oauth_token_url);
    a.oauth_scope = mepc::to_std(c.oauth_scope);
    a.server_saves_sent = c.server_saves_sent;
    a.insecure = c.insecure;
    a.signature = mepc::to_std(c.signature);
    a.trash = mepc::to_std(c.trash);
    a.archive = mepc::to_std(c.archive);
    a.sent = mepc::to_std(c.sent);
    a.drafts = mepc::to_std(c.drafts);
    return a;
}

/** @brief A C copy of `a`; the caller frees it with mail_account_free. */
inline MailAccount ToC(const Account &a) {
    MailAccount c{};
    c.id = Dup(a.id);
    c.name = Dup(a.name);
    c.email = Dup(a.email);
    c.username = Dup(a.username);
    c.provider = Dup(a.provider);
    c.imap_host = Dup(a.imap_host);
    c.imap_port = a.imap_port;
    c.smtp_host = Dup(a.smtp_host);
    c.smtp_port = a.smtp_port;
    c.secret = Dup(a.secret);
    c.secret_command = Dup(a.secret_command);
    c.oauth2 = a.oauth2;
    c.oauth_provider = Dup(a.oauth_provider);
    c.oauth_client_id = Dup(a.oauth_client_id);
    c.oauth_client_secret = Dup(a.oauth_client_secret);
    c.oauth_auth_url = Dup(a.oauth_auth_url);
    c.oauth_token_url = Dup(a.oauth_token_url);
    c.oauth_scope = Dup(a.oauth_scope);
    c.server_saves_sent = a.server_saves_sent;
    c.insecure = a.insecure;
    c.signature = Dup(a.signature);
    c.trash = Dup(a.trash);
    c.archive = Dup(a.archive);
    c.sent = Dup(a.sent);
    c.drafts = Dup(a.drafts);
    return c;
}

/** @brief A C copy of the accounts; the caller frees it with mail_account_list_free. */
inline MailAccountList ToC(const std::vector<Account> &v) {
    MailAccountList l{nullptr, 0, 0};
    l.items = static_cast<MailAccount *>(xcalloc(v.empty() ? 1 : v.size(), sizeof(MailAccount)));
    l.cap = v.size();
    for (const Account &a : v) l.items[l.len++] = ToC(a);
    return l;
}

inline OAuthProvider FromC(const MailOAuthProvider &c) {
    OAuthProvider p;
    p.id = mepc::to_std(c.id);
    p.label = mepc::to_std(c.label);
    p.auth_url = mepc::to_std(c.auth_url);
    p.token_url = mepc::to_std(c.token_url);
    p.scope = mepc::to_std(c.scope);
    p.redirect_host = mepc::to_std(c.redirect_host);
    p.extra_params = mepc::to_std(c.extra_params);
    p.needs_secret = c.needs_secret;
    p.console_url = mepc::to_std(c.console_url);
    return p;
}

/** @brief A C copy of `p`; the caller frees it with mail_oauth_provider_free. */
inline MailOAuthProvider ToC(const OAuthProvider &p) {
    MailOAuthProvider c{};
    c.id = Dup(p.id);
    c.label = Dup(p.label);
    c.auth_url = Dup(p.auth_url);
    c.token_url = Dup(p.token_url);
    c.scope = Dup(p.scope);
    c.redirect_host = Dup(p.redirect_host);
    c.extra_params = Dup(p.extra_params);
    c.needs_secret = p.needs_secret;
    c.console_url = Dup(p.console_url);
    return c;
}

inline OAuthTokens FromC(const MailOAuthTokens &c) {
    OAuthTokens t;
    t.email = mepc::to_std(c.email);
    t.name = mepc::to_std(c.name);
    t.access_token = mepc::to_std(c.access_token);
    t.refresh_token = mepc::to_std(c.refresh_token);
    t.expires_in = c.expires_in;
    t.scope = mepc::to_std(c.scope);
    t.error = mepc::to_std(c.error);
    return t;
}

inline std::vector<std::pair<std::string, std::string>> FromC(const MailQueryList &l) {
    std::vector<std::pair<std::string, std::string>> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.emplace_back(mepc::to_std(l.items[i].key), mepc::to_std(l.items[i].value));
    return v;
}

inline std::vector<std::pair<uint32_t, std::string>> FromC(const MailUidBodyList &l) {
    std::vector<std::pair<uint32_t, std::string>> v;
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.emplace_back(l.items[i].uid, mepc::to_std(l.items[i].raw));
    return v;
}

/** @brief The shim's copy of the C preset tables, made once. */
inline const std::vector<Provider> &ProviderTable() {
    static const std::vector<Provider> table = [] {
        size_t n = 0;
        const MailProvider *ps = mail_providers(&n);
        std::vector<Provider> v;
        for (size_t i = 0; i < n; i++) v.push_back(FromC(ps[i]));
        return v;
    }();
    return table;
}

inline const Provider *ProviderAt(const MailProvider *p) {
    if (!p) return nullptr;
    size_t n = 0;
    const MailProvider *ps = mail_providers(&n);
    return &ProviderTable()[static_cast<size_t>(p - ps)];
}

inline const std::vector<OAuthProvider> &OAuthTable() {
    static const std::vector<OAuthProvider> table = [] {
        size_t n = 0;
        const MailOAuthProvider *ps = mail_oauth_providers(&n);
        std::vector<OAuthProvider> v;
        for (size_t i = 0; i < n; i++) v.push_back(FromC(ps[i]));
        return v;
    }();
    return table;
}

inline const OAuthProvider *OAuthAt(const MailOAuthProvider *p) {
    if (!p) return nullptr;
    size_t n = 0;
    const MailOAuthProvider *ps = mail_oauth_providers(&n);
    return &OAuthTable()[static_cast<size_t>(p - ps)];
}

/** @brief Moves `*a` (C) back into the C++ account and frees the C one. */
inline void TakeAccount(MailAccount *c, Account *a) {
    *a = FromC(*c);
    mail_account_free(c);
}

}  // namespace detail

// --- Functions (as before) -------------------------------------------------

inline std::string Base64Encode(std::string_view in, size_t wrap = 0) { return detail::Take(mail_base64_encode(mepc::sv(in), wrap)); }
inline std::string Base64Decode(std::string_view in) { return detail::Take(mail_base64_decode(mepc::sv(in))); }
inline std::string QpDecode(std::string_view in, bool header = false) { return detail::Take(mail_qp_decode(mepc::sv(in), header)); }
inline std::string QpEncode(std::string_view in) { return detail::Take(mail_qp_encode(mepc::sv(in))); }
inline std::string ToUtf8(std::string_view bytes, std::string_view charset) {
    return detail::Take(mail_to_utf8(mepc::sv(bytes), mepc::sv(charset)));
}
inline std::string DecodeHeaderWords(std::string_view value) { return detail::Take(mail_decode_header_words(mepc::sv(value))); }
inline std::string EncodeHeaderWords(std::string_view value) { return detail::Take(mail_encode_header_words(mepc::sv(value))); }
inline std::string DecodeMailboxName(std::string_view name) { return detail::Take(mail_decode_mailbox_name(mepc::sv(name))); }
inline std::string EncodeMailboxName(std::string_view name) { return detail::Take(mail_encode_mailbox_name(mepc::sv(name))); }

inline std::vector<Header> ParseHeaders(std::string_view block) {
    MailHeaderList l{nullptr, 0, 0};
    mail_parse_headers(mepc::sv(block), &l);
    std::vector<Header> v = detail::FromC(l);
    mail_header_list_free(&l);
    return v;
}

inline std::string HeaderValue(const std::vector<Header> &headers, std::string_view name) {
    MailHeaderList l = detail::ToC(headers);
    std::string v = mepc::to_std(mail_header_value(&l, mepc::sv(name)));
    mail_header_list_free(&l);
    return v;
}

inline std::string Address::Display() const {
    MailAddress a{detail::Dup(name), detail::Dup(email)};
    std::string s = detail::Take(mail_address_display(&a));
    mail_address_free(&a);
    return s;
}

inline std::string Address::Short() const {
    MailAddress a{detail::Dup(name), detail::Dup(email)};
    std::string s = detail::Take(mail_address_short(&a));
    mail_address_free(&a);
    return s;
}

inline std::vector<Address> ParseAddressList(std::string_view value) {
    MailAddressList l{nullptr, 0, 0};
    mail_parse_address_list(mepc::sv(value), &l);
    std::vector<Address> v = detail::FromC(l);
    mail_address_list_free(&l);
    return v;
}

inline std::string FormatAddressList(const std::vector<Address> &addrs) {
    MailAddressList l{nullptr, 0, 0};
    detail::ToC(addrs, &l);
    std::string s = detail::Take(mail_format_address_list(l.items, l.len));
    mail_address_list_free(&l);
    return s;
}

inline long long ParseDate(std::string_view value) { return mail_parse_date(mepc::sv(value)); }
inline std::string FormatRfc5322Date(long long t) { return detail::Take(mail_format_rfc5322_date(t)); }
inline std::string FormatListDate(long long t, long long now) { return detail::Take(mail_format_list_date(t, now)); }
inline std::string FormatLongDate(long long t) { return detail::Take(mail_format_long_date(t)); }

inline Message ParseMessage(std::string_view raw) {
    MailMessage c;
    mail_message_init(&c);
    mail_parse_message(mepc::sv(raw), &c);
    Message m = detail::FromC(c);
    mail_message_free(&c);
    return m;
}

inline std::string HtmlToText(std::string_view html) { return detail::Take(mail_html_to_text(mepc::sv(html))); }
inline std::string GuessContentType(std::string_view filename) { return detail::Take(mail_guess_content_type(mepc::sv(filename))); }

template <class Lines = std::vector<std::string>>
inline Draft ParseDraft(const Lines &lines) {
    const std::vector<StrView> views = mepc::views(lines);
    MailDraft c{};
    mail_parse_draft(views.data(), views.size(), &c);
    Draft d = detail::FromC(c);
    mail_draft_free(&c);
    return d;
}

inline std::vector<std::string> DraftLines(const Draft &d) {
    MailDraft c = detail::ToC(d);
    StrList l = STRLIST_INIT;
    mail_draft_lines(&c, &l);
    std::vector<std::string> v = mepc::to_std(l);
    strlist_free(&l);
    mail_draft_free(&c);
    return v;
}

inline std::string ReplySubject(std::string_view subject) { return detail::Take(mail_reply_subject(mepc::sv(subject))); }
inline std::string ForwardSubject(std::string_view subject) { return detail::Take(mail_forward_subject(mepc::sv(subject))); }

inline Draft MakeReplyDraft(const Message &m, const std::string &from_line, const std::string &self_email, bool all) {
    MailMessage c;
    mail_message_init(&c);
    detail::ToC(m, &c);
    MailDraft cd{};
    mail_make_reply_draft(&c, mepc::sv(from_line), mepc::sv(self_email), all, &cd);
    Draft d = detail::FromC(cd);
    mail_draft_free(&cd);
    mail_message_free(&c);
    return d;
}

inline Draft MakeForwardDraft(const Message &m, const std::string &from_line) {
    MailMessage c;
    mail_message_init(&c);
    detail::ToC(m, &c);
    MailDraft cd{};
    mail_make_forward_draft(&c, mepc::sv(from_line), &cd);
    Draft d = detail::FromC(cd);
    mail_draft_free(&cd);
    mail_message_free(&c);
    return d;
}

inline std::string BuildMessage(const Draft &d, const std::vector<OutgoingFile> &files, long long now,
                                const std::string &message_id) {
    MailDraft c = detail::ToC(d);
    std::vector<MailOutgoingFile> cf;
    cf.reserve(files.size());
    for (const OutgoingFile &f : files) cf.push_back({mepc::sv(f.filename), mepc::sv(f.content_type), mepc::sv(f.data)});
    std::string s = detail::Take(mail_build_message(&c, cf.data(), cf.size(), now, mepc::sv(message_id)));
    mail_draft_free(&c);
    return s;
}

inline std::vector<std::string> DraftRecipients(const Draft &d) {
    MailDraft c = detail::ToC(d);
    StrList l = STRLIST_INIT;
    mail_draft_recipients(&c, &l);
    std::vector<std::string> v = mepc::to_std(l);
    strlist_free(&l);
    mail_draft_free(&c);
    return v;
}

inline std::string NewMessageId(const std::string &from_email, long long now) {
    return detail::Take(mail_new_message_id(mepc::sv(from_email), now));
}

inline bool ImapValue::IsAtom(std::string_view a) const {
    MailImapValue c{};
    detail::ToC(*this, &c);
    const bool r = mail_imap_value_is_atom(&c, mepc::sv(a));
    mail_imap_value_free(&c);
    return r;
}

inline std::vector<ImapResponse> ParseImapStream(std::string_view data) {
    MailImapResponseList l{nullptr, 0, 0};
    mail_parse_imap_stream(mepc::sv(data), &l);
    std::vector<ImapResponse> v = detail::FromC(l);
    mail_imap_response_list_free(&l);
    return v;
}

inline bool MessageSummary::HasFlag(std::string_view flag) const {
    MailSummary c;
    mail_summary_init(&c);
    c.flags = mepc::to_strlist(flags);
    const bool r = mail_summary_has_flag(&c, mepc::sv(flag));
    mail_summary_free(&c);
    return r;
}

inline void MessageSummary::SetFlag(std::string_view flag, bool on) {
    MailSummary c;
    mail_summary_init(&c);
    c.flags = mepc::to_strlist(flags);
    mail_summary_set_flag(&c, mepc::sv(flag), on);
    flags = mepc::to_std(c.flags);
    mail_summary_free(&c);
}

inline std::vector<Folder> ReadListResponses(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l = detail::ToC(rs);
    MailFolderList out{nullptr, 0, 0};
    mail_read_list_responses(&l, &out);
    std::vector<Folder> v = detail::FromC(out);
    mail_folder_list_free(&out);
    mail_imap_response_list_free(&l);
    return v;
}

inline std::vector<MessageSummary> ReadFetchSummaries(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l = detail::ToC(rs);
    MailSummaryList out{nullptr, 0, 0};
    mail_read_fetch_summaries(&l, &out);
    std::vector<MessageSummary> v = detail::FromC(out);
    mail_summary_list_free(&out);
    mail_imap_response_list_free(&l);
    return v;
}

inline std::vector<std::pair<uint32_t, std::string>> ReadFetchBodies(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l = detail::ToC(rs);
    MailUidBodyList out{nullptr, 0, 0};
    mail_read_fetch_bodies(&l, &out);
    std::vector<std::pair<uint32_t, std::string>> v = detail::FromC(out);
    mail_uid_body_list_free(&out);
    mail_imap_response_list_free(&l);
    return v;
}

inline std::vector<uint32_t> ReadSearch(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l = detail::ToC(rs);
    MailU32List out{nullptr, 0, 0};
    mail_read_search(&l, &out);
    std::vector<uint32_t> v(out.items, out.items + out.len);
    free(out.items);
    mail_imap_response_list_free(&l);
    return v;
}

inline SelectInfo ReadSelect(const std::vector<ImapResponse> &rs) {
    MailImapResponseList l = detail::ToC(rs);
    const SelectInfo s = detail::FromC(mail_read_select(&l));
    mail_imap_response_list_free(&l);
    return s;
}

inline std::string ImapQuote(std::string_view s) { return detail::Take(mail_imap_quote(mepc::sv(s))); }
inline std::string ImapSet(std::vector<uint32_t> nums) { return detail::Take(mail_imap_set(nums.data(), nums.size())); }
inline const char *SummaryFetchItems() { return mail_summary_fetch_items(); }

inline CurlTrace ParseCurlTrace(std::string_view trace) {
    MailCurlTrace c{STR_INIT, STRLIST_INIT};
    mail_parse_curl_trace(mepc::sv(trace), &c);
    CurlTrace t = detail::FromC(c);
    mail_curl_trace_free(&c);
    return t;
}

inline std::string TaggedStatus(const CurlTrace &t, const std::vector<ImapResponse> &rs, std::string_view command_prefix) {
    MailCurlTrace ct = detail::ToC(t);
    MailImapResponseList l = detail::ToC(rs);
    std::string s = detail::Take(mail_tagged_status(&ct, &l, mepc::sv(command_prefix)));
    mail_imap_response_list_free(&l);
    mail_curl_trace_free(&ct);
    return s;
}

inline const std::vector<Provider> &Providers() { return detail::ProviderTable(); }
inline const Provider *ProviderForEmail(std::string_view email) { return detail::ProviderAt(mail_provider_for_email(mepc::sv(email))); }
inline const Provider *ProviderById(std::string_view id) { return detail::ProviderAt(mail_provider_by_id(mepc::sv(id))); }

inline std::string Account::FromLine() const {
    MailAccount c = detail::ToC(*this);
    std::string s = detail::Take(mail_account_from_line(&c));
    mail_account_free(&c);
    return s;
}

inline std::vector<Account> LoadAccounts(const std::string &path, std::string *error) {
    MailAccountList l{nullptr, 0, 0};
    std::vector<Account> v;
    {
        detail::ErrOut err(error);
        mail_load_accounts(path.c_str(), &l, err.get());
    }
    v.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) v.push_back(detail::FromC(l.items[i]));
    mail_account_list_free(&l);
    return v;
}

inline bool SaveAccounts(const std::string &path, const std::vector<Account> &accounts) {
    MailAccountList l = detail::ToC(accounts);
    const bool ok = mail_save_accounts(path.c_str(), l.items, l.len);
    mail_account_list_free(&l);
    return ok;
}

inline void ApplyProviderDefaults(Account *a) {
    MailAccount c = detail::ToC(*a);
    mail_apply_provider_defaults(&c);
    detail::TakeAccount(&c, a);
}

inline std::string AccountIdFor(const std::string &email, const std::vector<Account> &existing) {
    MailAccountList l = detail::ToC(existing);
    std::string s = detail::Take(mail_account_id_for(mepc::sv(email), l.items, l.len));
    mail_account_list_free(&l);
    return s;
}

inline const std::vector<OAuthProvider> &OAuthProviders() { return detail::OAuthTable(); }
inline const OAuthProvider *OAuthProviderById(std::string_view id) { return detail::OAuthAt(mail_oauth_provider_by_id(mepc::sv(id))); }
inline const OAuthProvider *OAuthProviderForMail(std::string_view mail_provider) {
    return detail::OAuthAt(mail_oauth_provider_for_mail(mepc::sv(mail_provider)));
}
inline bool HasBuiltinOAuthClient(std::string_view provider_id) { return mail_has_builtin_oauth_client(mepc::sv(provider_id)); }

inline void FillBuiltinOAuthClient(Account *a) {
    MailAccount c = detail::ToC(*a);
    mail_fill_builtin_oauth_client(&c);
    detail::TakeAccount(&c, a);
}

inline std::string MailPresetForOAuth(std::string_view oauth_provider) {
    return detail::Take(mail_preset_for_oauth(mepc::sv(oauth_provider)));
}

inline bool AccountOAuthProvider(const Account &a, OAuthProvider *out) {
    MailAccount c = detail::ToC(a);
    MailOAuthProvider p{};
    const bool ok = mail_account_oauth_provider(&c, &p);
    if (ok) *out = detail::FromC(p);
    mail_oauth_provider_free(&p);
    mail_account_free(&c);
    return ok;
}

inline std::string Sha256(std::string_view data) { return detail::Take(mail_sha256(mepc::sv(data))); }
inline std::string Base64Url(std::string_view in) { return detail::Take(mail_base64_url(mepc::sv(in))); }
inline std::string PkceChallenge(std::string_view verifier) { return detail::Take(mail_pkce_challenge(mepc::sv(verifier))); }
inline std::string UrlEncodeComponent(std::string_view s) { return detail::Take(mail_url_encode_component(mepc::sv(s))); }
inline std::string UrlDecodeComponent(std::string_view s) { return detail::Take(mail_url_decode_component(mepc::sv(s))); }

inline std::vector<std::pair<std::string, std::string>> ParseQuery(std::string_view query) {
    MailQueryList l{nullptr, 0, 0};
    mail_parse_query(mepc::sv(query), &l);
    std::vector<std::pair<std::string, std::string>> v = detail::FromC(l);
    mail_query_list_free(&l);
    return v;
}

inline std::string OAuthAuthorizeUrl(const OAuthProvider &p, const std::string &client_id, const std::string &redirect_uri,
                                     const std::string &state, const std::string &challenge, const std::string &login_hint) {
    MailOAuthProvider c = detail::ToC(p);
    std::string s = detail::Take(mail_oauth_authorize_url(&c, mepc::sv(client_id), mepc::sv(redirect_uri),
                                                          mepc::sv(state), mepc::sv(challenge), mepc::sv(login_hint)));
    mail_oauth_provider_free(&c);
    return s;
}

inline void ParseIdTokenClaims(std::string_view jwt, std::string *email, std::string *name) {
    detail::ErrOut e(email), n(name);  // seeded: untouched when the token does not parse
    mail_parse_id_token_claims(mepc::sv(jwt), e.get(), n.get());
}

inline OAuthTokens ParseTokenResponse(std::string_view json) {
    MailOAuthTokens c{};
    mail_parse_token_response(mepc::sv(json), &c);
    OAuthTokens t = detail::FromC(c);
    mail_oauth_tokens_free(&c);
    return t;
}

inline std::string MissingMailScope(const OAuthProvider &p, const std::string &granted) {
    MailOAuthProvider c = detail::ToC(p);
    std::string s = detail::Take(mail_missing_mail_scope(&c, mepc::sv(granted)));
    mail_oauth_provider_free(&c);
    return s;
}

inline std::string CurlConfigQuote(std::string_view s) { return detail::Take(mail_curl_config_quote(mepc::sv(s))); }
inline std::string UrlEncodePath(std::string_view s, bool keep_slash) { return detail::Take(mail_url_encode_path(mepc::sv(s), keep_slash)); }

inline std::string ImapUrl(const Account &a, std::string_view mailbox_raw) {
    MailAccount c = detail::ToC(a);
    std::string s = detail::Take(mail_imap_url(&c, mepc::sv(mailbox_raw)));
    mail_account_free(&c);
    return s;
}

inline std::string SmtpUrl(const Account &a) {
    MailAccount c = detail::ToC(a);
    std::string s = detail::Take(mail_smtp_url(&c));
    mail_account_free(&c);
    return s;
}

inline bool IsLoopbackHost(std::string_view host) { return mail_is_loopback_host(mepc::sv(host)); }
inline std::string UrlHost(std::string_view url) { return detail::Take(mail_url_host(mepc::sv(url))); }
inline bool IsSafeAuthUrl(std::string_view url) { return mail_is_safe_auth_url(mepc::sv(url)); }
inline std::string CleanPastedValue(std::string_view s) { return detail::Take(mail_clean_pasted_value(mepc::sv(s))); }
inline bool LooksLikeGoogleClientId(std::string_view id) { return mail_looks_like_google_client_id(mepc::sv(id)); }
inline bool IsPlainEmail(std::string_view email) { return mail_is_plain_email(mepc::sv(email)); }

inline std::string Lower(std::string_view s) { return detail::Take(mail_lower(mepc::sv(s))); }
inline std::string Trim(std::string_view s) { return detail::Take(mail_trim(mepc::sv(s))); }
inline size_t DisplayWidth(std::string_view s) { return mail_display_width(mepc::sv(s)); }
inline std::string FitWidth(std::string_view s, size_t width) { return detail::Take(mail_fit_width(mepc::sv(s), width)); }
inline std::string HumanSize(uint64_t bytes) { return detail::Take(mail_human_size(bytes)); }
inline std::string SafeFilename(std::string_view name) { return detail::Take(mail_safe_filename(mepc::sv(name))); }

}  // namespace mail
#endif

#endif  // MEP_MAIL_H
