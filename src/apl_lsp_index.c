// Workspace and MEP_APL_PATH discovery, open-document overrides, and disk cache.
#include "apl_lsp_index.h"

#include <stdlib.h>

#include "base/mem.h"
#include "base/fs.h"
#include "base/map.h"

typedef struct ParsedDocument {
    int64_t mtime;
    uint64_t size;
    void *document;
} ParsedDocument;

struct AplWorkspaceIndexC {
    Str root;
    StrList files;
    StrMap seen;
    StrMap open;
    StrMap parsed;
    AplIndexParse parse;
    AplIndexRelease release;
};

static bool skip_dir(StrView name) {
    if (!name.len || name.ptr[0] == '.') return true;
    static const char *const excluded[] = {
        "node_modules", "CMakeFiles", "_build", "_deps", "__pycache__", "target", "obj", "venv", "result",
    };
    for (size_t i = 0; i < sizeof(excluded) / sizeof(*excluded); i++) {
        if (sv_eq_cstr(name, excluded[i])) return true;
    }
    return sv_starts_with(name, SV_LIT("build")) || sv_starts_with(name, SV_LIT("cmake-build"));
}

bool apl_source_name(StrView name) {
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS) return false;
    const StrView ext = sv_tail(name, dot + 1);
    static const char *const extensions[] = {"apl", "apls", "aplf", "aplo", "apln", "aplc", "apli", "dyalog"};
    for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); i++) {
        if (sv_eq_ignore_ascii_case(ext, sv_from_cstr(extensions[i]))) return true;
    }
    return false;
}

StrList apl_split_lines(StrView text) {
    StrList lines = STRLIST_INIT;
    if (!text.ptr) text = SV_LIT("");
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        strlist_push(&lines, line);
    }
    return lines;
}

static void add_file(AplWorkspaceIndexC *index, StrView path) {
    bool added;
    strmap_put(&index->seen, path, &added);
    if (added) strlist_push(&index->files, path);
}

static void scan(AplWorkspaceIndexC *index, const Str *dir, size_t *budget, unsigned depth) {
    if (!*budget) return;
    StrList names = STRLIST_INIT;
    StrList subdirs = STRLIST_INIT;
    fs_list_dir_native_order(str_cstr(dir), &names, *budget);
    *budget -= names.len;
    for (size_t i = 0; i < names.len; i++) {
        const StrView name = str_view(&names.items[i]);
        Str path = path_join(str_view(dir), name);
        if (fs_is_dir(str_cstr(&path))) {
            if (depth < 12 && !skip_dir(name)) strlist_push(&subdirs, str_view(&path));
        } else if (apl_source_name(name)) {
            add_file(index, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
    strlist_sort(&subdirs);
    for (size_t i = 0; i < subdirs.len && *budget; i++) scan(index, &subdirs.items[i], budget, depth + 1);
    strlist_free(&subdirs);
}

AplWorkspaceIndexC *apl_workspace_index_create(AplIndexParse parse, AplIndexRelease release) {
    AplWorkspaceIndexC *index = xcalloc(1, sizeof(*index));
    strmap_init(&index->seen, sizeof(bool));
    strmap_init(&index->open, sizeof(void *));
    strmap_init(&index->parsed, sizeof(ParsedDocument));
    index->parse = parse;
    index->release = release;
    return index;
}

void apl_workspace_index_free(AplWorkspaceIndexC *index) {
    if (!index) return;
    for (size_t i = 0; i < strmap_len(&index->open); i++) {
        void *document = *(void **)strmap_value_at(&index->open, i);
        if (document) index->release(document);
    }
    for (size_t i = 0; i < strmap_len(&index->parsed); i++) {
        ParsedDocument *entry = strmap_value_at(&index->parsed, i);
        index->release(entry->document);
    }
    strmap_free(&index->open);
    strmap_free(&index->parsed);
    strmap_free(&index->seen);
    strlist_free(&index->files);
    str_free(&index->root);
    free(index);
}

void apl_workspace_index_set_root(AplWorkspaceIndexC *index, StrView root) {
    str_set(&index->root, root);
    strlist_free(&index->files);
    strmap_clear(&index->seen);
    size_t budget = 50000;
    if (root.len) scan(index, &index->root, &budget, 0);
    StrView paths = sv_from_cstr(getenv("MEP_APL_PATH"));
    StrView entry;
    while (sv_split_next(&paths, ':', &entry)) {
        if (!entry.len) continue;
        Str path = str_from(entry);
        if (fs_is_file(str_cstr(&path))) {
            add_file(index, str_view(&path));
        } else {
            size_t extra_budget = 20000;
            scan(index, &path, &extra_budget, 0);
        }
        str_free(&path);
    }
}

void apl_workspace_index_set_open(AplWorkspaceIndexC *index, StrView path, void *document) {
    void **slot = strmap_put(&index->open, path, NULL);
    if (*slot) index->release(*slot);
    *slot = document;
}

void apl_workspace_index_close(AplWorkspaceIndexC *index, StrView path) {
    void *document;
    if (strmap_remove(&index->open, path, &document) && document) index->release(document);
}

void apl_workspace_index_refresh(AplWorkspaceIndexC *index, StrView path) {
    ParsedDocument old;
    if (strmap_remove(&index->parsed, path, &old)) index->release(old.document);
    if (index->root.len && sv_starts_with(path, str_view(&index->root)) && apl_source_name(path))
        add_file(index, path);
}

static void *load(AplWorkspaceIndexC *index, const Str *path) {
    const char *name = str_cstr(path);
    const StrView key = str_view(path);
    int64_t mtime;
    uint64_t size;
    if (!fs_mtime_ns(name, &mtime) || !fs_file_size(name, &size)) return NULL;
    ParsedDocument *entry = strmap_get(&index->parsed, key);
    if (entry && entry->mtime == mtime && entry->size == size) return entry->document;
    if (size > 64u * 1024u * 1024u) return NULL;
    Str text = STR_INIT;
    void *document = fs_read_file(name, &text) ? index->parse(str_view(&text), key) : NULL;
    str_free(&text);
    if (!document) return NULL;
    if (entry) index->release(entry->document);
    else entry = strmap_put(&index->parsed, key, NULL);
    *entry = (ParsedDocument){mtime, size, document};
    return document;
}

void apl_workspace_index_visit(AplWorkspaceIndexC *index, StrView exclude_path, AplIndexVisit visit, void *context) {
    size_t *order = strmap_sorted_order(&index->open);
    for (size_t i = 0; i < strmap_len(&index->open); i++) {
        const size_t j = order[i];
        if (sv_eq(strmap_key_at(&index->open, j), exclude_path)) continue;
        const void *document = *(void **)strmap_value_at(&index->open, j);
        if (document) visit(document, context);
    }
    free(order);
    for (size_t i = 0; i < index->files.len; i++) {
        const Str *file = &index->files.items[i];
        const StrView path = str_view(file);
        if (sv_eq(path, exclude_path) || strmap_has(&index->open, path)) continue;
        const void *document = load(index, file);
        if (document) visit(document, context);
    }
}

size_t apl_workspace_index_file_count(const AplWorkspaceIndexC *index) {
    return index->files.len;
}

AplAnalysis *apl_lsp_analyze_text(StrView text, StrView path) {
    StrList lines = apl_split_lines(text);
    ARRAY(StrView) views = {0};
    array_reserve(&views, lines.len);
    for (size_t i = 0; i < lines.len; i++) array_push(&views, str_view(&lines.items[i]));
    AplAnalysis *doc = apl_lsp_analyze(views.items, views.len, path);
    array_free(&views);
    strlist_free(&lines);
    return doc;
}

static void *parse_analysis(StrView text, StrView path) {
    return apl_lsp_analyze_text(text, path);
}

static void release_analysis(void *doc) {
    apl_lsp_analysis_free(doc);
}

AplWorkspaceIndexC *apl_lsp_analysis_index_create(void) {
    return apl_workspace_index_create(parse_analysis, release_analysis);
}

static void collect_analysis_view(const void *doc, void *context) {
    const AplAnalysis *analysis = doc;
    AplIndexedViews *views = context;
    array_push(views, &analysis->resolve_view);
}

AplIndexedViews apl_lsp_index_views(AplWorkspaceIndexC *index, StrView exclude_path) {
    AplIndexedViews views = {0};
    apl_workspace_index_visit(index, exclude_path, collect_analysis_view, &views);
    return views;
}
