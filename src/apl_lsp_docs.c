#include "apl_lsp_docs.h"

#include <ctype.h>

StrView apl_lsp_comment_text(StrView comment) {
    if (sv_starts_with(comment, SV_LIT("⍝"))) comment = sv_tail(comment, SV_LIT("⍝").len);
    else if (sv_starts_with(comment, SV_LIT("#!"))) comment = sv_tail(comment, 2);
    if (comment.len && comment.ptr[0] == ' ') comment = sv_tail(comment, 1);
    while (comment.len && (comment.ptr[comment.len - 1] == ' ' || comment.ptr[comment.len - 1] == '\r'))
        comment.len--;
    return comment;
}

static bool comment_only(const AplTokens *line) {
    return line->len == 1 && line->items[0].kind == APL_TOK_COMMENT;
}

static bool blank_comment(const AplTokens *line) {
    const StrView text = apl_lsp_comment_text(line->items[0].text);
    for (size_t i = 0; i < text.len; i++) {
        if (!isspace((unsigned char)text.ptr[i])) return false;
    }
    return true;
}

Str apl_lsp_comment_doc(const AplTokens *lines, size_t count, size_t line, bool above) {
    Str doc = STR_INIT;
    if (line >= count) return doc;

    size_t first = above ? line : line + 1;
    size_t end = first;
    if (above) {
        while (first && comment_only(&lines[first - 1])) first--;
    } else {
        while (end < count && comment_only(&lines[end])) end++;
    }
    while (first < end && blank_comment(&lines[first])) first++;
    while (end > first && blank_comment(&lines[end - 1])) end--;
    for (size_t i = first; i < end; i++) {
        if (i > first) str_push(&doc, '\n');
        str_append(&doc, apl_lsp_comment_text(lines[i].items[0].text));
    }
    return doc;
}

void apl_lsp_visit_comment_folds(const AplTokens *lines, size_t count, AplCommentFoldVisit visit, void *context) {
    size_t first = 0;
    for (size_t i = 0; i < count; i++) {
        if (comment_only(&lines[i])) continue;
        if (i - first > 1) visit(first, i - 1, context);
        first = i + 1;
    }
    if (count - first > 1) visit(first, count - 1, context);
}

static const char *kind_name(AplDefinitionKind kind) {
    switch (kind) {
    case APL_DEF_TRADFN: return "tradfn";
    case APL_DEF_TRADOP: return "operator (tradfn)";
    case APL_DEF_DFN: return "dfn";
    case APL_DEF_DOP: return "dop (dfn operator)";
    case APL_DEF_NAMESPACE: return "namespace";
    case APL_DEF_CLASS: return "class";
    case APL_DEF_VARIABLE: return "variable";
    case APL_DEF_LABEL: return "label";
    }
    return "";
}

Str apl_lsp_definition_markdown(const AplDefinitionDoc *definition) {
    Str out = str_from(SV_LIT("```apl\n"));
    str_append(&out, definition->header.len ? definition->header : definition->name);
    str_appendf(&out, "\n```\n*%s*", kind_name(definition->kind));
    if (!sv_eq(definition->qualified, definition->name)) {
        str_append(&out, SV_LIT(" `"));
        str_append(&out, definition->qualified);
        str_push(&out, '`');
    }
    str_push(&out, '\n');
    if (definition->doc.len) {
        str_push(&out, '\n');
        str_append(&out, definition->doc);
        str_push(&out, '\n');
    }
    if (definition->path.len) {
        size_t basename = definition->path.len;
        while (basename && definition->path.ptr[basename - 1] != '/' &&
               definition->path.ptr[basename - 1] != '\\') basename--;
        str_append(&out, SV_LIT("\n_"));
        str_append(&out, sv_tail(definition->path, basename));
        str_appendf(&out, ":%lld_\n", (long long)definition->declaration_line + 1);
    }
    return out;
}
