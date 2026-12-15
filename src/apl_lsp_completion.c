#include "apl_lsp_completion.h"

#include <ctype.h>

#include "apl_lsp_vocab.h"

static StrView trim(StrView text) {
    size_t first = 0, end = text.len;
    while (first < end && isspace((unsigned char)text.ptr[first])) first++;
    while (end > first && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, first, end - first);
}

static bool prefix_ignore_case(StrView text, StrView prefix) {
    if (text.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; i++) {
        if (toupper((unsigned char)text.ptr[i]) != toupper((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

AplCompletionContext apl_lsp_completion_context(StrView line, const AplTokens *tokens, int col) {
    AplCompletionContext context = {0};
    size_t end = col > 0 ? (size_t)col : 0;
    if (end > line.len) end = line.len;
    context.end = (int)end;
    for (size_t i = 0; i < tokens->len; i++) {
        const AplToken *token = &tokens->items[i];
        if (context.end <= token->col) continue;
        if (token->kind == APL_TOK_COMMENT || token->kind == APL_TOK_BAD_STRING ||
            (token->kind == APL_TOK_STRING && context.end < token->end)) return context;
    }
    context.mode = APL_COMPLETE_KEY;
    if (end && line.ptr[end - 1] == '`') {
        context.start = (int)(end - 1);
        return context;
    }
    if (end >= 2 && line.ptr[end - 2] == '`' && (unsigned char)line.ptr[end - 1] < 0x80) {
        context.start = (int)(end - 2);
        context.key = line.ptr[end - 1];
        return context;
    }

    // Scan back over UTF-8 name characters and dots.
    size_t start = end;
    while (start) {
        size_t p = start - 1;
        while (p && ((unsigned char)line.ptr[p] & 0xc0) == 0x80) p--;
        const StrView cp = sv_sub(line, p, start - p);
        if (!apl_is_name_char(cp) && !sv_eq(cp, SV_LIT("."))) break;
        start = p;
    }
    context.start = (int)start;
    context.prefix = sv_sub(line, start, end - start);
    const StrView quad = SV_LIT("⎕");
    const StrView before = sv_sub(line, 0, start);
    if (sv_ends_with(before, quad) && sv_find_char(context.prefix, '.', 0) == SV_NPOS) {
        context.mode = APL_COMPLETE_SYSTEM;
        context.start -= (int)quad.len;
        return context;
    }
    if (sv_eq(trim(before), SV_LIT(")"))) {
        context.mode = APL_COMPLETE_COMMAND;
        context.start = (int)sv_find_char(before, ')', 0);
        return context;
    }
    if (start && line.ptr[start - 1] == ':') {
        const StrView lead = trim(sv_sub(line, 0, start - 1));
        bool statement = !lead.len || sv_ends_with(lead, SV_LIT("⋄")) || sv_ends_with(lead, SV_LIT("◊"));
        for (size_t i = 0; !statement && i < lead.len; i++) {
            if (lead.ptr[i] == ':' && prefix_ignore_case(sv_tail(lead, i), SV_LIT(":FOR"))) statement = true;
        }
        if (statement) {
            context.mode = APL_COMPLETE_CONTROL;
            context.start--;
            return context;
        }
    }
    if (sv_starts_with(context.prefix, SV_LIT("."))) {
        context.prefix = sv_tail(context.prefix, 1);
        context.start++;
    }
    const size_t dot = sv_rfind_char(context.prefix, '.');
    context.mode = APL_COMPLETE_NAME;
    if (dot != SV_NPOS) {
        context.mode = APL_COMPLETE_MEMBER;
        context.namespace_name = sv_sub(context.prefix, 0, dot);
        context.prefix = sv_tail(context.prefix, dot + 1);
        context.start += (int)(dot + 1);
    }
    return context;
}

StrView apl_lsp_completion_member(const AplCompletionContext *context, StrView qualified) {
    const StrView ns = context->namespace_name;
    if (qualified.len <= ns.len + 1) return (StrView){0};
    // Preserve the last occurrence after confirming the namespace occurs on a segment boundary.
    bool on_boundary = false;
    size_t member_start = 0;
    for (size_t i = 0; i < qualified.len - ns.len; i++) {
        if (qualified.ptr[i + ns.len] != '.' || !sv_eq(sv_sub(qualified, i, ns.len), ns)) continue;
        if (!i || qualified.ptr[i - 1] == '.') on_boundary = true;
        member_start = i + ns.len + 1;
    }
    if (!on_boundary) return (StrView){0};
    const StrView member = sv_tail(qualified, member_start);
    if (sv_find_char(member, '.', 0) != SV_NPOS || !sv_starts_with(member, context->prefix)) return (StrView){0};
    return member;
}

static void add_glyph(AplBuiltinCompletions *out, const AplGlyph *glyph, Str display, bool key) {
    AplBuiltinCompletion item = {0};
    item.filter_text = display;
    item.label = str_printf("%s %s", str_cstr(&display), glyph->glyph);
    item.insert_text = str_from_cstr(glyph->glyph);
    item.kind = sv_eq_cstr(SV_LIT("operator"), glyph->kind) ? APL_COMPLETE_KIND_OPERATOR : APL_COMPLETE_KIND_FUNCTION;
    if (!key) str_appendf(&item.detail, "%s ", glyph->glyph);
    str_append_cstr(&item.detail, glyph->monadic[0] ? glyph->monadic : glyph->dyadic);
    if (glyph->monadic[0] && glyph->dyadic[0]) str_appendf(&item.detail, " / %s", glyph->dyadic);
    item.documentation = apl_glyph_markdown(glyph);
    array_push(out, item);
}

static void add_keyword(AplBuiltinCompletions *out, StrView prefix, const char *name, const char *doc) {
    if (!prefix_ignore_case(sv_tail(sv_from_cstr(name), 1), prefix)) return;
    AplBuiltinCompletion item = {0};
    item.label = str_from_cstr(name);
    item.insert_text = str_from_cstr(name);
    item.documentation = str_from_cstr(doc);
    item.kind = APL_COMPLETE_KIND_KEYWORD;
    array_push(out, item);
}

AplBuiltinCompletions apl_lsp_builtin_completions(const AplCompletionContext *context) {
    AplBuiltinCompletions out = {0};
    if (context->mode == APL_COMPLETE_KEY) {
        for (size_t i = 0; i < apl_glyph_count; i++) {
            const AplGlyph *glyph = &apl_glyphs[i];
            if (glyph->key[0] && (!context->key || context->key == glyph->key[0]))
                add_glyph(&out, glyph, str_printf("`%s", glyph->key), true);
        }
    } else if (context->mode == APL_COMPLETE_SYSTEM) {
        for (size_t i = 0; i < apl_system_name_count; i++) {
            const AplSystemName *entry = &apl_system_names[i];
            const StrView name = sv_from_cstr(entry->name);
            if (!prefix_ignore_case(sv_tail(name, SV_LIT("⎕").len), context->prefix)) continue;
            const StrView kind = sv_from_cstr(entry->kind);
            AplBuiltinCompletion item = {0};
            item.label = str_from(name);
            item.insert_text = str_from(name);
            item.kind = sv_eq(kind, SV_LIT("variable")) ? APL_COMPLETE_KIND_VARIABLE :
                        sv_eq(kind, SV_LIT("constant")) ? APL_COMPLETE_KIND_CONSTANT :
                        sv_eq(kind, SV_LIT("namespace")) ? APL_COMPLETE_KIND_MODULE : APL_COMPLETE_KIND_FUNCTION;
            item.detail = str_from_cstr(entry->syntax);
            item.documentation = apl_system_name_markdown(entry);
            array_push(&out, item);
        }
    } else if (context->mode == APL_COMPLETE_COMMAND) {
        for (size_t i = 0; i < apl_system_command_count; i++)
            add_keyword(&out, context->prefix, apl_system_commands[i].name, apl_system_commands[i].doc);
    } else if (context->mode == APL_COMPLETE_CONTROL) {
        for (size_t i = 0; i < apl_control_word_count; i++)
            add_keyword(&out, context->prefix, apl_control_words[i].name, apl_control_words[i].doc);
    } else if (context->mode == APL_COMPLETE_NAME && context->prefix.len >= 2) {
        Str prefix = str_from(context->prefix);
        for (size_t i = 0; i < prefix.len; i++) prefix.ptr[i] = (char)tolower((unsigned char)prefix.ptr[i]);
        for (size_t i = 0; i < apl_glyph_count; i++) {
            const AplGlyph *glyph = &apl_glyphs[i];
            StrView names = sv_from_cstr(glyph->names), name;
            while (sv_split_next(&names, ' ', &name)) {
                if (sv_starts_with(name, str_view(&prefix))) add_glyph(&out, glyph, str_from(name), false);
            }
        }
        str_free(&prefix);
    }
    return out;
}

void apl_lsp_builtin_completions_free(AplBuiltinCompletions *completions) {
    for (size_t i = 0; i < completions->len; i++) {
        AplBuiltinCompletion *item = &completions->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->filter_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(completions);
}

static AplBuiltinCompletionKind definition_kind(AplDefinitionKind kind) {
    switch (kind) {
    case APL_DEF_TRADFN:
    case APL_DEF_DFN: return APL_COMPLETE_KIND_FUNCTION;
    case APL_DEF_TRADOP:
    case APL_DEF_DOP: return APL_COMPLETE_KIND_OPERATOR;
    case APL_DEF_NAMESPACE: return APL_COMPLETE_KIND_MODULE;
    case APL_DEF_CLASS: return APL_COMPLETE_KIND_CLASS;
    default: return APL_COMPLETE_KIND_VARIABLE;
    }
}

static void visit_document(const AplCompletionContext *completion, const AplResolveDocument *doc, bool here,
                           AplDefinitionCompletionVisit visit, void *context) {
    for (size_t i = 0; i < doc->count; i++) {
        const AplResolveDefinition *definition = &doc->definitions[i];
        if (definition->kind == APL_DEF_LABEL) continue;
        AplDefinitionCompletion candidate = {.doc = doc, .definition = i, .kind = definition_kind(definition->kind)};
        if (completion->mode == APL_COMPLETE_MEMBER) {
            candidate.insert_text = apl_lsp_completion_member(completion, definition->qualified);
            if (!candidate.insert_text.ptr) continue;
        } else {
            if ((!here && definition->kind == APL_DEF_VARIABLE) || sv_eq(definition->name, SV_LIT("?")) ||
                !sv_starts_with(definition->name, completion->prefix)) continue;
            candidate.insert_text = definition->name;
            if (!here && !sv_eq(definition->qualified, definition->name)) {
                candidate.insert_text = definition->qualified;
                candidate.filter_text = definition->name;
            }
            if (sv_eq(candidate.insert_text, completion->prefix)) continue;
        }
        visit(&candidate, context);
    }
}

void apl_lsp_visit_definition_completions(const AplCompletionContext *completion, const AplResolveDocument *doc,
                                          const AplResolveDocument *const *workspace, size_t count,
                                          AplDefinitionCompletionVisit visit, void *context) {
    if (completion->mode != APL_COMPLETE_NAME && completion->mode != APL_COMPLETE_MEMBER) return;
    visit_document(completion, doc, true, visit, context);
    for (size_t i = 0; i < count; i++) {
        const AplResolveDocument *other = workspace[i];
        if (!other || other == doc) continue;
        if (completion->mode == APL_COMPLETE_NAME && doc->path.len && sv_eq(doc->path, other->path)) continue;
        visit_document(completion, other, false, visit, context);
    }
}
