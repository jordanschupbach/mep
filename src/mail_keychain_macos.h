#ifndef MEP_MAIL_KEYCHAIN_MACOS_H
#define MEP_MAIL_KEYCHAIN_MACOS_H

// macOS only (mail_keychain_macos.c): generic-password items through the
// Security framework, so the items trust mep alone.

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MailKeychainStatus {
    MAIL_KEYCHAIN_OK,
    MAIL_KEYCHAIN_NOT_FOUND,
    MAIL_KEYCHAIN_DENIED,
    MAIL_KEYCHAIN_ERROR
} MailKeychainStatus;

/**
 * @brief Reads an item. Without `allow_ui` an item that does not trust mep comes back DENIED instead of
 *        showing macOS's "allow access?" dialog. `*ours` says whether mep wrote it (trusts mep alone).
 *        `*secret` is replaced only when the item carries data.
 */
MailKeychainStatus mail_keychain_read(StrView service, StrView account, bool allow_ui, Str *secret, bool *ours);
/** @brief Whether an item exists and `*ours` (mep wrote it), from its attributes alone -- never a dialog. */
MailKeychainStatus mail_keychain_probe(StrView service, StrView account, bool *ours);
/** @brief Deletes an item (DENIED without `allow_ui` when it does not trust mep). */
MailKeychainStatus mail_keychain_delete(StrView service, StrView account, bool allow_ui);
/** @brief Adds an item that trusts this mep only (DENIED without `allow_ui` if macOS wanted to ask first). */
MailKeychainStatus mail_keychain_add(StrView service, StrView account, StrView label, StrView secret, bool allow_ui);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <string>

#include "base/cxx_shim.h"

namespace mail::keychain {

enum class Status { Ok, NotFound, Denied, Error };

namespace detail {
inline Status FromC(MailKeychainStatus s) {
    return s == MAIL_KEYCHAIN_OK          ? Status::Ok
           : s == MAIL_KEYCHAIN_NOT_FOUND ? Status::NotFound
           : s == MAIL_KEYCHAIN_DENIED    ? Status::Denied
                                          : Status::Error;
}
}  // namespace detail

inline Status Read(const std::string &service, const std::string &account, bool allow_ui, std::string *secret, bool *ours) {
    ::Str s = str_from(mepc::sv(*secret));  // seeded: replaced only when the item carries data
    const Status st = detail::FromC(mail_keychain_read(mepc::sv(service), mepc::sv(account), allow_ui, &s, ours));
    *secret = mepc::take_std(s);
    return st;
}

inline Status Probe(const std::string &service, const std::string &account, bool *ours) {
    return detail::FromC(mail_keychain_probe(mepc::sv(service), mepc::sv(account), ours));
}

inline Status Delete(const std::string &service, const std::string &account, bool allow_ui) {
    return detail::FromC(mail_keychain_delete(mepc::sv(service), mepc::sv(account), allow_ui));
}

inline Status Add(const std::string &service, const std::string &account, const std::string &label, const std::string &secret,
                  bool allow_ui) {
    return detail::FromC(mail_keychain_add(mepc::sv(service), mepc::sv(account), mepc::sv(label), mepc::sv(secret), allow_ui));
}

}  // namespace mail::keychain
#endif

#endif  // MEP_MAIL_KEYCHAIN_MACOS_H
