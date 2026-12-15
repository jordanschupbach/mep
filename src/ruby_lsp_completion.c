#include "ruby_lsp_completion.h"

#include "base/fs.h"
#include "base/map.h"
#include "ruby_lsp_cache.h"

#include <ctype.h>

size_t ruby_completion_word_start(StrView line, size_t cursor) {
    if (cursor > line.len) cursor = line.len;
    while (cursor) {
        unsigned char ch = (unsigned char)line.ptr[cursor - 1];
        if (!(isalnum(ch) || ch == '_' || ch >= 0x80)) break;
        --cursor;
    }
    return cursor;
}

size_t ruby_completion_repair_start(StrView line, size_t cursor) {
    size_t start = ruby_completion_word_start(line, cursor);
    if (start && line.ptr[start - 1] == '.') {
        --start;
        if (start && line.ptr[start - 1] == '&') --start;
    } else if (start >= 2 && line.ptr[start - 1] == ':' && line.ptr[start - 2] == ':') {
        start -= 2;
    }
    return start;
}

static bool typed_require(StrView before, StrView keyword, StrView *typed) {
    size_t start = 0, last = SV_NPOS;
    for (;;) {
        size_t next = sv_find(before, keyword, start);
        if (next == SV_NPOS) break;
        last = next;
        start = next + 1;
    }
    if (last == SV_NPOS) return false;
    StrView rest = sv_tail(before, last + keyword.len);
    size_t i = 0;
    while (i < rest.len && (rest.ptr[i] == ' ' || rest.ptr[i] == '(')) ++i;
    if (i == rest.len || (rest.ptr[i] != '\'' && rest.ptr[i] != '"')) return false;
    *typed = sv_tail(rest, i + 1);
    return sv_find_any(*typed, "'\"", 0) == SV_NPOS;
}

static void scan(StrMap *results, StrView root, StrView directory, StrView prefix, StrView current_file) {
    Str dir = path_join(root, directory);
    StrList entries = {0};
    (void)fs_list_dir(str_cstr(&dir), &entries);
    for (size_t i = 0; i < entries.len; ++i) {
        StrView filename = str_view(&entries.items[i]);
        if (!filename.len || filename.ptr[0] == '.') continue;
        Str path = path_join(str_view(&dir), filename);
        if (fs_is_dir(str_cstr(&path))) {
            Str name = str_from(filename);
            str_push(&name, '/');
            if (sv_starts_with(str_view(&name), prefix)) strmap_put(results, str_view(&name), NULL);
            str_free(&name);
        } else if (filename.len > 3 && sv_ends_with(filename, SV_LIT(".rb")) &&
                   (!current_file.len || !sv_eq(current_file, str_view(&path)))) {
            StrView stem = sv_sub(filename, 0, filename.len - 3);
            if (sv_starts_with(stem, prefix)) strmap_put(results, stem, NULL);
        }
        str_free(&path);
    }
    strlist_free(&entries);
    str_free(&dir);
}

RubyRequireCompletion ruby_completion_require(StrView line, size_t cursor, StrView path,
                                               const StrView *extra, size_t count) {
    RubyRequireCompletion result = {0};
    StrView typed;
    StrView before = sv_sub(line, 0, cursor);
    result.relative = typed_require(before, SV_LIT("require_relative"), &typed);
    if (!result.relative && !typed_require(before, SV_LIT("require"), &typed)) return result;
    result.found = true;
    size_t slash = sv_rfind_char(typed, '/');
    size_t split = slash == SV_NPOS ? 0 : slash + 1;
    StrView directory = sv_sub(typed, 0, split), prefix = sv_tail(typed, split);
    result.start = before.len - prefix.len;

    StrMap names;
    strmap_init(&names, sizeof(bool));
    if (result.relative) {
        if (path.len) {
            StrView parent, filename;
            path_split_parent(path, &parent, &filename);
            scan(&names, parent, directory, prefix, path);
        }
    } else {
        StrList roots = ruby_index_load_paths(path, extra, count);
        for (size_t i = 0; i < roots.len; ++i) scan(&names, str_view(&roots.items[i]), directory, prefix, (StrView){0});
        strlist_free(&roots);
    }
    for (size_t i = 0; i < strmap_len(&names); ++i) strlist_push(&result.names, strmap_key_at(&names, i));
    strlist_sort(&result.names);
    strmap_free(&names);
    return result;
}

RubyTypeName ruby_parse_type_name(StrView raw) {
    RubyTypeName type = {0};
    StrView text = sv_trim(raw);
    size_t split = sv_find_any(text, "<{(", 0);
    type.name = sv_trim(split == SV_NPOS ? text : sv_sub(text, 0, split));
    if (split != SV_NPOS && text.ptr[split] == '<') {
        StrView inner = sv_tail(text, split + 1);
        if (inner.len && inner.ptr[inner.len - 1] == '>') --inner.len;
        int depth = 0;
        size_t i = 0;
        for (; i < inner.len; ++i) {
            char ch = inner.ptr[i];
            if (ch == '<' || ch == '{' || ch == '(') ++depth;
            if (ch == '>' || ch == '}' || ch == ')') --depth;
            if (ch == ',' && !depth) break;
        }
        StrView first = sv_trim(sv_sub(inner, 0, i));
        if (sv_eq_cstr(type.name, "Class")) return (RubyTypeName){.name = first, .meta = true};
        type.element = first;
    }
    if (sv_eq_cstr(type.name, "Boolean") || sv_eq_cstr(type.name, "true") || sv_eq_cstr(type.name, "false")) {
        type.name = SV_LIT("TrueClass");
    }
    return type;
}

Str ruby_type_label(RubyTypeName type) {
    Str result = {0};
    if (!type.name.len) return result;
    if (type.meta) str_append_cstr(&result, "Class<");
    str_append(&result, type.name);
    if (type.meta) str_push(&result, '>');
    if (type.element.len) {
        str_push(&result, '<');
        str_append(&result, type.element);
        str_push(&result, '>');
    }
    return result;
}
