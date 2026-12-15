#include "rust_format_spelling.h"

void rust_format_path_spell(Str* out, size_t count, RustFormatPathAt at, const void* context,
                            bool use_source) {
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        RustFormatPathSegment segment = at(context, i);
        if (use_source && i == 0 && sv_eq_cstr(segment.name, "{{root}}")) continue;
        if (!first) str_append_cstr(out, "::");
        first = false;
        if (use_source) {
            str_append(out, segment.source);
        } else if (!sv_eq_cstr(segment.name, "{{root}}")) {
            if (segment.raw) str_append_cstr(out, "r#");
            str_append(out, segment.name);
            str_append(out, segment.arguments);
        }
    }
}

void rust_format_visibility_spell(Str* out, uint8_t kind, StrView path) {
    if (kind == RUST_FORMAT_VIS_PUBLIC) {
        str_append_cstr(out, "pub ");
    } else if (kind == RUST_FORMAT_VIS_RESTRICTED) {
        str_append_cstr(out, "pub(");
        if (!sv_eq_cstr(path, "crate") && !sv_eq_cstr(path, "self") && !sv_eq_cstr(path, "super")) {
            str_append_cstr(out, "in ");
        }
        str_append(out, path);
        str_append_cstr(out, ") ");
    }
}

void rust_format_impl_spell(Str* out, StrView path, bool shorthand) {
    str_append_cstr(out, shorthand ? "impl(" : "impl(in ");
    str_append(out, path);
    str_append_cstr(out, ") ");
}

void rust_format_extern_spell(Str* out, uint8_t kind, StrView abi, bool explicit_abi) {
    if (kind == RUST_FORMAT_ABI_NONE) return;
    str_append_cstr(out, "extern ");
    if (kind == RUST_FORMAT_ABI_IMPLICIT) abi = SV_LIT("C");
    if (!explicit_abi && sv_eq_cstr(abi, "C")) return;
    str_push(out, '"');
    str_append(out, abi);
    str_append_cstr(out, "\" ");
}

const char* rust_format_coro_word(uint8_t kind) {
    switch (kind) {
    case RUST_FORMAT_CORO_ASYNC: return "async ";
    case RUST_FORMAT_CORO_GEN: return "gen ";
    case RUST_FORMAT_CORO_ASYNC_GEN: return "async gen ";
    default: return "";
    }
}

const char* rust_format_default_word(uint8_t kind) {
    switch (kind) {
    case RUST_FORMAT_DEFAULT_DEFAULT: return "default ";
    case RUST_FORMAT_DEFAULT_FINAL: return "final ";
    default: return "";
    }
}

const char* rust_format_safety_word(uint8_t kind) {
    switch (kind) {
    case RUST_FORMAT_SAFETY_UNSAFE: return "unsafe ";
    case RUST_FORMAT_SAFETY_SAFE: return "safe ";
    default: return "";
    }
}

const char* rust_format_const_word(bool enabled, bool right) {
    return enabled ? (right ? " const" : "const ") : "";
}

const char* rust_format_auto_word(bool enabled) { return enabled ? "auto " : ""; }
const char* rust_format_pin_word(bool enabled) { return enabled ? "pin " : ""; }

const char* rust_format_mutability_word(bool pinned, bool mut) {
    return mut ? "mut " : rust_format_const_word(pinned, false);
}

uint8_t rust_format_merge_skip_names(bool all, bool other_all) {
    if (all) return RUST_FORMAT_SKIP_KEEP;
    return other_all ? RUST_FORMAT_SKIP_SET_ALL : RUST_FORMAT_SKIP_MERGE_NAMES;
}

uint8_t rust_format_skip_attribute(size_t segments, StrView first, StrView second, StrView third,
                                   bool third_has_args) {
    if (!sv_eq_cstr(first, "rustfmt") || !sv_eq_cstr(second, "skip")) return RUST_FORMAT_SKIP_NONE;
    if (segments == 2) return RUST_FORMAT_SKIP_ALL;
    if (segments != 3 || third_has_args) return RUST_FORMAT_SKIP_NONE;
    if (sv_eq_cstr(third, "macros")) return RUST_FORMAT_SKIP_MACROS;
    if (sv_eq_cstr(third, "attributes")) return RUST_FORMAT_SKIP_ATTRIBUTES;
    return RUST_FORMAT_SKIP_NONE;
}

bool rust_format_skip_names(size_t lo, size_t hi, RustFormatSkipTokenAt token, RustFormatSkipAdd add,
                            void* context) {
    size_t i = lo;
    while (i < hi) {
        uint8_t kind = token(context, i);
        size_t end = i + 1;
        if (kind == RUST_FORMAT_SKIP_IDENT) {
            while (hi - end >= 2 && token(context, end) == RUST_FORMAT_SKIP_PATH_SEP &&
                   token(context, end + 1) == RUST_FORMAT_SKIP_IDENT) end += 2;
        } else if (kind != RUST_FORMAT_SKIP_LITERAL) {
            return false;
        }
        if (end < hi && token(context, end) != RUST_FORMAT_SKIP_COMMA) return false;
        if (kind == RUST_FORMAT_SKIP_IDENT && end == i + 1) add(context, i);
        i = end + (end < hi);
    }
    return true;
}

bool rust_format_skip_meta(const void* meta, RustFormatSkipInspect inspect, void* context) {
    while (meta) {
        RustFormatSkipMeta entry = inspect(context, meta);
        if (sv_eq_cstr(entry.word, "rustfmt::skip") || sv_eq_cstr(entry.word, "rustfmt_skip")) return true;
        meta = entry.nested;
    }
    return false;
}
