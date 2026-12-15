#include "octave_lsp_queries.h"

#include "base/mem.h"
#include "octave_lsp_help.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_types.h"
#include "octave_lsp_vocab.h"

#include <ctype.h>
#include <string.h>

enum {
    COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3, COMPLETION_FIELD = 5, COMPLETION_VARIABLE = 6,
    COMPLETION_CLASS = 7, COMPLETION_MODULE = 9, COMPLETION_PROPERTY = 10, COMPLETION_KEYWORD = 14
};

static const char *const keywords[] = {
    "break", "case", "catch", "classdef", "continue", "do", "else", "elseif", "end", "end_try_catch",
    "end_unwind_protect", "endclassdef", "endenumeration", "endevents", "endfor", "endfunction", "endif",
    "endmethods", "endparfor", "endproperties", "endspmd", "endswitch", "endwhile", "enumeration", "events",
    "for", "function", "global", "if", "methods", "otherwise", "parfor", "persistent", "properties", "return",
    "spmd", "switch", "try", "until", "unwind_protect", "unwind_protect_cleanup", "while", "arguments"
};

typedef struct CompletionQuery {
    StrView prefix;
    StrMap seen;
    OctaveLspCompletionList *out;
    int start, col;
} CompletionQuery;

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool in_trivia(StrView line, int start) {
    bool single = false, double_quote = false;
    for (int i = 0; i < start; ++i) {
        const char c = line.ptr[i];
        if (double_quote) {
            if (c == '\\') ++i;
            else if (c == '"') double_quote = false;
        } else if (single) {
            if (c == '\'') single = false;
        } else if (c == '%' || c == '#') {
            return true;
        } else if (c == '"') {
            double_quote = true;
        } else if (c == '\'' && (!i || !(word_char(line.ptr[i - 1]) || strchr(")]}.'", line.ptr[i - 1])))) {
            single = true;
        }
    }
    return single || double_quote;
}

static void add_completion(CompletionQuery *query, StrView label, int kind, StrView detail) {
    if (!sv_starts_with(label, query->prefix)) return;
    bool added;
    strmap_put(&query->seen, label, &added);
    if (!added) return;
    OctaveLspNativeCompletion item = {
        .kind = kind, .replace_start = query->start, .replace_end = query->col,
    };
    str_set(&item.label, label);
    str_set(&item.detail, detail);
    array_push(query->out, item);
}

static StrView receiver_text(StrView source, int dot) {
    int start = dot, depth = 0;
    while (start > 0) {
        const char c = source.ptr[start - 1];
        if (c == ')') ++depth;
        else if (c == '(' && depth > 0) --depth;
        else if (!depth && !(word_char(c) || c == '.')) break;
        --start;
        if (c == '(' && !depth)
            while (start > 0 && source.ptr[start - 1] == ' ') --start;
    }
    return sv_sub(source, (size_t)start, (size_t)(dot - start));
}

static void field_completions(const OctaveLspOutlineInput *input, StrView path, StrView source, int line,
                              CompletionQuery *query) {
    const StrView receiver = receiver_text(source, query->start - 1);
    if (receiver.len && receiver.ptr[receiver.len - 1] != '.') {
        OctaveLspClassItems members = {0};
        octave_lsp_members_of(input, path, line, receiver, &members);
        const bool found = members.len != 0;
        for (size_t i = 0; i < members.len; ++i) {
            const OctaveLspClassItem *member = &members.items[i];
            StrView signature = str_view(&member->signature);
            int kind = member->property ? COMPLETION_PROPERTY : COMPLETION_METHOD;
            if (member->in_package) {
                if (sv_eq_cstr(signature, "package")) kind = COMPLETION_MODULE;
                else if (sv_starts_with(signature, SV_LIT("classdef "))) kind = COMPLETION_CLASS;
                else kind = COMPLETION_FUNCTION;
            }
            if (sv_starts_with(signature, SV_LIT("function "))) signature = sv_tail(signature, 9);
            add_completion(query, str_view(&member->name), kind, signature);
        }
        octave_lsp_class_items_free(&members);
        if (found) return;
    }
    for (size_t i = 0; i < input->tokens->len; ++i) {
        const OctaveLexToken *token = &input->tokens->items[i];
        if (token->kind != OCTAVE_TOKEN_StructElt || (token->line == line && token->col == query->start)) continue;
        add_completion(query, str_view(&token->text), COMPLETION_FIELD, SV_LIT("field"));
    }
}

static int scope_at(const OctaveLspOutlineInput *input, int line, int col) {
    int best = 0;
    int64_t best_size = INT64_C(1) << 30;
    for (size_t i = 1; i < input->analysis->scopes.len; ++i) {
        const OctaveLspScope *scope = &input->analysis->scopes.items[i];
        if (scope->fn < 0) continue;
        OctaveLspRange range;
        if (!octave_lsp_node_range(&input->nodes->items[scope->fn], input->tokens, input->line_starts,
                                   input->line_count, &range)) continue;
        const bool after = line > range.line || (line == range.line && col >= range.col);
        const bool before = line < range.end_line || (line == range.end_line && col <= range.end_col);
        if (!after || !before) continue;
        const int64_t size = ((int64_t)range.end_line - range.line) * 4096 + range.end_col - range.col;
        if (size < best_size) {
            best = (int)i;
            best_size = size;
        }
    }
    return best;
}

static bool scope_visible(const OctaveLspScopes *analysis, int from, int target) {
    for (int i = from; i >= 0;) {
        if (i == target) return true;
        const OctaveLspScope *scope = &analysis->scopes.items[i];
        if (!scope->anon && !scope->nested) return false;
        i = scope->parent;
    }
    return false;
}

static void bare_completions(const OctaveLspOutlineInput *input, int line, CompletionQuery *query) {
    const int scope = scope_at(input, line, query->col);
    for (size_t i = 0; i < input->analysis->occ.len; ++i) {
        const OctaveLspOccurrence *occ = &input->analysis->occ.items[i];
        if (!occ->write) continue;
        const OctaveLexToken *token = &input->tokens->items[occ->tok];
        if (token->line == line && token->col == query->start) continue;
        if (scope_visible(input->analysis, scope, occ->scope))
            add_completion(query, str_view(&token->text), COMPLETION_VARIABLE, SV_LIT("variable"));
    }
    Str signature = {0};
    for (size_t i = 0; i < input->analysis->functions.len; ++i) {
        const OctaveLspFunction *function = &input->analysis->functions.items[i];
        if (!function->name.len || !sv_starts_with(function->name, query->prefix)) continue;
        str_clear(&signature);
        octave_lsp_function_signature(input->nodes, input->tokens, function->node, function->name, &signature);
        add_completion(query, function->name, COMPLETION_FUNCTION, str_view(&signature));
    }
    str_free(&signature);
    for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
        add_completion(query, sv_from_cstr(keywords[i]), COMPLETION_KEYWORD, SV_LIT("keyword"));
    if (!query->prefix.len) return;

    size_t count;
    const OctaveVocabEntry *entries = OctaveVocab(&count);
    for (size_t i = 0; i < count; ++i) {
        const OctaveVocabEntry *entry = &entries[i];
        if (entry->name[0] == '_' && query->prefix.ptr[0] != '_') continue;
        const StrView name = sv_from_cstr(entry->name);
        if (!sv_starts_with(name, query->prefix)) continue;
        const StrView usage = sv_from_cstr(entry->usage);
        const StrView detail = usage.len ? sv_sub(usage, 0, sv_find_char(usage, '\n', 0)) : SV_LIT("Octave function");
        add_completion(query, name, COMPLETION_FUNCTION, detail);
    }
}

void octave_lsp_completions(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                             StrView path, int line, int col, OctaveLspCompletionList *out) {
    if (line < 0 || (size_t)line >= count) return;
    const StrView source = lines[line];
    if (col < 0) col = 0;
    if ((size_t)col > source.len) col = (int)source.len;
    int start = col;
    while (start > 0 && word_char(source.ptr[start - 1])) --start;
    if (in_trivia(source, start)) return;
    CompletionQuery query = {
        .prefix = start == col ? SV_LIT("") : sv_sub(source, (size_t)start, (size_t)(col - start)),
        .out = out, .start = start, .col = col,
    };
    strmap_init(&query.seen, sizeof(bool));
    if (start > 0 && source.ptr[start - 1] == '.') field_completions(input, path, source, line, &query);
    else bare_completions(input, line, &query);
    strmap_free(&query.seen);
}

void octave_lsp_completions_free(OctaveLspCompletionList *out) {
    for (size_t i = 0; i < out->len; ++i) {
        str_free(&out->items[i].label);
        str_free(&out->items[i].detail);
    }
    array_free(out);
}

static void append_quoted(Str *out, StrView name) {
    str_push(out, '`');
    str_append(out, name);
    str_push(out, '`');
}

static void document_markdown(const OctaveLspNativeDoc *doc, Str *out) {
    octave_lsp_doc_markdown(str_view(&doc->signature), str_view(&doc->help), str_view(&doc->note),
                            sv_from_cstr(doc->kind), str_view(&doc->qualified), str_view(&doc->path), out);
}

static bool variable_hover(const OctaveLspOutlineInput *input, StrView path, int index, StrView name, Str *out) {
    const int occurrence = input->analysis->tok_occ.items[index];
    if (occurrence < 0) return false;
    const OctaveLspOccurrence *occ = &input->analysis->occ.items[occurrence];
    const int owner = octave_lsp_scope_resolve(input->analysis, name, occ->scope);
    if (owner < 0 || occ->command) return false;
    const unsigned flags = octave_lsp_scope_flags(&input->analysis->scopes.items[owner], name);
    const char *role = flags & OCTAVE_LSP_PARAMETER ? "parameter" :
                       flags & OCTAVE_LSP_OUTPUT ? "output" :
                       flags & OCTAVE_LSP_GLOBAL ? "global or persistent variable" : "variable";
    str_appendf(out, "(%s) ", role);
    append_quoted(out, name);
    Str type = {0};
    octave_lsp_variable_class(input, path, index, &type);
    if (type.len) {
        str_append(out, SV_LIT(": "));
        append_quoted(out, str_view(&type));
    }
    str_free(&type);
    return true;
}

static bool local_hover(const OctaveLspOutlineInput *input, const StrView *lines, size_t count, StrView name, Str *out) {
    for (size_t i = 0; i < input->analysis->functions.len; ++i) {
        const OctaveLspFunction *function = &input->analysis->functions.items[i];
        if (!sv_eq(function->name, name)) continue;
        str_set(out, SV_LIT("```octave\nfunction "));
        octave_lsp_function_signature(input->nodes, input->tokens, function->node, function->name, out);
        str_append(out, SV_LIT("\n```\n"));
        OctaveLspRange range;
        if (octave_lsp_node_range(&input->nodes->items[function->node], input->tokens, input->line_starts,
                                  input->line_count, &range)) {
            Str help = {0};
            octave_lsp_function_help(lines, count, range.line, i == 0, &help);
            if (help.len) {
                str_append(out, SV_LIT("\n```text\n"));
                str_append(out, str_view(&help));
                str_append(out, SV_LIT("```\n\n"));
            }
            str_free(&help);
        }
        str_append(out, function->method ? SV_LIT("method in this file") : SV_LIT("function in this file"));
        return true;
    }
    return false;
}

static StrView *list_views(const StrList *list) {
    StrView *views = xcalloc(list->len, sizeof(*views));
    for (size_t i = 0; i < list->len; ++i) views[i] = str_view(&list->items[i]);
    return views;
}

static bool external_hover(const OctaveTokenBuffer *tokens, StrView path, StrView name, Str *out) {
    StrList dirs = {0}, imports = {0}, candidates = {0};
    octave_lsp_search_path(tokens, path, &dirs);
    octave_lsp_imports(tokens, &imports);
    StrView *dir_views = list_views(&dirs), *import_views = list_views(&imports);
    OctaveLspNativeDoc doc;
    octave_lsp_doc_resolve(name, dir_views, dirs.len, import_views, imports.len, &candidates, &doc);
    bool found = doc.found;
    if (found) {
        document_markdown(&doc, out);
    } else {
        Str package = {0};
        if (octave_lsp_package_directory(name, dir_views, dirs.len, &package)) {
            found = true;
            str_append(out, SV_LIT("package "));
            append_quoted(out, name);
            str_append(out, SV_LIT(" -- *"));
            str_append(out, str_view(&package));
            str_push(out, '*');
        } else if (candidates.len > 1 && !OctaveVocabFind(name.ptr, name.len)) {
            found = true;
            append_quoted(out, name);
            str_append(out, SV_LIT(" is ambiguous:"));
            for (size_t i = 0; i < candidates.len; ++i) {
                str_push(out, ' ');
                append_quoted(out, str_view(&candidates.items[i]));
            }
        }
        str_free(&package);
    }
    octave_lsp_doc_free(&doc);
    free(import_views);
    free(dir_views);
    strlist_free(&candidates);
    strlist_free(&imports);
    strlist_free(&dirs);
    return found;
}

static bool builtin_hover(StrView name, Str *out) {
    const OctaveVocabEntry *entry = OctaveVocabFind(name.ptr, name.len);
    if (!entry) return false;
    const StrView usage = sv_from_cstr(entry->usage);
    if (usage.len) {
        str_append(out, SV_LIT("```octave\n"));
        str_append(out, usage);
        if (!sv_ends_with(usage, SV_LIT("\n"))) str_push(out, '\n');
        str_append(out, SV_LIT("```\n"));
    }
    str_append(out, entry->builtin ? SV_LIT("Octave built-in function ") : SV_LIT("Octave function "));
    append_quoted(out, name);
    str_append(out, SV_LIT(" -- `help "));
    str_append(out, name);
    str_append(out, SV_LIT("` for the documentation"));
    return true;
}

void octave_lsp_hover(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                      StrView path, int line, int col, OctaveLspNativeHover *out) {
    *out = (OctaveLspNativeHover){0};
    const int index = octave_lsp_token_at(input->tokens, line, col);
    if (index < 0) return;
    const OctaveLexToken *token = &input->tokens->items[index];
    octave_lsp_token_range(token, &out->range);
    const StrView name = str_view(&token->text);
    if (token->kind == OCTAVE_TOKEN_StructElt) {
        OctaveLspNativeDoc member;
        octave_lsp_member_at(input, path, index, NULL, &member);
        if (member.found) {
            document_markdown(&member, &out->text);
        } else {
            str_append(&out->text, SV_LIT("field "));
            append_quoted(&out->text, name);
        }
        octave_lsp_doc_free(&member);
        out->found = true;
        return;
    }
    out->found = (token->kind == OCTAVE_TOKEN_Name && variable_hover(input, path, index, name, &out->text)) ||
                 local_hover(input, lines, count, name, &out->text) ||
                 external_hover(input->tokens, path, name, &out->text) ||
                 builtin_hover(name, &out->text);
}
