#include "octave_lsp_class.h"

#include "octave_lsp_help.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_syntax.h"

static StrView token_text(const OctaveLspOutlineInput *input, int tok) {
    return str_view(&input->tokens->items[tok].text);
}

static bool attr_set(const OctaveLspOutlineInput *input, const OctaveAstNode *block, const char *name) {
    for (size_t i = 0; i < block->kids.len; ++i) {
        const OctaveAstNode *attr = &input->nodes->items[block->kids.items[i]];
        if (attr->kind != OCTAVE_NODE_Attr || !attr->kids.len) continue;
        const int key = input->nodes->items[attr->kids.items[0]].tok;
        if (key < 0 || !sv_eq_cstr(token_text(input, key), name)) continue;
        const int value = attr->kids.len > 1 ? input->nodes->items[attr->kids.items[1]].tok : -1;
        return value < 0 || !sv_eq_cstr(token_text(input, value), "false");
    }
    return false;
}

static int node_line(const OctaveLspOutlineInput *input, const OctaveAstNode *node) {
    OctaveLspRange range;
    return octave_lsp_node_range(node, input->tokens, input->line_starts, input->line_count, &range) ? range.line : 0;
}

static void class_block(const OctaveLspOutlineInput *input, const OctaveAstNode *block, OctaveLspClassOutline *outline) {
    const StrView keyword = token_text(input, block->tok);
    const bool is_static = attr_set(input, block, "Static");
    const bool hidden = attr_set(input, block, "Hidden") || attr_set(input, block, "Access");
    for (size_t i = 0; i < block->kids.len; ++i) {
        const int index = block->kids.items[i];
        const OctaveAstNode *entry = &input->nodes->items[index];
        if (entry->kind == OCTAVE_NODE_Function && sv_eq_cstr(keyword, "methods")) {
            for (size_t j = 0; j < input->analysis->functions.len; ++j) {
                const OctaveLspFunction *function = &input->analysis->functions.items[j];
                if (function->node != index) continue;
                OctaveLspClassMethod method = {.line = node_line(input, entry), .is_static = is_static};
                str_set(&method.name, function->name);
                str_set(&method.signature, SV_LIT("function "));
                octave_lsp_function_signature(input->nodes, input->tokens, index, function->name, &method.signature);
                array_push(&outline->methods, method);
            }
        } else if (!hidden && entry->kind == OCTAVE_NODE_Property && entry->kids.len &&
                   sv_eq_cstr(keyword, "properties")) {
            const int tok = input->nodes->items[entry->kids.items[0]].tok;
            if (tok >= 0) strlist_push(&outline->properties, token_text(input, tok));
        }
    }
}

void octave_lsp_class_outline(const OctaveLspOutlineInput *input, OctaveLspClassOutline *outline) {
    *outline = (OctaveLspClassOutline){0};
    if (input->root < 0) return;
    for (size_t i = 0; i < input->nodes->len; ++i) {
        const OctaveAstNode *node = &input->nodes->items[i];
        if (node->kind != OCTAVE_NODE_Classdef) continue;
        if (node->name < 0 || input->nodes->items[node->name].tok < 0) return;
        outline->found = true;
        str_set(&outline->name, token_text(input, input->nodes->items[node->name].tok));
        outline->line = node_line(input, node);
        for (size_t j = 0; j < node->kids.len; ++j) {
            const OctaveAstNode *child = &input->nodes->items[node->kids.items[j]];
            if (child->kind == OCTAVE_NODE_Superclass && child->tok >= 0) {
                strlist_push(&outline->supers, token_text(input, child->tok));
            } else if (child->kind == OCTAVE_NODE_ClassBlock && child->tok >= 0) {
                class_block(input, child, outline);
            }
        }
        return;
    }
}

void octave_lsp_class_outline_free(OctaveLspClassOutline *outline) {
    for (size_t i = 0; i < outline->methods.len; ++i) {
        str_free(&outline->methods.items[i].name);
        str_free(&outline->methods.items[i].signature);
    }
    array_free(&outline->methods);
    strlist_free(&outline->properties);
    strlist_free(&outline->supers);
    str_free(&outline->name);
}

const OctaveLspClassMethod *octave_lsp_class_method(const OctaveLspClassOutline *outline, StrView name,
                                                      bool constructors) {
    if (!constructors && sv_eq(name, str_view(&outline->name))) return NULL;
    for (size_t i = 0; i < outline->methods.len; ++i) {
        const OctaveLspClassMethod *method = &outline->methods.items[i];
        if (sv_eq(name, str_view(&method->name))) return method;
    }
    return NULL;
}

static bool has_heading(StrView help, StrView heading) {
    StrView line;
    while (sv_split_next(&help, '\n', &line)) {
        size_t start = 0;
        while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) ++start;
        if (sv_starts_with(sv_tail(line, start), heading)) return true;
    }
    return false;
}

static void help_heading(Str *help, StrView heading) {
    if (help->len) str_push(help, '\n');
    str_append(help, heading);
}

void octave_lsp_class_help(const OctaveLspClassOutline *outline, const StrView *lines, size_t count, Str *help) {
    octave_lsp_function_help(lines, count, outline->line, true, help);
    const StrView written = str_view(help);
    const bool list_properties = outline->properties.len && !has_heading(written, SV_LIT("Properties"));
    const bool list_instance = !has_heading(written, SV_LIT("Methods"));
    const bool list_static = !has_heading(written, SV_LIT("Static methods"));
    if (list_properties) {
        help_heading(help, SV_LIT("Properties:\n"));
        for (size_t i = 0; i < outline->properties.len; ++i) {
            str_append(help, SV_LIT("  "));
            str_append(help, str_view(&outline->properties.items[i]));
            str_push(help, '\n');
        }
    }
    if (!list_instance && !list_static) return;
    Str instance = {0}, static_methods = {0};
    for (size_t i = 0; i < outline->methods.len; ++i) {
        const OctaveLspClassMethod *method = &outline->methods.items[i];
        if (sv_eq(str_view(&method->name), str_view(&outline->name))) continue;
        Str *buffer = method->is_static ? &static_methods : &instance;
        str_append(buffer, SV_LIT("  "));
        str_append(buffer, sv_tail(str_view(&method->signature), 9));
        str_push(buffer, '\n');
    }
    if (list_instance && instance.len) {
        help_heading(help, SV_LIT("Methods:\n"));
        str_append(help, str_view(&instance));
    }
    if (list_static && static_methods.len) {
        help_heading(help, SV_LIT("Static methods:\n"));
        str_append(help, str_view(&static_methods));
    }
    str_free(&static_methods);
    str_free(&instance);
}

void octave_lsp_class_signature(const OctaveLspClassOutline *outline, Str *out) {
    str_set(out, SV_LIT("classdef "));
    str_append(out, str_view(&outline->name));
    for (size_t i = 0; i < outline->supers.len; ++i) {
        str_append(out, i ? SV_LIT(" & ") : SV_LIT(" < "));
        str_append(out, str_view(&outline->supers.items[i]));
    }
}

static const OctaveLspClassOutline *class_on_path(const OctaveLspClassLookup *lookup, StrView name, Str *path) {
    StrView owner, leaf;
    if (octave_lsp_path_lookup(name, lookup->dirs, lookup->dir_count, path, &owner, &leaf) != OCTAVE_PATH_FILE)
        return NULL;
    const OctaveLspClassOutline *outline = lookup->load(str_view(path), lookup->context);
    if (!outline || !outline->found) return NULL;
    if (sv_eq(leaf, octave_lsp_basename(str_view(path))) || sv_eq(leaf, str_view(&outline->name))) return outline;
    return NULL;
}

bool octave_lsp_class_find(const OctaveLspClassLookup *lookup, StrView class_name, StrView member, int depth,
                            OctaveLspClassHit *hit) {
    if (depth > 8) return false;
    Str path = {0};
    const OctaveLspClassOutline *outline = class_on_path(lookup, class_name, &path);
    if (!outline) {
        str_free(&path);
        return false;
    }
    const OctaveLspClassMethod *method = octave_lsp_class_method(outline, member, false);
    bool property = false;
    if (!method) {
        for (size_t i = 0; i < outline->properties.len; ++i) {
            if (sv_eq(member, str_view(&outline->properties.items[i]))) {
                property = true;
                break;
            }
        }
    }
    if (property || method) {
        hit->path = path;
        str_set(&hit->qualified, class_name);
        str_push(&hit->qualified, '.');
        str_append(&hit->qualified, member);
        hit->property = property;
        if (method) {
            hit->line = method->line;
            hit->is_static = method->is_static;
            str_set(&hit->signature, str_view(&method->signature));
        } else {
            str_set(&hit->signature, SV_LIT("property "));
            str_append(&hit->signature, str_view(&hit->qualified));
        }
        return true;
    }
    str_free(&path);
    for (size_t i = 0; i < outline->supers.len; ++i)
        if (octave_lsp_class_find(lookup, str_view(&outline->supers.items[i]), member, depth + 1, hit)) return true;
    return false;
}

void octave_lsp_class_hit_free(OctaveLspClassHit *hit) {
    str_free(&hit->path);
    str_free(&hit->qualified);
    str_free(&hit->signature);
}

static void add_item(OctaveLspClassItems *items, StrMap *seen, StrView name, StrView signature,
                     bool is_static, bool property) {
    bool added;
    strmap_put(seen, name, &added);
    if (!added) return;
    OctaveLspClassItem item = {.is_static = is_static, .property = property};
    str_set(&item.name, name);
    str_set(&item.signature, signature);
    array_push(items, item);
}

void octave_lsp_class_members(const OctaveLspClassLookup *lookup, StrView class_name, OctaveLspClassItems *items) {
    StrList pending = {0};
    strlist_push(&pending, class_name);
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str path = {0};
    for (size_t i = 0; i < pending.len && i < 16; ++i) {
        const OctaveLspClassOutline *outline = class_on_path(lookup, str_view(&pending.items[i]), &path);
        if (!outline) continue;
        for (size_t j = 0; j < outline->methods.len; ++j) {
            const OctaveLspClassMethod *method = &outline->methods.items[j];
            const StrView name = str_view(&method->name);
            if (!sv_eq(name, str_view(&outline->name))) {
                add_item(items, &seen, name, str_view(&method->signature), method->is_static, false);
            }
        }
        for (size_t j = 0; j < outline->properties.len; ++j) {
            add_item(items, &seen, str_view(&outline->properties.items[j]), SV_LIT("property"), false, true);
        }
        for (size_t j = 0; j < outline->supers.len; ++j) strlist_push(&pending, str_view(&outline->supers.items[j]));
    }
    str_free(&path);
    strmap_free(&seen);
    strlist_free(&pending);
}

void octave_lsp_class_items_free(OctaveLspClassItems *items) {
    for (size_t i = 0; i < items->len; ++i) {
        str_free(&items->items[i].name);
        str_free(&items->items[i].signature);
    }
    array_free(items);
}
