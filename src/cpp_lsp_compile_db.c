#include "cpp_lsp_compile_db.h"

#include "base/fs.h"
#include "cpp_lsp_server_analysis.h"
#include "lsp_uri.h"
#include "json.h"

static void split_command(StrView command, StrList *out) {
    Str word = {0};
    bool have = false;
    char quote = 0;
    for (size_t i = 0; i < command.len; i++) {
        const char c = command.ptr[i];
        if (quote) {
            if (c == quote) quote = 0;
            else if (c == '\\' && quote == '"' && i + 1 < command.len) str_push(&word, command.ptr[++i]);
            else str_push(&word, c);
        } else if (c == '"' || c == '\'') {
            quote = c;
            have = true;
        } else if (c == '\\' && i + 1 < command.len) {
            str_push(&word, command.ptr[++i]);
            have = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (have) strlist_push(out, str_view(&word));
            str_clear(&word);
            have = false;
        } else {
            str_push(&word, c);
            have = true;
        }
    }
    if (have) strlist_push(out, str_view(&word));
    str_free(&word);
}

static void append_unique(StrList *list, StrView path) {
    for (size_t i = 0; i < list->len; i++) {
        if (sv_eq(str_view(&list->items[i]), path)) return;
    }
    strlist_push(list, path);
}

static void include_flags(const StrList *args, StrView directory, CppCompileNormalize normalize, StrList *out) {
    // System include paths are intentionally excluded from the header search.
    for (size_t i = 0; i < args->len; i++) {
        const StrView arg = str_view(&args->items[i]);
        StrView path = {0};
        if (sv_eq_cstr(arg, "-I") || sv_eq_cstr(arg, "-iquote") || sv_eq_cstr(arg, "/I")) {
            if (i + 1 < args->len) path = str_view(&args->items[++i]);
        } else if (sv_starts_with(arg, SV_LIT("-I")) || sv_starts_with(arg, SV_LIT("/I"))) {
            path = sv_tail(arg, 2);
        } else if (sv_starts_with(arg, SV_LIT("-iquote"))) {
            path = sv_tail(arg, 7);
        }
        if (!path.len) continue;
        Str normal = normalize(directory, path);
        append_unique(out, str_view(&normal));
        str_free(&normal);
    }
}

static StrView text_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

void cpp_lsp_compile_db_parse(CppCompileDb *db, StrView text, CppCompileNormalize normalize) {
    *db = (CppCompileDb){0};
    strmap_init(&db->by_file, sizeof(StrList));
    JsonValue root = {0};
    if (json_parse(text, &root) && root.type == JSON_ARRAY) {
        for (size_t i = 0; i < root.len; i++) {
            const JsonValue *entry = &root.items[i];
            if (entry->type != JSON_OBJECT) continue;
            const StrView directory = text_value(json_object_get(entry, SV_LIT("directory")));
            const JsonValue *arguments = json_object_get(entry, SV_LIT("arguments"));
            StrList args = {0};
            if (arguments && arguments->type == JSON_ARRAY) {
                for (size_t j = 0; j < arguments->len; j++) strlist_push(&args, text_value(&arguments->items[j]));
            } else {
                split_command(text_value(json_object_get(entry, SV_LIT("command"))), &args);
            }
            StrList dirs = {0};
            include_flags(&args, directory, normalize, &dirs);
            strlist_free(&args);
            const StrView file = text_value(json_object_get(entry, SV_LIT("file")));
            Str normalized = normalize(directory, file);
            for (size_t j = 0; j < dirs.len; j++) append_unique(&db->all, str_view(&dirs.items[j]));
            bool added;
            StrList *slot = strmap_put(&db->by_file, str_view(&normalized), &added);
            if (added) *slot = dirs;
            else strlist_free(&dirs);
            str_free(&normalized);
        }
    }
    json_free(&root);
}

void cpp_lsp_compile_db_free(CppCompileDb *db) {
    for (size_t i = 0; i < strmap_len(&db->by_file); i++) strlist_free(strmap_value_at(&db->by_file, i));
    strmap_free(&db->by_file);
    strlist_free(&db->all);
}

bool cpp_lsp_compile_db_empty(const CppCompileDb *db) {
    return !strmap_len(&db->by_file) && !db->all.len;
}

const StrList *cpp_lsp_compile_db_includes(const CppCompileDb *db, StrView normalized_file) {
    const StrList *own = strmap_get(&db->by_file, normalized_file);
    return own && own->len ? own : &db->all;
}

typedef struct CachedCompileDb {
    CppCompileDb database;
    int64_t mtime;
    bool loaded;
} CachedCompileDb;

void cpp_lsp_compile_cache_init(CppCompileDbCache *cache) {
    strmap_init(&cache->entries, sizeof(CachedCompileDb));
}

void cpp_lsp_compile_cache_free(CppCompileDbCache *cache) {
    for (size_t i = 0; i < strmap_len(&cache->entries); i++) {
        CachedCompileDb *entry = strmap_value_at(&cache->entries, i);
        cpp_lsp_compile_db_free(&entry->database);
    }
    strmap_free(&cache->entries);
}

static const CppCompileDb *load_database(CppCompileDbCache *cache, const Str *path, CppCompileNormalize normalize) {
    int64_t mtime;
    if (!fs_is_file(str_cstr(path)) || !fs_mtime_ns(str_cstr(path), &mtime)) return NULL;
    CachedCompileDb *entry = strmap_put(&cache->entries, str_view(path), NULL);
    if (!entry->loaded || entry->mtime != mtime) {
        Str text = {0};
        const bool read = fs_read_file(str_cstr(path), &text);
        cpp_lsp_compile_db_free(&entry->database);
        cpp_lsp_compile_db_parse(&entry->database, read ? str_view(&text) : (StrView){0}, normalize);
        str_free(&text);
        entry->mtime = mtime;
        entry->loaded = true;
    }
    return &entry->database;
}

void cpp_lsp_discover_includes(CppCompileDbCache *cache, StrView file, CppCompileNormalize normalize,
                               CppCompileParent parent, StrList *out) {
    Str dir = parent(file);
    StrList conventional = {0};
    bool have_database = false;
    for (int level = 0; level < 10 && dir.len; level++) {
        const StrView current = str_view(&dir);
        if (!have_database) {
            const char *const names[] = {"compile_commands.json", "build/compile_commands.json"};
            for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
                Str path = path_join(current, sv_from_cstr(names[i]));
                const CppCompileDb *db = load_database(cache, &path, normalize);
                str_free(&path);
                if (!db || cpp_lsp_compile_db_empty(db)) continue;
                Str normalized = normalize((StrView){0}, file);
                const StrList *matches = cpp_lsp_compile_db_includes(db, str_view(&normalized));
                for (size_t j = 0; j < matches->len; j++) strlist_push(out, str_view(&matches->items[j]));
                str_free(&normalized);
                have_database = true;
                break;
            }
        }
        Str include = path_join(current, SV_LIT("include"));
        if (fs_is_dir(str_cstr(&include))) {
            Str normalized = normalize((StrView){0}, str_view(&include));
            strlist_push(&conventional, str_view(&normalized));
            str_free(&normalized);
        }
        str_free(&include);
        Str marker = path_join(current, SV_LIT(".git"));
        const bool repository = fs_exists(str_cstr(&marker));
        str_free(&marker);
        if (repository) break;
        Str next = parent(current);
        if (sv_eq(current, str_view(&next))) {
            str_free(&next);
            break;
        }
        str_free(&dir);
        dir = next;
    }
    for (size_t i = 0; i < conventional.len; i++) append_unique(out, str_view(&conventional.items[i]));
    strlist_free(&conventional);
    str_free(&dir);
}

CppServerOptions cpp_lsp_server_options(CppCompileDbCache *cache, const CppLspSettings *settings, StrView uri) {
    CppServerOptions result = {.defines = &settings->defines, .max_line_length = settings->max_line_length};
    for (size_t i = 0; i < settings->include_dirs.len; i++) {
        strlist_push(&result.include_dirs, str_view(&settings->include_dirs.items[i]));
    }
    Str path = lsp_uri_to_path(uri);
    const StrView file = str_view(&path);
    if (sv_starts_with(file, SV_LIT("/"))) {
        result.doc_dir = cpp_lsp_compile_path_parent(file);
        result.file_name = cpp_lsp_compile_path_filename(file);
    }
    result.check_files = result.doc_dir.len != 0;
    if (result.check_files) {
        StrList discovered = {0};
        cpp_lsp_discover_includes(cache, file, cpp_lsp_normalize_compile_path, cpp_lsp_compile_path_parent, &discovered);
        for (size_t i = 0; i < discovered.len; i++) append_unique(&result.include_dirs, str_view(&discovered.items[i]));
        strlist_free(&discovered);
    }
    str_free(&path);
    return result;
}

void cpp_lsp_server_options_free(CppServerOptions *options) {
    str_free(&options->doc_dir);
    str_free(&options->file_name);
    strlist_free(&options->include_dirs);
}

#ifndef _WIN32
static size_t leading_slashes(StrView path) {
    size_t count = 0;
    while (count < path.len && path.ptr[count] == '/') count++;
    return count;
}

Str cpp_lsp_normalize_compile_path(StrView directory, StrView name) {
    Str path = path_join(directory, name);
    const StrView original = str_view(&path);
    // Preserve the spelling of an empty path and an all-slash root.
    if (leading_slashes(original) == original.len) return path;
    path_lexically_normal(&path);
    if (directory.len > 1 && leading_slashes(directory) == directory.len && !path_is_absolute(name)) {
        str_insert(&path, 0, sv_sub(directory, 0, directory.len - 1));
    }
    if (sv_ends_with(str_view(&path), SV_LIT("../"))) {
        const StrView last = path_basename(sv_sub(str_view(&path), 0, path.len - 1));
        if (sv_eq_cstr(last, "..")) str_erase(&path, path.len - 1, 1);
    }
    return path;
}

#else
Str cpp_lsp_normalize_compile_path(StrView directory, StrView name) {
    Str path = path_join(directory, name);
    path_lexically_normal(&path);
    for (size_t i = 0; i < path.len; i++)
        if (path.ptr[i] == '/') path.ptr[i] = '\\';
    return path;
}
#endif

Str cpp_lsp_compile_path_parent(StrView path) {
    StrView parent, filename;
    path_split_parent(path, &parent, &filename);
    return str_from(parent);
}

Str cpp_lsp_compile_path_filename(StrView path) {
    StrView parent, filename;
    path_split_parent(path, &parent, &filename);
    return str_from(filename);
}
