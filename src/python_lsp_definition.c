#include "python_lsp_definition.h"

#include "base/fs.h"
#include "python_node_queries.h"
#include "python_lsp_symbols.h"
#include "python_lsp_types.h"

static Str resolve_module(StrView directory, StrView module) {
    if (!directory.len || !module.len) return (Str){0};

    size_t dots = 0;
    while (dots < module.len && module.ptr[dots] == '.') {
        if (dots) {
            StrView filename;
            path_split_parent(directory, &directory, &filename);
        }
        ++dots;
    }

    Str path = str_from(directory);
    StrView rest = sv_tail(module, dots), part;
    while (sv_split_next(&rest, '.', &part)) {
        if (!part.len) continue;
        Str next = path_join(str_view(&path), part);
        str_free(&path);
        path = next;
    }

    size_t base_length = path.len;
    str_append(&path, SV_LIT(".py"));
    if (fs_exists(str_cstr(&path))) return path;
    Str package = path_join(sv_sub(str_view(&path), 0, base_length), SV_LIT("__init__.py"));
    str_free(&path);
    if (fs_exists(str_cstr(&package))) return package;
    str_free(&package);
    return (Str){0};
}

static int definition_line(const Str *path, StrView name) {
    if (!name.len) return 0;
    const size_t max_bytes = 4 * 1024 * 1024;
    uint64_t size;
    if (!fs_file_size(str_cstr(path), &size) || size > max_bytes) return 0;
    Str content = {0};
    if (!fs_read_file_limit(str_cstr(path), &content, max_bytes)) {
        str_free(&content);
        return 0;
    }

    ARRAY(StrView) lines = {0};
    StrView rest = str_view(&content), line;
    while (rest.len && sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    PythonLspSource source = {lines.items, lines.len};
    PythonParseResult parsed = python_parse(source.lines, source.count);
    PythonSymbols symbols = python_lsp_symbols(source, parsed.module);
    int result = 0;
    for (size_t i = 0; i < symbols.len; ++i) {
        const PythonSymbol *symbol = &symbols.items[i];
        if (symbol->parent < 0 && sv_eq(symbol->name, name)) {
            result = symbol->sel_line;
            break;
        }
    }

    python_lsp_symbols_free(&symbols);
    python_parse_result_free(&parsed);
    array_free(&lines);
    str_free(&content);
    return result;
}

PythonDefinition python_lsp_definition(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                       PythonPosition pos, StrView doc_dir, bool check_files) {
    PythonDefinition result = {0};
    if (python_cursor_in_text(parse->module, &parse->lex, pos)) return result;
    PythonNameHit hit = python_node_name_at(parse->module, (PyPos){pos.line, pos.col});
    if (!hit.found) return result;
    int scope = python_scope_at(&analysis->scopes, (PyPos){hit.pos.line, hit.pos.col});
    if (hit.is_attribute) {
        Str type = python_lsp_receiver_type(analysis, hit.owner, scope);
        const PythonClass *cls = python_class_named(&analysis->classes, str_view(&type));
        str_free(&type);
        if (!cls) return result;
        PythonInheritedMembers members = python_class_members(&analysis->classes, cls);
        for (size_t i = 0; i < members.len; ++i) {
            if (sv_eq(str_view(&members.items[i]->name), hit.name)) {
                result.found = true;
                result.pos = (PythonPosition){members.items[i]->pos.line, members.items[i]->pos.col};
                break;
            }
        }
        python_inherited_members_free(&members);
        return result;
    }

    int index = python_scope_resolve(&analysis->scopes, scope, hit.name, true);
    if (index < 0) return result;
    const PythonBinding *binding = &analysis->bindings.bound.items[index];
    result.found = true;
    result.pos = (PythonPosition){binding->pos.line, binding->pos.col};
    if (check_files && binding->node &&
        (binding->kind == PY_BIND_IMPORT || binding->kind == PY_BIND_IMPORT_FROM)) {
        result.path = resolve_module(doc_dir, str_view(&binding->import_module));
        if (result.path.len) {
            result.pos = (PythonPosition){definition_line(&result.path, str_view(&binding->import_symbol)), 0};
        }
    }
    return result;
}

void python_lsp_sibling_modules(StrView directory, StrView file_name,
                                PythonOfferModule offer, void *context) {
    if (!directory.len) return;
    Str path = str_from(directory);
    StrList entries = {0};
    bool listed = fs_list_dir_native_order(str_cstr(&path), &entries, SIZE_MAX);
    str_free(&path);
    if (listed) {
        for (size_t i = 0; i < entries.len; ++i) {
            StrView name = str_view(&entries.items[i]);
            if (!sv_eq(name, file_name) && sv_eq_cstr(path_extension(name), "py")) {
                offer(context, sv_sub(name, 0, name.len - 3), false);
                continue;
            }
            Str entry = path_join(directory, name);
            if (fs_is_dir(str_cstr(&entry))) {
                Str init = path_join(str_view(&entry), SV_LIT("__init__.py"));
                if (fs_exists(str_cstr(&init))) offer(context, name, true);
                str_free(&init);
            }
            str_free(&entry);
        }
    }
    strlist_free(&entries);
}
