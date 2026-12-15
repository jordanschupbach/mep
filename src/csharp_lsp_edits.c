#include "csharp_lsp_edits.h"
#include "csharp_lsp_document.h"

#include "base/array.h"
#include "base/mem.h"
#include "csharp_format_driver.h"
#include "csharp_syntax_kind_facts.h"

bool cs_lsp_valid_rename(StrView name) {
    if (!name.len) return false;
    bool escaped = name.ptr[0] == '@';
    if (escaped) name = sv_tail(name, 1);
    if (!name.len) return false;
    char16_t* text = xcalloc(name.len, sizeof(*text));
    size_t length = cs_syntax_utf8_to_utf16(name.ptr, name.len, text);
    bool valid = cs_fact_is_valid_identifier(text, length) &&
                 (escaped || cs_fact_keyword(text, length) == CS_SYNTAX_KIND_None);
    free(text);
    return valid;
}

bool cs_lsp_format_edit(const void* context, size_t count, StrView (*line)(const void*, size_t),
                        CsLspFormatEdit* edit) {
    *edit = (CsLspFormatEdit){0};
    Str source = STR_INIT;
    cs_lsp_doc_join_lines(context, count, line, &source);

    const CsFormatOptions options = {.verify = true};
    CsFormatResult result;
    bool changed = cs_format_source(str_view(&source), &options, &result) &&
                   !sv_eq(str_view(&source), str_view(&result.text));
    str_free(&source);
    if (changed) {
        ARRAY(StrView) formatted = ARRAY_INIT;
        StrView text = str_view(&result.text);
        size_t start = 0;
        for (size_t i = 0; i <= text.len; ++i) {
            if (i != text.len && text.ptr[i] != '\n') continue;
            array_push(&formatted, sv_make(text.ptr ? text.ptr + start : "", i - start));
            start = i + 1;
        }
        size_t head = 0;
        while (head < count && head < formatted.len && sv_eq(line(context, head), formatted.items[head])) ++head;
        size_t tail = 0;
        while (tail < count - head && tail < formatted.len - head &&
               sv_eq(line(context, count - 1 - tail), formatted.items[formatted.len - 1 - tail])) ++tail;
        for (size_t i = head; i < formatted.len - tail; ++i) {
            str_append(&edit->text, formatted.items[i]);
            str_append_cstr(&edit->text, "\n");
        }
        edit->start_line = (int)head;
        edit->end_line = (int)(count - tail);
        array_free(&formatted);
    }
    str_free(&result.text);
    return changed;
}

typedef struct {
    const CsSourceIndex* positions;
    const CsLspBindings* bindings;
    CsLspOccurrences* output;
    StrView name;
    Str scratch;
} Occurrences;

static void emit(Occurrences* state, const CsPositionedNode* token, bool declaration, bool write) {
    CsLspOccurrence row = {cs_tree_positioned_range(state->positions, token), declaration, write};
    array_push(state->output, row);
}

static void walk_occurrences(Occurrences* state, const CsPositionedNode* node) {
    if (node->green->type == CS_GREEN_TOKEN) {
        if (node->green->kind != CS_SYNTAX_KIND_IdentifierToken) return;
        str_truncate(&state->scratch, 0);
        cs_lsp_doc_token_value(node->green, &state->scratch);
        if (sv_eq(str_view(&state->scratch), state->name) && cs_lsp_binding_find(state->bindings, node) < 0) {
            bool declaration = cs_lsp_declaration_name(&cs_lsp_symbol_ops, node->parent) == node;
            emit(state, node, declaration, false);
        }
        return;
    }
    for (size_t i = 0; i < node->children.count; ++i)
        walk_occurrences(state, node->children.items[i]);
}

static bool file_declares(const CsParsedTree* tree, StrView name) {
    CsLspSourceRows rows = {0};
    cs_lsp_analyze_tree(tree, NULL, &rows);
    bool found = false;
    for (size_t i = 0; !found && i < rows.types.len; ++i)
        found = sv_eq(str_view(&rows.types.items[i].name), name);
    for (size_t i = 0; !found && i < rows.members.len; ++i)
        found = sv_eq(str_view(&rows.members.items[i].name), name);
    cs_lsp_source_rows_free(&rows);
    return found;
}

bool cs_lsp_occurrences(const CsParsedTree* tree, const CsPositionedNode* target, CsLspOccurrences* result) {
    if (!target || target->green->kind != CS_SYNTAX_KIND_IdentifierToken) return false;
    CsLspBindings* bindings = cs_lsp_bindings_create();
    cs_lsp_analyze_tree(tree, bindings, NULL);
    Occurrences walk = {.positions = &tree->source.index, .bindings = bindings, .output = result};
    int symbol = cs_lsp_binding_find(bindings, target);
    bool found = symbol >= 0;
    if (found) {
        CsLspLocalBindingView binding = cs_lsp_binding_at(bindings, (size_t)symbol);
        emit(&walk, binding.declaration.name_token, true, false);
        for (size_t i = 0; i < binding.reference_count; ++i) {
            CsLspBindingReference reference = binding.references[i];
            emit(&walk, reference.token, false, reference.write);
        }
    } else {
        Str name = STR_INIT;
        cs_lsp_doc_token_value(target->green, &name);
        walk.name = str_view(&name);
        found = file_declares(tree, walk.name);
        if (found) walk_occurrences(&walk, tree->root);
        str_free(&walk.scratch);
        str_free(&name);
    }
    if (found) result->target = cs_tree_positioned_range(walk.positions, target);
    cs_lsp_bindings_free(bindings);
    return found;
}

void cs_lsp_occurrences_free(CsLspOccurrences* result) {
    array_free(result);
}
