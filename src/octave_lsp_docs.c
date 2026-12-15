#include "octave_lsp_docs.h"

#include "base/fs.h"
#include "base/mem.h"
#include "m_dialect.h"
#include "octave_lsp_help.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_syntax.h"

#include <string.h>

typedef struct CachedFile {
    int64_t mtime;
    size_t refs;
    Str source;
    ARRAY(StrView) lines;
    OctaveLspSyntax syntax;
    OctaveLspScopes scopes;
    OctaveLspClassOutline outline;
} CachedFile;

static StrMap cache;
static bool cache_initialized;

static void release(CachedFile *file) {
    if (!file || --file->refs) return;
    octave_lsp_class_outline_free(&file->outline);
    octave_lsp_scopes_free(&file->scopes);
    octave_lsp_syntax_free(&file->syntax);
    array_free(&file->lines);
    str_free(&file->source);
    free(file);
}

static void clear_cache(void) {
    for (size_t i = 0; i < strmap_len(&cache); ++i) {
        CachedFile *const *entry = strmap_value_at(&cache, i);
        release(*entry);
    }
    strmap_free(&cache);
}

static const OctaveParseResult *file_tree(const CachedFile *file) {
    return file->syntax.has_repair ? &file->syntax.repaired : &file->syntax.original;
}

static bool analyze_file(const char *filename, StrView path, CachedFile *file) {
    if (!fs_read_file(filename, &file->source)) return false;
    StrView rest = str_view(&file->source), line;
    Str head = {0};
    // getline drops the final empty line and removes one trailing CR.
    while (rest.len && sv_split_next(&rest, '\n', &line)) {
        if (sv_ends_with(line, SV_LIT("\r"))) --line.len;
        array_push(&file->lines, line);
        if (head.len < 16384) {
            str_append(&head, line);
            str_push(&head, '\n');
        }
    }
    const bool objc = strcmp(m_dialect(str_view(&head)), "objc") == 0;
    str_free(&head);
    if (objc) return false;

    octave_lsp_syntax_build(file->lines.items, file->lines.len, path, &file->syntax);
    const OctaveParseResult *tree = file_tree(file);
    octave_lsp_scopes_build(&tree->nodes, &tree->tokens, tree->root, &file->scopes);
    const OctaveLspOutlineInput input = {
        .nodes = &tree->nodes, .tokens = &tree->tokens, .analysis = &file->scopes,
        .line_starts = file->syntax.line_start.items, .line_count = file->syntax.line_start.len,
        .root = tree->root,
    };
    octave_lsp_class_outline(&input, &file->outline);
    return true;
}

static CachedFile *acquire(StrView path) {
    Str filename = {0};
    str_set(&filename, path);
    int64_t mtime;
    if (!fs_mtime_ns(str_cstr(&filename), &mtime)) {
        str_free(&filename);
        return NULL;
    }
    if (!cache_initialized) {
        strmap_init(&cache, sizeof(CachedFile *));
        cache_initialized = true;
        atexit(clear_cache);
    }
    CachedFile **slot = strmap_get(&cache, path);
    if (slot && (*slot)->mtime == mtime) {
        str_free(&filename);
        ++(*slot)->refs;
        return *slot;
    }

    CachedFile *file = xcalloc(1, sizeof(*file));
    file->refs = 1;
    file->mtime = mtime;
    const bool ok = analyze_file(str_cstr(&filename), path, file);
    str_free(&filename);
    if (!ok) {
        release(file);
        return NULL;
    }
    if (slot) {
        release(*slot);
    } else {
        slot = strmap_put(&cache, path, NULL);
    }
    *slot = file;
    ++file->refs;
    return file;
}

static void method_doc(const CachedFile *file, const OctaveLspClassMethod *method, OctaveLspNativeDoc *result) {
    result->found = true;
    result->kind = method->is_static ? "static method" : "method";
    result->line = method->line;
    str_set(&result->signature, str_view(&method->signature));
    octave_lsp_function_help(file->lines.items, file->lines.len, method->line, false, &result->help);
}

static void class_doc(const CachedFile *file, StrView name, StrView stem, OctaveLspNativeDoc *result) {
    const OctaveLspClassOutline *outline = &file->outline;
    if (sv_eq(name, stem) || sv_eq(name, str_view(&outline->name))) {
        result->found = true;
        result->kind = "class";
        result->line = outline->line;
        octave_lsp_class_signature(outline, &result->signature);
        octave_lsp_class_help(outline, file->lines.items, file->lines.len, &result->help);
    } else {
        const OctaveLspClassMethod *method = octave_lsp_class_method(outline, name, true);
        if (method) method_doc(file, method, result);
        else str_clear(&result->path);
    }
}

static void function_doc(const CachedFile *file, StrView name, StrView stem, OctaveLspNativeDoc *result) {
    const OctaveLspFunction *function = NULL;
    for (size_t i = 0; i < file->scopes.functions.len; ++i) {
        const OctaveLspFunction *candidate = &file->scopes.functions.items[i];
        if (sv_eq(candidate->name, name)) {
            function = candidate;
            break;
        }
    }
    if (!function && sv_eq(name, stem) && file->scopes.functions.len) function = file->scopes.functions.items;
    if (!function) {
        if (sv_eq(name, stem)) {
            result->found = true;
            result->kind = "script";
            octave_lsp_script_help(file->lines.items, file->lines.len, &result->help);
        }
        return;
    }
    const OctaveParseResult *tree = file_tree(file);
    OctaveLspRange range = {0};
    octave_lsp_node_range(&tree->nodes.items[function->node], &tree->tokens, file->syntax.line_start.items,
                          file->syntax.line_start.len, &range);
    result->line = range.line;
    result->found = true;
    result->kind = "function";
    str_set(&result->signature, SV_LIT("function "));
    octave_lsp_function_signature(&tree->nodes, &tree->tokens, function->node, function->name, &result->signature);
    octave_lsp_function_help(file->lines.items, file->lines.len, range.line,
                              function == file->scopes.functions.items, &result->help);
}

void octave_lsp_doc_find_file(StrView name, StrView path, OctaveLspNativeDoc *result) {
    *result = (OctaveLspNativeDoc){0};
    CachedFile *file = acquire(path);
    if (!file) return;
    const StrView stem = octave_lsp_basename(path);
    str_set(&result->path, path);
    if (file->outline.found) class_doc(file, name, stem, result);
    else function_doc(file, name, stem, result);
    release(file);
}

typedef ARRAY(CachedFile *) RetainedFiles;

static const OctaveLspClassOutline *load_class(StrView path, void *context) {
    RetainedFiles *files = context;
    CachedFile *file = acquire(path);
    if (!file) return NULL;
    array_push(files, file);
    return &file->outline;
}

static void release_files(RetainedFiles *files) {
    for (size_t i = 0; i < files->len; ++i) release(files->items[i]);
    array_free(files);
}

void octave_lsp_doc_find_member(StrView class_name, StrView member, const StrView *dirs, size_t count,
                                 int depth, OctaveLspNativeDoc *result) {
    *result = (OctaveLspNativeDoc){0};
    RetainedFiles files = {0};
    const OctaveLspClassLookup lookup = {dirs, count, load_class, &files};
    OctaveLspClassHit hit = {0};
    if (octave_lsp_class_find(&lookup, class_name, member, depth, &hit)) {
        result->found = true;
        result->kind = hit.property ? "property" : hit.is_static ? "static method" : "method";
        result->line = hit.line;
        result->path = hit.path;
        result->qualified = hit.qualified;
        result->signature = hit.signature;
        if (!hit.property && files.len) {
            // The final loaded class is where the inherited member was found.
            const CachedFile *file = files.items[files.len - 1];
            octave_lsp_function_help(file->lines.items, file->lines.len, hit.line, false, &result->help);
        }
    } else {
        octave_lsp_class_hit_free(&hit);
    }
    release_files(&files);
}

void octave_lsp_doc_class_members(StrView class_name, const StrView *dirs, size_t count, OctaveLspClassItems *members) {
    RetainedFiles files = {0};
    const OctaveLspClassLookup lookup = {dirs, count, load_class, &files};
    octave_lsp_class_members(&lookup, class_name, members);
    release_files(&files);
}

static bool direct_method(StrView path, StrView class_name, StrView name, OctaveLspNativeDoc *result) {
    *result = (OctaveLspNativeDoc){0};
    CachedFile *file = acquire(path);
    if (!file) return false;
    const OctaveLspClassMethod *method = octave_lsp_class_method(&file->outline, name, false);
    if (method) {
        method_doc(file, method, result);
        str_set(&result->path, path);
        str_set(&result->qualified, class_name);
        str_push(&result->qualified, '.');
        str_append(&result->qualified, name);
    }
    release(file);
    return result->found;
}

void octave_lsp_doc_free(OctaveLspNativeDoc *result) {
    str_free(&result->path);
    str_free(&result->qualified);
    str_free(&result->signature);
    str_free(&result->help);
    str_free(&result->note);
}

void octave_lsp_doc_find_path(StrView name, const StrView *dirs, size_t count, OctaveLspNativeDoc *result) {
    Str path = {0};
    StrView owner = {0}, member = {0};
    switch (octave_lsp_path_lookup(name, dirs, count, &path, &owner, &member)) {
    case OCTAVE_PATH_FILE:
        octave_lsp_doc_find_file(member, str_view(&path), result);
        if (result->found) str_set(&result->qualified, name);
        break;
    case OCTAVE_PATH_METHOD:
        octave_lsp_doc_find_member(owner, member, dirs, count, 0, result);
        break;
    case OCTAVE_PATH_MISSING:
        *result = (OctaveLspNativeDoc){0};
        break;
    }
    str_free(&path);
}

bool octave_lsp_doc_resolve(StrView name, const StrView *dirs, size_t count, const StrView *imports,
                           size_t import_count, StrList *candidates, OctaveLspNativeDoc *result) {
    octave_lsp_doc_find_path(name, dirs, count, result);
    if (result->found) return false;
    octave_lsp_doc_free(result);

    const size_t dot = sv_find_char(name, '.', 0);
    const StrView head = dot == SV_NPOS ? name : sv_sub(name, 0, dot);
    const StrView rest = dot == SV_NPOS ? SV_LIT("") : sv_tail(name, dot);
    Str qualified = {0}, suffix = {0};
    str_push(&suffix, '.');
    str_append(&suffix, head);
    for (size_t i = 0; i < import_count; ++i) {
        const StrView imported = imports[i];
        if (imported.len > 2 && sv_ends_with(imported, SV_LIT(".*"))) {
            str_set(&qualified, sv_sub(imported, 0, imported.len - 2));
            str_append(&qualified, str_view(&suffix));
        } else if (imported.len > head.len && sv_ends_with(imported, str_view(&suffix))) {
            str_set(&qualified, imported);
        } else {
            continue;
        }
        str_append(&qualified, rest);
        octave_lsp_doc_find_path(str_view(&qualified), dirs, count, result);
        if (result->found) {
            str_free(&suffix);
            str_free(&qualified);
            return false;
        }
        octave_lsp_doc_free(result);
    }

    StrList packages = {0};
    octave_lsp_package_names(dirs, count, &packages);
    for (size_t i = 0; i < packages.len; ++i) {
        const StrView package = str_view(&packages.items[i]);
        const size_t last = sv_rfind_char(package, '.');
        const StrView short_name = last == SV_NPOS ? package : sv_tail(package, last + 1);
        if (sv_eq(short_name, head)) strlist_push(candidates, package);
    }
    if (candidates->len == 1) {
        str_set(&qualified, str_view(&candidates->items[0]));
        str_append(&qualified, rest);
        octave_lsp_doc_find_path(str_view(&qualified), dirs, count, result);
    } else {
        *result = (OctaveLspNativeDoc){0};
    }
    strlist_free(&packages);
    str_free(&suffix);
    str_free(&qualified);
    return true;
}

void octave_lsp_doc_methods(StrView name, const StrView *dirs, size_t count, size_t limit, OctaveLspNativeDocs *methods) {
    StrList packages = {0};
    octave_lsp_package_names(dirs, count, &packages);
    for (size_t i = 0; i < packages.len && methods->len < limit; ++i) {
        const StrView qualified = str_view(&packages.items[i]);
        OctaveLspNativeDoc cls;
        octave_lsp_doc_find_path(qualified, dirs, count, &cls);
        if (cls.found && strcmp(cls.kind, "class") == 0) {
            OctaveLspNativeDoc method;
            if (direct_method(str_view(&cls.path), qualified, name, &method)) array_push(methods, method);
        }
        octave_lsp_doc_free(&cls);
    }
    strlist_free(&packages);
}

void octave_lsp_docs_free(OctaveLspNativeDocs *docs) {
    for (size_t i = 0; i < docs->len; ++i) octave_lsp_doc_free(&docs->items[i]);
    array_free(docs);
}

void octave_lsp_doc_markdown(StrView signature, StrView help, StrView note, StrView kind,
                             StrView qualified, StrView path, Str *out) {
    if (signature.len) {
        str_append(out, SV_LIT("```octave\n"));
        str_append(out, signature);
        str_append(out, SV_LIT("\n```\n"));
    }
    if (help.len) {
        if (out->len) str_push(out, '\n');
        str_append(out, SV_LIT("```text\n"));
        str_append(out, help);
        str_append(out, SV_LIT("```\n"));
    }
    if (note.len) {
        if (out->len) str_push(out, '\n');
        str_push(out, '(');
        str_append(out, note);
        str_append(out, SV_LIT(")\n"));
    }
    const bool show_kind = kind.len && !sv_eq_cstr(kind, "function") && !sv_eq_cstr(kind, "script");
    if ((show_kind || path.len) && out->len) str_push(out, '\n');
    if (show_kind) {
        str_append(out, kind);
        if (qualified.len) {
            str_append(out, SV_LIT(" `"));
            str_append(out, qualified);
            str_push(out, '`');
        }
        if (path.len) str_append(out, SV_LIT(" -- "));
    }
    if (path.len) {
        str_push(out, '*');
        str_append(out, path);
        str_push(out, '*');
    }
}
