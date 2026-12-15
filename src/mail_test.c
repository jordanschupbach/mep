// Coverage for mail.h's pure half: encodings, header/address/date parsing,
// MIME walking (multipart, HTML-only, attachments, RFC 2231 names), the
// compose buffer format, reply/forward drafts, the outgoing message, the
// IMAP response grammar (literals, BODY[...] sections, LIST/SEARCH/
// SELECT/FETCH readers) and `curl --trace` parsing. No network.
#define _POSIX_C_SOURCE 200809L  // setenv/unsetenv

#include "mail.h"
#include "mail_crypto.h"
#include "platform_compat.h"  // setenv/unsetenv on Windows

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// --- Comparison helpers (each frees the Str it is handed) ----------------------

static StrView V(const char *s) { return sv_from_cstr(s); }
static bool is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }
static bool contains(StrView hay, const char *needle) { return sv_find(hay, V(needle), 0) != SV_NPOS; }
static bool str_contains(const Str *hay, const char *needle) { return contains(str_view(hay), needle); }
// `s` equals `want` (bytes); frees `s`.
static bool take_eq(Str s, StrView want) {
    const bool r = sv_eq(str_view(&s), want);
    str_free(&s);
    return r;
}
static bool take_is(Str s, const char *want) { return take_eq(s, V(want)); }
static bool take_contains(Str s, const char *needle) {
    const bool r = str_contains(&s, needle);
    str_free(&s);
    return r;
}
static bool take_empty(Str s) {
    const bool r = s.len == 0;
    str_free(&s);
    return r;
}
static size_t take_len(Str s) {
    const size_t n = s.len;
    str_free(&s);
    return n;
}

static void test_base64(void) {
    CHECK(take_is(mail_base64_encode(V(""), 0), ""));
    CHECK(take_is(mail_base64_encode(V("f"), 0), "Zg=="));
    CHECK(take_is(mail_base64_encode(V("fo"), 0), "Zm8="));
    CHECK(take_is(mail_base64_encode(V("foo"), 0), "Zm9v"));
    CHECK(take_is(mail_base64_encode(V("foobar"), 0), "Zm9vYmFy"));
    CHECK(take_is(mail_base64_decode(V("Zm9v\r\nYmFy")), "foobar"));
    CHECK(take_is(mail_base64_decode(V("Zg==")), "f"));
    Str bin = STR_INIT;
    for (int i = 0; i < 256; i++) str_push(&bin, (char)i);
    Str enc = mail_base64_encode(str_view(&bin), 76);
    CHECK(take_eq(mail_base64_decode(str_view(&enc)), str_view(&bin)));
    str_free(&enc);
    CHECK(take_contains(mail_base64_encode(str_view(&bin), 76), "\r\n"));
    str_free(&bin);
}

static void test_quoted_printable(void) {
    CHECK(take_is(mail_qp_decode(V("caf=C3=A9"), false), "caf\xC3\xA9"));
    CHECK(take_is(mail_qp_decode(V("soft=\r\nbreak"), false), "softbreak"));
    CHECK(take_is(mail_qp_decode(V("soft= \nbreak"), false), "softbreak"));
    CHECK(take_is(mail_qp_decode(V("a=3Db"), false), "a=b"));
    CHECK(take_is(mail_qp_decode(V("bad=ZZ"), false), "bad=ZZ"));
    CHECK(take_is(mail_qp_decode(V("a_b"), true), "a b"));
    CHECK(take_is(mail_qp_decode(V("a_b"), false), "a_b"));
    Str text = str_from_cstr("Caf\xC3\xA9 au lait = good\nline two   \n.dot\n");
    for (int i = 0; i < 200; i++) str_push(&text, 'x');
    Str enc = mail_qp_encode(str_view(&text));
    CHECK(str_contains(&enc, "=C3=A9"));
    CHECK(str_contains(&enc, "=3D"));
    CHECK(str_contains(&enc, "  =20\r\n"));  // trailing space protected
    CHECK(str_contains(&enc, "=2Edot"));
    size_t col = 0;
    for (size_t i = 0; i < enc.len; i++) {
        col = enc.ptr[i] == '\n' ? 0 : col + 1;
        CHECK(col <= 77);
    }
    Str round = mail_qp_decode(str_view(&enc), false);
    Str want = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') str_append_cstr(&want, "\r\n");
        else str_push(&want, text.ptr[i]);
    }
    CHECK(sv_eq(str_view(&round), str_view(&want)));
    str_free(&want);
    str_free(&round);
    str_free(&enc);
    str_free(&text);
}

static void test_charsets(void) {
    CHECK(take_is(mail_to_utf8(V("caf\xE9"), V("iso-8859-1")), "caf\xC3\xA9"));
    CHECK(take_is(mail_to_utf8(V("\x93hi\x94"), V("windows-1252")), "\xE2\x80\x9Chi\xE2\x80\x9D"));
    CHECK(take_is(mail_to_utf8(V("\xA4"), V("iso-8859-15")), "\xE2\x82\xAC"));
    CHECK(take_is(mail_to_utf8(V("caf\xC3\xA9"), V("UTF-8")), "caf\xC3\xA9"));
    CHECK(take_is(mail_to_utf8(V("caf\xE9"), V("us-ascii")), "caf\xC3\xA9"));  // mislabeled: read as cp1252
    CHECK(take_is(mail_to_utf8(V("a\xFF" "b"), V("utf-8")), "a\xEF\xBF\xBD" "b"));
    CHECK(take_is(mail_to_utf8(V("plain"), V("x-unknown")), "plain"));
}

static void test_encoded_words(void) {
    CHECK(take_is(mail_decode_header_words(V("=?utf-8?B?Q2Fmw6k=?=")), "Caf\xC3\xA9"));
    CHECK(take_is(mail_decode_header_words(V("=?ISO-8859-1?Q?Caf=E9_cr=E8me?=")), "Caf\xC3\xA9 cr\xC3\xA8me"));
    CHECK(take_is(mail_decode_header_words(V("=?utf-8?q?a?= =?utf-8?q?b?=")), "ab"));  // adjacent words join
    CHECK(take_is(mail_decode_header_words(V("Re: =?utf-8?q?hi?= there")), "Re: hi there"));
    CHECK(take_is(mail_decode_header_words(V("plain subject")), "plain subject"));
    CHECK(take_is(mail_decode_header_words(V("=?broken")), "=?broken"));
    CHECK(take_is(mail_encode_header_words(V("Hello")), "Hello"));
    const char *long_text =
        "\xC3\x9C" "berraschung f\xC3\xBC" "r alle Mitarbeiter und Mitarbeiterinnen im ganzen B\xC3\xBC" "ro";
    Str enc = mail_encode_header_words(V(long_text));
    CHECK(str_contains(&enc, "=?UTF-8?B?"));
    CHECK(take_is(mail_decode_header_words(str_view(&enc)), long_text));
    str_free(&enc);
}

static void test_mailbox_names(void) {
    CHECK(take_is(mail_decode_mailbox_name(V("INBOX")), "INBOX"));
    CHECK(take_is(mail_decode_mailbox_name(V("Entw&APw-rfe")), "Entw\xC3\xBCrfe"));
    CHECK(take_is(mail_decode_mailbox_name(V("A&-B")), "A&B"));
    CHECK(take_is(mail_encode_mailbox_name(V("Entw\xC3\xBCrfe")), "Entw&APw-rfe"));
    CHECK(take_is(mail_encode_mailbox_name(V("A&B")), "A&-B"));
    const char *jp = "\xE5\x8F\xB0\xE5\x8C\x97";  // 台北
    Str enc = mail_encode_mailbox_name(V(jp));
    CHECK(take_is(mail_decode_mailbox_name(str_view(&enc)), jp));
    str_free(&enc);
}

static MailAddress make_address(const char *name, const char *email) {
    MailAddress a = {str_from_cstr(name), str_from_cstr(email)};
    return a;
}

static void test_headers_and_addresses(void) {
    const char *block =
        "From: \"Doe, Jane\" <jane@example.com>\r\nSubject: a long\r\n  folded subject\r\nTo: bob@x.org, "
        "=?utf-8?q?Ren=C3=A9e?= <renee@y.fr>\r\n\r\nbody: not a header\r\n";
    MailHeaderList hs = {NULL, 0, 0};
    mail_parse_headers(V(block), &hs);
    CHECK(hs.len == 3);
    CHECK(sv_eq_cstr(mail_header_value(&hs, V("subject")), "a long folded subject"));
    MailAddressList from = {NULL, 0, 0};
    mail_parse_address_list(mail_header_value(&hs, V("From")), &from);
    CHECK(from.len == 1 && is(&from.items[0].name, "Doe, Jane") && is(&from.items[0].email, "jane@example.com"));
    MailAddressList to = {NULL, 0, 0};
    mail_parse_address_list(mail_header_value(&hs, V("To")), &to);
    CHECK(to.len == 2);
    CHECK(is(&to.items[0].email, "bob@x.org") && to.items[0].name.len == 0);
    CHECK(is(&to.items[1].name, "Ren\xC3\xA9" "e") && is(&to.items[1].email, "renee@y.fr"));
    CHECK(take_is(mail_address_display(&to.items[1]), "Ren\xC3\xA9" "e <renee@y.fr>"));
    MailAddressList grp = {NULL, 0, 0};
    mail_parse_address_list(V("team: a@x.com, B <b@x.com>;, c@x.com"), &grp);
    CHECK(grp.len == 3 && is(&grp.items[1].name, "B") && is(&grp.items[2].email, "c@x.com"));
    MailAddressList comment = {NULL, 0, 0};
    mail_parse_address_list(V("joe@x.com (Joe Q)"), &comment);
    CHECK(comment.len == 1 && is(&comment.items[0].email, "joe@x.com") && is(&comment.items[0].name, "Joe Q"));
    MailAddressList undisclosed = {NULL, 0, 0};
    mail_parse_address_list(V("undisclosed-recipients:;"), &undisclosed);
    CHECK(undisclosed.len == 0);
    MailAddress one[1] = {make_address("Doe, Jane", "j@x.com")};
    CHECK(take_is(mail_format_address_list(one, 1), "\"Doe, Jane\" <j@x.com>"));
    MailAddress two[2] = {make_address("Ada", "a@x.com"), make_address("", "b@y.com")};
    CHECK(take_is(mail_format_address_list(two, 2), "Ada <a@x.com>, b@y.com"));
    MailAddress rene[1] = {make_address("Ren\xC3\xA9", "r@x.com")};
    CHECK(take_contains(mail_format_address_list(rene, 1), "=?UTF-8?B?"));
    mail_address_free(&one[0]);
    mail_address_free(&two[0]);
    mail_address_free(&two[1]);
    mail_address_free(&rene[0]);
    mail_address_list_free(&undisclosed);
    mail_address_list_free(&comment);
    mail_address_list_free(&grp);
    mail_address_list_free(&to);
    mail_address_list_free(&from);
    mail_header_list_free(&hs);
}

static void test_dates(void) {
    CHECK(mail_parse_date(V("Thu, 01 Jan 1970 00:00:00 +0000")) == 0);
    CHECK(mail_parse_date(V("Sat, 10 Oct 2026 21:15:04 -0600")) == 1791688504);
    CHECK(mail_parse_date(V("10 Oct 2026 21:15:04 -0600")) == 1791688504);
    CHECK(mail_parse_date(V("Sun, 11 Oct 2026 03:15:04 GMT")) == 1791688504);
    CHECK(mail_parse_date(V("Sun, 11 Oct 2026 03:15:04 +0000 (UTC)")) == 1791688504);
    CHECK(mail_parse_date(V("10-Oct-2026 21:15:04 -0600")) == 1791688504);  // INTERNALDATE
    CHECK(mail_parse_date(V(" 1-Jan-2000 00:00:00 +0000")) == 946684800);
    CHECK(mail_parse_date(V("Mon, 3 Feb 97 10:00:00 EST")) == mail_parse_date(V("Mon, 3 Feb 1997 15:00:00 +0000")));
    CHECK(mail_parse_date(V("garbage")) == -1);
    const long long t = 1791688504;
    Str rfc = mail_format_rfc5322_date(t);
    CHECK(mail_parse_date(str_view(&rfc)) == t);
    str_free(&rfc);
    CHECK(take_len(mail_format_list_date(t, t)) == 5);  // "HH:MM" on the same day
    Str a = mail_format_list_date(t, t + 400LL * 86400), b = mail_format_list_date(t, t + 400LL * 86400);
    CHECK(sv_eq(str_view(&a), str_view(&b)));
    str_free(&a);
    str_free(&b);
    CHECK(take_len(mail_format_list_date(t, t + 400LL * 86400)) == 10);  // a past year: YYYY-MM-DD
}

static const char kMultipart[] =
    "From: Ada <ada@example.com>\r\n"
    "To: bob@example.com\r\n"
    "Subject: =?utf-8?q?Report_=E2=9C=93?=\r\n"
    "Date: Sat, 10 Oct 2026 21:15:04 -0600\r\n"
    "Message-ID: <abc@example.com>\r\n"
    "MIME-Version: 1.0\r\n"
    "Content-Type: multipart/mixed; boundary=\"outer\"\r\n"
    "\r\n"
    "preamble\r\n"
    "--outer\r\n"
    "Content-Type: multipart/alternative; boundary=inner\r\n"
    "\r\n"
    "--inner\r\n"
    "Content-Type: text/plain; charset=iso-8859-1\r\n"
    "Content-Transfer-Encoding: quoted-printable\r\n"
    "\r\n"
    "Caf=E9 report attached.\r\n"
    "--inner\r\n"
    "Content-Type: text/html; charset=utf-8\r\n"
    "\r\n"
    "<p>Caf\xC3\xA9 <b>report</b></p>\r\n"
    "--inner--\r\n"
    "--outer\r\n"
    "Content-Type: application/pdf; name=\"r.pdf\"\r\n"
    "Content-Disposition: attachment; filename*=UTF-8''R%C3%A9sum%C3%A9.pdf\r\n"
    "Content-Transfer-Encoding: base64\r\n"
    "\r\n"
    "JVBERi0xLjQ=\r\n"
    "--outer--\r\n";

// The parsed message; free with mail_message_free.
static MailMessage parse_message(StrView raw) {
    MailMessage m;
    mail_message_init(&m);
    mail_parse_message(raw, &m);
    return m;
}

static void test_parse_message(void) {
    MailMessage m = parse_message(V(kMultipart));
    CHECK(is(&m.subject, "Report \xE2\x9C\x93"));
    CHECK(m.from.len == 1 && is(&m.from.items[0].name, "Ada"));
    CHECK(m.date == 1791688504);
    CHECK(is(&m.message_id, "<abc@example.com>"));
    CHECK(is(&m.text, "Caf\xC3\xA9 report attached."));
    CHECK(!m.text_from_html);
    CHECK(str_contains(&m.html, "<b>report</b>"));
    CHECK(m.attachments.len == 1);
    CHECK(is(&m.attachments.items[0].filename, "R\xC3\xA9sum\xC3\xA9.pdf"));
    CHECK(is(&m.attachments.items[0].content_type, "application/pdf"));
    CHECK(is(&m.attachments.items[0].data, "%PDF-1.4"));
    mail_message_free(&m);

    MailMessage html_only = parse_message(V(
        "Subject: hi\nContent-Type: text/html\n\n<html><head><style>p{}</style></head><body><h1>Title</h1>"
        "<p>Hello&nbsp;<a href=\"https://example.com/x\">world</a> &amp; more</p><ul><li>one</li><li>two</li></ul>"
        "<script>alert(1)</script></body></html>"));
    CHECK(html_only.text_from_html);
    CHECK(str_contains(&html_only.text, "Title\n\nHello world [1] & more"));
    CHECK(str_contains(&html_only.text, "- one\n- two"));
    CHECK(!str_contains(&html_only.text, "alert"));
    CHECK(!str_contains(&html_only.text, "p{}"));
    CHECK(str_contains(&html_only.text, "[1] https://example.com/x"));
    mail_message_free(&html_only);

    MailMessage lf = parse_message(V("Subject: plain\n\nline1\nline2\n"));
    CHECK(is(&lf.text, "line1\nline2"));
    mail_message_free(&lf);
    MailMessage fwd = parse_message(V(
        "Subject: outer\nContent-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: text/plain\n\nsee below\n"
        "--b\nContent-Type: message/rfc822\n\nFrom: x@y.z\nSubject: inner\n\ninner body\n--b--\n"));
    CHECK(str_contains(&fwd.text, "see below"));
    CHECK(str_contains(&fwd.text, "Subject: inner"));
    CHECK(str_contains(&fwd.text, "inner body"));
    mail_message_free(&fwd);
}

// The draft the buffer lines parse to; free with mail_draft_free.
static MailDraft parse_draft(const char *const *lines, size_t n) {
    StrView views[8];
    for (size_t i = 0; i < n; i++) views[i] = V(lines[i]);
    MailDraft d;
    memset(&d, 0, sizeof d);
    mail_parse_draft(views, n, &d);
    return d;
}

static void test_drafts(void) {
    MailDraft d;
    memset(&d, 0, sizeof d);
    str_set(&d.from, V("Ada <ada@example.com>"));
    str_set(&d.to, V("bob@example.com"));
    str_set(&d.subject, V("Hi"));
    strlist_push_cstr(&d.attach, "/tmp/a.pdf");
    str_set(&d.body, V("Hello\n\nBye"));
    StrList lines = STRLIST_INIT;
    mail_draft_lines(&d, &lines);
    CHECK(is(&lines.items[0], "From: Ada <ada@example.com>"));
    CHECK(is(&lines.items[5], "Attach: /tmp/a.pdf"));
    CHECK(lines.items[6].len == 0);
    StrView *views = (StrView *)malloc(lines.len * sizeof(StrView));
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    MailDraft back;
    memset(&back, 0, sizeof back);
    mail_parse_draft(views, lines.len, &back);
    free(views);
    CHECK(sv_eq(str_view(&back.from), str_view(&d.from)) && sv_eq(str_view(&back.to), str_view(&d.to)) &&
          sv_eq(str_view(&back.subject), str_view(&d.subject)));
    CHECK(back.attach.len == 1 && is(&back.attach.items[0], "/tmp/a.pdf"));
    CHECK(is(&back.body, "Hello\n\nBye"));
    mail_draft_free(&back);
    strlist_free(&lines);
    mail_draft_free(&d);
    static const char *const kCont[] = {"To: a@x.com,", "  b@y.com", "Subject: s", "", "body"};
    MailDraft cont = parse_draft(kCont, 5);
    CHECK(is(&cont.to, "a@x.com, b@y.com"));
    mail_draft_free(&cont);
    static const char *const kRc[] = {"To: A <a@x.com>, b@y.com", "Cc: a@x.com, c@z.com", "Bcc: secret@q.com", "", ""};
    MailDraft rcd = parse_draft(kRc, 5);
    StrList rc = STRLIST_INIT;
    mail_draft_recipients(&rcd, &rc);
    CHECK(rc.len == 4 && is(&rc.items[0], "a@x.com") && is(&rc.items[3], "secret@q.com"));
    strlist_free(&rc);
    mail_draft_free(&rcd);

    MailMessage m = parse_message(V(
        "From: Ada <ada@example.com>\nTo: me@here.com, carl@example.com\nCc: dan@example.com\n"
        "Reply-To: list@example.com\nSubject: Plans\nMessage-ID: <m1@x>\nReferences: <m0@x>\n"
        "Date: Sat, 10 Oct 2026 21:15:04 -0600\n\nLine one\n> older\n"));
    MailDraft r;
    memset(&r, 0, sizeof r);
    mail_make_reply_draft(&m, V("Me <me@here.com>"), V("me@here.com"), false, &r);
    CHECK(is(&r.to, "list@example.com"));
    CHECK(r.cc.len == 0);
    CHECK(is(&r.subject, "Re: Plans"));
    CHECK(is(&r.in_reply_to, "<m1@x>"));
    CHECK(is(&r.references, "<m0@x> <m1@x>"));
    CHECK(str_contains(&r.body, "> Line one\n>> older\n"));
    CHECK(str_contains(&r.body, "Ada <ada@example.com> wrote:"));
    mail_draft_free(&r);
    MailDraft ra;
    memset(&ra, 0, sizeof ra);
    mail_make_reply_draft(&m, V("Me <me@here.com>"), V("ME@here.com"), true, &ra);
    CHECK(str_contains(&ra.to, "list@example.com") && str_contains(&ra.to, "carl@example.com"));
    CHECK(!str_contains(&ra.to, "me@here.com"));
    CHECK(is(&ra.cc, "dan@example.com"));
    mail_draft_free(&ra);
    CHECK(take_is(mail_reply_subject(V("Re: x")), "Re: x"));
    CHECK(take_is(mail_reply_subject(V("RE: x")), "RE: x"));
    MailDraft f;
    memset(&f, 0, sizeof f);
    mail_make_forward_draft(&m, V("Me <me@here.com>"), &f);
    CHECK(is(&f.subject, "Fwd: Plans"));
    CHECK(str_contains(&f.body, "Forwarded message"));
    CHECK(str_contains(&f.body, "Line one"));
    mail_draft_free(&f);
    mail_message_free(&m);
}

static void test_build_message(void) {
    MailDraft d;
    memset(&d, 0, sizeof d);
    str_set(&d.from, V("Ren\xC3\xA9 <rene@example.com>"));
    str_set(&d.to, V("bob@example.com"));
    str_set(&d.bcc, V("hidden@example.com"));
    str_set(&d.subject, V("Caf\xC3\xA9"));
    str_set(&d.in_reply_to, V("<m1@x>"));
    str_set(&d.body, V("Hello \xC3\xA9\n.\nbye"));
    Str plain = mail_build_message(&d, NULL, 0, 1791688504, V("<id@example.com>"));
    CHECK(str_contains(&plain, "Message-ID: <id@example.com>\r\n"));
    CHECK(str_contains(&plain, "In-Reply-To: <m1@x>\r\n"));
    CHECK(str_contains(&plain, "Subject: =?UTF-8?B?"));
    CHECK(str_contains(&plain, "From: =?UTF-8?B?"));
    CHECK(!str_contains(&plain, "hidden@example.com"));
    CHECK(str_contains(&plain, "Content-Transfer-Encoding: quoted-printable"));
    CHECK(str_contains(&plain, "Hello =C3=A9\r\n=2E\r\nbye"));
    MailMessage back = parse_message(str_view(&plain));
    CHECK(is(&back.subject, "Caf\xC3\xA9"));
    CHECK(is(&back.text, "Hello \xC3\xA9\n.\nbye"));
    CHECK(back.date == 1791688504);
    mail_message_free(&back);
    str_free(&plain);

    const MailOutgoingFile f = {SV_LIT("notes.txt"), SV_LIT("text/plain"), SV_LIT("attached")};
    str_set(&d.body, V("ascii only"));
    Str mixed = mail_build_message(&d, &f, 1, 1791688504, V("<id2@example.com>"));
    CHECK(str_contains(&mixed, "multipart/mixed"));
    CHECK(str_contains(&mixed, "Content-Transfer-Encoding: 7bit"));
    MailMessage mb = parse_message(str_view(&mixed));
    CHECK(is(&mb.text, "ascii only"));
    CHECK(mb.attachments.len == 1 && is(&mb.attachments.items[0].data, "attached") &&
          is(&mb.attachments.items[0].filename, "notes.txt"));
    mail_message_free(&mb);
    str_free(&mixed);
    CHECK(take_contains(mail_new_message_id(V("a@b.org"), 5), "@b.org>"));
    mail_draft_free(&d);
}

static void test_imap_parsing(void) {
    const char *hdr = "From: Alice <a@x.com>\r\nSubject: hi \"there\"\r\nContent-Type: multipart/mixed; b=1\r\n\r\n";
    Str stream = STR_INIT;
    str_appendf(&stream,
                "* 2 EXISTS\r\n"
                "* OK [UIDVALIDITY 7] ok\r\n"
                "* OK [UIDNEXT 9] ok\r\n"
                "* 1 FETCH (UID 5 FLAGS (\\Seen \\Flagged) INTERNALDATE \"10-Oct-2026 21:15:04 -0600\" RFC822.SIZE 1234 "
                "BODY[HEADER.FIELDS (FROM SUBJECT CONTENT-TYPE)] {%zu}\r\n",
                strlen(hdr));
    str_append_cstr(&stream, hdr);
    str_append_cstr(&stream,
                    ")\r\n"
                    "* 2 FETCH (UID 6 FLAGS () BODY[HEADER.FIELDS (FROM SUBJECT)] \"Subject: quoted\")\r\n"
                    "* 1 FETCH (FLAGS (\\Seen) UID 5)\r\n"
                    "* LIST (\\HasNoChildren \\Trash) \"/\" \"[Gmail]/Trash\"\r\n"
                    "* LIST (\\Noselect \\HasChildren) \"/\" \"[Gmail]\"\r\n"
                    "* LIST () \".\" Entw&APw-rfe\r\n"
                    "* LIST (\\HasNoChildren) \"/\" {9}\r\nSent Mai)\r\n"
                    "* SEARCH 3 17 42\r\n"
                    "A005 OK done\r\n"
                    "A006 NO [TRYCREATE] no such mailbox\r\n");
    MailImapResponseList rs = {NULL, 0, 0};
    mail_parse_imap_stream(str_view(&stream), &rs);
    const MailSelectInfo sel = mail_read_select(&rs);
    CHECK(sel.exists == 2 && sel.uidvalidity == 7 && sel.uidnext == 9);
    MailSummaryList sums = {NULL, 0, 0};
    mail_read_fetch_summaries(&rs, &sums);
    CHECK(sums.len == 2);
    const MailSummary *s = sums.items;
    CHECK(s[0].uid == 5 && s[0].seq == 1);
    CHECK(s[0].flags.len == 1 && mail_summary_has_flag(&s[0], V("\\Seen")) &&
          !mail_summary_has_flag(&s[0], V("\\Flagged")));  // the later FETCH updated it
    CHECK(is(&s[0].subject, "hi \"there\""));
    CHECK(s[0].from.len == 1 && is(&s[0].from.items[0].name, "Alice"));
    CHECK(s[0].size == 1234 && s[0].has_attachment);
    CHECK(s[0].internal_date == 1791688504);
    CHECK(s[1].uid == 6 && is(&s[1].subject, "quoted") && !mail_summary_has_flag(&s[1], V("\\Seen")));
    MailFolderList fs = {NULL, 0, 0};
    mail_read_list_responses(&rs, &fs);
    CHECK(fs.len == 4);
    CHECK(is(&fs.items[0].raw, "[Gmail]/Trash") && is(&fs.items[0].role, "trash") && fs.items[0].selectable);
    CHECK(!fs.items[1].selectable);
    CHECK(is(&fs.items[2].name, "Entw\xC3\xBCrfe") && fs.items[2].delim == '.');
    CHECK(is(&fs.items[3].raw, "Sent Mai)") && fs.items[3].role.len == 0);
    MailU32List found = {NULL, 0, 0};
    mail_read_search(&rs, &found);
    CHECK(found.len == 3 && found.items[2] == 42);
    const MailImapResponse *last = &rs.items[rs.len - 1];
    CHECK(is(&last->tag, "A006") && sv_starts_with(str_view(&last->values.items[0].text), SV_LIT("NO")));
    const uint32_t nums[] = {5, 1, 2, 3, 9, 10, 3};
    CHECK(take_is(mail_imap_set(nums, 7), "1:3,5,9:10"));
    CHECK(take_is(mail_imap_quote(V("a\"b\\c")), "\"a\\\"b\\\\c\""));
    free(found.items);
    mail_folder_list_free(&fs);
    mail_summary_list_free(&sums);
    mail_imap_response_list_free(&rs);
    str_free(&stream);
}

static void test_curl_trace(void) {
    const char *trace =
        "== Info: Trying 127.0.0.1:993...\n"
        "<= Recv header, 17 bytes (0x11)\n"
        "0000: 2a 20 4f 4b 20 66 61 6b 65 20 72 65 61 64 79 0d * OK fake ready.\n"
        "0010: 0a                                              .\n"
        "=> Send header, 25 bytes (0x19)\n"
        "0000: 41 30 30 32 20 41 55 54 48 45 4e 54 49 43 41 54 A002 AUTHENTICAT\n"
        "0010: 45 20 50 4c 41 49 4e 0d 0a                      E PLAIN..\n"
        "=> Send header, 10 bytes (0xa)\n"
        "0000: 41 48 55 41 63 41 3d 3d 0d 0a                   AHUAcA==..\n"
        "=> Send header, 19 bytes (0x13)\n"
        "0000: 41 30 30 33 20 4e 4f 4f 50 0d 0a                A003 NOOP..\n"
        "<= Recv data, 4 bytes (0x4)\n"
        "0000: 78 78 0d 0a                                     xx..\n"
        "<= Recv header, 12 bytes (0xc)\n"
        "0000: 41 30 30 33 20 4f 4b 20 64 6f 6e 65             A003 OK done\n"
        "* 1 FETCH stray stdout line\n";
    MailCurlTrace t = {STR_INIT, STRLIST_INIT};
    mail_parse_curl_trace(V(trace), &t);
    CHECK(is(&t.received, "* OK fake ready\r\nA003 OK done"));
    CHECK(t.sent.len == 1 && is(&t.sent.items[0], "A003 NOOP"));  // no AUTHENTICATE, no credential line
    Str received = str_printf("%s\r\n", str_cstr(&t.received));
    MailImapResponseList rs = {NULL, 0, 0};
    mail_parse_imap_stream(str_view(&received), &rs);
    CHECK(take_is(mail_tagged_status(&t, &rs, V("noop")), "OK done"));
    CHECK(take_empty(mail_tagged_status(&t, &rs, V("FETCH"))));
    mail_imap_response_list_free(&rs);
    str_free(&received);
    mail_curl_trace_free(&t);
}

static void test_accounts(void) {
    CHECK(mail_provider_for_email(V("someone@gmail.com")) != NULL);
    CHECK(is(&mail_provider_for_email(V("someone@GMAIL.com"))->id, "gmail"));
    CHECK(is(&mail_provider_for_email(V("x@hotmail.com"))->id, "outlook"));
    CHECK(mail_provider_for_email(V("x@example.org")) == NULL);
    MailAccount a;
    mail_account_init(&a);
    str_set(&a.email, V("jane.doe@gmail.com"));
    mail_apply_provider_defaults(&a);
    CHECK(is(&a.provider, "gmail") && is(&a.imap_host, "imap.gmail.com") && a.smtp_port == 465 && a.server_saves_sent);
    CHECK(take_is(mail_imap_url(&a, V("[Gmail]/All Mail")), "imaps://imap.gmail.com:993/%5BGmail%5D/All%20Mail"));
    CHECK(take_is(mail_smtp_url(&a), "smtps://smtp.gmail.com:465"));
    a.smtp_port = 587;
    CHECK(take_is(mail_smtp_url(&a), "smtp://smtp.gmail.com:587"));
    a.imap_port = 143;
    CHECK(take_is(mail_imap_url(&a, V("INBOX")), "imap://imap.gmail.com:143/INBOX"));
    mail_account_free(&a);
    CHECK(take_is(mail_account_id_for(V("jane.doe@gmail.com"), NULL, 0), "jane.doe"));
    MailAccount taken;
    mail_account_init(&taken);
    str_set(&taken.id, V("jane.doe"));
    CHECK(take_is(mail_account_id_for(V("jane.doe@work.com"), &taken, 1), "jane.doe2"));
    mail_account_free(&taken);
    CHECK(take_is(mail_curl_config_quote(V("p\"a\\ss")), "\"p\\\"a\\\\ss\""));

    const char *path = "mail_test_accounts.json";
    MailAccount b;
    mail_account_init(&b);
    str_set(&b.id, V("work"));
    str_set(&b.name, V("Jane"));
    str_set(&b.email, V("jane@corp.example"));
    str_set(&b.provider, V("custom"));
    str_set(&b.imap_host, V("mail.corp.example"));
    str_set(&b.smtp_host, V("smtp.corp.example"));
    b.smtp_port = 587;
    str_set(&b.secret, V("command"));
    str_set(&b.secret_command, V("pass show \"corp mail\""));
    str_set(&b.signature, V("Jane\nCorp"));
    str_set(&b.oauth_provider, V("microsoft"));
    str_set(&b.oauth_client_id, V("cid-123"));
    CHECK(mail_save_accounts(path, &b, 1));
    Str err = STR_INIT;
    MailAccountList loaded = {NULL, 0, 0};
    mail_load_accounts(path, &loaded, &err);
    CHECK(err.len == 0 && loaded.len == 1);
    const MailAccount *l = loaded.items;
    CHECK(is(&l[0].id, "work") && sv_eq(str_view(&l[0].secret_command), str_view(&b.secret_command)) && l[0].smtp_port == 587);
    CHECK(is(&l[0].signature, "Jane\nCorp") && !l[0].server_saves_sent);
    CHECK(is(&l[0].oauth_provider, "microsoft") && is(&l[0].oauth_client_id, "cid-123") && mail_account_uses_oauth(&l[0]));
    CHECK(take_is(mail_account_from_line(&l[0]), "Jane <jane@corp.example>"));
    remove(path);
    MailAccountList none = {NULL, 0, 0};
    mail_load_accounts("does-not-exist.json", &none, &err);
    CHECK(none.len == 0 && err.len == 0);
    mail_account_list_free(&none);
    mail_account_list_free(&loaded);
    str_free(&err);
    mail_account_free(&b);
}

static Str hex(StrView bytes) {
    static const char kHex[] = "0123456789abcdef";
    Str out = STR_INIT;
    for (size_t i = 0; i < bytes.len; i++) {
        str_push(&out, kHex[(unsigned char)bytes.ptr[i] >> 4]);
        str_push(&out, kHex[(unsigned char)bytes.ptr[i] & 15]);
    }
    return out;
}
// hex(s) == want; frees `s`.
static bool take_hex_is(Str s, const char *want) {
    const bool r = take_is(hex(str_view(&s)), want);
    str_free(&s);
    return r;
}

static void test_oauth(void) {
    CHECK(take_hex_is(mail_sha256(V("abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(take_hex_is(mail_sha256(V("")), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    char thousand_a[1000];
    memset(thousand_a, 'a', sizeof thousand_a);
    CHECK(take_hex_is(mail_sha256(sv_make(thousand_a, sizeof thousand_a)),
                      "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"));
    // RFC 7636 appendix B.
    CHECK(take_is(mail_pkce_challenge(V("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk")),
                  "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
    CHECK(take_is(mail_base64_url(V("\xfb\xff")), "-_8"));
    CHECK(take_is(mail_url_encode_component(V("a b/c?d=e")), "a%20b%2Fc%3Fd%3De"));
    CHECK(take_is(mail_url_decode_component(V("a+b%2Fc")), "a b/c"));
    MailQueryList q = {NULL, 0, 0};
    mail_parse_query(V("code=4%2F0Ab&state=xyz&scope=https%3A%2F%2Fmail.google.com%2F&flag"), &q);
    CHECK(q.len == 4 && is(&q.items[0].value, "4/0Ab") && is(&q.items[1].value, "xyz") &&
          is(&q.items[2].value, "https://mail.google.com/"));
    CHECK(is(&q.items[3].key, "flag") && q.items[3].value.len == 0);
    mail_query_list_free(&q);
    const MailOAuthProvider *g = mail_oauth_provider_for_mail(V("gmail"));
    CHECK(g && is(&g->id, "google") && g->needs_secret);
    CHECK(is(&mail_oauth_provider_for_mail(V("outlook"))->id, "microsoft"));
    CHECK(mail_oauth_provider_for_mail(V("yahoo")) == NULL);
    Str url = mail_oauth_authorize_url(g, V("id.apps"), V("http://127.0.0.1:5555"), V("st"), V("ch"), V("me@gmail.com"));
    CHECK(str_contains(&url, "https://accounts.google.com/o/oauth2/v2/auth?response_type=code&client_id=id.apps"));
    CHECK(str_contains(&url, "redirect_uri=http%3A%2F%2F127.0.0.1%3A5555"));
    CHECK(str_contains(&url, "scope=https%3A%2F%2Fmail.google.com%2F%20openid%20email%20profile"));
    CHECK(str_contains(&url, "code_challenge=ch&code_challenge_method=S256"));
    CHECK(str_contains(&url, "login_hint=me%40gmail.com") && str_contains(&url, "access_type=offline"));
    str_free(&url);
    MailOAuthTokens t;
    memset(&t, 0, sizeof t);
    mail_parse_token_response(
        V("{\"access_token\":\"ya29.x\",\"expires_in\":3599,\"refresh_token\":\"1//r\",\"token_type\":\"Bearer\"}"), &t);
    CHECK(t.error.len == 0 && is(&t.access_token, "ya29.x") && is(&t.refresh_token, "1//r") && t.expires_in == 3599);
    mail_oauth_tokens_free(&t);
    memset(&t, 0, sizeof t);
    mail_parse_token_response(V("{\"error\":\"invalid_grant\",\"error_description\":\"Token has been expired or revoked.\"}"), &t);
    CHECK(is(&t.error, "invalid_grant: Token has been expired or revoked.") && t.access_token.len == 0);
    mail_oauth_tokens_free(&t);
    memset(&t, 0, sizeof t);
    mail_parse_token_response(V("not json"), &t);
    CHECK(t.error.len != 0);
    mail_oauth_tokens_free(&t);
    // id_token claims: header.payload.signature, payload base64url without padding.
    Str payload = mail_base64_url(V("{\"iss\":\"https://accounts.google.com\",\"email\":\"ada@gmail.com\","
                                    "\"email_verified\":true,\"name\":\"Ada Lovelace\"}"));
    Str em = STR_INIT, nm = STR_INIT;
    Str jwt = str_printf("eyJhbGciOiJSUzI1NiJ9.%s.sig", str_cstr(&payload));
    mail_parse_id_token_claims(str_view(&jwt), &em, &nm);
    str_free(&jwt);
    CHECK(is(&em, "ada@gmail.com") && is(&nm, "Ada Lovelace"));
    str_clear(&em);
    Str bob = mail_base64_url(V("{\"preferred_username\":\"bob@outlook.com\"}"));
    jwt = str_printf("x.%s.y", str_cstr(&bob));
    str_free(&bob);
    mail_parse_id_token_claims(str_view(&jwt), &em, &nm);
    str_free(&jwt);
    CHECK(is(&em, "bob@outlook.com"));
    str_clear(&em);
    mail_parse_id_token_claims(V("garbage"), &em, &nm);
    CHECK(em.len == 0);
    str_free(&em);
    str_free(&nm);
    Str json = str_printf("{\"access_token\":\"a\",\"refresh_token\":\"r\",\"id_token\":\"h.%s.s\"}", str_cstr(&payload));
    memset(&t, 0, sizeof t);
    mail_parse_token_response(str_view(&json), &t);
    str_free(&json);
    CHECK(is(&t.email, "ada@gmail.com") && is(&t.name, "Ada Lovelace"));
    mail_oauth_tokens_free(&t);
    str_free(&payload);
    // Google's per-scope checkboxes: a token without Gmail's scope is caught before IMAP refuses it.
    memset(&t, 0, sizeof t);
    mail_parse_token_response(V("{\"access_token\":\"a\",\"scope\":\"openid https://www.googleapis.com/auth/userinfo.email\"}"), &t);
    CHECK(is(&t.scope, "openid https://www.googleapis.com/auth/userinfo.email"));
    CHECK(take_is(mail_missing_mail_scope(g, str_view(&t.scope)), "https://mail.google.com/"));
    mail_oauth_tokens_free(&t);
    CHECK(take_empty(mail_missing_mail_scope(g, V("openid https://mail.google.com/ email"))));
    CHECK(take_empty(mail_missing_mail_scope(g, V(""))));  // not stated: let the server decide
    CHECK(take_empty(mail_missing_mail_scope(mail_oauth_provider_for_mail(V("outlook")), V("openid"))));
    // Prefetched bodies (UID FETCH ... BODY.PEEK[]): the server answers with BODY[] literals.
    {
        const char *raw = "Subject: Hi\r\n\r\nbody\r\n";
        Str stream = str_printf("* 3 FETCH (UID 42 BODY[] {%zu}\r\n%s)\r\n* 4 FETCH (UID 43 FLAGS (\\Seen))\r\nA1 OK done\r\n",
                                strlen(raw), raw);
        MailImapResponseList rs = {NULL, 0, 0};
        mail_parse_imap_stream(str_view(&stream), &rs);
        MailUidBodyList bodies = {NULL, 0, 0};
        mail_read_fetch_bodies(&rs, &bodies);
        CHECK(bodies.len == 1 && bodies.items[0].uid == 42 && is(&bodies.items[0].raw, raw));
        mail_uid_body_list_free(&bodies);
        mail_imap_response_list_free(&rs);
        str_free(&stream);
    }
    // An HTML part's inline image keeps its Content-ID (for <img src="cid:...">).
    {
        MailMessage m = parse_message(V(
            "Subject: x\r\nContent-Type: multipart/related; boundary=\"b\"\r\n\r\n--b\r\nContent-Type: text/html\r\n\r\n"
            "<img src=\"cid:logo@x\">\r\n--b\r\nContent-Type: image/png\r\nContent-ID: <logo@x>\r\n"
            "Content-Transfer-Encoding: base64\r\n\r\naGk=\r\n--b--\r\n"));
        CHECK(m.attachments.len == 1 && is(&m.attachments.items[0].content_id, "logo@x") &&
              is(&m.attachments.items[0].data, "hi"));
        CHECK(str_contains(&m.html, "cid:logo@x"));
        mail_message_free(&m);
    }
    CHECK(take_is(mail_preset_for_oauth(V("google")), "gmail") && take_is(mail_preset_for_oauth(V("microsoft")), "outlook"));
    // A built-in client from the environment (the build's own is empty here).
    CHECK(!mail_has_builtin_oauth_client(V("google")));
    setenv("MEP_GOOGLE_OAUTH_CLIENT_ID", "builtin.apps.googleusercontent.com", 1);
    CHECK(!mail_has_builtin_oauth_client(V("google")));  // Google also needs the secret
    setenv("MEP_GOOGLE_OAUTH_CLIENT_SECRET", "GOCSPX-x", 1);
    CHECK(mail_has_builtin_oauth_client(V("google")));
    MailAccount filled;
    mail_account_init(&filled);
    str_set(&filled.oauth_provider, V("google"));
    mail_fill_builtin_oauth_client(&filled);
    CHECK(is(&filled.oauth_client_id, "builtin.apps.googleusercontent.com") && is(&filled.oauth_client_secret, "GOCSPX-x"));
    str_set(&filled.oauth_client_id, V("own"));
    str_set(&filled.oauth_client_secret, V("mine"));
    mail_fill_builtin_oauth_client(&filled);  // an account's own client wins
    CHECK(is(&filled.oauth_client_id, "own"));
    mail_account_free(&filled);
    CHECK(take_is(mail_clean_pasted_value(V("  \"123-abc.apps.googleusercontent.com\"\t")), "123-abc.apps.googleusercontent.com"));
    CHECK(take_is(mail_clean_pasted_value(V("'GOCSPX-x'")), "GOCSPX-x"));
    CHECK(mail_looks_like_google_client_id(V("1234567890-abcdef123ghi.apps.googleusercontent.com")));
    CHECK(!mail_looks_like_google_client_id(V("1234567890-abcdef123ghi.apps.googleusercontent.co")));
    CHECK(!mail_looks_like_google_client_id(V("GOCSPX-abc")));
    CHECK(!mail_looks_like_google_client_id(V("abc-def.apps.googleusercontent.com")));
    CHECK(!mail_looks_like_google_client_id(V("123 4-ab.apps.googleusercontent.com")));
    unsetenv("MEP_GOOGLE_OAUTH_CLIENT_ID");
    unsetenv("MEP_GOOGLE_OAUTH_CLIENT_SECRET");
    MailAccount a;
    mail_account_init(&a);
    str_set(&a.email, V("x@gmail.com"));
    CHECK(!mail_account_uses_oauth(&a));
    str_set(&a.oauth_provider, V("google"));
    str_set(&a.oauth_token_url, V("http://127.0.0.1:9/token"));
    MailOAuthProvider p;
    memset(&p, 0, sizeof p);
    CHECK(mail_account_uses_oauth(&a) && mail_account_oauth_provider(&a, &p));
    CHECK(is(&p.token_url, "http://127.0.0.1:9/token") && sv_eq(str_view(&p.auth_url), str_view(&g->auth_url)));
    mail_oauth_provider_free(&p);
    mail_account_free(&a);
}

// Bytes from a hex string; the caller frees the result.
static Str from_hex(const char *h) {
    Str out = STR_INIT;
    const size_t n = strlen(h);
    for (size_t i = 0; i + 1 < n; i += 2) {
        const char pair[3] = {h[i], h[i + 1], '\0'};
        str_push(&out, (char)strtol(pair, NULL, 16));
    }
    return out;
}

static void test_crypto(void) {
    // RFC 4231 test cases 1 and 2.
    CHECK(take_hex_is(mail_hmac_sha256(V("\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b"),
                                       V("Hi There")),
                      "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    CHECK(take_hex_is(mail_hmac_sha256(V("Jefe"), V("what do ya want for nothing?")),
                      "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    // RFC 7914 section 11 (PBKDF2-HMAC-SHA256).
    CHECK(take_hex_is(mail_pbkdf2_sha256(V("passwd"), V("salt"), 1, 64),
                      "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                      "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783"));
    CHECK(take_hex_is(mail_pbkdf2_sha256(V("Password"), V("NaCl"), 80000, 64),
                      "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56"
                      "a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d"));
    // RFC 8439 section 2.8.2 (AEAD_CHACHA20_POLY1305).
    Str key = from_hex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    Str nonce = from_hex("070000004041424344454647");
    Str aad = from_hex("50515253c0c1c2c3c4c5c6c7");
    const char *text =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    Str sealed = mail_aead_seal(str_view(&key), str_view(&nonce), V(text), str_view(&aad));
    CHECK(sealed.len == strlen(text) + 16);
    CHECK(take_is(hex(sv_make(sealed.ptr, 16)), "d31a8d34648e60db7b86afbc53ef7ec2"));
    CHECK(take_is(hex(sv_make(sealed.ptr + sealed.len - 16, 16)), "1ae10b594f09e26a7e902ecbd0600691"));
    Str opened = STR_INIT;
    CHECK(mail_aead_open(str_view(&key), str_view(&nonce), str_view(&sealed), str_view(&aad), &opened) && is(&opened, text));
    Str tampered = str_from(str_view(&sealed));
    tampered.ptr[5] = (char)(tampered.ptr[5] ^ 1);
    CHECK(!mail_aead_open(str_view(&key), str_view(&nonce), str_view(&tampered), str_view(&aad), &opened));
    CHECK(!mail_aead_open(str_view(&key), str_view(&nonce), str_view(&sealed), V("other aad"), &opened));
    Str wrong_key = str_from(str_view(&key));
    wrong_key.ptr[0] = 'x';
    CHECK(!mail_aead_open(str_view(&wrong_key), str_view(&nonce), str_view(&sealed), str_view(&aad), &opened));
    // Empty plaintext still authenticates.
    Str empty = mail_aead_seal(str_view(&key), str_view(&nonce), V(""), V(""));
    str_clear(&opened);
    CHECK(empty.len == 16 && mail_aead_open(str_view(&key), str_view(&nonce), str_view(&empty), V(""), &opened) &&
          opened.len == 0);
    Str r1 = STR_INIT, r2 = STR_INIT;
    mail_secure_random(32, &r1);
    mail_secure_random(32, &r2);
    CHECK(r1.len == 32 && !sv_eq(str_view(&r1), str_view(&r2)));
    Str secret = str_from_cstr("hunter2");
    mail_wipe(&secret);
    CHECK(secret.len == 0);
    str_free(&secret);
    str_free(&r1);
    str_free(&r2);
    str_free(&empty);
    str_free(&wrong_key);
    str_free(&tampered);
    str_free(&opened);
    str_free(&sealed);
    str_free(&aad);
    str_free(&nonce);
    str_free(&key);
}

static void test_display_helpers(void) {
    CHECK(take_is(mail_fit_width(V("abc"), 5), "abc  "));
    CHECK(take_is(mail_fit_width(V("abcdef"), 4), "abc\xE2\x80\xA6"));
    CHECK(mail_display_width(V("Ren\xC3\xA9")) == 4);
    CHECK(mail_display_width(V("\xE5\x8F\xB0")) == 2);
    CHECK(take_is(mail_fit_width(V("a\tb"), 3), "a b"));
    CHECK(take_is(mail_human_size(512), "512 B"));
    CHECK(take_is(mail_human_size(2048), "2 KB"));
    CHECK(take_is(mail_safe_filename(V("../etc/passwd")), "_etc_passwd"));
    CHECK(take_is(mail_safe_filename(V("")), "attachment"));
    CHECK(take_is(mail_guess_content_type(V("x.PDF")), "application/pdf"));
}

int main(void) {
    test_base64();
    test_quoted_printable();
    test_charsets();
    test_encoded_words();
    test_mailbox_names();
    test_headers_and_addresses();
    test_dates();
    test_parse_message();
    test_drafts();
    test_build_message();
    test_imap_parsing();
    test_curl_trace();
    test_accounts();
    test_display_helpers();
    test_oauth();
    test_crypto();
    printf("mail_test: all checks passed\n");
    return 0;
}
