#include "csharp_lsp_doc_text.h"

#include "csharp_syntax_metadata.h"
#include "csharp_syntax_text.h"

#include <ctype.h>

#define K(name) CS_SYNTAX_KIND_##name

enum {
    CS_LSP_DOC_CODE_START = 0x1c,
    CS_LSP_DOC_CODE_END = 0x1d,
    CS_LSP_DOC_PARAGRAPH = 0x1e,
};

typedef struct {
    Str summary;
    Str remarks;
    Str parameters;
    Str returns;
    Str value;
    Str exceptions;
} CsLspDocText;

typedef struct {
    const CsLspDocOps* ops;
    CsGreenText source;
} DocWalk;

void cs_lsp_doc_collapse_spaces(StrView text, Str* out) {
    bool space = false;
    bool started = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (isspace((unsigned char)c)) {
            space = true;
            continue;
        }
        if (space && started) str_append_cstr(out, " ");
        str_append_n(out, &c, 1);
        space = false;
        started = true;
    }
}

static void append_block(Str* out, StrView prefix, StrView text) {
    if (!text.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, prefix);
    str_append(out, text);
}

static size_t line_end(StrView text, size_t start) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') ++end;
    return end;
}

static void code_block(StrView text, Str* out) {
    size_t first = text.len;
    size_t last = 0;
    size_t indent = text.len;
    for (size_t start = 0; start < text.len;) {
        size_t end = line_end(text, start);
        size_t content = start;
        while (content < end && (text.ptr[content] == ' ' || text.ptr[content] == '\t')) ++content;
        if (content < end) {
            if (first == text.len) first = start;
            last = end;
            if (content - start < indent) indent = content - start;
        }
        start = end + 1;
    }
    if (first == text.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append_cstr(out, "```\n");
    for (size_t start = first; start < last;) {
        size_t end = line_end(text, start);
        if (start != first) str_append_cstr(out, "\n");
        if (end - start > indent) str_append(out, sv_sub(text, start + indent, end - start - indent));
        start = end + 1;
    }
    str_append_cstr(out, "\n```");
}

static void append_paragraph(Str* out, StrView text) {
    Str collapsed = STR_INIT;
    cs_lsp_doc_collapse_spaces(text, &collapsed);
    append_block(out, SV_LIT(""), str_view(&collapsed));
    str_free(&collapsed);
}

static void markdown_blocks(StrView marked, Str* out) {
    size_t start = 0;
    for (size_t i = 0; i < marked.len; ++i) {
        char c = marked.ptr[i];
        if (c != CS_LSP_DOC_PARAGRAPH && c != CS_LSP_DOC_CODE_START) continue;
        append_paragraph(out, sv_sub(marked, start, i - start));
        if (c == CS_LSP_DOC_CODE_START) {
            start = i + 1;
            while (i + 1 < marked.len && marked.ptr[i + 1] != CS_LSP_DOC_CODE_END) ++i;
            code_block(sv_sub(marked, start, i + 1 - start), out);
            if (i + 1 == marked.len) return;
            ++i;
        }
        start = i + 1;
    }
    append_paragraph(out, sv_tail(marked, start));
}

static void list_entry(Str* out, StrView attribute, StrView text) {
    str_append_cstr(out, "\n- `");
    str_append(out, attribute);
    str_append_cstr(out, "`");
    if (!text.len) return;
    str_append_cstr(out, ": ");
    str_append(out, text);
}

static void cs_lsp_doc_add(CsLspDocText* doc, StrView tag, StrView attribute, StrView marked) {
    if (sv_eq_cstr(tag, "summary")) {
        markdown_blocks(marked, &doc->summary);
    } else if (sv_eq_cstr(tag, "remarks")) {
        markdown_blocks(marked, &doc->remarks);
    } else if (sv_eq_cstr(tag, "value")) {
        markdown_blocks(marked, &doc->value);
    } else if (sv_eq_cstr(tag, "returns")) {
        str_free(&doc->returns);
        markdown_blocks(marked, &doc->returns);
    } else if (sv_eq_cstr(tag, "param") || sv_eq_cstr(tag, "exception")) {
        const bool parameter = sv_eq_cstr(tag, "param");
        Str text = STR_INIT;
        markdown_blocks(marked, &text);
        if (!parameter || text.len)
            list_entry(parameter ? &doc->parameters : &doc->exceptions, attribute, str_view(&text));
        str_free(&text);
    }
}

static void cs_lsp_doc_render(const CsLspDocText* doc, Str* out) {
    append_block(out, SV_LIT(""), str_view(&doc->summary));
    append_block(out, SV_LIT(""), str_view(&doc->remarks));
    append_block(out, SV_LIT("**Parameters**"), str_view(&doc->parameters));
    append_block(out, SV_LIT("**Returns:** "), str_view(&doc->returns));
    append_block(out, SV_LIT("**Value:** "), str_view(&doc->value));
    append_block(out, SV_LIT("**Exceptions**"), str_view(&doc->exceptions));
}

static void cs_lsp_doc_free(CsLspDocText* doc) {
    str_free(&doc->summary);
    str_free(&doc->remarks);
    str_free(&doc->parameters);
    str_free(&doc->returns);
    str_free(&doc->value);
    str_free(&doc->exceptions);
}

static CsTreeFieldRange fields(const DocWalk* walk, const void* node, unsigned id) {
    if (!node) return (CsTreeFieldRange){0};
    CsTreeNodeView view = walk->ops->nodes.view(node);
    return cs_tree_field_range(view.green, id, view.child_count);
}

static const void* field(const DocWalk* walk, const void* node, unsigned id) {
    CsTreeFieldRange range = fields(walk, node, id);
    return range.count ? walk->ops->nodes.child(node, range.first) : NULL;
}

static void append_bytes(void* context, const char* bytes, size_t size) {
    str_append_n(context, bytes, size);
}

static void append_utf16(Str* out, CsGreenText text) {
    cs_syntax_utf16_to_utf8(text.data, text.size, append_bytes, out);
}

void cs_lsp_doc_join_lines(const void* context, size_t count, StrView (*line)(const void*, size_t), Str* out) {
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append_cstr(out, "\n");
        str_append(out, line(context, i));
    }
}

void cs_lsp_doc_token_value(const CsGreenNode* token, Str* out) {
    if (!token) return;
    append_utf16(out, token->kind == K(IdentifierToken) ? token->value_text : token->text);
}

static void source_span(CsGreenText source, CsTreeNodeView view, Str* out) {
    int start = view.position + cs_green_trivia_width(view.green, false);
    int end = view.position + view.green->full_width - cs_green_trivia_width(view.green, true);
    size_t first = start < 0 ? 0 : (size_t)start;
    size_t last = end < 0 ? 0 : (size_t)end;
    if (first >= source.size || last <= first) return;
    if (last > source.size) last = source.size;
    append_utf16(out, (CsGreenText){source.data + first, last - first});
}

void cs_lsp_doc_source_text(CsGreenText source, const CsPositionedNode* node, Str* out) {
    if (node) source_span(source, cs_tree_positioned_view(node), out);
}

static void append_source(const DocWalk* walk, const void* node, Str* out) {
    if (node) source_span(walk->source, walk->ops->nodes.view(node), out);
}

static void element_tag(const DocWalk* walk, const void* element, Str* tag) {
    const void* start = field(walk, element, walk->ops->start_tag);
    append_source(walk, field(walk, start, walk->ops->name), tag);
}

static void element_attribute(const DocWalk* walk, const void* element, Str* out) {
    const void* start = field(walk, element, walk->ops->start_tag);
    CsTreeFieldRange attrs = fields(walk, start, walk->ops->attributes);
    for (size_t i = 0; i < attrs.count; ++i) {
        const void* attr = walk->ops->nodes.child(start, attrs.first + i);
        CsSyntaxKind kind = walk->ops->nodes.view(attr).green->kind;
        if (kind == K(XmlCrefAttribute) || kind == K(XmlNameAttribute)) {
            unsigned id = kind == K(XmlCrefAttribute) ? walk->ops->cref : walk->ops->identifier;
            append_source(walk, field(walk, attr, id), out);
            return;
        }
    }
}

static void empty_element(const DocWalk* walk, const void* node, Str* out) {
    CsTreeFieldRange attrs = fields(walk, node, walk->ops->attributes);
    for (size_t i = 0; i < attrs.count; ++i) {
        const void* attr = walk->ops->nodes.child(node, attrs.first + i);
        CsSyntaxKind kind = walk->ops->nodes.view(attr).green->kind;
        if (kind == K(XmlCrefAttribute) || kind == K(XmlNameAttribute)) {
            unsigned id = kind == K(XmlCrefAttribute) ? walk->ops->cref : walk->ops->identifier;
            str_append_cstr(out, "`");
            append_source(walk, field(walk, attr, id), out);
            str_append_cstr(out, "`");
        } else if (kind == K(XmlTextAttribute)) {
            str_append_cstr(out, "`");
            CsTreeFieldRange tokens = fields(walk, attr, walk->ops->text_tokens);
            for (size_t j = 0; j < tokens.count; ++j) {
                const void* token = walk->ops->nodes.child(attr, tokens.first + j);
                append_utf16(out, walk->ops->nodes.view(token).green->value_text);
            }
            str_append_cstr(out, "`");
        }
    }
}

static void xml_markdown(const DocWalk* walk, const void* node, Str* out, bool code);

static void element_content(const DocWalk* walk, const void* element, Str* out, bool code) {
    CsTreeFieldRange content = fields(walk, element, walk->ops->content);
    for (size_t i = 0; i < content.count; ++i)
        xml_markdown(walk, walk->ops->nodes.child(element, content.first + i), out, code);
}

static void element_markdown(const DocWalk* walk, const void* element, Str* out, bool code) {
    Str tag = STR_INIT;
    Str inner = STR_INIT;
    element_tag(walk, element, &tag);
    StrView name = str_view(&tag);
    bool code_tag = sv_eq_cstr(name, "code");
    element_content(walk, element, &inner, code || code_tag);
    StrView text = str_view(&inner);
    const char* fence = NULL;
    if (sv_eq_cstr(name, "c")) fence = "`";
    else if (sv_eq_cstr(name, "b") || sv_eq_cstr(name, "strong")) fence = "**";
    else if (sv_eq_cstr(name, "i") || sv_eq_cstr(name, "em")) fence = "*";

    if (fence) {
        str_append_cstr(out, fence);
        cs_lsp_doc_collapse_spaces(text, out);
        str_append_cstr(out, fence);
    } else if (code_tag || sv_eq_cstr(name, "para")) {
        const char start = code_tag ? CS_LSP_DOC_CODE_START : CS_LSP_DOC_PARAGRAPH;
        const char end = code_tag ? CS_LSP_DOC_CODE_END : CS_LSP_DOC_PARAGRAPH;
        str_append_n(out, &start, 1);
        str_append(out, text);
        str_append_n(out, &end, 1);
    } else {
        str_append(out, text);
    }
    str_free(&inner);
    str_free(&tag);
}

static void xml_markdown(const DocWalk* walk, const void* node, Str* out, bool code) {
    CsTreeNodeView view = walk->ops->nodes.view(node);
    CsSyntaxKind kind = view.green->kind;
    if (view.green->type == CS_GREEN_TOKEN) {
        if (kind == K(XmlTextLiteralToken) || kind == K(XmlEntityLiteralToken))
            append_utf16(out, view.green->value_text);
        else if (kind == K(XmlTextLiteralNewLineToken))
            str_append_cstr(out, code ? "\n" : " ");
    } else if (kind == K(XmlEmptyElement)) {
        empty_element(walk, node, out);
    } else if (kind == K(XmlElement)) {
        element_markdown(walk, node, out, code);
    } else {
        for (size_t i = 0; i < view.child_count; ++i)
            xml_markdown(walk, walk->ops->nodes.child(node, i), out, code);
    }
}

void cs_lsp_doc_summary(const CsLspDocOps* ops, CsGreenText source, const void* declaration, Str* out) {
    const CsPositionedNode* first = cs_tree_edge_token(&ops->nodes, declaration, false);
    if (!first) return;
    DocWalk walk = {ops, source};
    CsLspDocText doc = {0};
    for (size_t i = 0; i < first->leading.count; ++i) {
        const CsPositionedNode* structure = first->leading.items[i].structure;
        if (!structure) continue;
        CsTreeNodeView view = ops->nodes.view(structure);
        if (view.green->kind != K(SingleLineDocumentationCommentTrivia) &&
            view.green->kind != K(MultiLineDocumentationCommentTrivia)) continue;
        for (size_t j = 0; j < view.child_count; ++j) {
            const void* child = ops->nodes.child(structure, j);
            if (ops->nodes.view(child).green->kind != K(XmlElement)) continue;
            Str tag = STR_INIT;
            Str marked = STR_INIT;
            Str attribute = STR_INIT;
            element_tag(&walk, child, &tag);
            element_content(&walk, child, &marked, false);
            if (sv_eq_cstr(str_view(&tag), "param") || sv_eq_cstr(str_view(&tag), "exception"))
                element_attribute(&walk, child, &attribute);
            cs_lsp_doc_add(&doc, str_view(&tag), str_view(&attribute), str_view(&marked));
            str_free(&attribute);
            str_free(&marked);
            str_free(&tag);
        }
    }
    cs_lsp_doc_render(&doc, out);
    cs_lsp_doc_free(&doc);
}

const CsLspDocOps cs_lsp_documentation_ops = {
    {cs_tree_positioned_view, cs_tree_positioned_child},
    CS_FIELD_StartTag,
    CS_FIELD_Name,
    CS_FIELD_Attributes,
    CS_FIELD_Cref,
    CS_FIELD_Identifier,
    CS_FIELD_TextTokens,
    CS_FIELD_Content,
};
