// Lexical path operations for ASDF paths and Lisp library cache keys.
#include "lisp_lsp_library_path.h"

#include "base/fs.h"

static bool separator(char ch) {
#ifdef _WIN32
    return ch == '/' || ch == '\\';
#else
    return ch == '/';
#endif
}

static size_t root_name_length(StrView path) {
#ifdef _WIN32
    if (path.len >= 2 && path.ptr[1] == ':') return 2;
    if (path.len > 2 && separator(path.ptr[0]) && separator(path.ptr[1]) && !separator(path.ptr[2])) {
        size_t end = 2;
        while (end < path.len && !separator(path.ptr[end])) ++end;
        return end;
    }
#else
    (void)path;
#endif
    return 0;
}

static size_t separator_end(StrView path, size_t start) {
    while (start < path.len && separator(path.ptr[start])) ++start;
    return start;
}

StrView lisp_lib_path_parent(StrView path) {
    size_t name = root_name_length(path);
    size_t first = separator_end(path, name);
    if (first == path.len) return path;
    size_t end = path.len;
    while (end > first && !separator(path.ptr[end - 1])) --end;
    while (end > first && separator(path.ptr[end - 1])) --end;
    if (end == first && first > name) {
#if !defined(__EMSCRIPTEN__) && !defined(__APPLE__)
        end = name + 1;
#endif
    }
    return sv_sub(path, 0, end);
}

LispLibPath lisp_lib_path_from(StrView path) {
    size_t name = root_name_length(path);
    size_t root = separator_end(path, name) - name;
#if defined(__EMSCRIPTEN__) || defined(__APPLE__) || defined(_WIN32)
    if (root) root = 1;
#else
    if (root && name + root < path.len) root = 1;
#endif
    return (LispLibPath){str_from(path), root};
}

LispLibPath lisp_lib_path_join(const LispLibPath *base, StrView component) {
    StrView left = str_view(&base->text);
    size_t left_name = root_name_length(left);
    size_t right_name = root_name_length(component);
    size_t right_root = separator_end(component, right_name);
    bool starts_at_root = right_root > right_name;
    if (!left.len || (right_name && !sv_eq(sv_sub(left, 0, left_name), sv_sub(component, 0, right_name))))
        return lisp_lib_path_from(component);

#ifdef _WIN32
    if (starts_at_root && right_name == 0 && left_name) {
        LispLibPath result = {str_from(sv_sub(left, 0, left_name)), 1};
        str_append(&result.text, component);
        return result;
    }
#endif
    if (starts_at_root) return lisp_lib_path_from(component);

    LispLibPath result = {str_from(left), base->root_width};
    if (!separator(left.ptr[left.len - 1]) && left.len != left_name) str_push(&result.text, '/');
    str_append(&result.text, sv_tail(component, right_name));
    return result;
}

static Str normalize(const LispLibPath *path) {
    StrView raw = str_view(&path->text);
    if (!raw.len) return (Str){0};
    size_t name = root_name_length(raw);
    StrView remainder = sv_tail(raw, name);
    if (!remainder.len) return str_from(raw);
    Str normalized = str_from(remainder);
    path_lexically_normal(&normalized);

    StrView suffix = str_view(&normalized);
    if (sv_eq_cstr(suffix, "../") || sv_ends_with(suffix, SV_LIT("/../")))
        str_truncate(&normalized, normalized.len - 1);

    if (name) str_insert(&normalized, 0, sv_sub(raw, 0, name));
    if (path->root_width > 1) {
        // A separator-only GNU filesystem path keeps the complete root
        // separator component when a relative child is appended.
        StrView extra = sv_sub(raw, name, path->root_width - 1);
        str_insert(&normalized, name, extra);
    }
#ifdef _WIN32
    for (size_t i = 0; i < normalized.len; ++i)
        if (normalized.ptr[i] == '/') normalized.ptr[i] = '\\';
#endif
    return normalized;
}

Str lisp_lib_normalize_path(StrView path) {
    LispLibPath full = lisp_lib_path_from(path);
    Str result = normalize(&full);
    str_free(&full.text);
    return result;
}

Str lisp_lib_path_source_file(const LispLibPath *base, StrView component) {
    Str file = str_from(component);
    if (!sv_eq_cstr(path_extension(str_view(&file)), "lisp")) str_append_cstr(&file, ".lisp");
    LispLibPath full = lisp_lib_path_join(base, str_view(&file));
    str_free(&file);
    Str result = normalize(&full);
    str_free(&full.text);
    return result;
}
