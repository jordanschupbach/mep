#ifndef MEP_M_DIALECT_H
#define MEP_M_DIALECT_H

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

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief "octave" or "objc": the language of a .m file from its first 16 KB. Objective-C when a line
 * outside a comment is an `#import`/`#include` of a `<...>` or `"..."` header, an `@interface`,
 * `@implementation`, `@protocol`, `@class`, `@end`, `@property`, `@autoreleasepool` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or a method (`- (type)name` / `+ (type)name`) -- none of which Octave
 * writes (`#` starts an Octave comment, but never one spelled `#include <x>`); else Octave.
 */
const char *m_dialect(StrView text);

/**
 * @brief Whether a .h file reads as an Objective-C header (from its first 32 KB): a line outside a comment
 * that is an `@interface`, `@protocol`, `@class`, `@end`, `@property` or `@import`, an
 * `NS_ASSUME_NONNULL_BEGIN`, or an `#import` of Foundation, Cocoa, AppKit, UIKit or objc/ headers or of
 * a quoted ".h" header. Conservative: a C or C++ header (MSVC's `#import "lib.tlb"` included) is not.
 */
bool m_dialect_objc_header(StrView text);

/**
 * @brief Whether a file with extension `ext` (no dot, any case) and text `text` is Objective-C:
 * every .mm, a .m that m_dialect calls Objective-C, an .h that m_dialect_objc_header accepts.
 */
bool m_dialect_is_objc_source(StrView ext, StrView text);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string_view>

#include "base/cxx_shim.h"

inline const char *MDialect(std::string_view text) { return m_dialect(mepc::sv(text)); }
inline bool ObjcHeader(std::string_view text) { return m_dialect_objc_header(mepc::sv(text)); }
inline bool IsObjcSource(std::string_view ext, std::string_view text) {
    return m_dialect_is_objc_source(mepc::sv(ext), mepc::sv(text));
}
#endif

#endif  // MEP_M_DIALECT_H
