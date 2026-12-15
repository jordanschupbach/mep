#include "gap_lsp_hover.h"

#include "gap_lsp_names.h"
#include "gap_lsp_source.h"

static void append_one_line(Str *out, StrView text) {
    const size_t limit = 120;
    Str line = str_from(text);
    for (size_t i = 0; i < line.len; i++) {
        char c = line.ptr[i];
        if (c == '\n' || c == '\t' || c == '\r') line.ptr[i] = ' ';
    }
    size_t start = 0, end = line.len;
    while (end > start && line.ptr[end - 1] == ' ') end--;
    while (start < end && line.ptr[start] == ' ') start++;
    size_t length = end - start;
    str_append(out, sv_sub(str_view(&line), start, length > limit ? limit - 3 : length));
    if (length > limit) str_append(out, SV_LIT("..."));
    str_free(&line);
}

static void append_comments(Str *out, const GapScanner *scanner, int line) {
    StrView bodies[31];
    size_t count = 0;
    for (int row = line - 1; row >= 0 && count < sizeof bodies / sizeof bodies[0]; row--) {
        StrView text = gap_lsp_line_text(scanner, row);
        size_t i = 0;
        while (i < text.len && (text.ptr[i] == ' ' || text.ptr[i] == '\t')) i++;
        if (i == text.len || text.ptr[i] != '#') break;
        while (i < text.len && text.ptr[i] == '#') i++;
        while (i < text.len && text.ptr[i] == ' ') i++;
        bodies[count++] = sv_sub(text, i, text.len - i);
    }
    size_t first = 0;
    while (first < count && !bodies[first].len) first++;
    while (count > first && !bodies[count - 1].len) count--;
    if (count == first) return;
    while (count > first) {
        str_append(out, bodies[--count]);
        str_push(out, '\n');
    }
    str_push(out, '\n');
}

static void append_function_name(Str *text, const GapNativeParse *parse, int fn,
                                 GapFunctionName function_name, const void *context) {
    if (fn == 0) {
        str_append(text, SV_LIT("the file"));
        return;
    }
    StrView name = function_name(context, fn);
    if (name.ptr) {
        str_push(text, '`');
        str_append(text, name);
        str_push(text, '`');
    } else {
        const GapNode *node = &parse->tree.nodes.items[fn];
        int line = gap_scan_line(&parse->cursor.scanner, parse->cursor.tokens.items[node->first].begin);
        str_appendf(text, "the function at line %d", line + 1);
    }
}

static Str local_hover(const GapNativeParse *parse, const GapBinding *binding, StrView name,
                       GapFunctionName function_name, const void *context) {
    bool parameter = binding->kind == 'p';
    Str text = str_from(parameter ? SV_LIT("```gap\n(parameter) ") : SV_LIT("```gap\nlocal "));
    str_append(&text, name);
    str_append(&text, parameter ? SV_LIT("\n```\n\nParameter of ") : SV_LIT("\n```\n\nLocal variable of "));
    append_function_name(&text, parse, binding->func, function_name, context);
    str_push(&text, '.');
    return text;
}

static Str global_hover(const GapNativeParse *parse, const GapBindings *bindings, StrView name,
                        GapDefinedFunction defined, const void *context) {
    Str text = {0};
    const GapTokenList *definitions = gap_binding_definitions(bindings, name);
    if (definitions && definitions->len) {
        const GapScanner *scanner = &parse->cursor.scanner;
        int fn = defined(context, name);
        const GapScanToken *def = &parse->cursor.tokens.items[definitions->items[0]];
        int line = gap_scan_line(scanner, def->begin);
        str_append(&text, SV_LIT("```gap\n"));
        if (fn >= 0) {
            Str params = gap_lsp_param_list(parse, fn);
            str_append(&text, name);
            str_append(&text, SV_LIT(" := function( "));
            str_append(&text, str_view(&params));
            str_append(&text, SV_LIT(" )"));
            str_free(&params);
        } else {
            append_one_line(&text, gap_lsp_line_text(scanner, line));
        }
        str_append(&text, SV_LIT("\n```\n\n"));
        append_comments(&text, scanner, line);
        str_appendf(&text, "Defined in this file, line %d.", line + 1);
    }
    Str vocabulary = gap_lsp_vocab_hover(name);
    if (vocabulary.len) {
        if (text.len) str_append(&text, SV_LIT("\n\n"));
        str_append(&text, str_view(&vocabulary));
    }
    str_free(&vocabulary);
    if (!text.len && gap_lsp_known_global(name)) {
        str_append(&text, SV_LIT("```gap\n"));
        str_append(&text, name);
        str_append(&text, SV_LIT("\n```\n\nA global variable of GAP's library."));
    }
    return text;
}

GapNativeHover gap_lsp_hover(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                             GapDefinedFunction defined, GapFunctionName function_name, const void *context) {
    GapNativeHover hover = {0};
    int index = gap_lsp_token_at(&parse->cursor, offset);
    if (index < 0) return hover;
    const GapScanToken *token = &parse->cursor.tokens.items[index];
    if (token->kind != GAP_TOKEN_Ident) return hover;
    StrView name = str_view(&token->name);
    hover.range = gap_lsp_range(&parse->cursor, token->begin, token->end);
    const GapOccurrence *occ = gap_binding_at(bindings, index);
    if (occ) {
        const GapBinding *binding = &bindings->records.items[occ->binding];
        hover.text = binding->kind == 'p' || binding->kind == 'l' ? local_hover(parse, binding, name, function_name, context)
                                                                  : global_hover(parse, bindings, name, defined, context);
    } else if (strmap_has(&bindings->fields, name)) {
        hover.text = str_from(SV_LIT("Record component `"));
        str_append(&hover.text, name);
        str_append(&hover.text, SV_LIT("`."));
    }
    return hover;
}

GapNativeSignature gap_lsp_signature_help(const GapNativeParse *parse, uint32_t offset,
                                          GapDefinedFunction defined, const void *context) {
    StrView name;
    int commas;
    if (!gap_lsp_call_site(&parse->cursor, offset, &name, &commas)) return (GapNativeSignature){0};
    int fn = defined(context, name);
    if (fn >= 0) {
        Str args = gap_lsp_param_list(parse, fn);
        GapNativeSignature result = gap_lsp_signature(name, str_view(&args), commas);
        str_free(&args);
        result.documentation = str_from(SV_LIT("Defined in this file."));
        return result;
    }
    GapVocabForms forms = gap_lsp_vocab_forms(name);
    GapNativeSignature signature = {0};
    if (forms.len) {
        signature = gap_lsp_signature(name, gap_lsp_signature_args(forms.items, forms.len, commas), commas);
        const GapVocabEntry *entry = forms.items[0];
        signature.documentation = str_printf("GAP %s (%s)", gap_lsp_kind_word(entry->kind), entry->book);
    }
    array_free(&forms);
    return signature;
}
