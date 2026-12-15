#include "python_lsp_hover.h"

#include "python_lsp_signature.h"
#include "python_lsp_text.h"
#include "python_lsp_types.h"
#include "python_node_queries.h"

static void append_paragraph(Str *text, StrView paragraph) {
    if (!paragraph.len) return;
    str_append(text, SV_LIT("\n\n"));
    str_append(text, paragraph);
}

static void append_definition(Str *text, const Str *doc, int line) {
    Str markdown = python_lsp_hover_doc(str_view(doc));
    append_paragraph(text, str_view(&markdown));
    str_free(&markdown);
    Str location = str_printf("Defined on line %d", line + 1);
    append_paragraph(text, str_view(&location));
    str_free(&location);
}

static Str binding_hover(PythonLspSource source, const PythonLspAnalysis *analysis, const PythonBinding *binding) {
    StrView name = str_view(&binding->name);
    StrView detail = str_view(&binding->detail);
    Str text = {0};
    switch (binding->kind) {
    case PY_BIND_FUNCTION: {
        text = str_from_cstr(binding->node && binding->node->is_async ? "async def " : "def ");
        str_append(&text, name);
        str_append(&text, detail);
        const PythonScope *owner = &analysis->scopes.items[binding->scope];
        if (owner->kind == PY_SCOPE_CLASS) {
            str_append(&text, SV_LIT("\n\nMethod of "));
            str_append(&text, str_view(&owner->node->name));
        }
        break;
    }
    case PY_BIND_CLASS:
        text = str_from_cstr("class ");
        str_append(&text, name);
        str_append(&text, detail);
        break;
    case PY_BIND_PARAM:
        text = str_from_cstr("parameter ");
        str_append(&text, name);
        if (detail.len) {
            str_append(&text, SV_LIT(": "));
            str_append(&text, detail);
        }
        break;
    case PY_BIND_IMPORT:
        if (detail.len) text = str_from(detail);
        else {
            text = str_from_cstr("import ");
            str_append(&text, name);
        }
        break;
    case PY_BIND_IMPORT_FROM: {
        text = str_from(detail);
        const PythonLspVocabEntry *entry = python_lsp_import_vocab(binding);
        if (entry) {
            if (entry->detail[0]) {
                append_paragraph(&text, name);
                str_append(&text, sv_from_cstr(entry->detail));
            }
            append_paragraph(&text, sv_from_cstr(entry->doc));
        }
        break;
    }
    case PY_BIND_TYPE_ALIAS:
        text = str_from_cstr("type ");
        str_append(&text, name);
        break;
    case PY_BIND_EXCEPT_NAME:
    case PY_BIND_FOR_TARGET:
    case PY_BIND_COMP_TARGET:
    case PY_BIND_WITH_VAR:
    case PY_BIND_MATCH_CAPTURE: {
        const char *description = "captured by a 'case' pattern";
        if (binding->kind == PY_BIND_EXCEPT_NAME) description = "the exception this handler caught";
        if (binding->kind == PY_BIND_FOR_TARGET) description = "loop variable";
        if (binding->kind == PY_BIND_COMP_TARGET) description = "comprehension variable";
        if (binding->kind == PY_BIND_WITH_VAR) description = "bound by 'with'";
        text = str_from(name);
        str_append(&text, SV_LIT(": "));
        str_append(&text, sv_from_cstr(description));
        break;
    }
    default: {
        text = str_from(name);
        StrView type = str_view(&binding->type_name);
        StrView description = detail.len && !sv_eq(detail, type) ? detail : type;
        if (description.len) {
            str_append(&text, SV_LIT(": "));
            str_append(&text, description);
        }
        if (binding->node && binding->pos.line >= 0 && (size_t)binding->pos.line < source.count) {
            StrView line = source.lines[binding->pos.line];
            size_t begin = 0;
            while (begin < line.len && (line.ptr[begin] == ' ' || line.ptr[begin] == '\t')) ++begin;
            if (begin < line.len) line = sv_tail(line, begin);
            str_append(&text, SV_LIT("\n\n"));
            if (line.len > 120) {
                str_append(&text, sv_sub(line, 0, 117));
                str_append(&text, SV_LIT("..."));
            } else {
                str_append(&text, line);
            }
        }
        break;
    }
    }
    append_definition(&text, &binding->doc, binding->pos.line);
    return text;
}

static Str vocab_hover(PythonLspVocab vocab, StrView name, StrView category, StrView owner) {
    for (size_t i = 0; i < vocab.len; ++i) {
        const PythonLspVocabEntry *entry = &vocab.items[i];
        if (!sv_eq_cstr(name, entry->name)) continue;
        Str text = str_from(name);
        if (entry->detail[0]) {
            if (entry->detail[0] != '(') str_append(&text, SV_LIT("  "));
            str_append(&text, sv_from_cstr(entry->detail));
        }
        append_paragraph(&text, category);
        str_append(&text, owner);
        append_paragraph(&text, sv_from_cstr(entry->doc));
        return text;
    }
    return (Str){0};
}

static Str attribute_hover(const PythonLspAnalysis *analysis, StrView type, StrView name) {
    if (sv_starts_with(type, SV_LIT("module:"))) {
        StrView module = sv_tail(type, 7);
        Str text = vocab_hover(python_lsp_module_members(module), name, SV_LIT("Member of "), module);
        if (text.len) return text;

        Str submodule = str_from(module);
        str_push(&submodule, '.');
        str_append(&submodule, name);
        if (python_lsp_module_members(str_view(&submodule)).len) {
            text = str_from_cstr("module ");
            str_append(&text, str_view(&submodule));
        }
        str_free(&submodule);
        if (text.len) return text;
    }
    const PythonClass *cls = python_class_named(&analysis->classes, type);
    if (cls) {
        Str text = {0};
        PythonInheritedMembers members = python_class_members(&analysis->classes, cls);
        for (size_t i = 0; i < members.len; ++i) {
            const PythonClassMember *member = members.items[i];
            if (!sv_eq(str_view(&member->name), name)) continue;
            if (member->kind == 6) str_append(&text, SV_LIT("def "));
            str_append(&text, name);
            str_append(&text, str_view(&member->detail));
            str_append(&text, SV_LIT("\n\nMember of "));
            str_append(&text, str_view(&cls->name));
            append_definition(&text, &member->doc, member->pos.line);
            break;
        }
        python_inherited_members_free(&members);
        if (text.len) return text;
    }
    return vocab_hover(python_lsp_type_members(type), name, SV_LIT("Method of "), type);
}

PythonHover python_lsp_hover(PythonLspSource source, const PythonParseResult *parse,
                             const PythonLspAnalysis *analysis, PythonPosition pos) {
    PythonHover result = {0};
    if (python_cursor_in_text(parse->module, &parse->lex, pos)) return result;
    PythonNameHit hit = python_node_name_at(parse->module, (PyPos){pos.line, pos.col});
    if (!hit.found) {
        const PythonToken *token = python_cursor_keyword(&parse->lex.tokens, pos);
        if (token) {
            result.text = vocab_hover(python_lsp_keyword_vocab(), str_view(&token->text),
                                      SV_LIT("Python keyword"), (StrView){0});
            if (result.text.len) {
                result.line = token->start.line;
                result.col_start = token->start.col;
                result.col_end = token->end.col;
            }
        }
        return result;
    }

    result.line = hit.pos.line;
    result.col_start = hit.pos.col;
    result.col_end = hit.end_col;
    int scope = python_scope_at(&analysis->scopes, (PyPos){hit.pos.line, hit.pos.col});
    if (hit.is_attribute) {
        Str type = python_lsp_receiver_type(analysis, hit.owner, scope);
        result.text = attribute_hover(analysis, str_view(&type), hit.name);
        str_free(&type);
        return result;
    }
    int index = python_scope_resolve(&analysis->scopes, scope, hit.name, true);
    if (index >= 0) {
        result.text = binding_hover(source, analysis, &analysis->bindings.bound.items[index]);
        return result;
    }
    result.text = vocab_hover(python_lsp_builtin_vocab(), hit.name, SV_LIT("Python builtin"), (StrView){0});
    if (!result.text.len) {
        result.text = vocab_hover(python_lsp_exception_vocab(), hit.name, SV_LIT("Builtin exception"), (StrView){0});
    }
    if (!result.text.len) {
        result.text = vocab_hover(python_lsp_keyword_vocab(), hit.name, SV_LIT("Python keyword"), (StrView){0});
    }
    return result;
}
