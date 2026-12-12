#ifndef MEP_MAIL_IMAP_H
#define MEP_MAIL_IMAP_H

// mep's own IMAP connections (OpenSSL), kept open between operations.
//
// Every curl run is a fresh connection: TLS, login, and a SELECT before
// the command itself. Servers that hold each command back (Gmail tags its
// answers [THROTTLED] and delays them seconds apiece) make that SELECT the
// most expensive part of opening a folder. Here a logged-in connection
// goes back to a small per-account pool after each operation and keeps
// its selected mailbox, so the next operation on that folder sends only
// its own command.
//
// mail_run_imap (mail_net.c) comes here first and falls back to curl when
// this is unavailable (a build without OpenSSL, MEP_MAIL_CURL=1) or the
// TLS handshake itself fails (curl has its own trust store). The result
// is shaped exactly like curl's, trace included, so callers cannot tell.

#include <stdbool.h>
#include <stddef.h>

#include "mail_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Whether pooled native connections are compiled in and not switched off (MEP_MAIL_CURL=1). */
bool mail_native_imap_available(void);

/**
 * @brief Runs `steps` over a pooled connection, as mail_run_imap does over curl.
 * @return false when curl should run them instead (the connection could not
 *         be set up for a reason curl might not share); `*r` is then unspecified (but freeable).
 */
bool mail_run_imap_native(const MailLogin *s, const MailImapStep *steps, size_t n, bool traced,
                          const MailCancel *cancel, int timeout_ms, MailImapResult *r);

/** @brief Logs out of and drops every pooled connection (the saved secrets were forgotten). */
void mail_close_imap_connections(void);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <atomic>
#include <vector>

namespace mail {

inline bool NativeImapAvailable() { return mail_native_imap_available(); }

inline bool RunImapNative(const Session &s, const std::vector<ImapStep> &steps, bool traced, const std::atomic<bool> *cancel,
                          int timeout_ms, ImapResult *r) {
    detail::SessionC sc(s);
    detail::CancelOf c(cancel);
    std::vector<MailImapStep> cs;
    cs.reserve(steps.size());
    for (const ImapStep &st : steps) cs.push_back({mepc::sv(st.mailbox), mepc::sv(st.request), mepc::sv(st.url_suffix)});
    MailImapResult cr{};
    const bool handled = mail_run_imap_native(sc.get(), cs.data(), cs.size(), traced, c.get(), timeout_ms, &cr);
    if (handled) *r = detail::FromC(cr);
    mail_imap_result_free(&cr);
    return handled;
}

inline void CloseImapConnections() { mail_close_imap_connections(); }

}  // namespace mail
#endif

#endif  // MEP_MAIL_IMAP_H
