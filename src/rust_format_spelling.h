#ifndef RUST_FORMAT_SPELLING_H
#define RUST_FORMAT_SPELLING_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { RUST_FORMAT_VIS_INHERITED, RUST_FORMAT_VIS_PUBLIC, RUST_FORMAT_VIS_RESTRICTED };
enum { RUST_FORMAT_ABI_NONE, RUST_FORMAT_ABI_IMPLICIT, RUST_FORMAT_ABI_EXPLICIT };

typedef struct {
    StrView name, source, arguments;
    bool raw;
} RustFormatPathSegment;
typedef RustFormatPathSegment (*RustFormatPathAt)(const void* context, size_t index);
void rust_format_path_spell(Str* out, size_t count, RustFormatPathAt at, const void* context,
                            bool use_source);
void rust_format_visibility_spell(Str* out, uint8_t kind, StrView path);
void rust_format_impl_spell(Str* out, StrView path, bool shorthand);
void rust_format_extern_spell(Str* out, uint8_t kind, StrView abi, bool explicit_abi);

enum { RUST_FORMAT_CORO_NONE, RUST_FORMAT_CORO_ASYNC, RUST_FORMAT_CORO_GEN, RUST_FORMAT_CORO_ASYNC_GEN };
enum { RUST_FORMAT_DEFAULT_IMPLICIT, RUST_FORMAT_DEFAULT_DEFAULT, RUST_FORMAT_DEFAULT_FINAL };
enum { RUST_FORMAT_SAFETY_DEFAULT, RUST_FORMAT_SAFETY_UNSAFE, RUST_FORMAT_SAFETY_SAFE };
const char* rust_format_coro_word(uint8_t kind);
const char* rust_format_default_word(uint8_t kind);
const char* rust_format_safety_word(uint8_t kind);
const char* rust_format_const_word(bool enabled, bool right);
const char* rust_format_auto_word(bool enabled);
const char* rust_format_pin_word(bool enabled);
const char* rust_format_mutability_word(bool pinned, bool mut);

enum { RUST_FORMAT_SKIP_KEEP, RUST_FORMAT_SKIP_SET_ALL, RUST_FORMAT_SKIP_MERGE_NAMES };
uint8_t rust_format_merge_skip_names(bool all, bool other_all);

enum { RUST_FORMAT_SKIP_NONE, RUST_FORMAT_SKIP_ALL, RUST_FORMAT_SKIP_MACROS, RUST_FORMAT_SKIP_ATTRIBUTES };
uint8_t rust_format_skip_attribute(size_t segments, StrView first, StrView second, StrView third,
                                   bool third_has_args);
enum { RUST_FORMAT_SKIP_IDENT, RUST_FORMAT_SKIP_PATH_SEP, RUST_FORMAT_SKIP_LITERAL,
       RUST_FORMAT_SKIP_COMMA, RUST_FORMAT_SKIP_OTHER };
typedef uint8_t (*RustFormatSkipTokenAt)(void* context, size_t index);
typedef void (*RustFormatSkipAdd)(void* context, size_t index);
bool rust_format_skip_names(size_t lo, size_t hi, RustFormatSkipTokenAt token, RustFormatSkipAdd add,
                            void* context);

typedef struct {
    StrView word;
    const void* nested;
} RustFormatSkipMeta;
typedef RustFormatSkipMeta (*RustFormatSkipInspect)(void* context, const void* meta);
bool rust_format_skip_meta(const void* meta, RustFormatSkipInspect inspect, void* context);

#ifdef __cplusplus
}
#endif

#endif
