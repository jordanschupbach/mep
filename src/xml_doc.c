#include "xml_doc.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// -- Tree plumbing ----------------------------------------------------------------------

static XmlNode *new_node(XmlNodeType type, XmlNode *parent) {
    XmlNode *n = (XmlNode *)xcalloc(1, sizeof *n);
    n->type = type;
    n->parent = parent;
    return n;
}

static void free_node(XmlNode *n) {
    if (!n) return;
    str_free(&n->name);
    str_free(&n->value);
    for (size_t i = 0; i < n->nattrs; i++) {
        str_free(&n->attrs[i].name);
        str_free(&n->attrs[i].value);
    }
    free(n->attrs);
    for (size_t i = 0; i < n->nchildren; i++) free_node(n->children[i]);
    free(n->children);
    free(n);
}

static void insert_child_at(XmlNode *parent, size_t at, XmlNode *child) {
    parent->children =
        (XmlNode **)array_grow_(parent->children, &parent->children_cap, parent->nchildren + 1, sizeof *parent->children);
    memmove(parent->children + at + 1, parent->children + at, (parent->nchildren - at) * sizeof *parent->children);
    parent->children[at] = child;
    parent->nchildren++;
}

static XmlNode *append_child_node(XmlNode *parent, XmlNodeType type) {
    XmlNode *c = new_node(type, parent);
    insert_child_at(parent, parent->nchildren, c);
    return c;
}

static void push_attr(XmlNode *n, StrView name, StrView value) {
    n->attrs = (XmlAttr *)array_grow_(n->attrs, &n->attrs_cap, n->nattrs + 1, sizeof *n->attrs);
    n->attrs[n->nattrs].name = str_from(name);
    n->attrs[n->nattrs].value = str_from(value);
    n->nattrs++;
}

static bool name_is(const Str *s, const char *name) { return sv_eq(str_view(s), sv_from_cstr(name)); }

// -- xml_attribute -------------------------------------------------------------------------

bool xml_attr_valid(const XmlNode *owner, size_t index) { return owner != NULL && index < owner->nattrs; }

const char *xml_attr_as_string(const XmlNode *owner, size_t index, const char *def) {
    if (!xml_attr_valid(owner, index)) return def;
    return str_cstr(&owner->attrs[index].value);
}

int xml_attr_as_int(const XmlNode *owner, size_t index, int def) {
    if (!xml_attr_valid(owner, index)) return def;
    const Str *v = &owner->attrs[index].value;
    if (v->len == 0) return def;
    // std::stoi: strtol, failing (-> def) on no digits or on a value outside int.
    const char *s = str_cstr(v);
    char *end = NULL;
    errno = 0;
    const long r = strtol(s, &end, 10);
    if (end == s || errno == ERANGE || r < INT_MIN || r > INT_MAX) return def;
    return (int)r;
}

void xml_attr_set_value(XmlNode *owner, size_t index, const char *v) {
    if (xml_attr_valid(owner, index)) str_set(&owner->attrs[index].value, sv_from_cstr(v));
}

// -- xml_text --------------------------------------------------------------------------------

const char *xml_text_get(const XmlNode *n) {
    if (!n) return "";
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *c = n->children[i];
        if (c->type == XML_NODE_PCDATA || c->type == XML_NODE_CDATA) return str_cstr(&c->value);
    }
    return "";
}

void xml_text_set(XmlNode *n, const char *v) {
    if (!n) return;
    for (size_t i = 0; i < n->nchildren; i++) {
        XmlNode *c = n->children[i];
        if (c->type == XML_NODE_PCDATA || c->type == XML_NODE_CDATA) {
            str_set(&c->value, sv_from_cstr(v));
            return;
        }
    }
    XmlNode *t = append_child_node(n, XML_NODE_PCDATA);
    str_set(&t->value, sv_from_cstr(v));
}

// -- xml_node ----------------------------------------------------------------------------------

const char *xml_node_name(const XmlNode *n) { return n ? str_cstr(&n->name) : ""; }
const char *xml_node_value(const XmlNode *n) { return n ? str_cstr(&n->value) : ""; }
XmlNodeType xml_node_type(const XmlNode *n) { return n ? n->type : XML_NODE_NULL; }

XmlNode *xml_node_child(const XmlNode *n, const char *name) {
    if (!n) return NULL;
    for (size_t i = 0; i < n->nchildren; i++) {
        XmlNode *c = n->children[i];
        if (c->type == XML_NODE_ELEMENT && name_is(&c->name, name)) return c;
    }
    return NULL;
}

XmlNode *xml_node_first_child(const XmlNode *n) {
    if (!n || n->nchildren == 0) return NULL;
    return n->children[0];
}

XmlNode *xml_node_next_sibling(const XmlNode *n) {
    if (!n || !n->parent) return NULL;
    const XmlNode *p = n->parent;
    for (size_t i = 0; i < p->nchildren; i++) {
        if (p->children[i] == n) return i + 1 < p->nchildren ? p->children[i + 1] : NULL;
    }
    return NULL;
}

size_t xml_node_attribute(const XmlNode *n, const char *name) {
    if (!n) return XML_NO_ATTR;
    for (size_t i = 0; i < n->nattrs; i++)
        if (name_is(&n->attrs[i].name, name)) return i;
    return XML_NO_ATTR;
}

XmlNode *xml_node_append_element(XmlNode *n, const char *name) {
    if (!n) return NULL;
    XmlNode *c = append_child_node(n, XML_NODE_ELEMENT);
    str_set(&c->name, sv_from_cstr(name));
    return c;
}

XmlNode *xml_node_append_child(XmlNode *n, XmlNodeType type) {
    if (!n) return NULL;
    return append_child_node(n, type);
}

XmlNode *xml_node_insert_element_before(XmlNode *n, const char *name, const XmlNode *anchor) {
    if (!n) return NULL;
    XmlNode *c = new_node(XML_NODE_ELEMENT, n);
    str_set(&c->name, sv_from_cstr(name));
    size_t at = n->nchildren;  // anchor not found: append, a safe default
    for (size_t i = 0; i < n->nchildren; i++) {
        if (n->children[i] == anchor) {
            at = i;
            break;
        }
    }
    insert_child_at(n, at, c);
    return c;
}

void xml_node_set_value(XmlNode *n, const char *v) {
    if (n) str_set(&n->value, sv_from_cstr(v));
}

size_t xml_node_append_attribute(XmlNode *n, const char *name) {
    if (!n) return XML_NO_ATTR;
    push_attr(n, sv_from_cstr(name), SV_LIT(""));
    return n->nattrs - 1;
}

bool xml_node_remove_child(XmlNode *n, const XmlNode *child) {
    if (!n || !child) return false;
    for (size_t i = 0; i < n->nchildren; i++) {
        if (n->children[i] == child) {
            free_node(n->children[i]);
            memmove(n->children + i, n->children + i + 1, (n->nchildren - i - 1) * sizeof *n->children);
            n->nchildren--;
            return true;
        }
    }
    return false;
}

// -- xml_document -------------------------------------------------------------------------------

void xml_document_init(XmlDocument *doc) { doc->root = new_node(XML_NODE_DOCUMENT, NULL); }

void xml_document_free(XmlDocument *doc) {
    free_node(doc->root);
    doc->root = NULL;
}

void xml_document_reset(XmlDocument *doc) {
    xml_document_free(doc);
    xml_document_init(doc);
}

XmlNode *xml_document_element(const XmlDocument *doc) {
    for (XmlNode *c = xml_node_first_child(doc->root); c; c = xml_node_next_sibling(c))
        if (c->type == XML_NODE_ELEMENT) return c;
    return NULL;
}

// -- Parsing -------------------------------------------------------------------------------------

static bool is_name_char(unsigned char c) { return isalnum(c) || c == ':' || c == '_' || c == '-' || c == '.'; }

// Appends one decoded XML entity/character reference (the text right after
// '&', up to and including the terminating ';') as UTF-8 bytes.
// Unrecognized entities are passed through literally (matching real-world
// lenient parsers' behavior for the rare malformed-but-tolerated case,
// rather than aborting the whole parse).
static void append_entity(StrView src, size_t *i, Str *out) {
    const size_t semi = sv_find_char(src, ';', *i);
    if (semi == SV_NPOS) {
        str_push(out, '&');
        (*i)++;
        return;
    }
    // strtoul reads the entity text as a C string, as ent.c_str() was.
    Str ent = str_from(sv_sub(src, *i + 1, semi - *i - 1));
    const StrView ev = str_view(&ent);
    unsigned long cp = 0;
    bool numeric = false;
    if (ev.len > 0 && ev.ptr[0] == '#') {
        numeric = true;
        if (ev.len > 1 && (ev.ptr[1] == 'x' || ev.ptr[1] == 'X')) cp = strtoul(str_cstr(&ent) + 2, NULL, 16);
        else cp = strtoul(str_cstr(&ent) + 1, NULL, 10);
    } else if (sv_eq_cstr(ev, "amp")) {
        str_push(out, '&');
    } else if (sv_eq_cstr(ev, "lt")) {
        str_push(out, '<');
    } else if (sv_eq_cstr(ev, "gt")) {
        str_push(out, '>');
    } else if (sv_eq_cstr(ev, "quot")) {
        str_push(out, '"');
    } else if (sv_eq_cstr(ev, "apos")) {
        str_push(out, '\'');
    } else {
        // Unknown named entity -- pass through verbatim rather than drop or
        // abort (real-world producer error tolerance).
        str_push(out, '&');
        str_append(out, ev);
        str_push(out, ';');
    }
    if (numeric) {
        // Encode the codepoint as UTF-8 (no range check, as the C++ did).
        if (cp <= 0x7F) {
            str_push(out, (char)cp);
        } else if (cp <= 0x7FF) {
            str_push(out, (char)(0xC0 | (cp >> 6)));
            str_push(out, (char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            str_push(out, (char)(0xE0 | (cp >> 12)));
            str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
            str_push(out, (char)(0x80 | (cp & 0x3F)));
        } else {
            str_push(out, (char)(0xF0 | (cp >> 18)));
            str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
            str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
            str_push(out, (char)(0x80 | (cp & 0x3F)));
        }
    }
    str_free(&ent);
    *i = semi + 1;
}

static void decode_entities(StrView raw, Str *out) {
    str_clear(out);
    str_reserve(out, raw.len);
    size_t i = 0;
    while (i < raw.len) {
        if (raw.ptr[i] == '&') {
            append_entity(raw, &i, out);
        } else {
            str_push(out, raw.ptr[i]);
            i++;
        }
    }
}

typedef struct Parser {
    StrView s;
} Parser;

static bool at(const Parser *ps, size_t i, const char *lit) { return sv_starts_with(sv_tail(ps->s, i), sv_from_cstr(lit)); }

static size_t find_or_end(const Parser *ps, const char *lit, size_t from, size_t skip) {
    const size_t end = sv_find(ps->s, sv_from_cstr(lit), from);
    return end == SV_NPOS ? ps->s.len : end + skip;
}

// Skips whitespace, the XML declaration, comments, and processing
// instructions before the first real element -- none of these are
// represented in the tree on the read side (nothing ever queries a parsed
// document for its own declaration node; only the write side needs to
// produce one, via xml_node_append_child(XML_NODE_DECLARATION)).
static void skip_misc(const Parser *ps, size_t *i) {
    for (;;) {
        while (*i < ps->s.len && isspace((unsigned char)ps->s.ptr[*i])) (*i)++;
        if (*i + 1 < ps->s.len && ps->s.ptr[*i] == '<' && ps->s.ptr[*i + 1] == '?') {
            *i = find_or_end(ps, "?>", *i, 2);
            continue;
        }
        if (*i + 3 < ps->s.len && at(ps, *i, "<!--")) {
            *i = find_or_end(ps, "-->", *i, 3);
            continue;
        }
        break;
    }
}

static void parse_element(const Parser *ps, XmlNode *parent, size_t *i);

static void flush_text(XmlNode *parent, Str *text_run) {
    if (text_run->len == 0) return;
    XmlNode *t = append_child_node(parent, XML_NODE_PCDATA);
    decode_entities(str_view(text_run), &t->value);
    str_clear(text_run);
}

// Parses `parent`'s children starting at byte `*i` until a close tag (or end
// of input, tolerated the same way real-world lenient parsers handle a
// truncated/malformed tail).
static void parse_children(const Parser *ps, XmlNode *parent, size_t *i) {
    Str text_run = STR_INIT;
    const StrView s = ps->s;
    while (*i < s.len) {
        if (s.ptr[*i] != '<') {
            // The run up to the next '<' in one go.
            size_t end = *i;
            while (end < s.len && s.ptr[end] != '<') end++;
            str_append_n(&text_run, s.ptr + *i, end - *i);
            *i = end;
            continue;
        }
        if (at(ps, *i, "<!--")) {  // Comment.
            flush_text(parent, &text_run);
            *i = find_or_end(ps, "-->", *i, 3);
            continue;
        }
        if (at(ps, *i, "<![CDATA[")) {  // CDATA.
            flush_text(parent, &text_run);
            const size_t end = sv_find(s, SV_LIT("]]>"), *i);
            const size_t content_start = *i + 9;
            const size_t content_end = end == SV_NPOS ? s.len : end;
            XmlNode *cd = append_child_node(parent, XML_NODE_CDATA);
            str_set(&cd->value, sv_sub(s, content_start, content_end - content_start));
            *i = end == SV_NPOS ? s.len : end + 3;
            continue;
        }
        if (*i + 1 < s.len && s.ptr[*i + 1] == '?') {  // Processing instruction (e.g. a stray <?...?> mid-document).
            flush_text(parent, &text_run);
            *i = find_or_end(ps, "?>", *i, 2);
            continue;
        }
        if (*i + 1 < s.len && s.ptr[*i + 1] == '/') {  // Close tag.
            flush_text(parent, &text_run);
            const size_t end = sv_find_char(s, '>', *i);
            *i = end == SV_NPOS ? s.len : end + 1;
            str_free(&text_run);
            return;  // caller resumes right after this close tag
        }
        flush_text(parent, &text_run);  // Open (possibly self-closing) tag.
        parse_element(ps, parent, i);
    }
    str_free(&text_run);
}

static void parse_element(const Parser *ps, XmlNode *parent, size_t *i) {
    const StrView s = ps->s;
    (*i)++;  // consume '<'
    const size_t name_start = *i;
    while (*i < s.len && is_name_char((unsigned char)s.ptr[*i])) (*i)++;
    XmlNode *el = append_child_node(parent, XML_NODE_ELEMENT);
    str_set(&el->name, sv_sub(s, name_start, *i - name_start));
    Str attr_value = STR_INIT;
    for (;;) {
        while (*i < s.len && isspace((unsigned char)s.ptr[*i])) (*i)++;
        if (*i >= s.len) {
            str_free(&attr_value);
            return;
        }
        if (s.ptr[*i] == '/' && *i + 1 < s.len && s.ptr[*i + 1] == '>') {
            *i += 2;
            str_free(&attr_value);
            return;  // self-closing: no children to parse
        }
        if (s.ptr[*i] == '>') {
            (*i)++;
            break;
        }
        // Attribute: name, '=', quoted value.
        const size_t attr_name_start = *i;
        while (*i < s.len && is_name_char((unsigned char)s.ptr[*i])) (*i)++;
        const StrView attr_name = sv_sub(s, attr_name_start, *i - attr_name_start);
        if (attr_name.len == 0) {
            (*i)++;  // stray/unexpected byte -- skip forward rather than loop forever on malformed input
            continue;
        }
        while (*i < s.len && isspace((unsigned char)s.ptr[*i])) (*i)++;
        str_clear(&attr_value);
        if (*i < s.len && s.ptr[*i] == '=') {
            (*i)++;
            while (*i < s.len && isspace((unsigned char)s.ptr[*i])) (*i)++;
            if (*i < s.len && (s.ptr[*i] == '"' || s.ptr[*i] == '\'')) {
                const char quote = s.ptr[*i];
                (*i)++;
                const size_t val_start = *i;
                while (*i < s.len && s.ptr[*i] != quote) (*i)++;
                decode_entities(sv_sub(s, val_start, *i - val_start), &attr_value);
                if (*i < s.len) (*i)++;  // consume closing quote
            }
        }
        push_attr(el, attr_name, str_view(&attr_value));
    }
    str_free(&attr_value);
    parse_children(ps, el, i);
}

bool xml_document_load(XmlDocument *doc, const void *data, size_t size, Str *description) {
    xml_document_reset(doc);
    if (description) str_clear(description);
    if (!data || size == 0) {
        if (description) str_set(description, SV_LIT("empty document"));
        return false;
    }
    const Parser ps = {sv_make((const char *)data, size)};
    size_t i = 0;
    skip_misc(&ps, &i);
    parse_children(&ps, doc->root, &i);  // lenient: never fails outright
    for (size_t k = 0; k < doc->root->nchildren; k++)
        if (doc->root->children[k]->type == XML_NODE_ELEMENT) return true;
    if (description) str_set(description, SV_LIT("no element found"));
    return false;
}

// -- Writing -------------------------------------------------------------------------------------

static void write_escaped_text(Str *out, const Str *s) {
    for (size_t i = 0; i < s->len; i++) {
        switch (s->ptr[i]) {
        case '&': str_append(out, SV_LIT("&amp;")); break;
        case '<': str_append(out, SV_LIT("&lt;")); break;
        default: str_push(out, s->ptr[i]);
        }
    }
}

static void write_escaped_attr(Str *out, const Str *s) {
    for (size_t i = 0; i < s->len; i++) {
        switch (s->ptr[i]) {
        case '&': str_append(out, SV_LIT("&amp;")); break;
        case '<': str_append(out, SV_LIT("&lt;")); break;
        case '"': str_append(out, SV_LIT("&quot;")); break;
        default: str_push(out, s->ptr[i]);
        }
    }
}

static void write_node(Str *out, const XmlNode *n) {
    switch (n->type) {
    case XML_NODE_DECLARATION:
        // append_child(declaration) leaves the name empty (pugixml names it
        // "xml" implicitly); writing it bare produced `<? version=...?>`,
        // which strict readers reject.
        str_append(out, SV_LIT("<?"));
        str_append(out, n->name.len == 0 ? SV_LIT("xml") : str_view(&n->name));
        for (size_t i = 0; i < n->nattrs; i++) {
            str_push(out, ' ');
            str_append(out, str_view(&n->attrs[i].name));
            str_append(out, SV_LIT("=\""));
            str_append(out, str_view(&n->attrs[i].value));
            str_push(out, '"');
        }
        str_append(out, SV_LIT("?>"));
        return;
    case XML_NODE_PCDATA: write_escaped_text(out, &n->value); return;
    case XML_NODE_CDATA:
        str_append(out, SV_LIT("<![CDATA["));
        str_append(out, str_view(&n->value));
        str_append(out, SV_LIT("]]>"));
        return;
    case XML_NODE_ELEMENT:
        str_push(out, '<');
        str_append(out, str_view(&n->name));
        for (size_t i = 0; i < n->nattrs; i++) {
            str_push(out, ' ');
            str_append(out, str_view(&n->attrs[i].name));
            str_append(out, SV_LIT("=\""));
            write_escaped_attr(out, &n->attrs[i].value);
            str_push(out, '"');
        }
        if (n->nchildren == 0) {
            str_append(out, SV_LIT("/>"));
            return;
        }
        str_push(out, '>');
        for (size_t i = 0; i < n->nchildren; i++) write_node(out, n->children[i]);
        str_append(out, SV_LIT("</"));
        str_append(out, str_view(&n->name));
        str_push(out, '>');
        return;
    case XML_NODE_DOCUMENT:
    case XML_NODE_NULL:
    default:
        for (size_t i = 0; i < n->nchildren; i++) write_node(out, n->children[i]);
        return;
    }
}

void xml_document_save(const XmlDocument *doc, Str *out) { write_node(out, doc->root); }
