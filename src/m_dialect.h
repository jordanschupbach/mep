#pragma once

// `.m` is both Octave's (MATLAB's) and Objective-C's extension, and `.h` is
// C's and C++'s as well as Objective-C's headers (datamunge has
// examples/octave/*.m and examples/objc/*.m side by side, and its
// Objective-C binding is DM.h). MDialect reads the start of a .m file and
// names its language: Octave by default, Objective-C on clear evidence. An
// .h is an Objective-C header only on clear evidence too (ObjcHeader), so a
// plain C or C++ header is never affected. One place to extend when the
// rules change; the users are:
//   - treesitter grammar choice (main.cpp's mep.syntax_filetype: highlights,
//     folds and the structure outline use the objc grammar),
//   - the LSP attach (`accept` of octave_ls, objc_ls, cpp_ls; main.cpp),
//   - mep-octave-lsp (an Objective-C .m gets no Octave diagnostics and its
//     workspace lookups skip Objective-C files) and mep-objc-lsp,
//   - mep.format_octave (refuses Objective-C) and gf's formatter choice,
//   - the Run button's key and `gc`/`gq`'s comment markers (editor.cpp),
// through mep.m_dialect / mep.objc_header (lua_env.cpp).

#include <cctype>
#include <string_view>

namespace mdialect_detail {

inline bool StartsWord(std::string_view s, std::string_view w) {
    return s.size() >= w.size() && s.substr(0, w.size()) == w &&
           (s.size() == w.size() || !(std::isalnum(static_cast<unsigned char>(s[w.size()])) || s[w.size()] == '_'));
}

// `#import`/`#include` (with optional spaces after the `#`) followed by
// `<` or `"`; `*rest` is what follows the opening delimiter.
inline bool IsIncludeLine(std::string_view s, bool *is_import, std::string_view *rest) {
    if (s.empty() || s[0] != '#') return false;
    size_t i = 1;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
    std::string_view d = s.substr(i);
    size_t n = 0;
    if (StartsWord(d, "import")) {
        *is_import = true;
        n = 6;
    } else if (StartsWord(d, "include")) {
        *is_import = false;
        n = 7;
    } else {
        return false;
    }
    while (n < d.size() && (d[n] == ' ' || d[n] == '\t')) n++;
    if (n >= d.size() || (d[n] != '<' && d[n] != '"')) return false;
    *rest = d.substr(n + 1);
    return true;
}

// Calls `fn(line)` for each line of `text` (first `limit` bytes), with
// leading whitespace removed and lines inside /* */ comments skipped;
// stops when fn returns false.
template <class Fn>
void ForEachCodeLine(std::string_view text, size_t limit, Fn fn) {
    if (text.size() > limit) text = text.substr(0, limit);
    size_t pos = 0;
    bool in_block = false;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (in_block) {
            const size_t close = line.find("*/");
            if (close == std::string_view::npos) continue;
            in_block = false;
            line = line.substr(close + 2);
        }
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        line = line.substr(i);
        if (line.size() >= 2 && line[0] == '/' && line[1] == '*') {
            const size_t close = line.find("*/", 2);
            if (close == std::string_view::npos) {
                in_block = true;
                continue;
            }
            line = line.substr(close + 2);
            while (!line.empty() && (line[0] == ' ' || line[0] == '\t')) line.remove_prefix(1);
        }
        if (line.empty()) continue;
        if (!fn(line)) return;
    }
}

// Lines only Objective-C writes, wherever they appear in a file.
inline bool StrongObjcLine(std::string_view s) {
    if (s[0] == '@') {
        const std::string_view w = s.substr(1);
        return StartsWord(w, "interface") || StartsWord(w, "implementation") || StartsWord(w, "protocol") ||
               StartsWord(w, "autoreleasepool") || StartsWord(w, "class") || StartsWord(w, "end") ||
               StartsWord(w, "property") || StartsWord(w, "import") || StartsWord(w, "synthesize");
    }
    return StartsWord(s, "NS_ASSUME_NONNULL_BEGIN") || StartsWord(s, "NS_ASSUME_NONNULL_END");
}

}  // namespace mdialect_detail

/**
 * @brief "octave" or "objc": the language of a .m file from its first 16 KB. Objective-C when a line
 * outside a comment is an `#import`/`#include` of a `<...>` or `"..."` header, an `@interface`,
 * `@implementation`, `@protocol`, `@class`, `@end`, `@property`, `@autoreleasepool` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or a method (`- (type)name` / `+ (type)name`) -- none of which Octave
 * writes (`#` starts an Octave comment, but never one spelled `#include <x>`); else Octave.
 */
inline const char *MDialect(std::string_view text) {
    using namespace mdialect_detail;
    bool objc = false;
    ForEachCodeLine(text, 16384, [&](std::string_view s) {
        bool imp = false;
        std::string_view rest;
        if (IsIncludeLine(s, &imp, &rest) || StrongObjcLine(s)) {
            objc = true;
            return false;
        }
        // A method: `- (void)run {` or `+ (instancetype)new;` at the start of a line.
        if ((s[0] == '-' || s[0] == '+') && s.size() > 3) {
            size_t i = 1;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
            if (i < s.size() && s[i] == '(') {
                const size_t close = s.find(')', i);
                if (close != std::string_view::npos && close + 1 < s.size() &&
                    (std::isalpha(static_cast<unsigned char>(s[close + 1])) || s[close + 1] == '_')) {
                    objc = true;
                    return false;
                }
            }
        }
        return true;
    });
    return objc ? "objc" : "octave";
}

/**
 * @brief Whether a .h file reads as an Objective-C header (from its first 32 KB): a line outside a comment
 * that is an `@interface`, `@protocol`, `@class`, `@end`, `@property` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or an `#import` of Foundation, Cocoa, AppKit, UIKit or objc/ headers or of
 * a quoted ".h" header. Conservative: a C or C++ header (MSVC's `#import "lib.tlb"` included) is not.
 */
inline bool ObjcHeader(std::string_view text) {
    using namespace mdialect_detail;
    bool objc = false;
    ForEachCodeLine(text, 32768, [&](std::string_view s) {
        if (s[0] == '@' || s[0] == 'N') {
            if (StrongObjcLine(s) && !StartsWord(s.substr(1), "implementation") &&
                !StartsWord(s.substr(1), "autoreleasepool") && !StartsWord(s.substr(1), "synthesize")) {
                objc = true;
                return false;
            }
            return true;
        }
        bool imp = false;
        std::string_view rest;
        if (IsIncludeLine(s, &imp, &rest) && imp) {
            for (std::string_view fw : {"Foundation/", "Cocoa/", "AppKit/", "UIKit/", "objc/", "CoreFoundation/"}) {
                if (rest.substr(0, fw.size()) == fw) {
                    objc = true;
                    return false;
                }
            }
            const size_t q = rest.find('"');
            if (q != std::string_view::npos && q >= 2 && rest.substr(q - 2, 2) == ".h") {
                objc = true;
                return false;
            }
        }
        return true;
    });
    return objc;
}

/**
 * @brief Whether a file with extension `ext` (no dot, any case) and text `text` is Objective-C:
 * every .mm, a .m that MDialect calls Objective-C, an .h that ObjcHeader accepts.
 */
inline bool IsObjcSource(std::string_view ext, std::string_view text) {
    auto lower_is = [&](std::string_view w) {
        if (ext.size() != w.size()) return false;
        for (size_t i = 0; i < w.size(); i++) {
            if (std::tolower(static_cast<unsigned char>(ext[i])) != w[i]) return false;
        }
        return true;
    };
    if (lower_is("mm")) return true;
    if (lower_is("m")) return std::string_view(MDialect(text)) == "objc";
    if (lower_is("h")) return ObjcHeader(text);
    return false;
}
