#include "crystal_lsp_project.h"

#include "crystal_lsp_walk.h"
#include "crystal_lsp_references.h"

static StrView own_text(StrView input) {
    if (!input.len) return SV_LIT("");
    Str copy = str_from(input);
    return sv_make(str_take(&copy), input.len);
}

static void free_text(StrView text) {
    if (text.len) free((void*)text.ptr);
}

static void free_definition(CrystalProjectDefinition* def) {
    free_text(def->kind);
    free_text(def->owner);
    free_text(def->name);
    free_text(def->signature);
    free_text(def->doc);
    free_text(def->ret);
    free_text(def->superclass);
    free_text(def->path);
    strlist_free(&def->includes);
}

static void add_definition(CrystalProjectDefinitions* definitions, CrystalProjectDefinition input,
                           const StrList* includes) {
    CrystalProjectDefinition row = {
        own_text(input.kind), own_text(input.owner), own_text(input.name), own_text(input.signature),
        own_text(input.doc), own_text(input.ret), own_text(input.superclass), own_text(input.path),
        input.class_method, input.range, STRLIST_INIT,
    };
    if (includes) {
        for (size_t i = 0; i < includes->len; ++i) strlist_push(&row.includes, str_view(&includes->items[i]));
    }
    array_push(definitions, row);
}

static void remove_path(CrystalProjectDefinitions* definitions, StrView path) {
    size_t kept = 0;
    for (size_t i = 0; i < definitions->len; ++i) {
        CrystalProjectDefinition* def = &definitions->items[i];
        if (sv_eq(def->path, path)) free_definition(def);
        else definitions->items[kept++] = *def;
    }
    definitions->len = kept;
}

void crystal_lsp_project_free(CrystalProjectDefinitions* definitions) {
    for (size_t i = 0; i < definitions->len; ++i) free_definition(&definitions->items[i]);
    array_free(definitions);
}

static void collect_includes(StrMap* includes, const void* node, StrView owner, const CrystalProjectIncludeOps* ops) {
    if (!node) return;
    const CrystalProjectNode view = ops->read(node);
    switch (view.kind) {
    case CRYSTAL_NODE_Include:
        if (view.name) {
            Str type = {0};
            ops->render(&type, view.name);
            StrList* list = strmap_put(includes, owner, NULL);
            strlist_push(list, str_view(&type));
            str_free(&type);
        }
        return;
    case CRYSTAL_NODE_Expressions:
        for (size_t i = 0; i < view.statements; ++i) {
            collect_includes(includes, ops->statement(node, i), owner, ops);
        }
        return;
    case CRYSTAL_NODE_ClassDef: case CRYSTAL_NODE_ModuleDef: {
        Str type = {0};
        Str qualified = {0};
        ops->render(&type, view.name);
        crystal_lsp_qualified_name(&qualified, owner, str_view(&type), false);
        collect_includes(includes, view.child, str_view(&qualified), ops);
        str_free(&qualified);
        str_free(&type);
        return;
    }
    case CRYSTAL_NODE_VisibilityModifier:
        collect_includes(includes, view.child, owner, ops);
        return;
    default: return;
    }
}

static const StrList* find_includes(const StrMap* includes, StrView owner, StrView name) {
    Str qualified = {0};
    crystal_lsp_qualified_name(&qualified, owner, name, false);
    const StrList* result = strmap_get(includes, str_view(&qualified));
    str_free(&qualified);
    return result;
}

static void free_includes(StrMap* includes) {
    const size_t count = strmap_len(includes);
    for (size_t i = 0; i < count; ++i) strlist_free(strmap_value_at(includes, i));
    strmap_free(includes);
}

void crystal_lsp_project_index(CrystalProjectDefinitions* definitions, StrView path, const void* root,
                               const CrystalProjectIncludeOps* ops, size_t count,
                               CrystalProjectDefinitionRead read, const void* context) {
    StrMap includes;
    strmap_init(&includes, sizeof(StrList));
    collect_includes(&includes, root, SV_LIT(""), ops);
    CrystalProjectDefinitions indexed = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        CrystalProjectDefinition def = read(context, i);
        const StrList* inherited = crystal_lsp_type_kind(def.kind) ? find_includes(&includes, def.owner, def.name) : NULL;
        if (sv_eq_cstr(def.kind, "member")) def.kind = SV_LIT("const");
        def.path = path;
        add_definition(&indexed, def, inherited);
    }
    free_includes(&includes);

    Str key = str_from(path);
    remove_path(definitions, str_view(&key));
    str_free(&key);
    for (size_t i = 0; i < indexed.len; ++i) array_push(definitions, indexed.items[i]);
    array_free(&indexed);
}
