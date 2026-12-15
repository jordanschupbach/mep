#include "vb_lsp_presentation.h"

#include <ctype.h>
#include <stdlib.h>

#include "vb_lsp_resolve.h"
#include "vb_lsp_xml.h"

Str vb_lsp_declaration_markdown(const VbDeclaration *decl) {
    Str out = str_from_cstr("```vb\n");
    str_append(&out, str_view(&decl->signature));
    str_append_cstr(&out, "\n```");
    if (decl->container.len && decl->kind != VB_DECL_NAMESPACE) {
        str_appendf(&out, "\n\n%s in `", vb_lsp_kind_word(decl->kind));
        str_append(&out, str_view(&decl->container));
        str_push(&out, '`');
    }
    Str doc = vb_lsp_doc_render(str_view(&decl->doc));
    if (doc.len) {
        str_append_cstr(&out, "\n\n");
        str_append(&out, str_view(&doc));
    }
    str_free(&doc);
    return out;
}

static bool lists_members(VbDeclKind kind) {
    return kind == VB_DECL_NAMESPACE || kind == VB_DECL_CLASS || kind == VB_DECL_STRUCTURE ||
           kind == VB_DECL_MODULE || kind == VB_DECL_INTERFACE || kind == VB_DECL_ENUM ||
           kind == VB_DECL_DELEGATE;
}

static bool mark_new(StrMap *seen, StrView key) {
    bool added;
    strmap_put(seen, key, &added);
    return added;
}

static Str lowercase(StrView text) {
    Str out = str_from(text);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

static void append_member_docs(Str *out, const VbLookupFile *const *files, size_t count, StrView container) {
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < count; i++) {
        const VbLookupFile *file = files[i];
        const VbDeclIndices *matches = vb_decl_index_find(&file->index, true, container);
        for (size_t j = 0; j < matches->len; j++) {
            const VbDeclaration *member = &file->declarations.items[matches->items[j]];
            StrView signature = str_view(&member->signature);
            if (!mark_new(&seen, signature)) continue;
            if (strmap_len(&seen) == 1) str_append_cstr(out, "\n\n**Members**\n");
            str_append_cstr(out, "\n- `");
            str_append(out, signature);
            str_push(out, '`');
            Str summary = vb_lsp_doc_first_sentence(str_view(&member->doc));
            if (summary.len) {
                str_append_cstr(out, ": ");
                str_append(out, str_view(&summary));
            }
            str_free(&summary);
        }
    }
    strmap_free(&seen);
}

typedef ARRAY(const VbDeclaration *) DocHits;

Str vb_lsp_doc_for(const VbLookupFile *const *files, size_t count, StrView name) {
    name = sv_trim(name);
    if (vb_lex_iequals(sv_sub(name, 0, 7), SV_LIT("Global."))) name = sv_tail(name, 7);
    name = sv_sub(name, 0, sv_find_char(name, '(', 0));
    Str out = STR_INIT;
    if (!name.len) return out;
    size_t dot = sv_rfind_char(name, '.');
    StrView simple = dot == SV_NPOS ? name : sv_tail(name, dot + 1);

    StrMap seen;
    strmap_init(&seen, 1);
    DocHits hits = ARRAY_INIT;
    for (size_t i = 0; i < count; i++) {
        const VbLookupFile *file = files[i];
        const VbDeclIndices *matches = vb_decl_index_find(&file->index, false, simple);
        for (size_t j = 0; j < matches->len; j++) {
            const VbDeclaration *d = &file->declarations.items[matches->items[j]];
            if (!vb_lookup_qualified_suffix(str_view(&d->qualified), name)) continue;
            Str key = lowercase(str_view(&d->qualified));
            str_push(&key, '\n');
            str_append(&key, str_view(&d->signature));
            if (mark_new(&seen, str_view(&key))) array_push(&hits, d);
            str_free(&key);
        }
    }
    strmap_free(&seen);
    StrMap listed;
    strmap_init(&listed, 1);
    size_t shown = 0;
    // Types and namespaces precede other declarations. Preserve search order within each group.
    for (int group = 0; group < 2; group++) {
        for (size_t i = 0; i < hits.len && shown < 20; i++) {
            const VbDeclaration *d = hits.items[i];
            if (lists_members(d->kind) != (group == 0)) continue;
            if (d->kind == VB_DECL_NAMESPACE) {
                Str key = lowercase(str_view(&d->qualified));
                bool first = mark_new(&listed, str_view(&key));
                str_free(&key);
                if (!first) continue;
            }
            if (shown++) str_append_cstr(&out, "\n\n---\n\n");
            str_append_cstr(&out, "## ");
            str_append(&out, str_view(&d->qualified));
            str_append_cstr(&out, "\n\n");
            Str markdown = vb_lsp_declaration_markdown(d);
            str_append(&out, str_view(&markdown));
            str_free(&markdown);
            if (lists_members(d->kind)) append_member_docs(&out, files, count, str_view(&d->qualified));
        }
    }
    strmap_free(&listed);
    array_free(&hits);
    return out;
}

int vb_lsp_symbol_kind(VbDeclKind kind) {
    static const int kinds[] = {
        [VB_DECL_NAMESPACE] = 3, [VB_DECL_CLASS] = 5, [VB_DECL_STRUCTURE] = 23, [VB_DECL_MODULE] = 2,
        [VB_DECL_INTERFACE] = 11, [VB_DECL_ENUM] = 10, [VB_DECL_ENUM_MEMBER] = 22, [VB_DECL_SUB] = 6,
        [VB_DECL_FUNCTION] = 6, [VB_DECL_DECLARE] = 6, [VB_DECL_OPERATOR] = 25, [VB_DECL_CONSTRUCTOR] = 9,
        [VB_DECL_PROPERTY] = 7, [VB_DECL_FIELD] = 8, [VB_DECL_CONST] = 14, [VB_DECL_EVENT] = 24,
        [VB_DECL_DELEGATE] = 5
    };
    return (size_t)kind < sizeof(kinds) / sizeof(kinds[0]) ? kinds[kind] : 13;
}
