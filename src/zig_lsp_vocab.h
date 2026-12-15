#pragma once

// mep-zig-lsp's vocabulary, generated from Zig's own source tree by
// tools/gen_zig_vocab.py into zig_lsp_vocab_data.c:
//
//   zig_vocab_entries every builtin (`@name`, from doc/langref.html.in) and the public
//              declarations of lib/std (`std.mem.eql`, `std.ArrayList.append`)
//              with a one-line signature and the doc text (MIT, Zig
//              contributors; the notice is in the generated file).
//   zig_builtin_entries lib/std/zig/BuiltinFn.zig's table: parameter count, whether
//              the builtin may only appear in a function, whether it can be
//              assigned to -- what AstGen checks (zig_check.c).

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigVocabEntry {
    const char *name;  // "@memcpy", "std.mem.eql", "std.ArrayList.append"
    const char *kind;  // builtin | fn | type | const | var
    const char *sig;   // one line
    const char *doc;   // may be empty
} ZigVocabEntry;

extern const ZigVocabEntry zig_vocab_entries[];
extern const size_t zig_vocab_count;

typedef struct ZigBuiltinInfo {
    const char *name;               // "@addWithOverflow"
    int param_count;                // -1: variable
    bool illegal_outside_function;
    bool allows_lvalue;
} ZigBuiltinInfo;

extern const ZigBuiltinInfo zig_builtin_entries[];
extern const size_t zig_builtin_count;

/** @brief The BuiltinFn.zig entry for `name` ("@memcpy"), or NULL. */
const ZigBuiltinInfo *zig_vocab_find_builtin(StrView name);

/** @brief The vocabulary entry named exactly `name`, or NULL. */
const ZigVocabEntry *zig_vocab_find(StrView name);

#ifdef __cplusplus
}

// --- C++ shim
#include <string_view>

namespace zig_lsp {
using VocabEntry = ZigVocabEntry;
using BuiltinInfo = ZigBuiltinInfo;
inline constexpr auto &kVocab = zig_vocab_entries;
inline constexpr auto &kVocabCount = zig_vocab_count;
inline constexpr auto &kBuiltins = zig_builtin_entries;
inline constexpr auto &kBuiltinCount = zig_builtin_count;

inline const BuiltinInfo *findBuiltin(std::string_view name) {
    return zig_vocab_find_builtin(sv_make(name.data(), name.size()));
}
inline const VocabEntry *findVocab(std::string_view name) {
    return zig_vocab_find(sv_make(name.data(), name.size()));
}
}  // namespace zig_lsp
#endif
