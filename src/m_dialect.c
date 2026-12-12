#include "m_dialect.h"

#include <ctype.h>

static bool m_dialect_starts_word_(StrView s, const char *word) {
    const StrView w = sv_from_cstr(word);
    return sv_starts_with(s, w) &&
           (s.len == w.len || !(isalnum((unsigned char)s.ptr[w.len]) || s.ptr[w.len] == '_'));
}

// `#import`/`#include` (with optional spaces after the `#`) followed by
// `<` or `"`; `*rest` is what follows the opening delimiter.
static bool m_dialect_include_line_(StrView s, bool *is_import, StrView *rest) {
    if (s.len == 0 || s.ptr[0] != '#') return false;
    size_t i = 1;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) i++;
    const StrView d = sv_tail(s, i);
    size_t n = 0;
    if (m_dialect_starts_word_(d, "import")) {
        *is_import = true;
        n = 6;
    } else if (m_dialect_starts_word_(d, "include")) {
        *is_import = false;
        n = 7;
    } else {
        return false;
    }
    while (n < d.len && (d.ptr[n] == ' ' || d.ptr[n] == '\t')) n++;
    if (n >= d.len || (d.ptr[n] != '<' && d.ptr[n] != '"')) return false;
    *rest = sv_tail(d, n + 1);
    return true;
}

typedef bool (*MDialectLineFn)(void *ctx, StrView line);

// Calls fn(ctx, line) for each line of `text` (first `limit` bytes), with
// leading whitespace removed and lines inside /* */ comments skipped;
// stops when fn returns false.
static void m_dialect_each_code_line_(StrView text, size_t limit, MDialectLineFn fn, void *ctx) {
    if (text.len > limit) text.len = limit;
    size_t pos = 0;
    bool in_block = false;
    while (pos < text.len) {
        size_t end = sv_find_char(text, '\n', pos);
        if (end == SV_NPOS) end = text.len;
        StrView line = sv_sub(text, pos, end - pos);
        pos = end + 1;
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') line.len--;
        if (in_block) {
            const size_t close = sv_find(line, SV_LIT("*/"), 0);
            if (close == SV_NPOS) continue;
            in_block = false;
            line = sv_tail(line, close + 2);
        }
        size_t i = 0;
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
        line = sv_tail(line, i);
        if (line.len >= 2 && line.ptr[0] == '/' && line.ptr[1] == '*') {
            const size_t close = sv_find(line, SV_LIT("*/"), 2);
            if (close == SV_NPOS) {
                in_block = true;
                continue;
            }
            line = sv_tail(line, close + 2);
            while (line.len > 0 && (line.ptr[0] == ' ' || line.ptr[0] == '\t')) line = sv_tail(line, 1);
        }
        if (line.len == 0) continue;
        if (!fn(ctx, line)) return;
    }
}

// Lines only Objective-C writes, wherever they appear in a file.
static bool m_dialect_strong_objc_line_(StrView s) {
    if (s.ptr[0] == '@') {
        const StrView w = sv_tail(s, 1);
        static const char *const kAt[] = {"interface", "implementation", "protocol", "autoreleasepool", "class",
                                          "end", "property", "import", "synthesize"};
        for (size_t k = 0; k < sizeof kAt / sizeof kAt[0]; k++)
            if (m_dialect_starts_word_(w, kAt[k])) return true;
        return false;
    }
    return m_dialect_starts_word_(s, "NS_ASSUME_NONNULL_BEGIN") || m_dialect_starts_word_(s, "NS_ASSUME_NONNULL_END");
}

static bool m_dialect_objc_m_line_(void *ctx, StrView s) {
    bool imp = false;
    StrView rest;
    if (m_dialect_include_line_(s, &imp, &rest) || m_dialect_strong_objc_line_(s)) {
        *(bool *)ctx = true;
        return false;
    }
    // A method: `- (void)run {` or `+ (instancetype)new;` at the start of a line.
    if ((s.ptr[0] == '-' || s.ptr[0] == '+') && s.len > 3) {
        size_t i = 1;
        while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) i++;
        if (i < s.len && s.ptr[i] == '(') {
            const size_t close = sv_find_char(s, ')', i);
            if (close != SV_NPOS && close + 1 < s.len &&
                (isalpha((unsigned char)s.ptr[close + 1]) || s.ptr[close + 1] == '_')) {
                *(bool *)ctx = true;
                return false;
            }
        }
    }
    return true;
}

/**
 * @brief "octave" or "objc": the language of a .m file from its first 16 KB. Objective-C when a line
 * outside a comment is an `#import`/`#include` of a `<...>` or `"..."` header, an `@interface`,
 * `@implementation`, `@protocol`, `@class`, `@end`, `@property`, `@autoreleasepool` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or a method (`- (type)name` / `+ (type)name`) -- none of which Octave
 * writes (`#` starts an Octave comment, but never one spelled `#include <x>`); else Octave.
 */
const char *m_dialect(StrView text) {
    bool objc = false;
    m_dialect_each_code_line_(text, 16384, m_dialect_objc_m_line_, &objc);
    return objc ? "objc" : "octave";
}

static bool m_dialect_objc_h_line_(void *ctx, StrView s) {
    if (s.ptr[0] == '@' || s.ptr[0] == 'N') {
        const StrView w = sv_tail(s, 1);
        if (m_dialect_strong_objc_line_(s) && !m_dialect_starts_word_(w, "implementation") &&
            !m_dialect_starts_word_(w, "autoreleasepool") && !m_dialect_starts_word_(w, "synthesize")) {
            *(bool *)ctx = true;
            return false;
        }
        return true;
    }
    bool imp = false;
    StrView rest;
    if (m_dialect_include_line_(s, &imp, &rest) && imp) {
        static const char *const kFrameworks[] = {"Foundation/", "Cocoa/", "AppKit/", "UIKit/", "objc/",
                                                  "CoreFoundation/"};
        for (size_t k = 0; k < sizeof kFrameworks / sizeof kFrameworks[0]; k++) {
            if (sv_starts_with(rest, sv_from_cstr(kFrameworks[k]))) {
                *(bool *)ctx = true;
                return false;
            }
        }
        const size_t q = sv_find_char(rest, '"', 0);
        if (q != SV_NPOS && q >= 2 && sv_eq(sv_sub(rest, q - 2, 2), SV_LIT(".h"))) {
            *(bool *)ctx = true;
            return false;
        }
    }
    return true;
}

/**
 * @brief Whether a .h file reads as an Objective-C header (from its first 32 KB): a line outside a comment
 * that is an `@interface`, `@protocol`, `@class`, `@end`, `@property` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or an `#import` of Foundation, Cocoa, AppKit, UIKit or objc/ headers or of
 * a quoted ".h" header. Conservative: a C or C++ header (MSVC's `#import "lib.tlb"` included) is not.
 */
bool m_dialect_objc_header(StrView text) {
    bool objc = false;
    m_dialect_each_code_line_(text, 32768, m_dialect_objc_h_line_, &objc);
    return objc;
}

/**
 * @brief Whether a file with extension `ext` (no dot, any case) and text `text` is Objective-C:
 * every .mm, a .m that m_dialect calls Objective-C, an .h that m_dialect_objc_header accepts.
 */
bool m_dialect_is_objc_source(StrView ext, StrView text) {
    if (sv_eq_ignore_ascii_case(ext, SV_LIT("mm"))) return true;
    if (sv_eq_ignore_ascii_case(ext, SV_LIT("m"))) return sv_eq_cstr(sv_from_cstr(m_dialect(text)), "objc");
    if (sv_eq_ignore_ascii_case(ext, SV_LIT("h"))) return m_dialect_objc_header(text);
    return false;
}
