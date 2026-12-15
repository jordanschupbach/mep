#include "python_lsp_completion.h"

#include "python_lsp_definition.h"
#include "python_lsp_text.h"
#include "python_lsp_vocab.h"
#include "python_node_queries.h"

static void set_package(PythonCompletionContext *context, StrView head, size_t start) {
    size_t comma = sv_rfind_char(head, ',');
    if (comma != SV_NPOS && comma >= start) start = comma + 1;
    while (start < head.len && head.ptr[start] == ' ') ++start;
    StrView path = sv_tail(head, start);
    if (context->prefix.len <= path.len) path.len -= context->prefix.len;
    if (sv_find_char(path, ' ', 0) != SV_NPOS) {
        context->import_alias = true;
        return;
    }
    if (path.len && path.ptr[path.len - 1] == '.') --path.len;
    context->import_package = path;
}

PythonCompletionContext python_lsp_completion_context(PythonLspSource source, const PyNode *module,
                                                       const PythonScopes *scopes, PythonPosition pos) {
    PythonCompletionContext context = {0};
    if (pos.line < 0 || (size_t)pos.line >= source.count) return context;

    StrView text = source.lines[pos.line];
    size_t limit = pos.col > 0 ? (size_t)pos.col : 0;
    if (limit > text.len) limit = text.len;
    size_t start = limit;
    while (start && python_is_ident_char((unsigned char)text.ptr[start - 1])) --start;
    context.prefix = sv_sub(text, start, limit - start);
    context.replace_start = (int)start;
    context.replace_end = (int)limit;
    context.scope = python_scope_at(scopes, (PyPos){pos.line, pos.col});
    context.after_dot = start && text.ptr[start - 1] == '.';
    if (context.after_dot) {
        PythonNameHit hit = python_node_name_at(module, (PyPos){pos.line, (int)start});
        context.receiver = hit.found && hit.is_attribute
                               ? hit.owner
                               : python_node_receiver_at_dot(module, (PyPos){pos.line, (int)start - 1});
    }

    size_t indent = 0;
    while (indent < limit && (text.ptr[indent] == ' ' || text.ptr[indent] == '\t')) ++indent;
    StrView head = sv_sub(text, indent, limit - indent);
    size_t word_length = 0;
    while (word_length < head.len && python_is_ident_char((unsigned char)head.ptr[word_length])) ++word_length;
    StrView first = sv_sub(head, 0, word_length);
    if (sv_eq_cstr(first, "import")) {
        context.import_module = true;
        set_package(&context, head, 6);
    } else if (sv_eq_cstr(first, "from")) {
        size_t import_at = sv_find(head, SV_LIT(" import "), 0);
        if (import_at == SV_NPOS) {
            context.import_module = true;
            set_package(&context, head, 4);
        } else {
            context.from_import = true;
            size_t module_start = 4;
            while (module_start < head.len && head.ptr[module_start] == ' ') ++module_start;
            context.from_module = sv_sub(head, module_start,
                                         import_at >= module_start ? import_at - module_start : SV_NPOS);
        }
    } else if (sv_eq_cstr(first, "raise") || sv_eq_cstr(first, "except")) {
        context.after_raise = true;
    } else if (sv_eq_cstr(first, "def")) {
        // A partial declaration may already have opened a function scope.
        int enclosing = context.scope;
        const PythonScope *own = &scopes->items[enclosing];
        if (own->kind == PY_SCOPE_FUNCTION && own->node && own->node->start.line == pos.line) {
            enclosing = own->parent < 0 ? 0 : own->parent;
        }
        context.def_in_class = scopes->items[enclosing].kind == PY_SCOPE_CLASS;
    } else {
        context.decorator = head.len && head.ptr[0] == '@';
    }
    return context;
}

enum {
    KIND_TEXT = 1, KIND_METHOD = 2, KIND_FUNCTION = 3, KIND_FIELD = 5, KIND_VARIABLE = 6,
    KIND_CLASS = 7, KIND_MODULE = 9, KIND_PROPERTY = 10, KIND_KEYWORD = 14, KIND_CONSTANT = 21,
    KIND_TYPE_PARAMETER = 25,
};

typedef struct {
    PythonCompletionContext cursor;
    PythonCompletions items;
} CompletionList;

static void offer(CompletionList *list, StrView name, int kind, StrView detail, StrView doc, bool append_detail) {
    if (!sv_starts_with(name, list->cursor.prefix)) return;
    for (size_t i = 0; i < list->items.len; ++i) {
        if (sv_eq(str_view(&list->items.items[i].label), name)) return;
    }
    PythonCompletion item = {
        .label = str_from(name), .insert_text = str_from(name), .detail = str_from(detail),
        .documentation = str_from(doc), .kind = kind, .replace_start = list->cursor.replace_start,
        .replace_end = list->cursor.replace_end,
    };
    if (append_detail) str_append(&item.insert_text, detail);
    array_push(&list->items, item);
}

static void offer_vocab(CompletionList *list, PythonLspVocab vocab, int kind, const char *override_detail,
                        bool append_detail) {
    for (size_t i = 0; i < vocab.len; ++i) {
        const PythonLspVocabEntry *entry = &vocab.items[i];
        int entry_kind = kind ? kind : (entry->detail[0] == '(' ? KIND_FUNCTION : KIND_CONSTANT);
        offer(list, sv_from_cstr(entry->name), entry_kind,
              sv_from_cstr(override_detail ? override_detail : entry->detail), sv_from_cstr(entry->doc),
              append_detail);
    }
}

static int binding_kind(PythonBindKind kind) {
    switch (kind) {
    case PY_BIND_FUNCTION: return KIND_FUNCTION;
    case PY_BIND_CLASS: return KIND_CLASS;
    case PY_BIND_IMPORT:
    case PY_BIND_IMPORT_FROM: return KIND_MODULE;
    case PY_BIND_TYPE_ALIAS: return KIND_TYPE_PARAMETER;
    default: return KIND_VARIABLE;
    }
}

static void offer_scope(CompletionList *list, const PythonLspAnalysis *analysis) {
    PythonBindingIndices visible = python_scope_visible(&analysis->scopes, list->cursor.scope);
    for (size_t i = 0; i < visible.len; ++i) {
        const PythonBinding *binding = &analysis->bindings.bound.items[visible.items[i]];
        Str summary = python_lsp_doc_summary(str_view(&binding->doc), 220);
        offer(list, str_view(&binding->name), binding_kind(binding->kind), str_view(&binding->detail),
              str_view(&summary), false);
        str_free(&summary);
    }
    python_binding_indices_free(&visible);
}

static void external_offer(void *context, StrView name, int kind, StrView detail, StrView doc) {
    CompletionList *list = context;
    if (name.len && name.ptr[0] == '_' &&
        !(list->cursor.prefix.len && list->cursor.prefix.ptr[0] == '_')) return;
    offer(list, name, kind, detail, doc, false);
}

static void sibling_offer(void *context, StrView name, bool package) {
    offer(context, name, KIND_MODULE, sv_from_cstr(package ? "package in this directory" : "module in this directory"),
          (StrView){0}, false);
}

static bool offer_known_type(CompletionList *list, const PythonLspAnalysis *analysis, StrView type, bool module) {
    if (module) {
        PythonLspVocab vocab = python_lsp_module_members(sv_tail(type, 7));
        offer_vocab(list, vocab, 0, NULL, false);
        return vocab.len != 0;
    }
    if (!type.len) return false;
    const PythonClass *cls = python_class_named(&analysis->classes, type);
    if (cls) {
        PythonInheritedMembers members = python_class_members(&analysis->classes, cls);
        for (size_t i = 0; i < members.len; ++i) {
            const PythonClassMember *member = members.items[i];
            int kind = member->kind == 6 ? KIND_METHOD : (member->kind == 7 ? KIND_PROPERTY : KIND_FIELD);
            offer(list, str_view(&member->name), kind, str_view(&member->detail), str_view(&member->doc), false);
        }
        python_inherited_members_free(&members);
        return true;
    }
    PythonLspVocab vocab = python_lsp_type_members(type);
    offer_vocab(list, vocab, KIND_METHOD, NULL, false);
    return vocab.len != 0;
}

static void offer_attributes(CompletionList *list, PythonLspSource source, const PyNode *module,
                             const PythonLspAnalysis *analysis, const PythonCompletionOptions *options) {
    Str inferred = python_lsp_receiver_type(analysis, list->cursor.receiver, list->cursor.scope);
    StrView type = str_view(&inferred);
    bool module_type = sv_starts_with(type, SV_LIT("module:"));
    bool found = offer_known_type(list, analysis, type, module_type);
    bool try_external = !type.len || module_type;
    str_free(&inferred);
    if (found) return;

    if (try_external && options->members) {
        Str qualified = python_lsp_qualified_name(analysis, module, list->cursor.receiver, list->cursor.scope,
                                                  options->return_type, options->context);
        StrView name = str_view(&qualified);
        StrView root = sv_sub(name, 0, sv_find_char(name, '.', 0));
        found = name.len && !python_lsp_module_members(root).len &&
                options->members(options->context, name, external_offer, list);
        str_free(&qualified);
        if (found) return;
    }

    Str owner = python_lsp_node_text(source, list->cursor.receiver);
    for (size_t i = 0; i < analysis->attributes.len; ++i) {
        const PythonAttributeUse *use = &analysis->attributes.items[i];
        if (sv_eq(str_view(&use->owner_text), str_view(&owner))) {
            offer(list, str_view(&use->name), KIND_FIELD, (StrView){0}, (StrView){0}, false);
        }
    }
    str_free(&owner);
    for (size_t i = 0; i < analysis->attributes.len; ++i) {
        offer(list, str_view(&analysis->attributes.items[i].name), KIND_FIELD, (StrView){0},
              SV_LIT("Seen elsewhere in this file"), false);
    }
}

static void offer_import(CompletionList *list, const PythonCompletionOptions *options) {
    StrView package = list->cursor.import_package;
    if (package.len) {
        if (package.ptr[0] != '.' && options->modules) {
            options->modules(options->context, package, external_offer, list);
        }
        return;
    }
    offer_vocab(list, python_lsp_module_vocab(), KIND_MODULE, NULL, false);
    if (options->check_files) python_lsp_sibling_modules(options->doc_dir, options->file_name, sibling_offer, list);
    if (options->modules) options->modules(options->context, (StrView){0}, external_offer, list);
}

static void offer_from_import(CompletionList *list, const PythonCompletionOptions *options) {
    StrView module = list->cursor.from_module;
    PythonLspVocab vocab = python_lsp_module_members(module);
    if (vocab.len) {
        offer_vocab(list, vocab, 0, NULL, false);
    } else if (module.len && module.ptr[0] != '.') {
        if (options->members) options->members(options->context, module, external_offer, list);
        if (options->modules) options->modules(options->context, module, external_offer, list);
    }
    offer(list, SV_LIT("*"), KIND_TEXT, SV_LIT("everything"),
          SV_LIT("Import every public name (rarely a good idea)"), false);
}

PythonCompletions python_lsp_completions(PythonLspSource source, const PythonParseResult *parse,
                                         const PythonLspAnalysis *analysis, PythonPosition pos,
                                         const PythonCompletionOptions *options) {
    PythonPosition before = {pos.line, pos.col > 0 ? pos.col - 1 : 0};
    if (pos.line < 0 || (size_t)pos.line >= source.count ||
        python_cursor_in_text(parse->module, &parse->lex, before)) return (PythonCompletions){0};

    CompletionList list = {.cursor = python_lsp_completion_context(source, parse->module, &analysis->scopes, pos)};
    if (list.cursor.import_alias) return list.items;
    if (list.cursor.after_dot && !list.cursor.import_module) {
        offer_attributes(&list, source, parse->module, analysis, options);
    } else if (list.cursor.import_module) {
        offer_import(&list, options);
    } else if (list.cursor.from_import) {
        offer_from_import(&list, options);
    } else if (list.cursor.def_in_class) {
        offer_vocab(&list, python_lsp_dunder_vocab(), KIND_METHOD, NULL, true);
    } else if (list.cursor.decorator) {
        static const char *const decorators[] = {
            "property", "staticmethod", "classmethod", "dataclass", "abstractmethod",
            "functools.cache", "functools.wraps", "contextlib.contextmanager",
        };
        for (size_t i = 0; i < sizeof(decorators) / sizeof(decorators[0]); ++i) {
            offer(&list, sv_from_cstr(decorators[i]), KIND_FUNCTION, SV_LIT("decorator"), (StrView){0}, false);
        }
        offer_scope(&list, analysis);
    } else {
        if (list.cursor.after_raise) offer_vocab(&list, python_lsp_exception_vocab(), KIND_CLASS, NULL, false);
        offer_scope(&list, analysis);
        offer_vocab(&list, python_lsp_builtin_vocab(), 0, NULL, false);
        offer_vocab(&list, python_lsp_exception_vocab(), KIND_CLASS, "exception", false);
        offer_vocab(&list, python_lsp_keyword_vocab(), KIND_KEYWORD, NULL, false);
    }
    return list.items;
}

void python_lsp_completions_free(PythonCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        PythonCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}
