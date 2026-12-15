#include "c_lsp_completion.h"

#include "base/fs.h"
#include "c_lsp_header_completion.h"
#include "c_lsp_macros.h"
#include "c_lsp_query.h"
#include "c_lsp_vocab.h"

#include <stdlib.h>

enum {
    KIND_FUNCTION = 3, KIND_FIELD = 5, KIND_VARIABLE = 6, KIND_KEYWORD = 14,
    KIND_FILE = 17, KIND_FOLDER = 19, KIND_ENUM_MEMBER = 20, KIND_CONSTANT = 21,
    KIND_STRUCT = 22, KIND_TYPE_PARAMETER = 25,
};

typedef struct Completion {
    CLspCandidates *out;
    StrView prefix;
    StrMap seen;
} Completion;

static void add(CLspCandidates *out, StrView name, int kind, Str detail, Str documentation) {
    array_push(&out->entries, ((CLspCandidate){str_from(name), detail, documentation, kind}));
}

static bool select_name(Completion *completion, StrView name) {
    if (!c_lsp_matches_prefix(name, completion->prefix)) return false;
    bool added;
    strmap_put(&completion->seen, name, &added);
    return added;
}

static void complete_vocabulary(Completion *completion, CLspVocab vocab) {
    for (size_t i = 0; i < vocab.count; ++i) {
        const CLspVocabEntry *entry = &vocab.items[i];
        StrView name = sv_from_cstr(entry->name);
        if (select_name(completion, name))
            add(completion->out, name, KIND_KEYWORD, str_from_cstr(entry->detail), str_from_cstr(entry->doc));
    }
}

static void complete_macros(Completion *completion, const StrMap *macros) {
    size_t *order = c_lsp_binding_order(macros);
    for (size_t i = 0; i < strmap_len(macros); ++i) {
        size_t index = order[i];
        StrView name = strmap_key_at(macros, index);
        if (!select_name(completion, name)) continue;
        const CLspMacro *macro = strmap_value_at(macros, index);
        Str detail = c_lsp_render_macro(name, macro->function_like, &macro->parameters, str_view(&macro->body));
        add(completion->out, name, KIND_CONSTANT, detail, (Str){0});
    }
    free(order);
}

static void complete_headers(CLspCandidates *out, StrView line, bool angled, StrView directory) {
    CLspHeaderCompletions headers = c_lsp_complete_header(line, out->end, angled, directory);
    out->start = headers.start;
    out->end = headers.end;
    for (size_t i = 0; i < headers.candidates.len; ++i) {
        const CLspHeaderCandidate *candidate = &headers.candidates.items[i];
        add(out, str_view(&candidate->label), candidate->directory ? KIND_FOLDER : KIND_FILE,
            str_from_cstr(candidate->detail), (Str){0});
    }
    c_lsp_header_completions_free(&headers);
}

static void complete_directive(Completion *completion, const CLspQuery *query, CAstDirectiveKind kind,
                               StrView text, StrView directory) {
    size_t hash = sv_find_char(text, '#', 0);
    int col = completion->out->end;
    if (hash != SV_NPOS && col > 0 && hash < (size_t)col) {
        StrView before = sv_sub(text, hash + 1, (size_t)col - hash - 1);
        if (sv_find_char(before, ' ', 0) == SV_NPOS && sv_find_char(before, '\t', 0) == SV_NPOS) {
            complete_vocabulary(completion, c_lsp_directive_vocab());
            return;
        }
    }
    if (kind == C_AST_PP_INCLUDE || kind == C_AST_PP_EMBED) {
        size_t angle = sv_find_char(text, '<', 0), quote = sv_find_char(text, '"', 0);
        if (angle != SV_NPOS || quote != SV_NPOS)
            complete_headers(completion->out, text, angle < quote, directory);
    } else if (kind == C_AST_PP_IF || kind == C_AST_PP_ELIF || kind == C_AST_PP_IFDEF ||
               kind == C_AST_PP_IFNDEF || kind == C_AST_PP_UNDEF || kind == C_AST_PP_DEFINE) {
        complete_macros(completion, &query->macros);
    }
}

static bool complete_members(Completion *completion, const CLspQuery *query, StrView text) {
    const CNode *record = c_lsp_member_record(&query->types, &query->scopes, &query->bindings,
                                              text, completion->out->start, NULL);
    if (!record) return false;
    for (size_t i = 0; i < record->body.len; ++i) {
        const CNode *field = record->body.items[i];
        StrView name = str_view(&field->name);
        if (field->kind == C_AST_NODE_Field && name.len && c_lsp_matches_prefix(name, completion->prefix))
            add(completion->out, name, KIND_FIELD, str_from(str_view(&field->type.spelling)), (Str){0});
    }
    return completion->out->entries.len != 0;
}

static bool complete_tags(Completion *completion, const StrMap *tags, StrView text) {
    int at = completion->out->start;
    while (at > 0 && (text.ptr[at - 1] == ' ' || text.ptr[at - 1] == '\t')) --at;
    const CLspCursorWord word = c_lsp_cursor_word(text, at, false);
    StrView keyword = sv_sub(text, (size_t)word.start, (size_t)(word.end - word.start));
    if (!sv_eq_cstr(keyword, "struct") && !sv_eq_cstr(keyword, "union") && !sv_eq_cstr(keyword, "enum"))
        return false;

    size_t *order = c_lsp_binding_order(tags);
    for (size_t i = 0; i < strmap_len(tags); ++i) {
        StrView key = strmap_key_at(tags, order[i]);
        size_t space = sv_find_char(key, ' ', 0);
        if (space == SV_NPOS || !sv_eq(sv_sub(key, 0, space), keyword)) continue;
        StrView name = sv_tail(key, space + 1);
        if (c_lsp_matches_prefix(name, completion->prefix))
            add(completion->out, name, KIND_STRUCT, str_from(key), (Str){0});
    }
    free(order);
    return true;
}

static int binding_kind(CLspBindingKind kind) {
    switch (kind) {
        case C_LSP_BIND_FUNCTION: return KIND_FUNCTION;
        case C_LSP_BIND_TYPEDEF: return KIND_TYPE_PARAMETER;
        case C_LSP_BIND_ENUM_CONSTANT: return KIND_ENUM_MEMBER;
        default: return KIND_VARIABLE;
    }
}

static void complete_scope(Completion *completion, const CLspBindings *bindings, const StrMap *scope) {
    size_t *order = c_lsp_binding_order(scope);
    for (size_t i = 0; i < strmap_len(scope); ++i) {
        size_t index = *(const size_t *)strmap_value_at(scope, order[i]);
        const CLspBinding *binding = &bindings->items[index];
        if (!select_name(completion, binding->name)) continue;
        Str doc = {0};
        if (binding->path.len) {
            doc = str_from_cstr("declared in ");
            str_append(&doc, path_basename(str_view(&binding->path)));
        }
        add(completion->out, binding->name, binding_kind(binding->kind),
            str_from(str_view(&binding->detail)), doc);
    }
    free(order);
}

static void complete_standard(Completion *completion) {
    if (!completion->prefix.len) return;
    for (size_t i = 0; i < kCStdDeclCount; ++i) {
        const CStdDecl *decl = &kCStdDecls[i];
        StrView name = sv_from_cstr(decl->name);
        if (!select_name(completion, name)) continue;
        StrView detail = sv_from_cstr(decl->detail);
        int kind = sv_find_char(detail, '(', 0) != SV_NPOS && !sv_starts_with(detail, SV_LIT("#define"))
            ? KIND_FUNCTION : KIND_CONSTANT;
        Str doc = {0};
        CLspVocabEntry vocab;
        if (c_lsp_lookup_standard_name(name, &vocab) && vocab.doc[0])
            str_appendf(&doc, "%s\n\n", vocab.doc);
        str_appendf(&doc, "<%s>", decl->header);
        add(completion->out, name, kind, str_from(detail), doc);
        if (completion->out->entries.len > 400) break;
    }
}

static void complete(Completion *completion, CLspQuery *query, StrView line, CPos cursor, StrView directory) {
    const CAstFrontendDirective *directive = c_lsp_query_directive(query, cursor.line);
    if (directive) {
        complete_directive(completion, query, directive->parsed.kind, line, directory);
        return;
    }
    if (cursor.col < 0 || (size_t)cursor.col > line.len || c_lsp_cursor_in_region(&query->regions, cursor)) return;
    c_lsp_query_locals(query, cursor);
    if (complete_members(completion, query, line) || complete_tags(completion, &query->types.tags, line)) return;
    for (size_t i = query->scopes.stack.len; i > 0; --i)
        complete_scope(completion, &query->bindings, &query->scopes.stack.items[i - 1]);
    complete_scope(completion, &query->bindings, &query->scopes.globals);
    complete_macros(completion, &query->macros);
    complete_vocabulary(completion, c_lsp_keyword_vocab());
    complete_standard(completion);
}

void c_lsp_complete(const StrView *lines, size_t count, CPos cursor, StrView directory,
                    CLspCandidates *out) {
    *out = (CLspCandidates){0};
    StrView line = cursor.line >= 0 && (size_t)cursor.line < count ? lines[cursor.line] : SV_LIT("");
    CLspCursorWord word = c_lsp_cursor_word(line, cursor.col, false);
    out->start = word.start != word.end ? word.start : cursor.col;
    out->end = cursor.col;

    CLspQuery query;
    c_lsp_query_init(&query, lines, count, directory);
    Completion completion = {
        .out = out,
        .prefix = sv_sub(line, (size_t)word.start, (size_t)(word.end - word.start)),
    };
    strmap_init(&completion.seen, sizeof(bool));
    complete(&completion, &query, line, cursor, directory);
    strmap_free(&completion.seen);
    c_lsp_query_free(&query);
}

void c_lsp_candidates_free(CLspCandidates *candidates) {
    for (size_t i = 0; i < candidates->entries.len; ++i) {
        CLspCandidate *entry = &candidates->entries.items[i];
        str_free(&entry->label);
        str_free(&entry->detail);
        str_free(&entry->documentation);
    }
    array_free(&candidates->entries);
}
