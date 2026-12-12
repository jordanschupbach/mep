// The mail client's macOS Keychain access (mail_net.c, secret ==
// "keychain"), through the Security framework rather than the `security`
// command. That difference is the point: an item created by a program
// trusts *that program*. Made through `security`, any process could read
// the password back silently by running `security find-generic-password`;
// made by mep itself, macOS asks you before anything else -- `security`
// included -- may read it. (A rebuilt mep is a different program to macOS,
// so the first read after a rebuild asks once too: "Always Allow".)

#include "mail_keychain_macos.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <string.h>

#include "base/thread.h"

// Marks items written by this code, so items the `security` command made
// (which trust that command) are recognised and re-created as mep's own.
static const char kMarker[] = "mep-v2";

static Mutex g_mutex;  // SecKeychainSetUserInteractionAllowed is process-wide
static Once g_mutex_once = ONCE_INIT;

static void mutex_setup(void) { mutex_init(&g_mutex); }

static void lock(void) {
    once_run(&g_mutex_once, mutex_setup);
    mutex_lock(&g_mutex);
}

static CFStringRef cf_str(StrView s) {
    return CFStringCreateWithBytes(kCFAllocatorDefault, (const UInt8 *)s.ptr, (CFIndex)s.len, kCFStringEncodingUTF8,
                                   false);
}

static CFMutableDictionaryRef query(StrView service, StrView account) {
    CFMutableDictionaryRef q =
        CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef svc = cf_str(service), acc = cf_str(account);
    CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(q, kSecAttrService, svc);
    CFDictionarySetValue(q, kSecAttrAccount, acc);
    CFRelease(svc);
    CFRelease(acc);
    return q;
}

// Turns off (or back on) the "allow access?" dialogs for this process.
// Deprecated but still the one switch that covers the file-based login
// keychain's ACL prompts; held under g_mutex for the duration of a call.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static void allow_ui(bool allow) { SecKeychainSetUserInteractionAllowed(allow ? TRUE : FALSE); }
#pragma clang diagnostic pop

static MailKeychainStatus from_os_status(OSStatus st) {
    if (st == errSecSuccess) return MAIL_KEYCHAIN_OK;
    if (st == errSecItemNotFound) return MAIL_KEYCHAIN_NOT_FOUND;
    // Not allowed for this program: reading reports errSecAuthFailed,
    // deleting someone else's item errSecInvalidOwnerEdit.
    if (st == errSecInteractionNotAllowed || st == errSecAuthFailed || st == errSecUserCanceled ||
        st == errSecInvalidOwnerEdit) {
        return MAIL_KEYCHAIN_DENIED;
    }
    return MAIL_KEYCHAIN_ERROR;
}

static bool comment_is_ours(CFDictionaryRef dict) {
    CFStringRef comment = (CFStringRef)CFDictionaryGetValue(dict, kSecAttrComment);
    if (!comment) return false;
    char buf[32] = {0};
    return CFStringGetCString(comment, buf, sizeof(buf), kCFStringEncodingUTF8) && strcmp(buf, kMarker) == 0;
}

MailKeychainStatus mail_keychain_read(StrView service, StrView account, bool allow, Str *secret, bool *ours) {
    lock();
    CFMutableDictionaryRef q = query(service, account);
    CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecReturnAttributes, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    allow_ui(allow);
    CFTypeRef result = NULL;
    const OSStatus st = SecItemCopyMatching(q, &result);
    allow_ui(true);
    CFRelease(q);
    if (st != errSecSuccess || !result) {
        mutex_unlock(&g_mutex);
        return from_os_status(st);
    }
    *ours = false;
    if (CFGetTypeID(result) == CFDictionaryGetTypeID()) {
        CFDictionaryRef dict = (CFDictionaryRef)result;
        CFDataRef data = (CFDataRef)CFDictionaryGetValue(dict, kSecValueData);
        if (data) {
            str_set(secret, sv_make((const char *)CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)));
        }
        *ours = comment_is_ours(dict);
    }
    CFRelease(result);
    mutex_unlock(&g_mutex);
    return MAIL_KEYCHAIN_OK;
}

MailKeychainStatus mail_keychain_probe(StrView service, StrView account, bool *ours) {
    lock();
    CFMutableDictionaryRef q = query(service, account);
    CFDictionarySetValue(q, kSecReturnAttributes, kCFBooleanTrue);
    CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
    allow_ui(false);
    CFTypeRef result = NULL;
    const OSStatus st = SecItemCopyMatching(q, &result);
    allow_ui(true);
    CFRelease(q);
    if (st != errSecSuccess || !result) {
        mutex_unlock(&g_mutex);
        return from_os_status(st);
    }
    *ours = false;
    if (CFGetTypeID(result) == CFDictionaryGetTypeID()) *ours = comment_is_ours((CFDictionaryRef)result);
    CFRelease(result);
    mutex_unlock(&g_mutex);
    return MAIL_KEYCHAIN_OK;
}

MailKeychainStatus mail_keychain_delete(StrView service, StrView account, bool allow) {
    lock();
    CFMutableDictionaryRef q = query(service, account);
    allow_ui(allow);
    const OSStatus st = SecItemDelete(q);
    allow_ui(true);
    CFRelease(q);
    mutex_unlock(&g_mutex);
    return from_os_status(st);
}

MailKeychainStatus mail_keychain_add(StrView service, StrView account, StrView label, StrView secret, bool allow) {
    lock();
    CFMutableDictionaryRef q = query(service, account);
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, (const UInt8 *)secret.ptr, (CFIndex)secret.len);
    CFStringRef lbl = cf_str(label), marker = cf_str(sv_from_cstr(kMarker));
    CFDictionarySetValue(q, kSecValueData, data);
    CFDictionarySetValue(q, kSecAttrLabel, lbl);
    CFDictionarySetValue(q, kSecAttrComment, marker);
    // No explicit access object: the default trusts exactly the program
    // adding the item -- this mep -- and no other.
    allow_ui(allow);
    const OSStatus st = SecItemAdd(q, NULL);
    allow_ui(true);
    CFRelease(data);
    CFRelease(lbl);
    CFRelease(marker);
    CFRelease(q);
    mutex_unlock(&g_mutex);
    return from_os_status(st);
}
