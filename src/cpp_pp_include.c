#include "cpp_pp_include.h"

#include "base/fs.h"

static bool separator(char ch) {
#ifdef _WIN32
    return ch == '/' || ch == '\\';
#else
    return ch == '/';
#endif
}

#ifdef _WIN32
static size_t root_name_length(StrView path) {
    if (path.len >= 2 && path.ptr[1] == ':') return 2;
    if (path.len >= 3 && separator(path.ptr[0]) && separator(path.ptr[1]) && !separator(path.ptr[2])) {
        size_t i = 2;
        while (i < path.len && !separator(path.ptr[i])) i++;
        return i;
    }
    return 0;
}

static Str join_header(StrView root, StrView header) {
    const size_t left_len = root_name_length(root);
    const size_t right_len = root_name_length(header);
    const StrView left_name = sv_make(root.ptr, left_len);
    const StrView right_name = sv_make(header.ptr, right_len);
    const bool rooted = header.len > right_len && separator(header.ptr[right_len]);
    if (right_len && (rooted || !sv_eq(left_name, right_name))) return str_from(header);
    if (rooted) {
        Str path = str_from(left_name);
        str_append(&path, header);
        return path;
    }
    StrView tail = sv_make(header.ptr + right_len, header.len - right_len);
    if (left_len && root.len == left_len && root.ptr[1] == ':') {
        Str path = str_from(root);
        str_append(&path, tail);
        return path;
    }
    return path_join(root, tail);
}
#endif

// The root prefix is excluded from the ancestor search.
static size_t root_prefix(StrView path) {
    size_t i = 0;
#ifdef _WIN32
    i = root_name_length(path);
#endif
    while (i < path.len && separator(path.ptr[i])) i++;
    return i;
}

static StrView parent_directory(StrView path) {
    const size_t root = root_prefix(path);
    size_t end = path.len;
    while (end > root && !separator(path.ptr[end - 1])) end--;
    while (end > root && separator(path.ptr[end - 1])) end--;
    return sv_make(path.ptr, end > root ? end : 0);
}

static Str try_root(StrView root, StrView header) {
#ifdef _WIN32
    Str path = join_header(root, header);
#else
    Str path = path_join(root, header);
#endif
    if (!fs_is_file(str_cstr(&path))) {
        str_free(&path);
        return (Str){0};
    }
#ifdef _WIN32
    // Preserve the drive or network root while the shared helper normalizes the components.
    const size_t name_len = root_name_length(str_view(&path));
    if (name_len) {
        Str tail = str_from(sv_make(path.ptr + name_len, path.len - name_len));
        path_lexically_normal(&tail);
        str_erase(&path, name_len, path.len - name_len);
        str_append(&path, str_view(&tail));
        str_free(&tail);
    } else {
        path_lexically_normal(&path);
    }
    for (size_t i = 0; i < path.len; i++) {
        if (path.ptr[i] == '/') path.ptr[i] = '\\';
    }
#else
    path_lexically_normal(&path);
#endif
    return path;
}

Str cpp_pp_resolve_include(StrView header, bool angled, StrView doc_dir,
                           const StrView *include_dirs, size_t include_count) {
    if (!header.len) return (Str){0};
    if (!angled && doc_dir.len) {
        Str local = try_root(doc_dir, header);
        if (local.len) return local;
    }
    for (size_t i = 0; i < include_count; i++) {
        Str candidate = try_root(include_dirs[i], header);
        if (candidate.len) return candidate;
    }
    // Quoted includes may be relative to the project root.
    if (!angled) {
        for (int level = 0; level < 3; level++) {
            doc_dir = parent_directory(doc_dir);
            if (!doc_dir.len) break;
            Str candidate = try_root(doc_dir, header);
            if (candidate.len) return candidate;
        }
    }
    return (Str){0};
}
