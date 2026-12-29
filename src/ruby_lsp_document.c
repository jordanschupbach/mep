#include "ruby_lsp_document.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "ruby_lsp_cache.h"
#include "ruby_lsp_cursor.h"
#include "ruby_lsp_navigation.h"
#include "ruby_lsp_paths.h"
#include "ruby_lsp_vocab.h"

#include <stdlib.h>

typedef struct {
    AtomicInt refs;
    Str path, source;
    TSTree *tree;
    RubyDefinitions definitions;
    ARRAY(RubyRequireView) requirements;
    ARRAY(YardDoc *) docs;
    StrList load_paths;
} RubyFile;

typedef ARRAY(RubyFile *) RubyFiles;
typedef ARRAY(StrView) Views;

struct RubyNativeDocument {
    RubyFile *file;
    RubyFiles files;
    RubyWorld *world;
    Views lines, extra;
};

static RubyFile *file_new(StrView path, Str source) {
    RubyFile *file = xcalloc(1, sizeof(*file));
    atomic_int_store(&file->refs, 1);
    file->path = str_from(path);
    file->source = source;
    StrView text = str_view(&file->source);
    file->tree = ruby_lsp_parse_tree(text);
    if (!file->tree) return file;
    TSNode root = ts_tree_root_node(file->tree);
    RubySource rows = ruby_source_init(text, root);
    file->definitions = ruby_source_definitions(text, root);
    for (size_t i = 0; i < file->definitions.len; ++i) {
        RubySourceDefinition *def = file->definitions.items[i];
        YardDoc *doc = def->documented ? ruby_source_doc_above(&rows, ts_node_start_point(def->node).row) : NULL;
        array_push(&file->docs, doc);
    }
    RubyDependencies dependencies = ruby_source_dependencies(text, root);
    for (size_t i = 0; i < dependencies.required_files.len; ++i) {
        const RubySourceRequire *item = &dependencies.required_files.items[i];
        RubyRequireView view = {item->name, ruby_navigation_range(item->location), item->relative, item->conditional};
        array_push(&file->requirements, view);
    }
    for (size_t i = 0; i < dependencies.load_paths.len; ++i) {
        Str dir = ruby_path_expression(text, path, dependencies.load_paths.items[i]);
        if (dir.len) array_push(&file->load_paths, dir);
        else str_free(&dir);
    }
    StrList cmd = ruby_source_cmd_paths(&rows);
    for (size_t i = 0; i < cmd.len; ++i) strlist_push(&file->load_paths, str_view(&cmd.items[i]));
    strlist_free(&cmd);
    ruby_path_normalize_directives(&file->load_paths, path);
    ruby_source_dependencies_free(&dependencies);
    ruby_source_free(&rows);
    return file;
}

static void file_release(void *handle) {
    RubyFile *file = handle;
    if (atomic_int_add(&file->refs, -1) != 1) return;
    for (size_t i = 0; i < file->docs.len; ++i) ruby_yard_free(file->docs.items[i]);
    array_free(&file->docs);
    ruby_source_definitions_free(&file->definitions);
    array_free(&file->requirements);
    strlist_free(&file->load_paths);
    if (file->tree) ts_tree_delete(file->tree);
    str_free(&file->source);
    str_free(&file->path);
    free(file);
}

static void *cached_file_create(StrView source, StrView path) { return file_new(path, str_from(source)); }

static void cached_file_retain(void *out, const void *handle) {
    RubyFile *file = (RubyFile *)handle;
    atomic_int_add(&file->refs, 1);
    *(RubyFile **)out = file;
}

static void append_views(Views *views, const StrList *strings) {
    for (size_t i = 0; i < strings->len; ++i) array_push(views, str_view(&strings->items[i]));
}

typedef ARRAY(RubyParamView) ParamViews;

static ParamViews parameter_views(const RubyParams *params) {
    ParamViews views = {0};
    for (size_t i = 0; i < params->len; ++i) {
        const RubyParam *param = &params->items[i];
        RubyParamView view = {param->kind, str_view(&param->name), str_view(&param->def)};
        array_push(&views, view);
    }
    return views;
}

static bool add_file(RubyNativeDocument *doc, RubyFile *file) {
    StrView path = str_view(&file->path);
    if (!ruby_world_add_file(doc->world, path)) return false;
    array_push(&doc->files, file);
    for (size_t i = 0; i < file->definitions.len; ++i) {
        const RubySourceDefinition *def = file->definitions.items[i];
        const YardDoc *yard = file->docs.items[i];
        Views nesting = {0}, includes = {0}, extends = {0};
        append_views(&nesting, &def->nesting);
        append_views(&includes, &def->includes);
        append_views(&extends, &def->extends);
        ParamViews params = parameter_views(&def->params);
        TSPoint start = ts_node_start_point(def->node);
        RubySourceRange selection = ruby_navigation_range(def->selection);
        bool annotated = yard && yard->returns.len;
        RubyWorldSymbol symbol = {
            .name = str_view(&def->name), .owner = str_view(&def->owner), .fqn = str_view(&def->fqn),
            .superclass = str_view(&def->superclass), .attr = sv_from_cstr(def->attr),
            .nesting = nesting.items, .includes = includes.items, .extends = extends.items,
            .nesting_count = nesting.len, .include_count = includes.len, .extend_count = extends.len,
            .kind = def->kind, .singleton = def->singleton, .definition = def,
            .return_annotation = ruby_infer_return_annotation(yard, (StrView){0}),
            .constant_annotation = annotated ? str_view(&yard->returns.items[0].types) : (StrView){0},
            .has_constant_annotation = annotated, .doc = yard, .file = file,
            .line = start.row, .column = start.column,
            .selection_line = (uint32_t)selection.line, .selection_column = (uint32_t)selection.col,
            .selection = selection, .params = params.items, .param_count = params.len, .path = path,
            .value = str_view(&def->value), .alias_of = str_view(&def->alias_of),
            .visibility = sv_from_cstr(def->visibility),
        };
        ruby_world_add_symbol(doc->world, &symbol);
        array_free(&params);
        array_free(&extends);
        array_free(&includes);
        array_free(&nesting);
    }
    return true;
}

static RubyBuiltins builtins;
static Once builtin_once = ONCE_INIT;
static void free_builtins(void) { ruby_lsp_builtins_free(&builtins); }
static void init_builtins(void) {
    builtins = ruby_lsp_build_builtins();
    atexit(free_builtins);
}

static void add_builtins(RubyWorld *world) {
    once_run(&builtin_once, init_builtins);
    ruby_world_add_file(world, SV_LIT("<builtin>"));
    static const RubyDefinitionKind kinds[] = {RUBY_DEF_CLASS, RUBY_DEF_MODULE, RUBY_DEF_CONSTANT, RUBY_DEF_METHOD};
    for (size_t i = 0; i < builtins.len; ++i) {
        const RubyBuiltin *def = &builtins.items[i];
        Views includes = {0};
        append_views(&includes, &def->includes);
        ParamViews params = parameter_views(&def->params);
        bool annotated = def->doc && def->doc->returns.len;
        RubyWorldSymbol symbol = {
            .name = def->name, .owner = def->owner, .fqn = str_view(&def->fqn), .superclass = def->superclass,
            .includes = includes.items, .include_count = includes.len, .kind = kinds[def->kind],
            .singleton = def->singleton, .builtin = true, .builtin_file = true, .definition = def,
            .return_annotation = ruby_infer_return_annotation(def->doc, def->return_type),
            .constant_annotation = annotated ? str_view(&def->doc->returns.items[0].types) : def->return_type,
            .has_constant_annotation = annotated || def->return_type.len > 0,
            .doc = def->doc, .params = params.items, .param_count = params.len, .path = SV_LIT("<builtin>"),
            .declared_return = def->return_type,
        };
        ruby_world_add_symbol(world, &symbol);
        array_free(&params);
        array_free(&includes);
    }
}

static bool contains_view(const Views *views, StrView entry) {
    for (size_t i = 0; i < views->len; ++i) if (sv_eq(views->items[i], entry)) return true;
    return false;
}

static void add_dependencies(RubyNativeDocument *doc) {
    static const RubyIndexCacheOps cache = {cached_file_create, cached_file_retain, file_release};
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    StrView current = str_view(&doc->file->path);
    if (current.len) strmap_put(&seen, current, NULL);
    for (size_t i = 0; i < doc->files.len && doc->files.len + 1 < 400; ++i) {
        const RubyFile *file = doc->files.items[i];
        Views extra = {0};
        for (size_t j = 0; j < doc->extra.len; ++j) array_push(&extra, doc->extra.items[j]);
        for (size_t j = 0; j < file->load_paths.len; ++j) {
            StrView path = str_view(&file->load_paths.items[j]);
            if (!contains_view(&extra, path)) array_push(&extra, path);
        }
        StrView from = str_view(&file->path);
        for (size_t j = 0; j < file->requirements.len; ++j) {
            const RubyRequireView *requirement = &file->requirements.items[j];
            StrList roots = {0};
            if (!requirement->relative && !path_is_absolute(requirement->name) &&
                !sv_starts_with(requirement->name, SV_LIT("./")) && !sv_starts_with(requirement->name, SV_LIT("../"))) {
                roots = ruby_index_load_paths(from, extra.items, extra.len);
            }
            Str path = ruby_lsp_resolve_require(requirement->name, requirement->relative, from, &roots);
            strlist_free(&roots);
            if (path.len) {
                bool fresh;
                strmap_put(&seen, str_view(&path), &fresh);
                if (fresh) {
                    RubyFile *dependency = NULL;
                    ruby_index_cached_file(str_cstr(&path), &cache, &dependency);
                    if (dependency && !add_file(doc, dependency)) file_release(dependency);
                }
            }
            str_free(&path);
        }
        array_free(&extra);
    }
    strmap_free(&seen);
}

RubyNativeDocument *ruby_lsp_document_new(const StrView *lines, size_t count, StrView path) {
    RubyNativeDocument *doc = xcalloc(1, sizeof(*doc));
    Str source = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    doc->file = file_new(path, source);
    StrView text = str_view(&doc->file->source);
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        array_push(&doc->lines, sv_sub(text, offset, lines[i].len));
        offset += lines[i].len + 1;
    }
    if (!count) array_push(&doc->lines, text);
    append_views(&doc->extra, &doc->file->load_paths);
    doc->world = ruby_world_new();
    add_builtins(doc->world);
    add_file(doc, doc->file);
    add_dependencies(doc);
    return doc;
}

void ruby_lsp_document_free(RubyNativeDocument *doc) {
    if (!doc) return;
    ruby_world_free(doc->world);
    if (!doc->files.len) file_release(doc->file);
    for (size_t i = 0; i < doc->files.len; ++i) file_release(doc->files.items[i]);
    array_free(&doc->files);
    array_free(&doc->lines);
    array_free(&doc->extra);
    free(doc);
}

RubyInferOps ruby_document_infer(const RubyNativeDocument *doc) {
    RubyInferOps ops = {.file = doc->file, .world = doc->world, .source = str_view(&doc->file->source)};
    if (doc->file->tree) ops.root = ts_tree_root_node(doc->file->tree);
    return ops;
}

StrView ruby_document_path(const RubyNativeDocument *doc) { return str_view(&doc->file->path); }

const StrView *ruby_document_lines(const RubyNativeDocument *doc, size_t *count) {
    *count = doc->lines.len;
    return doc->lines.items;
}

uint32_t ruby_document_offset(const RubyNativeDocument *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->lines.len) return (uint32_t)doc->file->source.len;
    StrView text = doc->lines.items[line];
    size_t column = col < 0 ? 0 : (size_t)col > text.len ? text.len : (size_t)col;
    return (uint32_t)((size_t)(text.ptr - str_cstr(&doc->file->source)) + column);
}

RubyTarget ruby_document_target(const RubyNativeDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    return ruby_lsp_target(&native, ruby_document_offset(doc, line, col), ruby_document_path(doc),
                           doc->extra.items, doc->extra.len, doc->file->requirements.items, doc->file->requirements.len);
}

RubySourceDiagnostics ruby_document_diagnostics(const RubyNativeDocument *doc) {
    RubyInferOps native = ruby_document_infer(doc);
    return ruby_lsp_diagnose(native.root, native.source, doc->lines.items, doc->lines.len, ruby_document_path(doc),
                             doc->file->requirements.items, doc->file->requirements.len);
}

RubyOutline ruby_document_outline(const RubyNativeDocument *doc) {
    ARRAY(RubyOutlineDefinition) views = {0};
    StrList signatures = {0};
    for (size_t i = 0; i < doc->file->definitions.len; ++i) {
        const RubySourceDefinition *def = doc->file->definitions.items[i];
        Str signature = {0};
        if (def->kind == RUBY_DEF_METHOD) {
            ParamViews params = parameter_views(&def->params);
            signature = ruby_lsp_signature((StrView){0}, params.items, params.len);
            array_free(&params);
        }
        array_push(&signatures, signature);
        RubyOutlineDefinition view = {
            str_view(&def->name), str_view(&def->owner), str_view(&def->superclass), str_view(&def->alias_of),
            sv_from_cstr(def->attr), str_view(&def->value), str_view(&signature),
            ruby_navigation_range(def->node), ruby_navigation_range(def->selection), def->kind, def->singleton,
        };
        array_push(&views, view);
    }
    RubyOutline result = ruby_lsp_outline(views.items, views.len);
    array_free(&views);
    strlist_free(&signatures);
    return result;
}

RubySuggestions ruby_document_completions(const RubyNativeDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->lines.len) return (RubySuggestions){0};
    StrView current = doc->lines.items[line];
    size_t cursor = col < 0 ? 0 : (size_t)col > current.len ? current.len : (size_t)col;
    RubyInferOps native = ruby_document_infer(doc);
    RubyNativeDocument *repaired = NULL;
    if (!ts_node_is_null(native.root) && ts_node_has_error(native.root)) {
        Views lines = {0};
        for (size_t i = 0; i < doc->lines.len; ++i) array_push(&lines, doc->lines.items[i]);
        Str row = str_from(current);
        size_t start = ruby_completion_repair_start(current, cursor);
        for (size_t i = start; i < cursor; ++i) row.ptr[i] = ' ';
        lines.items[line] = str_view(&row);
        repaired = ruby_lsp_document_new(lines.items, lines.len, ruby_document_path(doc));
        str_free(&row);
        array_free(&lines);
        doc = repaired;
        native = ruby_document_infer(doc);
    }
    RubySuggestions result = ruby_lsp_suggest(&native, current, cursor, ruby_document_offset(doc, line, (int)cursor),
                                              ruby_document_path(doc), doc->extra.items, doc->extra.len);
    ruby_lsp_document_free(repaired);
    return result;
}
