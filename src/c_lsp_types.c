#include "c_lsp_types.h"

void c_lsp_types_init(CLspTypes *types) {
    strmap_init(&types->tags, sizeof(const CNode *));
    strmap_init(&types->aliases, sizeof(const CType *));
}

void c_lsp_types_free(CLspTypes *types) {
    strmap_free(&types->tags);
    strmap_free(&types->aliases);
}

static void register_tag(StrMap *tags, StrView keyword, const CNode *tag) {
    Str qualified = str_from(keyword);
    str_push(&qualified, ' ');
    str_append(&qualified, str_view(&tag->name));
    bool added;
    const CNode **slot = strmap_put(tags, str_view(&qualified), &added);
    if (added) *slot = tag;
    str_free(&qualified);
}

void c_lsp_register_tags(CLspTypes *types, const CNode *declaration,
                         void *context, CLspVisitEnumerator visit) {
    for (size_t i = 0; i < declaration->kids.len; ++i) {
        const CNode *tag = declaration->kids.items[i];
        if (tag->kind == C_AST_NODE_RecordDecl) {
            if (tag->name.len && tag->body.len) register_tag(&types->tags, str_view(&tag->str_value), tag);
            for (size_t j = 0; j < tag->body.len; ++j) {
                const CNode *field = tag->body.items[j];
                for (size_t k = 0; k < field->kids.len; ++k) {
                    const CNode *nested = field->kids.items[k];
                    if (nested->kind == C_AST_NODE_RecordDecl && nested->name.len && nested->body.len)
                        register_tag(&types->tags, str_view(&nested->str_value), nested);
                }
            }
        } else if (tag->kind == C_AST_NODE_EnumDecl) {
            if (tag->name.len) register_tag(&types->tags, SV_LIT("enum"), tag);
            for (size_t j = 0; j < tag->body.len; ++j) {
                const CNode *enumerator = tag->body.items[j];
                if (visit && enumerator->kind == C_AST_NODE_Enumerator && enumerator->name.len)
                    visit(context, tag, enumerator);
            }
        }
    }
}

const CNode *c_lsp_find_tag(const CLspTypes *types, StrView tag) {
    const CNode *const *node = strmap_get(&types->tags, tag);
    return node ? *node : NULL;
}

void c_lsp_register_typedef(CLspTypes *types, const CNode *declarator, bool overwrite) {
    bool added;
    const CType **slot = strmap_put(&types->aliases, str_view(&declarator->name), &added);
    if (added || overwrite) *slot = &declarator->type;
}

bool c_lsp_has_typedef(const CLspTypes *types, StrView name) {
    return strmap_has(&types->aliases, name);
}

static const CType *resolve(const CLspTypes *types, const CType *type, int *pointers, int *arrays) {
    *pointers = type->fields.pointers;
    *arrays = type->fields.array_dims;
    for (int hops = 0; hops < 8; ++hops) {
        StrView base = str_view(&type->base);
        const CType *const *next = strmap_get(&types->aliases, base);
        if (!next || sv_eq(str_view(&(*next)->base), base)) break;
        type = *next;
        *pointers += type->fields.pointers;
        *arrays += type->fields.array_dims;
    }
    return type;
}

void c_lsp_resolve_typedef(const CLspTypes *types, const CType *input, CType *out) {
    int pointers, arrays;
    const CType *type = resolve(types, input, &pointers, &arrays);
    out->fields = type->fields;
    out->fields.pointers = pointers;
    out->fields.array_dims = arrays;
    out->spelling = str_from(str_view(&type->spelling));
    out->base = str_from(str_view(&type->base));
}

const CNode *c_lsp_find_record(const CLspTypes *types, const CType *input) {
    int pointers, arrays;
    const CType *type = resolve(types, input, &pointers, &arrays);
    StrView base = str_view(&type->base);
    if (!type->fields.is_struct && !sv_starts_with(base, SV_LIT("struct ")) &&
        !sv_starts_with(base, SV_LIT("union "))) return NULL;
    return c_lsp_find_tag(types, base);
}

const CNode *c_lsp_find_field(const CNode *record, StrView name) {
    if (!record) return NULL;
    for (size_t i = 0; i < record->body.len; ++i) {
        const CNode *field = record->body.items[i];
        if (field->kind == C_AST_NODE_Field && sv_eq(str_view(&field->name), name)) return field;
    }
    return NULL;
}
