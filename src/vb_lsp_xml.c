#include "vb_lsp_xml.h"

#include <ctype.h>
#include <stdlib.h>

typedef struct VbXmlAttr {
    Str name, value;
} VbXmlAttr;

typedef struct VbXmlNode VbXmlNode;
struct VbXmlNode {
    Str tag, text;
    ARRAY(VbXmlAttr) attrs;
    ARRAY(VbXmlNode) children;
};

static Str lower(StrView source) {
    Str out = str_from(source);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

static StrView trim(StrView source) {
    size_t start = 0, end = source.len;
    while (start < end && isspace((unsigned char)source.ptr[start])) start++;
    while (end > start && isspace((unsigned char)source.ptr[end - 1])) end--;
    return sv_sub(source, start, end - start);
}

static Str unescape(StrView source) {
    static const struct { const char *name; char value; } entities[] = {
        {"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}
    };
    Str out = STR_INIT;
    for (size_t i = 0; i < source.len;) {
        if (source.ptr[i] == '&') {
            bool matched = false;
            for (size_t j = 0; j < sizeof(entities) / sizeof(entities[0]); j++) {
                StrView name = sv_from_cstr(entities[j].name);
                if (!sv_starts_with(sv_tail(source, i), name)) continue;
                str_push(&out, entities[j].value);
                i += name.len;
                matched = true;
                break;
            }
            if (matched) continue;
        }
        str_push(&out, source.ptr[i++]);
    }
    return out;
}

static const Str *xml_attr(const VbXmlNode *node, const char *name) {
    for (size_t i = node->attrs.len; i > 0; i--) {
        const VbXmlAttr *attr = &node->attrs.items[i - 1];
        if (sv_eq_cstr(str_view(&attr->name), name)) return &attr->value;
    }
    return NULL;
}

static VbXmlNode parse_open_tag(StrView inner) {
    VbXmlNode node = {0};
    size_t p = 0;
    while (p < inner.len && !isspace((unsigned char)inner.ptr[p])) p++;
    node.tag = lower(sv_sub(inner, 0, p));
    while (p < inner.len) {
        while (p < inner.len && isspace((unsigned char)inner.ptr[p])) p++;
        size_t q = p;
        while (q < inner.len && inner.ptr[q] != '=' && !isspace((unsigned char)inner.ptr[q])) q++;
        StrView name = sv_sub(inner, p, q - p);
        while (q < inner.len && (inner.ptr[q] == '=' || isspace((unsigned char)inner.ptr[q]))) q++;
        if (q < inner.len && (inner.ptr[q] == '"' || inner.ptr[q] == '\'')) {
            size_t end = sv_find_char(inner, inner.ptr[q], q + 1);
            size_t value_end = end == SV_NPOS ? inner.len : end;
            if (name.len) {
                VbXmlAttr attr = {lower(name), unescape(sv_sub(inner, q + 1, value_end - q - 1))};
                array_push(&node.attrs, attr);
            }
            p = end == SV_NPOS ? inner.len : end + 1;
        } else {
            p = q + 1;
        }
    }
    return node;
}

static VbXmlNode xml_parse(StrView source) {
    VbXmlNode root = {0};
    root.tag = str_from_cstr("#root");
    ARRAY(VbXmlNode *) stack = ARRAY_INIT;
    array_push(&stack, &root);
    size_t i = 0;
    while (i < source.len) {
        VbXmlNode *parent = stack.items[stack.len - 1];
        if (source.ptr[i] != '<') {
            size_t next = sv_find_char(source, '<', i);
            if (next == SV_NPOS) next = source.len;
            VbXmlNode node = {0};
            node.text = unescape(sv_sub(source, i, next - i));
            array_push(&parent->children, node);
            i = next;
            continue;
        }
        size_t close_index = sv_find_char(source, '>', i);
        if (close_index == SV_NPOS) break;
        StrView inner = sv_sub(source, i + 1, close_index - i - 1);
        i = close_index + 1;
        if (!inner.len || inner.ptr[0] == '!' || inner.ptr[0] == '?') continue;
        if (inner.ptr[0] == '/') {
            Str tag = lower(trim(sv_tail(inner, 1)));
            for (size_t k = stack.len; k-- > 1;) {
                if (!sv_eq(str_view(&stack.items[k]->tag), str_view(&tag))) continue;
                stack.len = k;
                break;
            }
            str_free(&tag);
            continue;
        }
        bool self_closing = inner.ptr[inner.len - 1] == '/';
        if (self_closing) inner.len--;
        VbXmlNode node = parse_open_tag(inner);
        array_push(&parent->children, node);
        if (!self_closing) array_push(&stack, &parent->children.items[parent->children.len - 1]);
    }
    array_free(&stack);
    return root;
}

static void xml_free(VbXmlNode *node) {
    for (size_t i = 0; i < node->children.len; i++) xml_free(&node->children.items[i]);
    for (size_t i = 0; i < node->attrs.len; i++) {
        str_free(&node->attrs.items[i].name);
        str_free(&node->attrs.items[i].value);
    }
    array_free(&node->children);
    array_free(&node->attrs);
    str_free(&node->tag);
    str_free(&node->text);
}

static bool tag_is(const VbXmlNode *node, const char *tag) {
    return sv_eq_cstr(str_view(&node->tag), tag);
}

static StrView attr_view(const VbXmlNode *node, const char *name) {
    const Str *value = xml_attr(node, name);
    return value ? str_view(value) : SV_LIT("");
}

static StrView cref_name(StrView cref) {
    if (cref.len > 2 && cref.ptr[1] == ':') cref = sv_tail(cref, 2);
    return sv_sub(cref, 0, sv_find_char(cref, '(', 0));
}

static void raw_text(const VbXmlNode *node, Str *out) {
    if (!node->tag.len) {
        str_append(out, str_view(&node->text));
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) raw_text(&node->children.items[i], out);
}

static bool next_line(StrView *source, StrView *line) {
    if (!sv_split_next(source, '\n', line)) return false;
    if (line->len && line->ptr[line->len - 1] == '\r') line->len--;
    return true;
}

static void append_dedented(Str *out, StrView source) {
    StrView rest = source, line;
    size_t common = SV_NPOS;
    size_t first = 0, last = 0, index = 0;
    while (next_line(&rest, &line)) {
        if (trim(line).len) {
            if (common == SV_NPOS) first = index;
            last = index;
            size_t indent = 0;
            while (indent < line.len && (line.ptr[indent] == ' ' || line.ptr[indent] == '\t')) indent++;
            if (indent < common) common = indent;
        }
        index++;
    }
    if (common == SV_NPOS) return;
    rest = source;
    for (index = 0; index <= last && next_line(&rest, &line); index++) {
        if (index < first) continue;
        if (index > first) str_push(out, '\n');
        str_append(out, line.len >= common ? sv_tail(line, common) : trim(line));
    }
}

static void append_code(const VbXmlNode *node, Str *out) {
    Str text = STR_INIT;
    raw_text(node, &text);
    str_append_cstr(out, "\n\n```vb\n");
    append_dedented(out, str_view(&text));
    str_append_cstr(out, "\n```\n\n");
    str_free(&text);
}

static void append_ticks(Str *out, StrView text) {
    str_push(out, '`');
    str_append(out, text);
    str_push(out, '`');
}

static void append_inline(const VbXmlNode *node, Str *out);

static void append_link(const VbXmlNode *node, Str *out) {
    const Str *href = xml_attr(node, "href");
    const Str *cref = xml_attr(node, "cref");
    const Str *langword = xml_attr(node, "langword");
    Str label_text = STR_INIT;
    append_inline(node, &label_text);
    StrView label = trim(str_view(&label_text));
    if (href) {
        StrView url = str_view(href);
        str_push(out, '[');
        str_append(out, label.len ? label : url);
        str_append_cstr(out, "](");
        str_append(out, url);
        str_push(out, ')');
    } else if (cref && !label.len) {
        append_ticks(out, cref_name(str_view(cref)));
    } else if (!cref && langword) {
        append_ticks(out, str_view(langword));
    } else {
        str_append(out, label);
    }
    str_free(&label_text);
}

static void append_list(const VbXmlNode *node, Str *out) {
    str_push(out, '\n');
    for (size_t i = 0; i < node->children.len; i++) {
        const VbXmlNode *item = &node->children.items[i];
        if (!tag_is(item, "item") && !tag_is(item, "listheader")) continue;
        const VbXmlNode *term = NULL, *description = NULL;
        for (size_t j = 0; j < item->children.len; j++) {
            const VbXmlNode *part = &item->children.items[j];
            if (tag_is(part, "term")) term = part;
            if (tag_is(part, "description")) description = part;
        }
        Str title = STR_INIT, detail = STR_INIT;
        if (term) append_inline(term, &title);
        if (description) append_inline(description, &detail);
        if (!term && !description) append_inline(item, &detail);
        StrView name = trim(str_view(&title)), body = trim(str_view(&detail));
        str_append_cstr(out, "\n- ");
        if (name.len) {
            str_append_cstr(out, "**");
            str_append(out, name);
            str_append_cstr(out, "**");
            if (body.len) str_append_cstr(out, ": ");
        }
        str_append(out, body);
        str_free(&title);
        str_free(&detail);
    }
    str_append_cstr(out, "\n\n");
}

static void append_collapsed(Str *out, StrView text) {
    bool space = false;
    for (size_t i = 0; i < text.len; i++) {
        if (isspace((unsigned char)text.ptr[i])) {
            space = true;
            continue;
        }
        if (space) str_push(out, ' ');
        space = false;
        str_push(out, text.ptr[i]);
    }
    if (space) str_push(out, ' ');
}

static void append_inline(const VbXmlNode *node, Str *out) {
    for (size_t i = 0; i < node->children.len; i++) {
        const VbXmlNode *child = &node->children.items[i];
        if (!child->tag.len) {
            append_collapsed(out, str_view(&child->text));
        } else if (tag_is(child, "c")) {
            Str text = STR_INIT;
            raw_text(child, &text);
            append_ticks(out, trim(str_view(&text)));
            str_free(&text);
        } else if (tag_is(child, "code")) {
            append_code(child, out);
        } else if (tag_is(child, "para") || tag_is(child, "p")) {
            Str text = STR_INIT;
            append_inline(child, &text);
            str_append_cstr(out, "\n\n");
            str_append(out, trim(str_view(&text)));
            str_append_cstr(out, "\n\n");
            str_free(&text);
        } else if (tag_is(child, "br")) {
            str_push(out, '\n');
        } else if (tag_is(child, "see") || tag_is(child, "seealso")) {
            append_link(child, out);
        } else if (tag_is(child, "paramref") || tag_is(child, "typeparamref")) {
            const Str *name = xml_attr(child, "name");
            if (name) append_ticks(out, str_view(name));
        } else if (tag_is(child, "list")) {
            append_list(child, out);
        } else {
            append_inline(child, out);
        }
    }
}

static Str tidy_markdown(StrView source) {
    Str out = STR_INIT;
    bool fence = false, blank = false;
    StrView line;
    while (next_line(&source, &line)) {
        bool marker = sv_starts_with(line, SV_LIT("```"));
        if (marker) fence = !fence;
        if (!fence && !marker) line = trim(line);
        bool skip = !fence && !marker && !line.len;
        if (!skip || (!blank && out.len)) {
            str_append(&out, line);
            str_push(&out, '\n');
        }
        blank = skip;
    }
    size_t end = out.len;
    while (end && (out.ptr[end - 1] == '\n' || out.ptr[end - 1] == ' ')) end--;
    str_truncate(&out, end);
    return out;
}

static Str render_node(const VbXmlNode *node, bool code) {
    Str raw = STR_INIT;
    if (code) append_code(node, &raw);
    else append_inline(node, &raw);
    Str out = tidy_markdown(str_view(&raw));
    str_free(&raw);
    return out;
}

static void append_block(Str *out, StrView block) {
    if (!block.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, block);
}

static void append_section(Str *out, const char *heading, const Str *body) {
    if (!body->len) return;
    append_block(out, sv_from_cstr(heading));
    str_append(out, str_view(body));
}

static Str render_summary(const VbXmlNode *root) {
    bool any_tag = false;
    Str summary = STR_INIT;
    for (size_t i = 0; i < root->children.len; i++) {
        const VbXmlNode *node = &root->children.items[i];
        if (node->tag.len) any_tag = true;
        if (!tag_is(node, "summary")) continue;
        Str block = render_node(node, false);
        append_block(&summary, str_view(&block));
        str_free(&block);
    }
    return any_tag ? summary : render_node(root, false);
}

Str vb_lsp_doc_summary(StrView xml) {
    if (!trim(xml).len) return (Str)STR_INIT;
    VbXmlNode root = xml_parse(xml);
    Str summary = render_summary(&root);
    xml_free(&root);
    return summary;
}

Str vb_lsp_doc_first_sentence(StrView xml) {
    Str summary = vb_lsp_doc_summary(xml);
    for (size_t i = 0; i < summary.len; i++) if (summary.ptr[i] == '\n') summary.ptr[i] = ' ';
    size_t dot = sv_find(str_view(&summary), SV_LIT(". "), 0);
    if (dot != SV_NPOS) str_truncate(&summary, dot + 1);
    str_set(&summary, trim(str_view(&summary)));
    return summary;
}

Str vb_lsp_doc_param(StrView xml, StrView name) {
    VbXmlNode root = xml_parse(xml);
    Str out = STR_INIT;
    for (size_t i = 0; i < root.children.len; i++) {
        const VbXmlNode *node = &root.children.items[i];
        if (tag_is(node, "param") && sv_eq_ignore_ascii_case(attr_view(node, "name"), name)) {
            out = render_node(node, false);
            break;
        }
    }
    xml_free(&root);
    return out;
}

static void append_doc_item(Str *out, StrView name, StrView description, bool always_colon) {
    str_append_cstr(out, "\n- ");
    append_ticks(out, name);
    if (description.len || always_colon) str_append_cstr(out, ": ");
    str_append(out, description);
}

Str vb_lsp_doc_render(StrView xml) {
    if (!trim(xml).len) return (Str)STR_INIT;
    VbXmlNode root = xml_parse(xml);
    Str out = render_summary(&root);
    Str remarks = STR_INIT, returns = STR_INIT, value = STR_INIT, example = STR_INIT;
    Str params = STR_INIT, typeparams = STR_INIT, exceptions = STR_INIT;
    for (size_t i = 0; i < root.children.len; i++) {
        const VbXmlNode *node = &root.children.items[i];
        bool code = tag_is(node, "code");
        if (!node->tag.len || tag_is(node, "summary")) continue;
        Str block = render_node(node, code);
        StrView md = str_view(&block);
        if (tag_is(node, "remarks")) append_block(&remarks, md);
        else if (tag_is(node, "returns")) str_set(&returns, md);
        else if (tag_is(node, "value")) str_set(&value, md);
        else if (code || tag_is(node, "example")) append_block(&example, md);
        else if (tag_is(node, "param")) append_doc_item(&params, attr_view(node, "name"), md, false);
        else if (tag_is(node, "typeparam")) append_doc_item(&typeparams, attr_view(node, "name"), md, false);
        else if (tag_is(node, "exception")) append_doc_item(&exceptions, cref_name(attr_view(node, "cref")), md, true);
        str_free(&block);
    }
    append_block(&out, str_view(&remarks));
    append_section(&out, "**Type parameters**\n", &typeparams);
    append_section(&out, "**Parameters**\n", &params);
    append_section(&out, "**Value:** ", &value);
    append_section(&out, "**Returns:** ", &returns);
    append_section(&out, "**Exceptions**\n", &exceptions);
    append_section(&out, "**Example**\n\n", &example);
    str_free(&remarks);
    str_free(&returns);
    str_free(&value);
    str_free(&example);
    str_free(&params);
    str_free(&typeparams);
    str_free(&exceptions);
    xml_free(&root);
    return out;
}
