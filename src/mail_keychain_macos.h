#ifndef MEP_MAIL_KEYCHAIN_MACOS_H
#define MEP_MAIL_KEYCHAIN_MACOS_H

// macOS only (mail_keychain_macos.c): generic-password items through the
// Security framework, so the items trust mep alone.

#include <stdbool.h>

#include "base/str.h"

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

#endif  // MEP_MAIL_KEYCHAIN_MACOS_H
