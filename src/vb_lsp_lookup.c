#include "vb_lsp_lookup.h"

#include <ctype.h>
#include <stdlib.h>

VbLookupFile vb_lookup_file_create(const VbLspSource *source) {
    VbLookupFile file = {0};
    vb_decl_index_init(&file.index);
    file.declarations = vb_lsp_extract_declarations(source);
    for (size_t i = 0; i < file.declarations.len; i++) {
        const VbDeclaration *decl = &file.declarations.items[i];
        vb_decl_index_add(&file.index, str_view(&decl->name), str_view(&decl->container), (int)i);
    }
    return file;
}

void vb_lookup_file_free(VbLookupFile *file) {
    str_free(&file->path);
    vb_decl_index_free(&file->index);
    vb_lsp_declarations_free(&file->declarations);
}

static StrView bare_type(StrView type) {
    while (type.len && isspace((unsigned char)type.ptr[0])) {
        type.ptr++;
        type.len--;
    }
    while (type.len && isspace((unsigned char)type.ptr[type.len - 1])) type.len--;
    if (vb_lex_iequals(sv_sub(type, 0, 7), SV_LIT("Global."))) type = sv_tail(type, 7);
    type = sv_sub(type, 0, sv_find_char(type, '(', 0));
    while (type.len && (type.ptr[type.len - 1] == '?' || type.ptr[type.len - 1] == ' ')) type.len--;
    return type;
}

bool vb_lookup_qualified_suffix(StrView qualified, StrView name) {
    if (!name.len || qualified.len < name.len) return false;
    size_t start = qualified.len - name.len;
    return (!start || qualified.ptr[start - 1] == '.') && vb_lex_iequals(sv_tail(qualified, start), name);
}

static bool is_type(VbDeclKind kind) {
    return kind == VB_DECL_CLASS || kind == VB_DECL_STRUCTURE || kind == VB_DECL_MODULE ||
           kind == VB_DECL_INTERFACE || kind == VB_DECL_ENUM || kind == VB_DECL_DELEGATE;
}

VbLookupRef vb_lookup_type(const VbLookupFile *const *files, size_t count, StrView type) {
    VbLookupRef fallback = {0, -1};
    StrView bare = bare_type(type);
    if (!bare.len) return fallback;
    size_t dot = sv_rfind_char(bare, '.');
    StrView simple = dot == SV_NPOS ? bare : sv_tail(bare, dot + 1);
    for (size_t i = 0; i < count; i++) {
        const VbLookupFile *file = files[i];
        const VbDeclIndices *matches = vb_decl_index_find(&file->index, false, simple);
        for (size_t j = 0; j < matches->len; j++) {
            int index = matches->items[j];
            const VbDeclaration *decl = &file->declarations.items[index];
            if (!is_type(decl->kind)) continue;
            VbLookupRef ref = {i, index};
            if (vb_lookup_qualified_suffix(str_view(&decl->qualified), bare)) return ref;
            if (fallback.index < 0) fallback = ref;
        }
    }
    return fallback;
}

static void collect_members(const VbLookupFile *const *files, size_t count, VbLookupRef type,
                            int depth, VbLookupRefs *out) {
    if (type.index < 0 || depth > 6) return;
    const VbDeclaration *decl = &files[type.file]->declarations.items[type.index];
    for (size_t i = 0; i < count; i++) {
        const VbDeclIndices *matches = vb_decl_index_find(&files[i]->index, true, str_view(&decl->qualified));
        for (size_t j = 0; j < matches->len; j++) {
            int index = matches->items[j];
            if (depth && files[i]->declarations.items[index].kind == VB_DECL_CONSTRUCTOR) continue;
            VbLookupRef ref = {i, index};
            array_push(out, ref);
        }
    }
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < decl->bases.len; i++) {
        VbLookupRef base = vb_lookup_type(files, count, str_view(&decl->bases.items[i]));
        if (base.index < 0 || (base.file == type.file && base.index == type.index)) continue;
        const VbDeclaration *parent = &files[base.file]->declarations.items[base.index];
        bool added;
        strmap_put(&seen, str_view(&parent->qualified), &added);
        if (added) collect_members(files, count, base, depth + 1, out);
    }
    strmap_free(&seen);
}

VbLookupRefs vb_lookup_members(const VbLookupFile *const *files, size_t count, VbLookupRef type) {
    VbLookupRefs out = ARRAY_INIT;
    if (type.file < count && type.index >= 0 && (size_t)type.index < files[type.file]->declarations.len)
        collect_members(files, count, type, 0, &out);
    return out;
}
