#include "apl_lsp_hover.h"

#include <ctype.h>

#include "apl_lsp_references.h"
#include "apl_lsp_signature.h"
#include "apl_lsp_vocab.h"
#include "base/map.h"

static StrView trim(StrView text) {
    size_t a = 0, b = text.len;
    while (a < b && isspace((unsigned char)text.ptr[a])) a++;
    while (b > a && isspace((unsigned char)text.ptr[b - 1])) b--;
    return sv_sub(text, a, b - a);
}

static Str special_doc(StrView text) {
    if (sv_eq(text, SV_LIT("⍺"))) return str_from(SV_LIT("**⍺** *(dfn left argument)*\n\nThe left argument of the dfn; `⍺←value` gives it a default."));
    if (sv_eq(text, SV_LIT("⍵"))) return str_from(SV_LIT("**⍵** *(dfn right argument)*\n\nThe right argument of the dfn."));
    if (sv_eq(text, SV_LIT("⍺⍺"))) return str_from(SV_LIT("**⍺⍺** *(dop left operand)*\n\nThe left operand of the dfn operator."));
    if (sv_eq(text, SV_LIT("⍵⍵"))) return str_from(SV_LIT("**⍵⍵** *(dop right operand)*\n\nThe right operand of the dfn operator."));
    if (sv_eq(text, SV_LIT("λ"))) return str_from(SV_LIT("**λ** *(GNU APL lambda result)*\n\nThe result of a GNU APL lambda."));
    if (sv_eq(text, SV_LIT("χ"))) return str_from(SV_LIT("**χ** *(GNU APL lambda axis)*\n\nThe axis argument of a GNU APL lambda."));
    return (Str){0};
}

static Str keyword_doc(const AplControlWord *word, bool hover) {
    return str_printf("**%s**%s\n\n%s", word->name, hover ? " *(control word)*" : "", word->doc);
}

static Str command_doc(const AplSystemCommand *command) {
    return str_printf("**%s** *(system command)*\n\n%s", command->name, command->doc);
}

Str apl_lsp_analysis_definition_markdown(const AplAnalysis *doc, size_t index) {
    const AplAnalysisDefinition *def = &doc->definitions.items[index];
    const AplDefinitionDoc info = {def->kind, str_view(&def->name), str_view(&def->qualified),
        str_view(&def->header), str_view(&def->doc), str_view(&doc->path), def->selection.line};
    return apl_lsp_definition_markdown(&info);
}

static void append_card(Str *result, const Str *card) {
    if (result->len) str_append(result, SV_LIT("\n---\n\n"));
    str_append(result, str_view(card));
}

static void append_matching_docs(const AplAnalysis *doc, StrView name, StrView suffix, StrMap *seen, Str *out) {
    Str key = STR_INIT;
    for (size_t i = 0; i < doc->definitions.len; i++) {
        const AplAnalysisDefinition *def = &doc->definitions.items[i];
        if (def->kind == APL_DEF_LABEL) continue;
        const StrView qualified = str_view(&def->qualified);
        if (!sv_eq(str_view(&def->name), name) && !sv_eq(qualified, name) && !sv_ends_with(qualified, suffix)) continue;
        str_set(&key, qualified);
        str_push(&key, '\n');
        str_append(&key, str_view(&def->header));
        bool added;
        strmap_put(seen, str_view(&key), &added);
        if (added) {
            Str card = apl_lsp_analysis_definition_markdown(doc, i);
            append_card(out, &card);
            str_free(&card);
        }
    }
    str_free(&key);
}

static const AplGlyph *glyph_by_name(StrView name) {
    Str query = str_from(SV_LIT(" "));
    for (size_t i = 0; i < name.len; i++) str_push(&query, (char)tolower((unsigned char)name.ptr[i]));
    str_push(&query, ' ');
    const AplGlyph *result = NULL;
    Str names = STR_INIT;
    for (size_t i = 0; i < apl_glyph_count; i++) {
        str_clear(&names);
        str_appendf(&names, " %s ", apl_glyphs[i].names);
        if (sv_find(str_view(&names), str_view(&query), 0) != SV_NPOS) {
            result = &apl_glyphs[i];
            break;
        }
    }
    str_free(&names);
    str_free(&query);
    return result;
}

Str apl_lsp_doc_for(StrView query, const AplAnalysis *doc, const AplResolveDocument *const *workspace, size_t count) {
    const StrView name = trim(query);
    Str out = STR_INIT;
    if (!name.len) return out;
    const AplGlyph *glyph = apl_find_glyph(name);
    if (glyph) return apl_glyph_markdown(glyph);
    const bool system_name = sv_starts_with(name, SV_LIT("⎕"));
    if (system_name) {
        const AplSystemName *system = apl_find_system_name(name);
        if (system) return apl_system_name_markdown(system);
    }
    if (name.ptr[0] == ':') {
        const AplControlWord *word = apl_find_control_word(name);
        if (word) return keyword_doc(word, false);
    }
    if (name.ptr[0] == ')') {
        const AplSystemCommand *command = apl_find_system_command(name);
        if (command) return command_doc(command);
    }
    const StrView stripped = apl_lsp_strip_root(name);
    Str suffix = str_from(SV_LIT("."));
    str_append(&suffix, stripped);
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    if (doc) append_matching_docs(doc, stripped, str_view(&suffix), &seen, &out);
    for (size_t i = 0; i < count; i++) {
        if (workspace[i]) append_matching_docs(workspace[i]->owner, stripped, str_view(&suffix), &seen, &out);
    }
    strmap_free(&seen);
    str_free(&suffix);
    if (out.len) return out;
    glyph = glyph_by_name(name);
    if (glyph) return apl_glyph_markdown(glyph);
    if (!system_name) {
        const AplSystemName *system = apl_find_system_name(name);
        if (system) return apl_system_name_markdown(system);
    }
    return out;
}

static Str local_doc(const AplAnalysisDefinition *def, StrView name) {
    const AplFunctionFields function = {def->kind, str_view(&def->name), str_view(&def->header), str_view(&def->result),
        str_view(&def->left), str_view(&def->right), str_view(&def->left_operand), str_view(&def->right_operand), def->left_optional};
    ARRAY(StrView) locals = {0};
    array_reserve(&locals, def->locals.len);
    for (size_t i = 0; i < def->locals.len; i++) array_push(&locals, str_view(&def->locals.items[i]));
    const char *role = apl_lsp_local_role(&function, locals.items, locals.len, name);
    array_free(&locals);
    if (*role) {
        Str out = str_from(SV_LIT("```apl\n"));
        str_append(&out, str_view(&def->header));
        str_append(&out, SV_LIT("\n```\n`"));
        str_append(&out, name);
        str_appendf(&out, "`: %s of **", role);
        str_append(&out, str_view(&def->name));
        str_append(&out, SV_LIT("**"));
        return out;
    }
    for (size_t i = 0; i < def->labels.len; i++) {
        if (!sv_eq(str_view(&def->labels.items[i]), name)) continue;
        Str out = str_from(SV_LIT("`"));
        str_append(&out, name);
        str_append(&out, SV_LIT(":` *label in "));
        str_append(&out, str_view(&def->name));
        str_push(&out, '*');
        return out;
    }
    return (Str){0};
}

typedef struct HoverCards {
    AplAnalysisHover *result;
    StrMap seen;
} HoverCards;

static void hover_card(const AplResolveDocument *resolved, size_t index, void *context) {
    HoverCards *cards = context;
    if (strmap_len(&cards->seen) >= 3) return;
    cards->result->found = true;
    Str card = apl_lsp_analysis_definition_markdown(resolved->owner, index);
    bool added;
    strmap_put(&cards->seen, str_view(&card), &added);
    if (added) append_card(&cards->result->text, &card);
    str_free(&card);
}

AplAnalysisHover apl_lsp_hover(const AplAnalysis *doc, const AplResolveDocument *const *workspace, size_t count,
                               int line, int col) {
    AplAnalysisHover result = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return result;
    const AplTokens *tokens = &doc->tokens[line];
    const AplToken *token = apl_lsp_token_at(tokens, col, false);
    if (!token) return result;
    result.range = (AplAnalysisRange){line, token->col, line, token->end};
    switch (token->kind) {
    case APL_TOK_PRIMITIVE:
    case APL_TOK_OPERATOR:
    case APL_TOK_ASSIGN:
    case APL_TOK_BRANCH:
    case APL_TOK_DIAMOND:
    case APL_TOK_ZILDE:
    case APL_TOK_DEL:
    case APL_TOK_LOCK: {
        const AplGlyph *glyph = apl_find_glyph(token->text);
        if (glyph) result.text = apl_glyph_markdown(glyph);
        break;
    }
    case APL_TOK_DEL_DEL:
        result.text = str_from(SV_LIT("**∇∇** *(dop self-reference)*\n\nInside a dfn operator: the operator itself (recursion)."));
        break;
    case APL_TOK_SPECIAL:
        result.found = true;
        result.text = special_doc(token->text);
        break;
    case APL_TOK_SYS_NAME: {
        const AplSystemName *system = apl_find_system_name(token->text);
        if (system) result.text = apl_system_name_markdown(system);
        else if (sv_eq(token->text, SV_LIT("⎕"))) {
            const AplGlyph *quad = apl_find_glyph(token->text);
            if (quad) result.text = apl_glyph_markdown(quad);
        }
        break;
    }
    case APL_TOK_KEYWORD: {
        const AplControlWord *word = apl_find_control_word(token->text);
        if (word) result.text = keyword_doc(word, true);
        break;
    }
    case APL_TOK_SYS_COMMAND: {
        Str command = str_from(sv_sub(token->text, 0, sv_find_any(token->text, " \t", 0)));
        for (size_t i = 0; i < command.len; i++) command.ptr[i] = (char)toupper((unsigned char)command.ptr[i]);
        const AplSystemCommand *entry = apl_find_system_command(str_view(&command));
        if (entry) result.text = command_doc(entry);
        str_free(&command);
        break;
    }
    case APL_TOK_NAME:
    case APL_TOK_QUAL_NAME: {
        AplNameSpan name;
        if (!apl_lsp_name_at(tokens, col, &name)) break;
        result.range = (AplAnalysisRange){line, name.col, line, name.end};
        const int fn = apl_lsp_enclosing_function(&doc->resolve_view, line, col, true);
        if (fn >= 0 && token->kind == APL_TOK_NAME) {
            result.text = local_doc(&doc->definitions.items[fn], name.text);
            if (result.text.len) break;
        }
        HoverCards cards = {.result = &result};
        strmap_init(&cards.seen, sizeof(bool));
        apl_lsp_resolve(&doc->resolve_view, workspace, count, name.text, line, col, hover_card, &cards);
        strmap_free(&cards.seen);
        break;
    }
    default:
        break;
    }
    result.found = result.found || result.text.len > 0;
    return result;
}
