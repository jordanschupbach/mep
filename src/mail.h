#ifndef MEP_MAIL_H
#define MEP_MAIL_H

// The email client's pure half (:Mail, src/pure_c/editor_mail_*.c): everything that
// turns bytes into messages and messages into bytes, with no network, no
// editor and no display -- so all of it is unit-tested (mail_test.c).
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

#endif  // MEP_MAIL_H
