#include "lisp_lsp_library_hover.h"

#include "lisp_lsp_library_doc.h"

static void lower_append(Str *out, StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        str_push(out, c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c);
    }
}

static void qualified_name(Str *out, StrView pkg, StrView name) {
    lower_append(out, pkg);
    str_push(out, ':');
    lower_append(out, name);
}

static void heading(Str *out, const char *kind, StrView pkg, StrView name) {
    str_appendf(out, "**%s** `", kind);
    qualified_name(out, pkg, name);
    str_push(out, '`');
}

static void doc_append(Str *out, StrView doc) {
    Str md = lisp_lib_doc_markdown(doc);
    str_append(out, str_view(&md));
    str_free(&md);
}

static void signature(Str *out, StrView pkg, StrView name, StrView args) {
    str_push(out, '(');
    qualified_name(out, pkg, name);
    if (args.len) {
        str_push(out, ' ');
        str_append(out, args);
    }
    str_append_cstr(out, ")\n");
}

static bool has_doc_signatures(StrView doc, StrView name) {
    Str lower = {0};
    lower_append(&lower, name);
    StrList sigs = lisp_lib_doc_signatures(doc, str_view(&lower));
    bool found = sigs.len != 0;
    strlist_free(&sigs);
    str_free(&lower);
    return found;
}

static void signature_block(Str *out, StrView pkg, StrView name, const LispLibSourceDef *def, StrView doc) {
    if (has_doc_signatures(doc, name)) return;
    str_append_cstr(out, "```lisp\n");
    signature(out, pkg, name, str_view(&def->lambda_list));
    str_append_cstr(out, "```\n\n");
}

static void join_code(Str *out, const StrList *names, size_t shown) {
    for (size_t i = 0; i < names->len && i < shown; ++i) {
        str_append_cstr(out, i ? ", `" : "`");
        lower_append(out, str_view(&names->items[i]));
        str_push(out, '`');
    }
    if (names->len > shown) str_appendf(out, " and %zu more", names->len - shown);
}

static void system_note(Str *out, const LispLibIndexedSource *file, const char *separator) {
    if (!file || !file->system.len) return;
    str_append_cstr(out, separator);
    str_append_cstr(out, "*System `");
    str_append(out, str_view(&file->system));
    str_append_cstr(out, "`.*");
}

static void generic_hover(Str *out, const LispLibView *view, StrView pkg, StrView name, LispLibMethodChoice choice) {
    heading(out, "generic function", pkg, name);
    if (choice.method) {
        str_append_cstr(out, " — method on `");
        lower_append(out, str_view(&choice.method->specializer));
        str_push(out, '`');
    }
    str_append_cstr(out, "\n\n");
    StrView doc = choice.method ? str_view(&choice.method->doc) : SV_LIT("");
    if (!doc.len && choice.generic) doc = str_view(&choice.generic->doc);
    const LispLibSourceDef *shape = choice.method ? choice.method : choice.generic;
    if (shape) signature_block(out, pkg, name, shape, doc);
    if (doc.len) {
        doc_append(out, doc);
        str_append_cstr(out, "\n\n");
    }

    Str setf = str_from_cstr("(SETF ");
    str_append(&setf, name);
    str_push(&setf, ')');
    LispLibViewDefs setters = lisp_lib_view_defs(view, pkg, str_view(&setf));
    str_free(&setf);
    if (setters.count) {
        str_append_cstr(out, "Setf-able: `(setf (");
        lower_append(out, name);
        str_append_cstr(out, " object) value)`.\n\n");
    }
    if (choice.others.len) {
        if (choice.receiver.len) {
            str_append_cstr(out, "*Chosen for the receiver's class `");
            lower_append(out, choice.receiver);
            str_append_cstr(out, "`; also a method of ");
        } else {
            str_append_cstr(out, "*Also a method of ");
        }
        join_code(out, &choice.others, 8);
        str_append_cstr(out, ".*");
    } else if (choice.receiver.len && choice.method &&
               !sv_eq(choice.receiver, str_view(&choice.method->specializer))) {
        str_append_cstr(out, "*Inherited by the receiver's class `");
        lower_append(out, choice.receiver);
        str_append_cstr(out, "`.*");
    }
}

static void constructor_hover(Str *out, const LispLibView *view, StrView pkg, StrView ctor, StrView class_doc) {
    if (has_doc_signatures(class_doc, ctor)) return;
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, ctor);
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        if (def->kind != LISP_LIB_FUNCTION) continue;
        Str lower = {0};
        lower_append(&lower, ctor);
        StrList sigs = lisp_lib_doc_signatures(str_view(&def->doc), str_view(&lower));
        str_free(&lower);
        if (!sigs.len) strlist_push(&sigs, str_view(&def->lambda_list));
        str_append_cstr(out, "Constructor:\n```lisp\n");
        for (size_t j = 0; j < sigs.len; ++j) signature(out, pkg, ctor, str_view(&sigs.items[j]));
        str_append_cstr(out, "```\n\n");
        strlist_free(&sigs);
        break;
    }
}

static StrList class_methods(const LispLibView *view, StrView pkg, StrView name) {
    StrList symbols = lisp_lib_view_symbols(view, pkg);
    StrList methods = {0};
    for (size_t i = 0; i < symbols.len; ++i) {
        StrView symbol = str_view(&symbols.items[i]);
        if (sv_find_char(symbol, '(', 0) != SV_NPOS) continue;
        LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, symbol);
        for (size_t j = 0; j < defs.count; ++j) {
            const LispLibSourceDef *def = defs.items[j];
            if ((def->kind == LISP_LIB_METHOD || def->kind == LISP_LIB_ACCESSOR) &&
                sv_eq(str_view(&def->specializer), name)) {
                strlist_push(&methods, symbol);
                break;
            }
        }
    }
    strlist_free(&symbols);
    return methods;
}

static void class_hover(Str *out, const LispLibView *view, StrView pkg, StrView name, const LispLibSourceDef *def) {
    const char *kind = def->kind == LISP_LIB_CLASS ? "class" :
                       def->kind == LISP_LIB_CONDITION ? "condition" : "structure";
    heading(out, kind, pkg, name);
    if (def->supers.len) {
        str_append_cstr(out, " — subclass of ");
        join_code(out, &def->supers, 6);
    }
    str_append_cstr(out, "\n\n");
    StrView doc = str_view(&def->doc);
    if (doc.len) {
        doc_append(out, doc);
        str_append_cstr(out, "\n\n");
    }
    Str ctor = str_from_cstr("MAKE-");
    str_append(&ctor, name);
    constructor_hover(out, view, pkg, str_view(&ctor), doc);
    str_free(&ctor);
    StrList methods = class_methods(view, pkg, name);
    if (methods.len) {
        str_append_cstr(out, "*Methods:* ");
        join_code(out, &methods, 16);
    }
    strlist_free(&methods);
}

static void value_hover(Str *out, StrView pkg, StrView name, const LispLibSourceDef *def) {
    StrView doc = str_view(&def->doc), value = str_view(&def->value);
    if (def->kind == LISP_LIB_TYPE) {
        heading(out, "type", pkg, name);
        str_append_cstr(out, "\n\n");
        if (doc.len) {
            doc_append(out, doc);
            str_append_cstr(out, "\n\n");
        }
        if (value.len && value.ptr[0] == '\'') value = sv_tail(value, 1);
        if (value.len) {
            str_append_cstr(out, "```lisp\n");
            str_append(out, value);
            str_append_cstr(out, "\n```");
        }
    } else {
        heading(out, def->kind == LISP_LIB_CONSTANT ? "constant" : "variable", pkg, name);
        if (value.len) {
            str_append_cstr(out, " = `");
            str_append(out, value);
            str_push(out, '`');
        }
        str_append_cstr(out, "\n\n");
        if (doc.len) doc_append(out, doc);
    }
}

static void append_section(Str *out, Str *section) {
    StrView text = str_view(section);
    while (text.len && (text.ptr[text.len - 1] == '\n' || text.ptr[text.len - 1] == ' ')) --text.len;
    if (out->len) str_append_cstr(out, "\n\n---\n\n");
    str_append(out, text);
    str_free(section);
}

Str lisp_lib_symbol_hover(const LispLibView *view, const LispLibraryRefs *refs, const LispReaderTree *tree,
                          StrView pkg, int node) {
    const LispReaderNode *symbol = &tree->nodes.items[node];
    StrView name = str_view(&symbol->name);
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    const LispLibSourcePackage *package = lisp_lib_view_package(view, pkg);
    bool exported = package && strmap_has(&package->exports, name);
    const LispLibSourceDef *fn = NULL;
    bool generic = false;
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        if (def->kind == LISP_LIB_GENERIC || def->kind == LISP_LIB_METHOD || def->kind == LISP_LIB_ACCESSOR) generic = true;
        if (!fn && (def->kind == LISP_LIB_FUNCTION || def->kind == LISP_LIB_MACRO)) fn = def;
    }
    Str out = {0};
    if (generic) {
        LispLibMethodChoice choice = lisp_lib_choose_method(view, refs, tree, pkg, name, node);
        Str section = {0};
        generic_hover(&section, view, pkg, name, choice);
        append_section(&out, &section);
        strlist_free(&choice.others);
    } else if (fn) {
        Str section = {0};
        heading(&section, fn->kind == LISP_LIB_MACRO ? "macro" : "function", pkg, name);
        str_append_cstr(&section, "\n\n");
        signature_block(&section, pkg, name, fn, str_view(&fn->doc));
        if (fn->doc.len) doc_append(&section, str_view(&fn->doc));
        append_section(&out, &section);
    }
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        Str section = {0};
        if (lisp_lib_is_class(def->kind)) class_hover(&section, view, pkg, name, def);
        else if (def->kind == LISP_LIB_TYPE || def->kind == LISP_LIB_CONSTANT || def->kind == LISP_LIB_VARIABLE)
            value_hover(&section, pkg, name, def);
        else continue;
        append_section(&out, &section);
    }
    if (!out.len) {
        if (!exported) return out;
        str_push(&out, '`');
        qualified_name(&out, pkg, name);
        str_append_cstr(&out, "`\n\nExported from `");
        str_append(&out, pkg);
        str_append_cstr(&out, "`; its definition is not in the indexed sources.");
    }
    if (package && !exported && !symbol->internal && symbol->package.len) {
        str_append_cstr(&out, "\n\n*Not exported from `");
        str_append(&out, pkg);
        str_append_cstr(&out, "`: write `");
        lower_append(&out, str_view(&symbol->package));
        str_append_cstr(&out, "::");
        lower_append(&out, name);
        str_append_cstr(&out, "`.*");
    }
    if (defs.count) system_note(&out, lisp_lib_view_def_file(view, defs.items[0]), "\n\n");
    return out;
}

Str lisp_lib_package_hover(const LispLibView *view, const LispLibraryRefs *refs, StrView pkg, StrView written) {
    const LispLibSourcePackage *package = lisp_lib_view_package(view, pkg);
    if (!package) return (Str){0};
    StrView name = str_view(&package->name);
    Str out = str_from_cstr("**package** `");
    str_append(&out, name);
    str_push(&out, '`');
    if (!sv_eq(written, name)) {
        str_append_cstr(&out, " (written `");
        lower_append(&out, written);
        str_append_cstr(&out, strmap_has(&refs->local_nicknames, written) ? "`, a local nickname)" : "`)");
    }
    str_append_cstr(&out, "\n\n");
    if (package->nicknames.len) {
        str_append_cstr(&out, "Nicknames: ");
        join_code(&out, &package->nicknames, 8);
        str_append_cstr(&out, "\n\n");
    }
    if (package->doc.len) {
        doc_append(&out, str_view(&package->doc));
        str_append_cstr(&out, "\n\n");
    }
    str_appendf(&out, "%zu exported symbols.", strmap_len(&package->exports));
    system_note(&out, lisp_lib_view_package_file(view, package), " ");
    return out;
}
