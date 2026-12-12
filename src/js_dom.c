// The embedded JS engine's DOM side: text/markup helpers, <select>/<option>
// state, property reads and writes on any object (the magic DOM, style,
// dataset, canvas, location and document bindings live here), the
// per-document event state and event dispatch.

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "js_engine_internal.h"
#include "svg_doc.h"
#include "url_util.h"

StrView js_attr_view(const DomNode *n, const char *name) {
    const Str *v = dom_attr(n, name);
    return v ? str_view(v) : sv_make("", 0);
}

static bool tag_eq(const DomNode *n, const char *tag) { return sv_eq_cstr(str_view(&n->tag), tag); }

static JsValue str_attr(const DomNode *n, const char *name) {
    const Str *v = dom_attr(n, name);
    return v ? js_strs(v) : js_strc("");
}

bool js_read_file(const char *path, Str *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    str_clear(out);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, n);
    fclose(f);
    return true;
}

// Splits a normalised path into std::filesystem::path's components: a
// leading "/" is the root, each name follows, a trailing separator adds an
// empty final component.
static void path_components(StrView p, StrList *out) {
    size_t i = 0;
    if (p.len && p.ptr[0] == '/') {
        strlist_push(out, SV_LIT("/"));
        while (i < p.len && p.ptr[i] == '/') i++;
    }
    while (i < p.len) {
        size_t start = i;
        while (i < p.len && p.ptr[i] != '/') i++;
        strlist_push(out, sv_make(p.ptr + start, i - start));
        if (i < p.len) {
            while (i < p.len && p.ptr[i] == '/') i++;
            if (i == p.len) strlist_push(out, SV_LIT(""));
        }
    }
}

bool js_resolve_document_resource(StrView base_dir, StrView url, Str *out) {
    if (!base_dir.len || !url.len || sv_find(url, SV_LIT("://"), 0) != SV_NPOS) return false;
    if (path_is_absolute(url)) return false;
    Str base_in = str_from(base_dir), base = STR_INIT, joined = STR_INIT, candidate = STR_INIT;
    bool ok = fs_weakly_canonical(str_cstr(&base_in), &base);
    if (ok) {
        joined = path_join(str_view(&base), url);
        ok = fs_weakly_canonical(str_cstr(&joined), &candidate);
    }
    if (ok) {
        StrList a = {0}, b = {0};
        path_components(str_view(&base), &a);
        path_components(str_view(&candidate), &b);
        for (size_t i = 0; i < a.len && ok; i++)
            if (i >= b.len || !sv_eq(str_view(&a.items[i]), str_view(&b.items[i]))) ok = false;
        strlist_free(&a);
        strlist_free(&b);
    }
    if (ok) str_set(out, str_view(&candidate));
    str_free(&base_in);
    str_free(&base);
    str_free(&joined);
    str_free(&candidate);
    return ok;
}

/**
 * @brief Recursively concatenates the text of a DOM node's descendant Text nodes, matching the real DOM's .textContent getter.
 */
void js_get_text_content(const DomNode *n, Str *out) {
    for (size_t i = 0; i < n->children.len; i++) {
        const DomNode *c = n->children.items[i];
        if (c->type == DOM_TEXT) str_append(out, str_view(&c->text));
        else js_get_text_content(c, out);
    }
}

static JsValue text_content_value(const DomNode *n) {
    Str s = STR_INIT;
    js_get_text_content(n, &s);
    return js_str_take(&s);
}

static void escape_html_text(StrView text, Str *escaped) {
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (c == '&') str_append_cstr(escaped, "&amp;");
        else if (c == '<') str_append_cstr(escaped, "&lt;");
        else if (c == '>') str_append_cstr(escaped, "&gt;");
        else str_push(escaped, c);
    }
}

void js_serialize_dom_node(const DomNode *node, Str *html) {
    if (!node) return;
    if (node->type == DOM_TEXT) {
        escape_html_text(str_view(&node->text), html);
        return;
    }
    if (tag_eq(node, "#document")) {
        for (size_t i = 0; i < node->children.len; i++) js_serialize_dom_node(node->children.items[i], html);
        return;
    }
    str_push(html, '<');
    str_append(html, str_view(&node->tag));
    for (const UMapNode *a = umap_first(&node->attrs); a; a = a->next) {
        if (!a->key.len || a->key.ptr[0] == '\x01') continue;  // \x01-prefixed: engine-private caches
        str_push(html, ' ');
        str_append(html, str_view(&a->key));
        str_append_cstr(html, "=\"");
        escape_html_text(str_view(&a->value), html);
        str_push(html, '"');
    }
    static const char *const kVoidTags[] = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"};
    for (size_t i = 0; i < sizeof kVoidTags / sizeof kVoidTags[0]; i++)
        if (tag_eq(node, kVoidTags[i])) {
            str_push(html, '>');
            return;
        }
    str_push(html, '>');
    for (size_t i = 0; i < node->children.len; i++) js_serialize_dom_node(node->children.items[i], html);
    str_append_cstr(html, "</");
    str_append(html, str_view(&node->tag));
    str_push(html, '>');
}

// Nodes a script drops from the tree are parked, never freed, while the
// page lives: wrappers, listeners and script variables hold raw pointers.
void js_retire_children(DomNode *node) {
    if (g_js_active_doc) {
        for (size_t i = 0; i < node->children.len; i++) {
            DomNode *child = node->children.items[i];
            child->parent = NULL;
            dom_node_list_push(&g_js_active_doc->detached_nodes, child);
        }
        node->children.len = 0;
    } else {
        dom_node_list_clear(&node->children);
    }
}

void js_replace_inner_html(DomNode *node, StrView html) {
    if (!node || node->type != DOM_ELEMENT) return;
    HtmlDoc fragment;
    html_doc_init(&fragment);
    html_parse(html, &fragment, /*full_document=*/false, true);
    js_retire_children(node);
    if (fragment.root) {
        for (size_t i = 0; i < fragment.root->children.len; i++) {
            DomNode *child = fragment.root->children.items[i];
            child->parent = node;
            dom_node_list_push(&node->children, child);
        }
        fragment.root->children.len = 0;
    }
    html_doc_free(&fragment);
}

// Replaces every child with a single Text node -- matches real DOM's own
// `el.textContent = x` (any existing children, element or text, are gone),
// not an append. Deliberately doesn't recompute styles: a Text node's
// own style is never consulted by anything and this doesn't touch the
// element's tag/attrs/position, so the element's *own* already-computed
// style stays correct.
void js_set_text_content(DomNode *n, StrView text) {
    js_retire_children(n);
    DomNode *t = dom_node_new_text(text);
    t->parent = n;
    dom_node_list_push(&n->children, t);
}

/**
 * @brief Recursively searches an element subtree (depth-first, pre-order) for an element with the given id attribute.
 */
DomNode *js_find_by_id(DomNode *n, StrView id) {
    if (n->type == DOM_ELEMENT && sv_eq(dom_node_id(n), id)) return n;
    for (size_t i = 0; i < n->children.len; i++) {
        DomNode *found = js_find_by_id(n->children.items[i], id);
        if (found) return found;
    }
    return NULL;
}

DomNode *js_find_by_tag(DomNode *n, const char *tag) {
    if (!n) return NULL;
    if (n->type == DOM_ELEMENT && tag_eq(n, tag)) return n;
    for (size_t i = 0; i < n->children.len; i++) {
        DomNode *found = js_find_by_tag(n->children.items[i], tag);
        if (found) return found;
    }
    return NULL;
}

// Intrinsic pixel size from an image file's header (PNG, GIF, BMP, JPEG,
// WebP/VP8X, SVG width/height) -- enough for img.naturalWidth/Height
// without pulling a decoder into the script engine.
static int be32(const unsigned char *b, size_t at) {
    return (int)(((unsigned)b[at] << 24) | ((unsigned)b[at + 1] << 16) | ((unsigned)b[at + 2] << 8) | b[at + 3]);
}
static int le16(const unsigned char *b, size_t at) { return (int)(b[at] | (b[at + 1] << 8)); }
static int le32(const unsigned char *b, size_t at) {
    return (int)((unsigned)b[at] | ((unsigned)b[at + 1] << 8) | ((unsigned)b[at + 2] << 16) | ((unsigned)b[at + 3] << 24));
}
static bool bytes_at(StrView s, size_t at, const char *lit) {
    size_t n = strlen(lit);
    return at <= s.len && s.len - at >= n && memcmp(s.ptr + at, lit, n) == 0;
}

bool js_sniff_image_size(StrView bytes, int *width, int *height) {
    const unsigned char *b = (const unsigned char *)bytes.ptr;
    const size_t n = bytes.len;
    if (n >= 24 && bytes_at(bytes, 1, "PNG")) {
        *width = be32(b, 16);
        *height = be32(b, 20);
        return true;
    }
    if (n >= 10 && bytes_at(bytes, 0, "GIF")) {
        *width = le16(b, 6);
        *height = le16(b, 8);
        return true;
    }
    if (n >= 26 && bytes_at(bytes, 0, "BM")) {
        *width = le32(b, 18);
        *height = abs(le32(b, 22));
        return true;
    }
    if (n >= 30 && bytes_at(bytes, 0, "RIFF") && bytes_at(bytes, 8, "WEBP") && bytes_at(bytes, 12, "VP8X")) {
        *width = 1 + (b[24] | (b[25] << 8) | (b[26] << 16));
        *height = 1 + (b[27] | (b[28] << 8) | (b[29] << 16));
        return true;
    }
    if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
        for (size_t at = 2; at + 9 < n;) {
            if (b[at] != 0xFF) {
                ++at;
                continue;
            }
            const unsigned char marker = b[at + 1];
            if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
                *height = (b[at + 5] << 8) | b[at + 6];
                *width = (b[at + 7] << 8) | b[at + 8];
                return true;
            }
            at += 2 + (size_t)((b[at + 2] << 8) | b[at + 3]);
        }
        return false;
    }
    const size_t svg = sv_find(bytes, SV_LIT("<svg"), 0);
    if (svg != SV_NPOS) {
        // The C++ read these with atoi on the (NUL-terminated) buffer.
        Str copy = str_from(bytes);
        int dims[2] = {0, 0};
        const char *names[2] = {" width=\"", " height=\""};
        for (int k = 0; k < 2; k++) {
            const size_t at = sv_find(str_view(&copy), sv_from_cstr(names[k]), svg);
            dims[k] = at == SV_NPOS ? 0 : atoi(str_cstr(&copy) + at + strlen(names[k]));
        }
        str_free(&copy);
        *width = dims[0];
        *height = dims[1];
        return *width > 0 && *height > 0;
    }
    return false;
}

// Loads an <img>'s bytes once (over the page's fetch hook, or from disk for
// a file:// page) and caches the sniffed size on the node.
bool js_dom_image_size(HtmlDoc *doc, DomNode *node, int *width, int *height) {
    const Str *cached = dom_attr(node, "\x01natural-size");
    const Str *src = dom_attr(node, "src");
    Str src_text = src ? str_from(str_view(src)) : str_from_cstr("");
    Str prefix = str_from(str_view(&src_text));
    str_push(&prefix, '|');
    if (!cached || !sv_starts_with(str_view(cached), str_view(&prefix))) {
        int w = 0, h = 0;
        if (src_text.len) {
            Str url = url_resolve(str_view(&doc->document_url), str_view(&src_text));
            Str bytes = STR_INIT;
            if (url_is_http(str_view(&url))) {
                if (html_have_url_fetcher()) {
                    HtmlFetchResponse got;
                    html_fetch_response_init(&got);
                    html_fetch_url(str_view(&url), &got);
                    if (!got.error.len && got.status >= 200 && got.status < 300) {
                        str_free(&bytes);
                        bytes = got.body;
                        str_init(&got.body);
                    }
                    html_fetch_response_free(&got);
                }
            } else if (sv_starts_with(str_view(&url), SV_LIT("file://"))) {
                Str path = str_from(sv_tail(str_view(&url), 7));
                js_read_file(str_cstr(&path), &bytes);
                str_free(&path);
            }
            if (!js_sniff_image_size(str_view(&bytes), &w, &h)) {
                w = 0;
                h = 0;
            }
            str_free(&bytes);
            str_free(&url);
        }
        Str value = str_from(str_view(&src_text));
        str_appendf(&value, "|%dx%d", w, h);
        umap_set(&node->attrs, SV_LIT("\x01natural-size"), str_view(&value));
        str_free(&value);
        cached = dom_attr(node, "\x01natural-size");
    }
    StrView c = str_view(cached);
    Str size = str_from(sv_tail(c, sv_rfind_char(c, '|') + 1));
    *width = atoi(str_cstr(&size));
    size_t x = sv_find_char(str_view(&size), 'x', 0);
    *height = atoi(str_cstr(&size) + (x == SV_NPOS ? 0 : x) + 1);
    str_free(&size);
    str_free(&prefix);
    str_free(&src_text);
    return *width > 0 && *height > 0;
}

// ---- <select>/<option> state ------------------------------------------------
// An option's live selectedness is kept in a private attribute ("\x01selected");
// until a script or the user changes it, the `selected` content attribute
// (and "first option of a single select") decides, as in the platform.
static void collect_options(DomNode *root, DomNodePtrList *out) {
    for (size_t i = 0; i < root->children.len; i++) {
        DomNode *child = root->children.items[i];
        if (tag_eq(child, "option")) array_push(out, child);
        else collect_options(child, out);
    }
}

static void option_value(DomNode *option, Str *out) {
    const Str *attr = dom_attr(option, "value");
    if (attr) {
        str_append(out, str_view(attr));
        return;
    }
    Str text = STR_INIT;
    js_get_text_content(option, &text);
    StrView t = str_view(&text);
    size_t first = 0, last = t.len;
    while (first < t.len && strchr(" \t\r\n", t.ptr[first]) && t.ptr[first]) first++;
    while (last > first && strchr(" \t\r\n", t.ptr[last - 1]) && t.ptr[last - 1]) last--;
    if (first < t.len) str_append(out, sv_make(t.ptr + first, last - first));
    str_free(&text);
}

static JsValue option_value_js(DomNode *option) {
    Str s = STR_INIT;
    option_value(option, &s);
    return js_str_take(&s);
}

static DomNode *owner_select(DomNode *option) {
    for (DomNode *cur = option->parent; cur; cur = cur->parent)
        if (tag_eq(cur, "select")) return cur;
    return NULL;
}

static bool option_explicitly_selected(DomNode *option) {
    const Str *live = dom_attr(option, "\x01selected");
    return live ? sv_eq_cstr(str_view(live), "1") : dom_has_attr(option, "selected");
}

static bool option_selected(DomNode *option) {
    if (option_explicitly_selected(option)) return true;
    DomNode *select = owner_select(option);
    if (!select || dom_has_attr(select, "multiple")) return false;
    DomNodePtrList options = {NULL, 0, 0};
    collect_options(select, &options);
    bool result = true;
    for (size_t i = 0; i < options.len; i++)
        if (option_explicitly_selected(options.items[i])) result = false;
    if (result) result = options.len && options.items[0] == option;  // nothing chosen: the first one shows
    free(options.items);
    return result;
}

static void set_option_selected(DomNode *option, bool selected) {
    DomNode *select = owner_select(option);
    if (select && selected && !dom_has_attr(select, "multiple")) {
        DomNodePtrList options = {NULL, 0, 0};
        collect_options(select, &options);
        for (size_t i = 0; i < options.len; i++) umap_set(&options.items[i]->attrs, SV_LIT("\x01selected"), SV_LIT("0"));
        free(options.items);
    }
    umap_set(&option->attrs, SV_LIT("\x01selected"), selected ? SV_LIT("1") : SV_LIT("0"));
    if (select && selected) {
        str_clear(&select->form_value);
        option_value(option, &select->form_value);
    }
}

static JsValue select_value(DomNode *select) {
    DomNodePtrList options = {NULL, 0, 0};
    collect_options(select, &options);
    JsValue result = js_strc("");
    for (size_t i = 0; i < options.len; i++)
        if (option_selected(options.items[i])) {
            result = option_value_js(options.items[i]);
            break;
        }
    free(options.items);
    return result;
}

static void set_select_value(DomNode *select, StrView value) {
    DomNodePtrList options = {NULL, 0, 0};
    collect_options(select, &options);
    bool found = false;
    for (size_t i = 0; i < options.len; i++) {
        Str v = STR_INIT;
        option_value(options.items[i], &v);
        const bool match = !found && sv_eq(str_view(&v), value);
        str_free(&v);
        umap_set(&options.items[i]->attrs, SV_LIT("\x01selected"), match ? SV_LIT("1") : SV_LIT("0"));
        found = found || match;
    }
    free(options.items);
    str_set(&select->form_value, found ? value : SV_LIT(""));
}

// HTMLInputElement.prototype's `value` accessors (and select/option/textarea's).
JsValue js_dom_form_value(DomNode *n) {
    if (tag_eq(n, "select")) return select_value(n);
    if (tag_eq(n, "option")) return option_value_js(n);
    return js_strs(&n->form_value);
}

void js_dom_set_form_value(DomNode *n, StrView text) {
    if (tag_eq(n, "select")) set_select_value(n, text);
    else if (tag_eq(n, "option")) umap_set(&n->attrs, SV_LIT("value"), text);
    else str_set(&n->form_value, text);
}

// "fooBar" <-> "data-foo-bar" for element.dataset.
void js_dataset_attr_name(StrView key, Str *out) {
    str_append_cstr(out, "data-");
    for (size_t i = 0; i < key.len; i++) {
        char c = key.ptr[i];
        if (isupper((unsigned char)c)) {
            str_push(out, '-');
            str_push(out, (char)tolower((unsigned char)c));
        } else
            str_push(out, c);
    }
}

// Attributes that read and write straight through as same-named string
// properties (`a.href`, `input.type`, `img.src`, `el.id`, ...).
bool js_is_reflected_attr(StrView key) {
    static const char *const kReflected[] = {"id",   "href",   "src", "type", "name", "placeholder", "alt", "title",   "rel",    "target",
                                             "action", "method", "lang", "dir", "role", "min",         "max", "step",    "pattern", "accept"};
    for (size_t i = 0; i < sizeof kReflected / sizeof kReflected[0]; i++)
        if (sv_eq_cstr(key, kReflected[i])) return true;
    return false;
}

bool js_is_reflected_bool_attr(StrView key) {
    static const char *const kReflected[] = {"disabled", "hidden", "readOnly", "required", "multiple", "selected", "autofocus"};
    for (size_t i = 0; i < sizeof kReflected / sizeof kReflected[0]; i++)
        if (sv_eq_cstr(key, kReflected[i])) return true;
    return false;
}

void js_lower_ascii(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = (char)tolower((unsigned char)s->ptr[i]);
}

static Str lower_copy(StrView v) {
    Str s = str_from(v);
    js_lower_ascii(&s);
    return s;
}

static void css_key_of(StrView key, Str *css_key) {
    for (size_t i = 0; i < key.len; i++) {
        char c = key.ptr[i];
        if (isupper((unsigned char)c)) {
            str_push(css_key, '-');
            str_push(css_key, (char)tolower((unsigned char)c));
        } else
            str_push(css_key, c);
    }
}

// ---------------------------------------------------------------------
// Methods js_get_prop hands out (collections, regexps, arrays)
// ---------------------------------------------------------------------

typedef struct ObjKeyCap {
    JsObject *obj;
    int which;
} ObjKeyCap;

static JsValue native_obj(JsNativeFn fn, JsObject *obj, int which) {
    ObjKeyCap *cap = JS_CAP(ObjKeyCap);
    cap->obj = obj;
    cap->which = which;
    return js_make_native(fn, cap);
}

enum { C_HAS, C_GET, C_SET, C_ADD, C_DELETE, C_CLEAR };

static JsValue collection_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    ObjKeyCap *cap = (ObjKeyCap *)cap_;
    JsObject *obj = cap->obj;
    const int key = cap->which;
    JsVals *entries = &obj->collection_entries;
    if (key == C_CLEAR) {
        entries->len = 0;
        return js_undef();
    }
    size_t it = SIZE_MAX;
    if (args->len)
        for (size_t i = 0; i + 1 < entries->len; i += 2)
            if (js_strict_equals(entries->items[i], args->items[0])) {
                it = i;
                break;
            }
    if (key == C_HAS) return js_bool(it != SIZE_MAX);
    if (key == C_GET) return it == SIZE_MAX ? js_undef() : entries->items[it + 1];
    if (key == C_DELETE) {
        if (it == SIZE_MAX) return js_bool(false);
        js_vals_erase(entries, it);
        js_vals_erase(entries, it);
        return js_bool(true);
    }
    if (key == C_SET || key == C_ADD) {
        if (args->len == 0) return js_obj_val(obj);
        JsValue value = key == C_ADD ? args->items[0] : (args->len > 1 ? args->items[1] : js_undef());
        if (it == SIZE_MAX) {
            js_vals_push(entries, args->items[0]);
            js_vals_push(entries, value);
        } else
            entries->items[it + 1] = value;
        return js_obj_val(obj);
    }
    return js_undef();
}

static JsValue regexp_test(void *cap_, JsVals *args, bool *threw, Str *err) {
    ObjKeyCap *cap = (ObjKeyCap *)cap_;
    JsObject *obj = cap->obj;
    if (!obj->regexp && js_str_len(obj->regexp_error)) {
        *threw = true;
        str_set(err, js_sv(obj->regexp_error));
        return js_undef();
    }
    if (!obj->regexp || args->len == 0) return js_bool(false);
    JsStr *text = js_display(args->items[0]);
    RegexMatch m;
    regex_search(&obj->regexp->re, js_sv(text), 0, &m);
    const bool found = m.start >= 0;
    regex_match_free(&m);
    return js_bool(found);
}

static JsValue regexp_exec(void *cap_, JsVals *args, bool *threw, Str *err) {
    ObjKeyCap *cap = (ObjKeyCap *)cap_;
    JsObject *obj = cap->obj;
    if (!obj->regexp && js_str_len(obj->regexp_error)) {
        *threw = true;
        str_set(err, js_sv(obj->regexp_error));
        return js_undef();
    }
    if (!obj->regexp || args->len == 0) return js_null();
    JsStr *text_str = js_display(args->items[0]);
    StrView text = js_sv(text_str);
    RegexMatch match;
    regex_search(&obj->regexp->re, text, obj->regexp_global ? (int)obj->regexp_last_index : 0, &match);
    if (match.start < 0) {
        regex_match_free(&match);
        if (obj->regexp_global) obj->regexp_last_index = 0;
        return js_null();
    }
    if (obj->regexp_global) {
        obj->regexp_last_index = match.end > match.start ? match.end : match.end + 1;
        js_put(obj, "lastIndex", js_num((double)obj->regexp_last_index));
    }
    JsObject *result = js_obj_new();
    result->is_array = true;
    char buf[24];
    for (size_t i = 0; i < match.ngroups; ++i) {
        const int first = match.groups[2 * i], second = match.groups[2 * i + 1];
        text = js_sv(text_str);
        js_props_set(&result->props, js_index_key((long)i, buf),
                     first < 0 ? js_undef() : js_strv(sv_make(text.ptr + first, (size_t)(second - first))));
    }
    js_put(result, "length", js_num((double)match.ngroups));
    js_put(result, "index", js_num((double)match.start));
    js_put(result, "input", js_str_val(text_str));
    JsValue groups = js_undef();
    for (size_t i = 1; i < obj->regexp_group_names.len && i < match.ngroups; ++i) {
        JsStr *name = (JsStr *)obj->regexp_group_names.items[i];
        if (!js_str_len(name)) continue;
        if (groups.type == JS_UNDEFINED) groups = js_obj_val(js_obj_new());
        JsValue group = *js_props_slot(&result->props, js_index_key((long)i, buf));
        *js_props_slot_str(&groups.obj->props, name) = group;
    }
    js_put(result, "groups", groups);
    regex_match_free(&match);
    return js_obj_val(result);
}

enum { AR_PUSH, AR_POP, AR_SHIFT, AR_UNSHIFT, AR_REVERSE, AR_JOIN, AR_INDEX_OF, AR_INCLUDES, AR_SLICE, AR_CONCAT, AR_SPLICE, AR_SORT, AR_FLAT };
static const char *const kArrayMethods[] = {"push",  "pop",    "shift",  "unshift", "reverse", "join", "indexOf",
                                            "includes", "slice", "concat", "splice",  "sort",    "flat"};

typedef struct SortItem {
    JsValue value;
    JsStr *key;
} SortItem;

static int sort_item_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    StrView x = js_sv(((const SortItem *)a)->key), y = js_sv(((const SortItem *)b)->key);
    size_t n = x.len < y.len ? x.len : y.len;
    int c = n ? memcmp(x.ptr, y.ptr, n) : 0;
    if (c) return c;
    return x.len < y.len ? -1 : x.len > y.len ? 1 : 0;
}

static void flat_append(JsObject *result, long *index, JsValue value, int remaining) {
    char buf[24];
    if (remaining > 0 && value.type == JS_OBJECT && value.obj && value.obj->is_array) {
        for (long i = 0; i < js_array_length(value.obj); ++i) flat_append(result, index, js_get_prop(value.obj, js_index_key(i, buf)), remaining - 1);
    } else {
        js_props_set(&result->props, js_index_key((*index)++, buf), value);
    }
}

static JsValue array_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    ObjKeyCap *cap = (ObjKeyCap *)cap_;
    JsObject *obj = cap->obj;
    char buf[24], buf2[24];
    switch (cap->which) {
        case AR_PUSH: {
            long length = js_array_length(obj);
            for (size_t i = 0; i < args->len; i++) js_props_set(&obj->props, js_index_key(length++, buf), args->items[i]);
            js_put(obj, "length", js_num((double)length));
            return js_num((double)length);
        }
        case AR_POP: {
            long length = js_array_length(obj);
            if (length == 0) return js_undef();
            JsValue last = js_get_prop(obj, js_index_key(js_wsub(length, 1), buf));
            js_props_erase(&obj->props, js_index_key(js_wsub(length, 1), buf));
            js_put(obj, "length", js_num((double)js_wsub(length, 1)));
            return last;
        }
        case AR_SHIFT: {
            long length = js_array_length(obj);
            if (length == 0) return js_undef();
            JsValue first = js_get(obj, "0");
            for (long i = 1; i < length; ++i) {
                JsValue v = js_get_prop(obj, js_index_key(i, buf));
                js_props_set(&obj->props, js_index_key(i - 1, buf2), v);
            }
            js_props_erase(&obj->props, js_index_key(js_wsub(length, 1), buf));
            js_put(obj, "length", js_num((double)js_wsub(length, 1)));
            return first;
        }
        case AR_UNSHIFT: {
            long length = js_array_length(obj);
            for (long i = length; i-- > 0;) {
                JsValue v = js_get_prop(obj, js_index_key(i, buf));
                js_props_set(&obj->props, js_index_key(i + (long)args->len, buf2), v);
            }
            for (size_t i = 0; i < args->len; ++i) js_props_set(&obj->props, js_index_key((long)i, buf), args->items[i]);
            length += (long)args->len;
            js_put(obj, "length", js_num((double)length));
            return js_num((double)length);
        }
        case AR_REVERSE: {
            long length = js_array_length(obj);
            for (long i = 0; i < length / 2; ++i) {
                // std::swap(props[a], props[b]): both slots made (undefined if absent), then exchanged.
                (void)js_props_slot(&obj->props, js_index_key(i, buf));
                (void)js_props_slot(&obj->props, js_index_key(length - 1 - i, buf2));
                JsValue *a = js_props_slot(&obj->props, js_index_key(i, buf));
                JsValue *b = js_props_slot(&obj->props, js_index_key(length - 1 - i, buf2));
                JsValue t = *a;
                *a = *b;
                *b = t;
            }
            return js_obj_val(obj);
        }
        case AR_JOIN: {
            JsStr *separator = args->len == 0 ? js_str_from_cstr(",") : js_display(args->items[0]);
            Str joined = STR_INIT;
            long length = js_array_length(obj);
            for (long i = 0; i < length; ++i) {
                if (i) str_append(&joined, js_sv(separator));
                JsValue value = js_get_prop(obj, js_index_key(i, buf));
                if (value.type != JS_UNDEFINED && value.type != JS_NULL) js_display_append(&joined, value);
            }
            return js_str_take(&joined);
        }
        case AR_INDEX_OF:
        case AR_INCLUDES: {
            const bool includes = cap->which == AR_INCLUDES;
            if (args->len == 0) return includes ? js_bool(false) : js_num(-1);
            long length = js_array_length(obj);
            for (long i = 0; i < length; ++i)
                if (js_strict_equals(js_get_prop(obj, js_index_key(i, buf)), args->items[0])) return includes ? js_bool(true) : js_num((double)i);
            return includes ? js_bool(false) : js_num(-1);
        }
        case AR_SLICE: {
            long length = js_array_length(obj), start = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            long end = args->len < 2 ? length : js_d2l(js_to_number(args->items[1]));
            if (start < 0) start = js_wadd(length, start) > 0 ? js_wadd(length, start) : 0;
            else start = start < length ? start : length;
            if (end < 0) end = js_wadd(length, end) > 0 ? js_wadd(length, end) : 0;
            else end = end < length ? end : length;
            JsObject *result = js_obj_new();
            result->is_array = true;
            long index = 0;
            for (long i = start; i < end; ++i) {
                JsValue v = js_get_prop(obj, js_index_key(i, buf));
                js_props_set(&result->props, js_index_key(index++, buf2), v);
            }
            js_put(result, "length", js_num((double)index));
            return js_obj_val(result);
        }
        case AR_CONCAT: {
            JsObject *result = js_obj_new();
            result->is_array = true;
            long index = 0;
            for (size_t a = 0; a <= args->len; a++) {
                JsValue value = a == 0 ? js_obj_val(obj) : args->items[a - 1];
                if (value.type == JS_OBJECT && value.obj && value.obj->is_array) {
                    for (long i = 0; i < js_array_length(value.obj); ++i) {
                        JsValue v = js_get_prop(value.obj, js_index_key(i, buf));
                        js_props_set(&result->props, js_index_key(index++, buf2), v);
                    }
                } else
                    js_props_set(&result->props, js_index_key(index++, buf), value);
            }
            js_put(result, "length", js_num((double)index));
            return js_obj_val(result);
        }
        case AR_SPLICE: {
            const long length = js_array_length(obj);
            long start = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            if (start < 0) start = js_wadd(length, start) > 0 ? js_wadd(length, start) : 0;
            else start = start < length ? start : length;
            long remove;
            if (args->len < 2) remove = js_wsub(length, start);
            else {
                long wanted = js_d2l(js_to_number(args->items[1]));
                remove = js_wsub(length, start) < wanted ? js_wsub(length, start) : wanted;
                if (remove < 0) remove = 0;
            }
            JsObject *removed = js_obj_new();
            removed->is_array = true;
            for (long i = 0; i < remove; ++i) {
                JsValue v = js_get_prop(obj, js_index_key(js_wadd(start, i), buf));
                js_props_set(&removed->props, js_index_key(i, buf2), v);
            }
            js_put(removed, "length", js_num((double)remove));
            JsVals tail = {NULL, 0, 0};
            for (long i = js_wadd(start, remove); i < length; ++i) js_vals_push(&tail, js_get_prop(obj, js_index_key(i, buf)));
            const long insertion = (long)(args->len > 2 ? args->len - 2 : 0);
            for (long i = start; i < length; ++i) js_props_erase(&obj->props, js_index_key(i, buf));
            for (long i = 0; i < insertion; ++i) js_props_set(&obj->props, js_index_key(js_wadd(start, i), buf), args->items[i + 2]);
            for (size_t i = 0; i < tail.len; ++i) js_props_set(&obj->props, js_index_key(js_wadd(js_wadd(start, insertion), (long)i), buf), tail.items[i]);
            js_put(obj, "length", js_num((double)js_wadd(js_wsub(length, remove), insertion)));
            return js_obj_val(removed);
        }
        case AR_SORT: {
            long length = js_array_length(obj);
            size_t n = length > 0 ? (size_t)length : 0;
            SortItem *items = (SortItem *)js_gc_alloc((n ? n : 1) * sizeof(SortItem), JS_GC_SCANNED);
            for (long i = 0; i < js_array_length(obj); ++i) {
                items[i].value = js_get_prop(obj, js_index_key(i, buf));
                items[i].key = js_display(items[i].value);
            }
            if (n > 1) sort_like_std(items, n, sizeof(SortItem), sort_item_cmp, NULL);
            for (size_t i = 0; i < n; ++i) js_props_set(&obj->props, js_index_key((long)i, buf), items[i].value);
            return js_obj_val(obj);
        }
        default: {
            int depth = args->len == 0 ? 1 : js_d2i(js_to_number(args->items[0]));
            if (depth < 0) depth = 0;
            JsObject *result = js_obj_new();
            result->is_array = true;
            long index = 0;
            for (long i = 0; i < js_array_length(obj); ++i) flat_append(result, &index, js_get_prop(obj, js_index_key(i, buf)), depth);
            js_put(result, "length", js_num((double)index));
            return js_obj_val(result);
        }
    }
}

static DomNode *find_focused(DomNode *current) {
    if (!current) return NULL;
    if (current->interaction_focus) return current;
    for (size_t i = 0; i < current->children.len; i++) {
        DomNode *found = find_focused(current->children.items[i]);
        if (found) return found;
    }
    return current->shadow_root ? find_focused(current->shadow_root) : NULL;
}

static bool is_media(const DomNode *node) { return tag_eq(node, "audio") || tag_eq(node, "video"); }

// The DOM-wrapper part of js_get_prop; *handled says whether it answered.
static JsValue get_dom_prop(JsObject *obj, StrView key, bool *handled) {
    DomNode *node = obj->dom_node;
    HtmlDoc *doc = obj->owner_doc;
    *handled = true;
    char buf[24];
    if (sv_eq_cstr(key, "parentNode") || sv_eq_cstr(key, "parentElement")) return node->parent ? js_wrap_dom_node(doc, node->parent) : js_null();
    if (sv_eq_cstr(key, "firstChild") || sv_eq_cstr(key, "lastChild")) {
        if (!node->children.len) return js_null();
        return js_wrap_dom_node(doc, sv_eq_cstr(key, "firstChild") ? node->children.items[0] : node->children.items[node->children.len - 1]);
    }
    if (sv_eq_cstr(key, "firstElementChild") || sv_eq_cstr(key, "lastElementChild")) {
        if (sv_eq_cstr(key, "firstElementChild")) {
            for (size_t i = 0; i < node->children.len; i++)
                if (node->children.items[i]->type == DOM_ELEMENT) return js_wrap_dom_node(doc, node->children.items[i]);
        }
        if (sv_eq_cstr(key, "lastElementChild")) {
            for (size_t i = node->children.len; i-- > 0;)
                if (node->children.items[i]->type == DOM_ELEMENT) return js_wrap_dom_node(doc, node->children.items[i]);
        }
        return js_null();
    }
    if (sv_eq_cstr(key, "nextSibling") || sv_eq_cstr(key, "previousSibling") || sv_eq_cstr(key, "nextElementSibling") ||
        sv_eq_cstr(key, "previousElementSibling")) {
        if (!node->parent) return js_null();
        const DomNodeList *siblings = &node->parent->children;
        for (size_t i = 0; i < siblings->len; ++i)
            if (siblings->items[i] == node) {
                bool forward = sv_starts_with(key, SV_LIT("next"));
                bool elements_only = sv_find(key, SV_LIT("Element"), 0) != SV_NPOS;
                for (size_t cursor = i; forward ? ++cursor < siblings->len : cursor-- > 0;) {
                    if (!elements_only || siblings->items[cursor]->type == DOM_ELEMENT) return js_wrap_dom_node(doc, siblings->items[cursor]);
                }
                return js_null();
            }
    }
    if (sv_eq_cstr(key, "children") || sv_eq_cstr(key, "childNodes")) {
        JsObject *array = js_obj_new();
        array->is_array = true;
        size_t count = 0;
        const bool all = sv_eq_cstr(key, "childNodes");
        for (size_t i = 0; i < node->children.len; i++)
            if (all || node->children.items[i]->type == DOM_ELEMENT) {
                JsValue w = js_wrap_dom_node(doc, node->children.items[i]);
                js_props_set(&array->props, js_index_key((long)count++, buf), w);
            }
        js_put(array, "length", js_num((double)count));
        return js_obj_val(array);
    }
    if (sv_eq_cstr(key, "className")) return js_strv(dom_node_class(node));
    if (tag_eq(node, "select")) {
        if (sv_eq_cstr(key, "value")) return select_value(node);
        if (sv_eq_cstr(key, "options") || sv_eq_cstr(key, "selectedOptions") || sv_eq_cstr(key, "selectedIndex") || sv_eq_cstr(key, "length")) {
            DomNodePtrList options = {NULL, 0, 0};
            collect_options(node, &options);
            JsValue result;
            if (sv_eq_cstr(key, "length")) result = js_num((double)options.len);
            else if (sv_eq_cstr(key, "selectedIndex")) {
                result = js_num(-1);
                for (size_t i = 0; i < options.len; ++i)
                    if (option_selected(options.items[i])) {
                        result = js_num((double)i);
                        break;
                    }
            } else {
                JsObject *list = js_obj_new();
                list->is_array = true;
                size_t count = 0;
                for (size_t i = 0; i < options.len; i++)
                    if (sv_eq_cstr(key, "options") || option_selected(options.items[i])) {
                        JsValue w = js_wrap_dom_node(doc, options.items[i]);
                        js_props_set(&list->props, js_index_key((long)count++, buf), w);
                    }
                js_put(list, "length", js_num((double)count));
                result = js_obj_val(list);
            }
            free(options.items);
            return result;
        }
        if (sv_eq_cstr(key, "type")) return js_strc(dom_has_attr(node, "multiple") ? "select-multiple" : "select-one");
    }
    if (tag_eq(node, "option")) {
        if (sv_eq_cstr(key, "value")) return option_value_js(node);
        if (sv_eq_cstr(key, "selected")) return js_bool(option_selected(node));
        if (sv_eq_cstr(key, "defaultSelected")) return js_bool(dom_has_attr(node, "selected"));
        if (sv_eq_cstr(key, "text") || sv_eq_cstr(key, "label")) return text_content_value(node);
        if (sv_eq_cstr(key, "index")) {
            DomNodePtrList options = {NULL, 0, 0};
            DomNode *select = owner_select(node);
            if (select) collect_options(select, &options);
            JsValue result = js_num(0);
            for (size_t i = 0; i < options.len; ++i)
                if (options.items[i] == node) {
                    result = js_num((double)i);
                    break;
                }
            free(options.items);
            return result;
        }
    }
    if (sv_eq_cstr(key, "defaultValue") && node->type == DOM_ELEMENT) return str_attr(node, "value");
    if (sv_eq_cstr(key, "defaultChecked")) return js_bool(dom_has_attr(node, "checked"));
    if (tag_eq(node, "img") && (sv_eq_cstr(key, "naturalWidth") || sv_eq_cstr(key, "naturalHeight") || sv_eq_cstr(key, "complete") ||
                                sv_eq_cstr(key, "width") || sv_eq_cstr(key, "height"))) {
        int natural_w = 0, natural_h = 0;
        js_dom_image_size(doc, node, &natural_w, &natural_h);
        if (sv_eq_cstr(key, "complete")) return js_bool(true);  // loading is synchronous here
        const bool want_width = sv_eq_cstr(key, "naturalWidth") || sv_eq_cstr(key, "width");
        if (sv_eq_cstr(key, "width") || sv_eq_cstr(key, "height")) {
            const Str *attr = umap_get(&node->attrs, key);
            if (attr && atoi(str_cstr(attr)) > 0) return js_num(atoi(str_cstr(attr)));
        }
        return js_num(want_width ? natural_w : natural_h);
    }
    if (sv_eq_cstr(key, "isConnected")) {
        DomNode *top = node;
        while (top->parent) top = top->parent;
        return js_bool(top == doc->root);
    }
    if (sv_eq_cstr(key, "ownerDocument")) {
        JsValue *own = js_own(obj, "ownerDocument");
        if (own) return *own;
    }
    if (sv_eq_cstr(key, "nodeValue") || sv_eq_cstr(key, "data")) return node->type == DOM_ELEMENT ? js_null() : js_strs(&node->text);
    if (sv_eq_cstr(key, "innerText")) return text_content_value(node);
    if (sv_eq_cstr(key, "localName")) {
        Str lower = lower_copy(str_view(&node->tag));
        return js_str_take(&lower);
    }
    if (sv_eq_cstr(key, "childElementCount")) {
        double count = 0;
        for (size_t i = 0; i < node->children.len; i++)
            if (node->children.items[i]->type == DOM_ELEMENT) count++;
        return js_num(count);
    }
    if (node->type == DOM_ELEMENT && js_is_reflected_attr(key) && !js_props_has(&obj->props, key)) {
        const Str *attr = umap_get(&node->attrs, key);
        return attr ? js_strs(attr) : js_strc("");
    }
    if (node->type == DOM_ELEMENT && js_is_reflected_bool_attr(key)) {
        Str lower = lower_copy(key);
        bool has = umap_has(&node->attrs, str_view(&lower));
        str_free(&lower);
        return js_bool(has);
    }
    if (sv_eq_cstr(key, "htmlFor")) return str_attr(node, "for");
    if (sv_eq_cstr(key, "shadowRoot")) return node->shadow_root ? js_wrap_dom_node(doc, node->shadow_root) : js_null();
    if (sv_eq_cstr(key, "tagName") || sv_eq_cstr(key, "nodeName")) {
        if (node->type != DOM_ELEMENT) return js_strc(sv_eq_cstr(key, "nodeName") ? "#text" : "");
        // HTML elements report an uppercase name; SVG/other-namespace ones keep their case.
        for (DomNode *cur = node; cur; cur = cur->parent)
            if (tag_eq(cur, "svg") || tag_eq(cur, "math") || dom_has_attr(cur, "xmlns")) return js_strs(&node->tag);
        Str upper = str_from(str_view(&node->tag));
        for (size_t i = 0; i < upper.len; i++) upper.ptr[i] = (char)toupper((unsigned char)upper.ptr[i]);
        return js_str_take(&upper);
    }
    if (sv_eq_cstr(key, "nodeType")) return js_num(node->type == DOM_ELEMENT ? 1.0 : 3.0);
    if (sv_eq_cstr(key, "value")) return js_strs(&node->form_value);
    if (sv_eq_cstr(key, "checked")) return js_bool(node->form_checked);
    if (sv_eq_cstr(key, "open")) return js_bool(node->details_open);
    if (is_media(node)) {
        if (sv_eq_cstr(key, "paused")) return js_bool(node->media_paused);
        if (sv_eq_cstr(key, "muted")) return js_bool(node->media_muted);
        if (sv_eq_cstr(key, "currentTime")) return js_num(node->media_current_time);
        if (sv_eq_cstr(key, "volume")) return js_num(node->media_volume);
        if (sv_eq_cstr(key, "duration")) return js_num(node->media_ready_state >= 1 ? node->media_duration : nan(""));
        if (sv_eq_cstr(key, "ended")) return js_bool(node->media_ended);
        if (sv_eq_cstr(key, "readyState")) return js_num(node->media_ready_state);
        if (sv_eq_cstr(key, "loop")) return js_bool(dom_has_attr(node, "loop"));
        if (sv_eq_cstr(key, "error")) {
            if (!node->media_error.len) return js_null();
            JsObject *error = js_obj_new();
            js_put(error, "code", js_num(4));  // MEDIA_ERR_SRC_NOT_SUPPORTED
            js_put(error, "message", js_strs(&node->media_error));
            return js_obj_val(error);
        }
    }
    if (tag_eq(node, "canvas") && sv_eq_cstr(key, "width")) return js_num(node->canvas_width);
    if (tag_eq(node, "canvas") && sv_eq_cstr(key, "height")) return js_num(node->canvas_height);
    *handled = false;
    return js_undef();
}

JsValue js_get_prop(JsObject *obj, StrView key) {
    if (!obj) return js_undef();
    if (obj->dataset_node) {
        Str name = STR_INIT;
        js_dataset_attr_name(key, &name);
        const Str *attr = umap_get(&obj->dataset_node->attrs, str_view(&name));
        str_free(&name);
        return attr ? js_strs(attr) : js_undef();
    }
    // An ordinary (script-defined, non-class) function is a constructor:
    // its `prototype` object springs into being the first time anything
    // reads it (`F.prototype.m = ...`, `new F`, `x instanceof F`).
    if (sv_eq_cstr(key, "prototype") && obj->is_function && !obj->is_class && obj->fn_node && !obj->is_arrow_function && !js_has_own(obj, "prototype")) {
        JsObject *proto = js_obj_new();
        js_put(proto, "constructor", js_obj_val(obj));
        js_put(obj, "prototype", js_obj_val(proto));
        return js_obj_val(proto);
    }
    if ((obj->is_map || obj->is_set) && sv_eq_cstr(key, "size")) return js_num((double)(obj->collection_entries.len / 2));
    if (obj->is_map || obj->is_set) {
        static const char *const kNames[] = {"has", "get", "set", "add", "delete", "clear"};
        for (int i = 0; i < 6; i++)
            if (sv_eq_cstr(key, kNames[i])) return native_obj(collection_method, obj, i);
    }
    if (obj->is_regexp && sv_eq_cstr(key, "test")) return native_obj(regexp_test, obj, 0);
    if (obj->is_regexp && sv_eq_cstr(key, "exec")) return native_obj(regexp_exec, obj, 0);
    if (obj->is_array) {
        for (int i = 0; i < (int)(sizeof kArrayMethods / sizeof kArrayMethods[0]); i++)
            if (sv_eq_cstr(key, kArrayMethods[i])) return native_obj(array_method, obj, i);
    }
    if (obj->dom_node && sv_eq_cstr(key, "textContent")) return text_content_value(obj->dom_node);
    if (obj->dom_node && sv_eq_cstr(key, "innerHTML")) {
        Str html = STR_INIT;
        for (size_t i = 0; i < obj->dom_node->children.len; i++) js_serialize_dom_node(obj->dom_node->children.items[i], &html);
        return js_str_take(&html);
    }
    // The panel-scroll offset a fixed overflowing box carries (rail body /
    // sidebar auto-scroll); a non-panel node just reads back 0.
    if (obj->dom_node && sv_eq_cstr(key, "scrollTop")) return js_num((double)obj->dom_node->fixed_scroll_y);
    if (obj->dom_node && (sv_eq_cstr(key, "scrollWidth") || sv_eq_cstr(key, "clientWidth"))) return js_num((double)obj->dom_node->layout_w);
    if (obj->dom_node && (sv_eq_cstr(key, "scrollHeight") || sv_eq_cstr(key, "clientHeight"))) return js_num((double)obj->dom_node->layout_h);
    if (obj->dom_node && sv_eq_cstr(key, "outerHTML")) {
        Str html = STR_INIT;
        js_serialize_dom_node(obj->dom_node, &html);
        return js_str_take(&html);
    }
    if (obj->dom_node && obj->owner_doc) {
        bool handled = false;
        JsValue v = get_dom_prop(obj, key, &handled);
        if (handled) return v;
    }
    if (obj->is_canvas_context) {
        JsCanvas *cv = obj->canvas;
        if (sv_eq_cstr(key, "fillStyle") || sv_eq_cstr(key, "strokeStyle")) {
            bool stroke = sv_eq_cstr(key, "strokeStyle");
            JsObject *gradient = stroke ? cv->stroke_gradient : cv->fill_gradient;
            if (gradient) return js_obj_val(gradient);
            unsigned char r = stroke ? cv->stroke_r : cv->r, g = stroke ? cv->stroke_g : cv->g, b = stroke ? cv->stroke_b : cv->b,
                          a = stroke ? cv->stroke_a : cv->a;
            char text[40];
            // Serialization follows the spec: opaque colors as #rrggbb, others as rgba().
            if (a == 255) snprintf(text, sizeof text, "#%02x%02x%02x", r, g, b);
            else snprintf(text, sizeof text, "rgba(%d, %d, %d, %g)", r, g, b, (double)a / 255.0);
            return js_strc(text);
        }
        if (sv_eq_cstr(key, "lineWidth")) return js_num((double)cv->line_width);
        if (sv_eq_cstr(key, "globalAlpha")) return js_num((double)cv->global_alpha);
        if (sv_eq_cstr(key, "font")) {
            char text[48];
            snprintf(text, sizeof text, "%dpx monospace", js_d2i((double)cv->font_size));
            return js_strc(text);
        }
    }
    if (obj->style_node) {
        Str css_key = STR_INIT;
        css_key_of(key, &css_key);
        str_push(&css_key, ':');
        // operator[]: reading a style property makes the attribute exist.
        const Str *style = umap_put(&obj->style_node->attrs, SV_LIT("style"), NULL);
        StrView s = str_view(style);
        size_t pos = sv_find(s, str_view(&css_key), 0);
        if (pos != SV_NPOS) {
            size_t start = pos + css_key.len;
            while (start < s.len && isspace((unsigned char)s.ptr[start])) ++start;
            size_t end = sv_find_char(s, ';', start);
            str_free(&css_key);
            return js_strv(sv_make(s.ptr + start, (end == SV_NPOS ? s.len : end) - start));
        }
        str_free(&css_key);
    }
    if (obj->is_document && sv_eq_cstr(key, "title")) return obj->owner_doc ? js_strs(&obj->owner_doc->title) : js_strc("");
    if (obj->is_document && sv_eq_cstr(key, "cookie")) {
        JsValue *cookie = js_own(obj, "cookie");
        return cookie ? *cookie : js_strc("");
    }
    if (obj->is_document && obj->owner_doc && (sv_eq_cstr(key, "body") || sv_eq_cstr(key, "head") || sv_eq_cstr(key, "documentElement"))) {
        const char *tag = sv_eq_cstr(key, "documentElement") ? "html" : sv_eq_cstr(key, "body") ? "body" : "head";
        DomNode *found = obj->owner_doc->root ? js_find_by_tag(obj->owner_doc->root, tag) : NULL;
        return found ? js_wrap_dom_node(obj->owner_doc, found) : js_null();
    }
    if (obj->is_document && obj->owner_doc && sv_eq_cstr(key, "activeElement")) {
        DomNode *focused = find_focused(obj->owner_doc->root);
        return focused ? js_wrap_dom_node(obj->owner_doc, focused) : js_null();
    }
    if (obj->is_class) {
        // A class's [[Prototype]] slot holds its instances' prototype (see
        // AST_NEW); statics are found on the class and its bases.
        if (sv_eq_cstr(key, "prototype")) return obj->prototype ? js_obj_val(obj->prototype) : js_undef();
        for (JsObject *klass = obj; klass; klass = klass->super_class) {
            JsValue *it = js_props_get(&klass->props, key);
            if (it) return *it;
        }
    }
    for (JsObject *current = obj; current; current = current->prototype) {
        JsValue *it = js_props_get(&current->props, key);
        if (it) return *it;
    }
    return js_undef();
}

JsObject *js_find_accessor(JsObject *obj, StrView key, bool setter) {
    for (JsObject *current = obj; current; current = current->prototype) {
        JsObject *found = js_accessor_get(setter ? current->setters : current->getters, key);
        if (found) return found;
    }
    return NULL;
}

static void set_location_href(JsObject *obj, JsValue val) {
    JsStr *href_in = js_display(val);
    Str href = str_from(js_sv(href_in));
    // A relative assignment (history.pushState(s, '', '?view=about'),
    // location.href = 'next.html') resolves against the current URL,
    // and an absolute URL exposes its parts the way window.location does.
    JsValue *current_slot = js_own(obj, "href");
    JsValue current = current_slot ? *current_slot : js_undef();
    if (current.type == JS_STRING && url_has_scheme(js_sv(current.str))) {
        Str resolved = url_resolve(js_sv(current.str), str_view(&href));
        str_free(&href);
        href = resolved;
    }
    UrlParts parsed = url_parse(str_view(&href));
    if (parsed.valid) {
        js_put(obj, "href", js_strs(&href));
        Str protocol = str_from(str_view(&parsed.scheme));
        str_push(&protocol, ':');
        js_put(obj, "protocol", js_str_take(&protocol));
        Str host = STR_INIT;
        url_host_with_port(&host, &parsed);
        js_put(obj, "host", js_str_take(&host));
        js_put(obj, "hostname", js_strs(&parsed.host));
        Str port = STR_INIT;
        if (parsed.port) str_appendf(&port, "%d", parsed.port);
        js_put(obj, "port", js_str_take(&port));
        Str origin = STR_INIT;
        if (sv_eq_cstr(str_view(&parsed.scheme), "file")) str_append_cstr(&origin, "null");
        else url_origin(&origin, &parsed);
        js_put(obj, "origin", js_str_take(&origin));
        js_put(obj, "pathname", js_strs(&parsed.path));
        js_put(obj, "search", js_strs(&parsed.query));
        js_put(obj, "hash", js_strs(&parsed.fragment));
        url_parts_free(&parsed);
        str_free(&href);
        return;
    }
    url_parts_free(&parsed);
    js_put(obj, "href", js_strs(&href));
    StrView h = str_view(&href);
    size_t hash = sv_find_char(h, '#', 0), query = sv_find_char(h, '?', 0);
    size_t qend = query == SV_NPOS ? h.len : query, hend = hash == SV_NPOS ? h.len : hash;
    const size_t path_end = qend < hend ? qend : hend;
    js_put(obj, "pathname", js_strv(sv_make(h.ptr, path_end)));
    js_put(obj, "search", query == SV_NPOS ? js_strc("") : js_strv(sv_make(h.ptr + query, (hash == SV_NPOS ? h.len : hash) - query)));
    js_put(obj, "hash", hash == SV_NPOS ? js_strc("") : js_strv(sv_make(h.ptr + hash, h.len - hash)));
    str_free(&href);
}

static void set_attr_display(DomNode *node, StrView name, JsValue val) {
    JsStr *s = js_display(val);
    umap_set(&node->attrs, name, js_sv(s));
}

/**
 * @brief Writes a property on an object, resolving the magic DOM/style/dataset/canvas/location/document bindings and
 * array-length bookkeeping before falling back to a plain property store.
 */
void js_set_prop(JsObject *obj, StrView key, JsValue val) {
    if (!obj) return;
    if (obj->dom_node && key.len > 2 && key.ptr[0] == 'o' && key.ptr[1] == 'n') js_set_dom_event_handler(obj, key, val);
    if (obj->frozen) return;
    // Any write to a DOM element / its style / dataset can change the cascade
    // (className, id, style, reflected attrs); flag a restyle. Coarse on purpose
    // -- textContent/value also flag it, which is harmless (coalesced per frame).
    if (obj->dom_node || obj->style_node || obj->dataset_node) js_mark_html_style_dirty();
    if (obj->is_location && sv_eq_cstr(key, "href")) {
        set_location_href(obj, val);
        return;
    }
    if (obj->is_window && sv_eq_cstr(key, "location") && obj->location_object) {
        js_set(obj->location_object, "href", val);
        return;
    }
    if (obj->is_regexp && sv_eq_cstr(key, "lastIndex")) {
        long v = js_d2l(js_to_number(val));
        obj->regexp_last_index = v > 0 ? v : 0;
        js_put(obj, "lastIndex", js_num((double)obj->regexp_last_index));
        return;
    }
    DomNode *node = obj->dom_node;
    if (node && sv_eq_cstr(key, "textContent")) {
        js_set_text_content(node, js_sv(js_display(val)));
        return;
    }
    if (node && sv_eq_cstr(key, "innerHTML")) {
        js_replace_inner_html(node, js_sv(js_display(val)));
        return;
    }
    if (node && sv_eq_cstr(key, "scrollTop")) {
        node->fixed_scroll_y = (float)js_maxd(0.0, js_to_number(val));
        return;
    }
    if (node && tag_eq(node, "select") && sv_eq_cstr(key, "value")) {
        set_select_value(node, js_sv(js_display(val)));
        return;
    }
    if (node && tag_eq(node, "select") && sv_eq_cstr(key, "selectedIndex")) {
        DomNodePtrList options = {NULL, 0, 0};
        collect_options(node, &options);
        const long wanted = js_d2l(js_to_number(val));
        for (size_t i = 0; i < options.len; ++i) umap_set(&options.items[i]->attrs, SV_LIT("\x01selected"), (long)i == wanted ? SV_LIT("1") : SV_LIT("0"));
        str_clear(&node->form_value);
        if (wanted >= 0 && (size_t)wanted < options.len) option_value(options.items[wanted], &node->form_value);
        free(options.items);
        return;
    }
    if (node && tag_eq(node, "option") && sv_eq_cstr(key, "selected")) {
        set_option_selected(node, js_truthy(val));
        return;
    }
    if (node && tag_eq(node, "option") && sv_eq_cstr(key, "defaultSelected")) {
        if (js_truthy(val)) umap_set(&node->attrs, SV_LIT("selected"), SV_LIT(""));
        else umap_erase(&node->attrs, SV_LIT("selected"));
        return;
    }
    if (node && tag_eq(node, "option") && sv_eq_cstr(key, "value")) {
        set_attr_display(node, SV_LIT("value"), val);
        return;
    }
    if (node && sv_eq_cstr(key, "defaultValue")) {
        set_attr_display(node, SV_LIT("value"), val);
        return;
    }
    if (node && sv_eq_cstr(key, "defaultChecked")) {
        if (js_truthy(val)) umap_set(&node->attrs, SV_LIT("checked"), SV_LIT(""));
        else umap_erase(&node->attrs, SV_LIT("checked"));
        return;
    }
    if (node && sv_eq_cstr(key, "value")) {
        str_set(&node->form_value, js_sv(js_display(val)));
        return;
    }
    if (node && sv_eq_cstr(key, "checked")) {
        node->form_checked = js_truthy(val);
        return;
    }
    if (node && sv_eq_cstr(key, "open")) {
        node->details_open = js_truthy(val);
        return;
    }
    if (node && is_media(node)) {
        if (sv_eq_cstr(key, "muted")) {
            node->media_muted = js_truthy(val);
            return;
        }
        if (sv_eq_cstr(key, "currentTime")) {
            node->media_current_time = js_maxd(0.0, js_to_number(val));
            return;
        }
        if (sv_eq_cstr(key, "volume")) {
            node->media_volume = js_maxd(0.0, js_mind(1.0, js_to_number(val)));
            return;
        }
        if (sv_eq_cstr(key, "loop")) {
            if (js_truthy(val)) umap_set(&node->attrs, SV_LIT("loop"), SV_LIT(""));
            else umap_erase(&node->attrs, SV_LIT("loop"));
            return;
        }
    }
    if (node && tag_eq(node, "canvas") && (sv_eq_cstr(key, "width") || sv_eq_cstr(key, "height"))) {
        int value = js_d2i(js_to_number(val));
        if (value > 8192) value = 8192;
        if (value < 1) value = 1;
        if (sv_eq_cstr(key, "width")) node->canvas_width = value;
        else node->canvas_height = value;
        char text[16];
        snprintf(text, sizeof text, "%d", value);
        umap_set(&node->attrs, key, sv_from_cstr(text));
        for (size_t i = 0; i < node->canvas_commands.len; i++) canvas_command_free(&node->canvas_commands.items[i]);
        node->canvas_commands.len = 0;  // HTML resets its bitmap when either dimension changes.
        return;
    }
    if (obj->dataset_node) {
        Str name = STR_INIT;
        js_dataset_attr_name(key, &name);
        set_attr_display(obj->dataset_node, str_view(&name), val);
        str_free(&name);
        return;
    }
    if (node && node->type == DOM_ELEMENT && js_is_reflected_attr(key)) {
        set_attr_display(node, key, val);
        return;
    }
    if (node && node->type == DOM_ELEMENT && js_is_reflected_bool_attr(key)) {
        Str lower = lower_copy(key);
        if (js_truthy(val)) umap_set(&node->attrs, str_view(&lower), SV_LIT(""));
        else umap_erase(&node->attrs, str_view(&lower));
        str_free(&lower);
        return;
    }
    if (node && sv_eq_cstr(key, "htmlFor")) {
        set_attr_display(node, SV_LIT("for"), val);
        return;
    }
    if (node && (sv_eq_cstr(key, "nodeValue") || sv_eq_cstr(key, "data")) && node->type != DOM_ELEMENT) {
        str_set(&node->text, js_sv(js_display(val)));
        return;
    }
    if (node && sv_eq_cstr(key, "className")) {
        set_attr_display(node, SV_LIT("class"), val);
        return;
    }
    if (obj->style_node) {
        Str css_key = STR_INIT;
        css_key_of(key, &css_key);
        Str probe = str_from(str_view(&css_key));
        str_push(&probe, ':');
        Str declaration = str_from(str_view(&css_key));
        str_append_cstr(&declaration, ": ");
        js_display_append(&declaration, val);
        str_push(&declaration, ';');
        Str *style = umap_put(&obj->style_node->attrs, SV_LIT("style"), NULL);
        size_t pos = sv_find(str_view(style), str_view(&probe), 0);
        if (pos == SV_NPOS) {
            if (style->len) str_push(style, ' ');
            str_append(style, str_view(&declaration));
        } else {
            size_t end = sv_find_char(str_view(style), ';', pos);
            str_erase(style, pos, end == SV_NPOS ? style->len - pos : end - pos + 1);
            str_insert(style, pos, str_view(&declaration));
        }
        str_free(&css_key);
        str_free(&probe);
        str_free(&declaration);
        js_props_set(&obj->props, key, val);
        return;
    }
    if (obj->is_canvas_context) {
        JsCanvas *cv = obj->canvas;
        if (sv_eq_cstr(key, "lineWidth")) {
            cv->line_width = js_maxf(0.0f, (float)js_to_number(val));
            return;
        }
        if (sv_eq_cstr(key, "font")) {
            JsStr *font_str = js_display(val);
            const char *font = js_str_chars(font_str);
            char *end = NULL;
            float size = strtof(font, &end);
            if (end != font && sv_find(js_sv(font_str), SV_LIT("px"), 0) != SV_NPOS) cv->font_size = js_maxf(1.0f, size);
            return;
        }
        if (sv_eq_cstr(key, "globalAlpha")) {
            double alpha = js_to_number(val);
            if (alpha >= 0.0 && alpha <= 1.0) cv->global_alpha = (float)alpha;
            return;
        }
        if (sv_eq_cstr(key, "fillStyle") || sv_eq_cstr(key, "strokeStyle")) {
            bool stroke = sv_eq_cstr(key, "strokeStyle");
            JsObject **gradient = stroke ? &cv->stroke_gradient : &cv->fill_gradient;
            if (val.type == JS_OBJECT && val.obj && val.obj->is_canvas_gradient) {
                *gradient = val.obj;
                return;
            }
            unsigned char r, g, b, a;
            // An unparseable color leaves the style untouched, as the spec requires.
            if (!svg_parse_css_color(js_sv(js_display(val)), &r, &g, &b, &a)) return;
            *gradient = NULL;
            if (stroke) {
                cv->stroke_r = r;
                cv->stroke_g = g;
                cv->stroke_b = b;
                cv->stroke_a = a;
            } else {
                cv->r = r;
                cv->g = g;
                cv->b = b;
                cv->a = a;
            }
            return;
        }
    }
    if (obj->is_document && sv_eq_cstr(key, "title")) {
        if (obj->owner_doc) str_set(&obj->owner_doc->title, js_sv(js_display(val)));
        return;
    }
    long idx;
    if (obj->is_array && js_is_array_index_key(key, &idx)) {
        js_props_set(&obj->props, key, val);
        long cur_len = js_array_length(obj);
        // idx + 1 overflowed for idx == LONG_MAX (UB in the C++; the harness copy has the same guard).
        if (idx >= cur_len) js_put(obj, "length", js_num(idx == LONG_MAX ? -(double)LONG_MIN : (double)(idx + 1)));
        return;
    }
    js_props_set(&obj->props, key, val);
}

// ---------------------------------------------------------------------
// Per-document event state
// ---------------------------------------------------------------------

struct JsNodeMapEntry {
    JsNodeMapEntry *next;
    const DomNode *node;
    void *value;
};

static size_t node_hash(const DomNode *node) {
    uintptr_t p = (uintptr_t)node;
    return (size_t)((p >> 4) * 0x9E3779B97F4A7C15ull >> 16);
}

void **js_node_map_slot(JsNodeMap *m, const DomNode *node, bool create) {
    if (m->nbuckets) {
        for (JsNodeMapEntry *e = m->buckets[node_hash(node) & (m->nbuckets - 1)]; e; e = e->next)
            if (e->node == node) return &e->value;
    }
    if (!create) return NULL;
    if (m->count + 1 > m->nbuckets) {
        size_t n = m->nbuckets ? m->nbuckets * 2 : 16;
        JsNodeMapEntry **buckets = (JsNodeMapEntry **)js_gc_alloc(n * sizeof(JsNodeMapEntry *), JS_GC_SCANNED);
        for (size_t i = 0; i < m->nbuckets; i++) {
            JsNodeMapEntry *e = m->buckets[i];
            while (e) {
                JsNodeMapEntry *next = e->next;
                size_t at = node_hash(e->node) & (n - 1);
                e->next = buckets[at];
                buckets[at] = e;
                e = next;
            }
        }
        m->buckets = buckets;
        m->nbuckets = n;
    }
    JsNodeMapEntry *e = (JsNodeMapEntry *)js_gc_alloc(sizeof(JsNodeMapEntry), JS_GC_SCANNED);
    e->node = node;
    size_t at = node_hash(node) & (m->nbuckets - 1);
    e->next = m->buckets[at];
    m->buckets[at] = e;
    m->count++;
    return &e->value;
}

void js_node_map_erase(JsNodeMap *m, const DomNode *node) {
    if (!m->nbuckets) return;
    JsNodeMapEntry **link = &m->buckets[node_hash(node) & (m->nbuckets - 1)];
    for (; *link; link = &(*link)->next)
        if ((*link)->node == node) {
            *link = (*link)->next;
            m->count--;
            return;
        }
}

// The listeners one node has, one list per event type (stable cells).
typedef struct TypedListeners {
    struct TypedListeners *next;
    JsStr *type;
    JsListenerList list;
} TypedListeners;

static void event_state_free(void *state_) {
    JsDomEventState *state = (JsDomEventState *)state_;
    dom_node_destroy(&state->window_node);
    js_gc_remove_root(state);
    free(state);
}

JsDomEventState *js_dom_event_state(HtmlDoc *doc) {
    if (!doc->js_event_state) {
        JsDomEventState *state = (JsDomEventState *)xcalloc(1, sizeof(JsDomEventState));
        dom_node_init(&state->window_node);
        js_gc_add_root(state, sizeof *state);
        doc->js_event_state = state;
        doc->js_event_state_free = event_state_free;
    }
    return (JsDomEventState *)doc->js_event_state;
}

JsListenerList *js_listener_list(JsDomEventState *state, DomNode *node, StrView type, bool create) {
    void **slot = js_node_map_slot(&state->listeners, node, create);
    if (!slot) return NULL;
    TypedListeners **link = (TypedListeners **)slot;
    for (TypedListeners *t = *link; t; t = t->next)
        if (sv_eq(js_sv(t->type), type)) return &t->list;
    if (!create) return NULL;
    TypedListeners *t = (TypedListeners *)js_gc_alloc(sizeof(TypedListeners), JS_GC_SCANNED);
    t->type = js_str_from_sv(type);
    // Appended last: order among types never shows (each dispatch looks one up).
    t->next = NULL;
    while (*link) link = &(*link)->next;
    *link = t;
    return &t->list;
}

void js_listener_push(JsListenerList *l, JsListener listener) {
    if (l->len == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 4;
        JsListener *items = (JsListener *)js_gc_alloc(cap * sizeof(JsListener), JS_GC_SCANNED);
        if (l->len) memcpy(items, l->items, l->len * sizeof(JsListener));
        l->items = items;
        l->cap = cap;
    }
    l->items[l->len++] = listener;
}

static void listener_erase(JsListenerList *l, size_t at) {
    memmove(l->items + at, l->items + at + 1, (l->len - at - 1) * sizeof(JsListener));
    l->len--;
}

void js_set_dom_event_handler(JsObject *obj, StrView key, JsValue value) {
    if (!obj || !obj->dom_node || !obj->owner_doc) return;
    StrView type = sv_tail(key, 2);
    JsDomEventState *state = js_dom_event_state(obj->owner_doc);
    if (value.type == JS_OBJECT && value.obj && value.obj->is_function) {
        void **slot = js_node_map_slot(&state->property_handlers, obj->dom_node, true);
        if (!*slot) *slot = js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
        js_props_set((JsProps *)*slot, type, value);
    } else {
        void **slot = js_node_map_slot(&state->property_handlers, obj->dom_node, false);
        if (slot && *slot) js_props_erase((JsProps *)*slot, type);
    }
}

// ---------------------------------------------------------------------
// Event dispatch
// ---------------------------------------------------------------------

typedef struct EventCap {
    JsObject *event;
    int which;
} EventCap;

static JsValue event_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    EventCap *cap = (EventCap *)cap_;
    if (cap->which == 0) js_put(cap->event, "defaultPrevented", js_bool(true));
    else {
        js_put(cap->event, "cancelBubble", js_bool(true));
        if (cap->which == 2) js_put(cap->event, "immediatePropagationStopped", js_bool(true));
    }
    return js_undef();
}

static JsValue event_native(JsObject *event, int which) {
    EventCap *cap = JS_CAP(EventCap);
    cap->event = event;
    cap->which = which;
    return js_make_native(event_method, cap);
}

static void clear_focus(DomNode *current) {
    if (!current) return;
    current->interaction_focus = false;
    for (size_t i = 0; i < current->children.len; i++) clear_focus(current->children.items[i]);
    if (current->shadow_root) clear_focus(current->shadow_root);
}

typedef struct Dispatch {
    JsInterp *interp;
    HtmlDoc *doc;
    JsDomEventState *state;
    JsObject *event;
    JsStr *type;
    bool *threw;
    Str *error;
} Dispatch;

static JsValue target_value(Dispatch *d, DomNode *node) {
    return node == &d->state->window_node ? js_obj_val(d->interp->window_object) : js_wrap_dom_node(d->doc, node);
}

static bool fire(Dispatch *d, DomNode *node, bool capture) {
    js_put(d->event, "currentTarget", target_value(d, node));
    JsListenerList *typed = js_listener_list(d->state, node, js_sv(d->type), false);
    if (typed) {
        for (size_t index = 0; index < typed->len;) {
            JsListener listener = typed->items[index];
            if (listener.capture != capture) {
                ++index;
                continue;
            }
            JsVals event_args = {NULL, 0, 0};
            js_vals_push(&event_args, js_obj_val(d->event));
            JsValue receiver = target_value(d, node);
            JsCompletion called = js_call_function(d->interp, listener.callback, &event_args, &receiver);
            // erase(begin() + index) past the end was UB in the C++ (a `once`
            // listener whose call shrank the list); guarded the same in the harness.
            if (listener.once) {
                if (index < typed->len) listener_erase(typed, index);
            } else
                ++index;
            if (called.type == JS_C_THROW) {
                *d->threw = true;
                str_clear(d->error);
                js_display_append(d->error, called.value);
                return false;
            }
            if (js_truthy(js_get(d->event, "immediatePropagationStopped"))) break;
        }
    }
    if (!capture && !js_truthy(js_get(d->event, "immediatePropagationStopped"))) {
        void **handlers = js_node_map_slot(&d->state->property_handlers, node, false);
        if (handlers && *handlers) {
            JsValue *handler = js_props_get((JsProps *)*handlers, js_sv(d->type));
            if (handler && handler->obj) {
                JsVals event_args = {NULL, 0, 0};
                js_vals_push(&event_args, js_obj_val(d->event));
                JsValue receiver = target_value(d, node);
                JsCompletion called = js_call_function(d->interp, handler->obj, &event_args, &receiver);
                if (called.type == JS_C_THROW) {
                    *d->threw = true;
                    str_clear(d->error);
                    js_display_append(d->error, called.value);
                    return false;
                }
            }
        }
    }
    return !js_truthy(js_get(d->event, "cancelBubble"));
}

static JsValue not_prevented(JsObject *event) { return js_bool(!js_truthy(js_get(event, "defaultPrevented"))); }

// Runs one event through capture -> target -> bubble over the node's
// ancestor chain (the window pseudo-target last), calling addEventListener
// listeners and on<type> property handlers. Returns !defaultPrevented.
JsValue js_dispatch_dom_event(JsInterp *interp, HtmlDoc *doc, DomNode *target, JsVals *args, bool *threw, Str *error) {
    if (args->len == 0 || args->items[0].type != JS_OBJECT || !args->items[0].obj) {
        *threw = true;
        str_set(error, SV_LIT("dispatchEvent requires an Event"));
        return js_undef();
    }
    JsObject *event = args->items[0].obj;
    JsDomEventState *state = js_dom_event_state(doc);
    JsValue type = js_get(event, "type");
    if (type.type != JS_STRING || !js_str_len(type.str)) {
        *threw = true;
        str_set(error, SV_LIT("event type is required"));
        return js_undef();
    }
    Dispatch d = {interp, doc, state, event, type.str, threw, error};
    js_put(event, "target", target_value(&d, target));
    {
        JsValue event_target = *js_props_slot(&event->props, SV_LIT("target"));
        js_put(event, "srcElement", event_target);
    }
    js_put(event, "defaultPrevented", js_bool(false));
    js_put(event, "cancelBubble", js_bool(false));
    js_put(event, "immediatePropagationStopped", js_bool(false));
    js_put(event, "preventDefault", event_native(event, 0));
    js_put(event, "stopPropagation", event_native(event, 1));
    js_put(event, "stopImmediatePropagation", event_native(event, 2));
    StrView t = js_sv(type.str);
    if (sv_eq_cstr(t, "mouseover") || sv_eq_cstr(t, "mouseenter")) target->interaction_hover = true;
    else if (sv_eq_cstr(t, "mouseout") || sv_eq_cstr(t, "mouseleave")) target->interaction_hover = false;
    else if (sv_eq_cstr(t, "mousedown")) {
        target->interaction_active = true;
        if (tag_eq(target, "input") || tag_eq(target, "textarea") || tag_eq(target, "select") || tag_eq(target, "button")) {
            clear_focus(doc->root);
            target->interaction_focus = true;
        }
    } else if (sv_eq_cstr(t, "mouseup") || sv_eq_cstr(t, "click"))
        target->interaction_active = false;
    DomNodePtrList path = {NULL, 0, 0};
    for (DomNode *node = target; node; node = node->parent) array_push(&path, node);
    if (target != &state->window_node) {
        DomNode *window = &state->window_node;
        array_push(&path, window);
    }
    JsValue result;
    for (size_t i = path.len; i-- > 0;)
        if (!fire(&d, path.items[i], true)) {
            result = not_prevented(event);
            goto done;
        }
    if (!fire(&d, target, false)) {
        result = not_prevented(event);
        goto done;
    }
    if (js_truthy(js_get(event, "bubbles")))
        for (size_t index = 1; index < path.len; ++index)
            if (!fire(&d, path.items[index], false)) break;
    result = not_prevented(event);
done:
    free(path.items);
    return result;
}

// ---------------------------------------------------------------------
// Node helpers
// ---------------------------------------------------------------------

DomNode *js_take_dom_node(HtmlDoc *doc, DomNode *node) {
    if (!node) return NULL;
    for (size_t i = 0; i < doc->detached_nodes.len; i++)
        if (doc->detached_nodes.items[i] == node) return dom_node_list_take(&doc->detached_nodes, i);
    if (!node->parent) return NULL;
    for (size_t i = 0; i < node->parent->children.len; i++)
        if (node->parent->children.items[i] == node) return dom_node_list_take(&node->parent->children, i);
    return NULL;
}

static DomNode *clone_dom_node(const DomNode *source, bool deep) {
    if (!source) return NULL;
    DomNode *clone = dom_node_new();
    clone->type = source->type;
    str_set(&clone->tag, str_view(&source->tag));
    str_set(&clone->text, str_view(&source->text));
    umap_assign(&clone->attrs, &source->attrs);
    str_set(&clone->form_value, str_view(&source->form_value));
    clone->form_checked = source->form_checked;
    clone->form_disabled = source->form_disabled;
    clone->details_open = source->details_open;
    clone->media_paused = source->media_paused;
    clone->media_muted = source->media_muted;
    clone->media_current_time = source->media_current_time;
    clone->media_volume = source->media_volume;
    if (source->shadow_root) {
        clone->shadow_root = clone_dom_node(source->shadow_root, true);
        clone->shadow_root->parent = clone;
    }
    if (deep)
        for (size_t i = 0; i < source->children.len; i++) {
            DomNode *copied = clone_dom_node(source->children.items[i], true);
            copied->parent = clone;
            dom_node_list_push(&clone->children, copied);
        }
    return clone;
}

// The whitespace-separated words of `s` (what `istringstream >> word` reads).
static bool next_word(StrView *rest, StrView *word) {
    size_t i = 0;
    while (i < rest->len && isspace((unsigned char)rest->ptr[i])) i++;
    if (i == rest->len) {
        *rest = sv_make(rest->ptr + i, 0);
        return false;
    }
    size_t start = i;
    while (i < rest->len && !isspace((unsigned char)rest->ptr[i])) i++;
    *word = sv_make(rest->ptr + start, i - start);
    *rest = sv_make(rest->ptr + i, rest->len - i);
    return true;
}

static bool dom_has_class(const DomNode *node, StrView want) {
    if (!node) return false;
    StrView rest = dom_node_class(node), word;
    while (next_word(&rest, &word))
        if (sv_eq(word, want)) return true;
    return false;
}

static JsValue make_node_list(HtmlDoc *doc, const DomNodePtrList *nodes) {
    JsObject *array = js_obj_new();
    array->is_array = true;
    for (size_t i = 0; i < nodes->len; ++i) {
        char buf[24];
        JsValue w = js_wrap_dom_node(doc, nodes->items[i]);
        js_props_set(&array->props, js_index_key((long)i, buf), w);
    }
    js_put(array, "length", js_num((double)nodes->len));
    return js_obj_val(array);
}

static bool elements_by_accept(DomNode *candidate, bool by_class, StrView what, StrView tag) {
    if (!by_class) {
        if (sv_eq_cstr(what, "*")) return true;
        Str lower = lower_copy(str_view(&candidate->tag));
        bool eq = sv_eq(str_view(&lower), tag);
        str_free(&lower);
        return eq;
    }
    StrView rest = what, word;
    bool any = false;
    while (next_word(&rest, &word)) {
        any = true;
        if (!dom_has_class(candidate, word)) return false;
    }
    return any;
}

static void collect_descendants(DomNode *root, bool by_class, StrView what, StrView tag, DomNodePtrList *out) {
    for (size_t i = 0; i < root->children.len; i++) {
        DomNode *child = root->children.items[i];
        if (child->type == DOM_ELEMENT && elements_by_accept(child, by_class, what, tag)) array_push(out, child);
        collect_descendants(child, by_class, what, tag, out);
    }
}

// getElementsByTagName / getElementsByClassName under `root` (static snapshot).
JsValue js_elements_by(HtmlDoc *doc, DomNode *root, bool by_class, StrView what) {
    DomNodePtrList found = {NULL, 0, 0};
    if (root) {
        Str tag = lower_copy(what);
        collect_descendants(root, by_class, what, str_view(&tag), &found);
        str_free(&tag);
    }
    JsValue list = make_node_list(doc, &found);
    free(found.items);
    return list;
}

static bool dom_matches_selector(DomNode *node, StrView selector) {
    DomNode *top = node;
    while (top->parent) top = top->parent;
    DomNodePtrList matches = {NULL, 0, 0};
    html_query_selector_all(top, selector, &matches);
    bool found = false;
    for (size_t i = 0; i < matches.len; i++)
        if (matches.items[i] == node) found = true;
    free(matches.items);
    return found;
}

// Builds an Event object the way `new Event(type, {bubbles})` would.
JsValue js_make_synthetic_event(StrView type, bool bubbles, bool cancelable) {
    JsObject *event = js_obj_new();
    js_put(event, "type", js_strv(type));
    js_put(event, "bubbles", js_bool(bubbles));
    js_put(event, "cancelable", js_bool(cancelable));
    js_put(event, "isTrusted", js_bool(false));
    return js_obj_val(event);
}

// Dispatches a synthetic event at `node`; false when a listener called preventDefault().
bool js_fire_dom_event(HtmlDoc *doc, DomNode *node, StrView type, bool bubbles, bool *threw, Str *error) {
    if (!g_js_active_interp) return true;
    JsVals args = {NULL, 0, 0};
    js_vals_push(&args, js_make_synthetic_event(type, bubbles, true));
    JsValue result = js_dispatch_dom_event(g_js_active_interp, doc, node, &args, threw, error);
    return *threw ? false : js_truthy(result);
}

static void collect_checked(DomNode *n, DomNode *node, DomNodePtrList *out) {
    if (n->form_checked && n != node) array_push(out, n);
    for (size_t i = 0; i < n->children.len; i++) collect_checked(n->children.items[i], node, out);
}

static Str type_attr_lower(DomNode *node) {
    const Str *t = dom_attr(node, "type");
    return t ? lower_copy(str_view(t)) : str_from_cstr("");
}

// element.click(): the click event, then the control's default action.
bool js_activate_dom_node(HtmlDoc *doc, DomNode *node, bool *threw, Str *error) {
    Str type = type_attr_lower(node);
    const bool checkbox = tag_eq(node, "input") && sv_eq_cstr(str_view(&type), "checkbox");
    const bool radio = tag_eq(node, "input") && sv_eq_cstr(str_view(&type), "radio");
    str_free(&type);
    const bool was_checked = node->form_checked;
    // A checkbox flips before its listeners run (they read the new state)
    // and flips back if one of them cancels the click.
    if (checkbox) node->form_checked = !node->form_checked;
    // A radio unchecks the rest of its group; a cancelled click puts them back.
    DomNodePtrList group_was_checked = {NULL, 0, 0};
    if (radio) {
        DomNode *top = node;
        while (top->parent) top = top->parent;
        collect_checked(top, node, &group_was_checked);
        html_check_radio(node);
    }
    const bool proceed = js_fire_dom_event(doc, node, SV_LIT("click"), true, threw, error);
    if (*threw) {
        free(group_was_checked.items);
        return false;
    }
    if (!proceed) {
        if (checkbox || radio) node->form_checked = was_checked;
        for (size_t i = 0; i < group_was_checked.len; i++) group_was_checked.items[i]->form_checked = true;
        free(group_was_checked.items);
        return false;
    }
    free(group_was_checked.items);
    if (checkbox || radio) {
        js_fire_dom_event(doc, node, SV_LIT("input"), true, threw, error);
        if (!*threw) js_fire_dom_event(doc, node, SV_LIT("change"), true, threw, error);
        return true;
    }
    // A submit control submits its form (cancelable through the submit event).
    DomNode *submitter = NULL;
    for (DomNode *cur = node; cur && !submitter; cur = cur->parent) {
        Str cur_type = type_attr_lower(cur);
        StrView ct = str_view(&cur_type);
        if ((tag_eq(cur, "button") && (ct.len == 0 || sv_eq_cstr(ct, "submit"))) || (tag_eq(cur, "input") && sv_eq_cstr(ct, "submit"))) submitter = cur;
        str_free(&cur_type);
    }
    if (!submitter || dom_has_attr(submitter, "disabled")) return true;
    for (DomNode *form = submitter->parent; form; form = form->parent) {
        if (tag_eq(form, "form")) {
            js_fire_dom_event(doc, form, SV_LIT("submit"), true, threw, error);
            return true;
        }
    }
    return true;
}

// ---------------------------------------------------------------------
// Element wrappers
// ---------------------------------------------------------------------

typedef struct NodeCap {
    HtmlDoc *doc;
    DomNode *node;
    int which;
} NodeCap;

enum {
    N_CLICK,
    N_MATCHES,
    N_CLOSEST,
    N_CONTAINS,
    N_BY_TAG,
    N_BY_CLASS,
    N_HAS_CHILD_NODES,
    N_BOUNDING_RECT,
    N_SCROLL_INTO_VIEW,
    N_FOCUS,
    N_BLUR,
    N_ADD_LISTENER,
    N_REMOVE_LISTENER,
    N_ATTACH_SHADOW,
    N_GET_CONTEXT,
    N_PLAY,
    N_PAUSE,
    N_LOAD,
    N_CAN_PLAY_TYPE,
    N_APPEND_CHILD,
    N_INSERT_BEFORE,
    N_REMOVE_CHILD,
    N_REPLACE_CHILD,
    N_CLONE_NODE,
    N_REMOVE,
    N_SET_ATTRIBUTE,
    N_GET_ATTRIBUTE,
    N_REMOVE_ATTRIBUTE,
    N_HAS_ATTRIBUTE,
    N_QUERY_SELECTOR,
    N_QUERY_SELECTOR_ALL,
    N_APPEND,
    N_PREPEND,
    N_REPLACE_CHILDREN,
    N_BEFORE,
    N_AFTER,
    N_INSERT_ADJACENT_HTML,
    N_CLASS_CONTAINS,
    N_CLASS_ADD,
    N_CLASS_REMOVE,
    N_CLASS_TOGGLE,
    N_STYLE_SET_PROPERTY,
    N_STYLE_GET_PROPERTY_VALUE,
    N_STYLE_REMOVE_PROPERTY,
};

static JsValue node_method(void *cap_, JsVals *args, bool *threw, Str *error);

static JsValue node_native(HtmlDoc *doc, DomNode *node, int which) {
    NodeCap *cap = JS_CAP(NodeCap);
    cap->doc = doc;
    cap->node = node;
    cap->which = which;
    return js_make_native(node_method, cap);
}

static bool is_dom_arg(const JsVals *args, size_t i) {
    return args->len > i && args->items[i].type == JS_OBJECT && args->items[i].obj && args->items[i].obj->dom_node;
}

static JsValue as_node(HtmlDoc *doc, JsValue arg) {
    if (arg.type == JS_OBJECT && arg.obj && arg.obj->dom_node) return arg;
    DomNode *text = dom_node_new_text(js_sv(js_display(arg)));
    dom_node_list_push(&doc->detached_nodes, text);
    return js_wrap_dom_node(doc, text);
}

// Calls the wrapper's own appendChild / insertBefore native (looked up as
// the C++ did, through the wrapper's own property table).
static void insert_at(HtmlDoc *doc, DomNode *parent, DomNode *before, JsValue child, bool *threw, Str *error) {
    if (!parent) return;
    JsObject *parent_wrapper = js_wrap_dom_node(doc, parent).obj;
    JsVals call_args = {NULL, 0, 0};
    js_vals_push(&call_args, child);
    if (before) {
        js_vals_push(&call_args, js_wrap_dom_node(doc, before));
        JsObject *fn = js_props_slot(&parent_wrapper->props, SV_LIT("insertBefore"))->obj;
        fn->native(fn->native_cap, &call_args, threw, error);
    } else {
        JsObject *fn = js_props_slot(&parent_wrapper->props, SV_LIT("appendChild"))->obj;
        fn->native(fn->native_cap, &call_args, threw, error);
    }
}

static void set_class(DomNode *node, StrView classes) {
    umap_set(&node->attrs, SV_LIT("class"), classes);
    js_mark_html_style_dirty();
}

static JsObject *style_for(DomNode *node) {
    JsObject *s = js_obj_new();
    s->style_node = node;
    return s;
}

static JsValue canvas_get_context(DomNode *node, JsVals *args);

static JsValue node_method(void *cap_, JsVals *args, bool *threw, Str *error) {
    NodeCap *cap = (NodeCap *)cap_;
    HtmlDoc *doc = cap->doc;
    DomNode *node = cap->node;
    switch (cap->which) {
        case N_CLICK:
            js_activate_dom_node(doc, node, threw, error);
            return js_undef();
        case N_MATCHES:
            return js_bool(args->len && dom_matches_selector(node, js_sv(js_display(args->items[0]))));
        case N_CLOSEST: {
            if (args->len == 0) return js_null();
            JsStr *selector = js_display(args->items[0]);
            DomNode *top = node;
            while (top->parent) top = top->parent;
            DomNodePtrList matches = {NULL, 0, 0};
            html_query_selector_all(top, js_sv(selector), &matches);
            JsValue result = js_null();
            for (DomNode *cur = node; cur && result.type == JS_NULL; cur = cur->parent) {
                if (cur->type != DOM_ELEMENT) continue;
                for (size_t i = 0; i < matches.len; i++)
                    if (matches.items[i] == cur) {
                        result = js_wrap_dom_node(doc, cur);
                        break;
                    }
            }
            free(matches.items);
            return result;
        }
        case N_CONTAINS:
            if (!is_dom_arg(args, 0)) return js_bool(false);
            for (DomNode *cur = args->items[0].obj->dom_node; cur; cur = cur->parent)
                if (cur == node) return js_bool(true);
            return js_bool(false);
        case N_BY_TAG: {
            JsStr *what = args->len == 0 ? js_str_from_cstr("*") : js_display(args->items[0]);
            return js_elements_by(doc, node, false, js_sv(what));
        }
        case N_BY_CLASS: {
            JsStr *what = args->len == 0 ? js_str_from_cstr("") : js_display(args->items[0]);
            return js_elements_by(doc, node, true, js_sv(what));
        }
        case N_HAS_CHILD_NODES:
            return js_bool(node->children.len != 0);
        case N_BOUNDING_RECT: {
            // Viewport-relative box from the layout pass's stamped geometry
            // (DomNode layout_*, page-content coordinates) and the pane's live
            // scroll (HtmlDoc view_scroll_y) -- what a scroll-spy compares
            // against 0 to find the section under the top of the viewport.
            JsObject *rect = js_obj_new();
            const double top = (double)node->layout_y - (double)doc->view_scroll_y;
            const double left = (double)node->layout_x;
            const double width = (double)node->layout_w;
            const double height = (double)node->layout_h;
            js_put(rect, "x", js_num(left));
            js_put(rect, "left", js_num(left));
            js_put(rect, "y", js_num(top));
            js_put(rect, "top", js_num(top));
            js_put(rect, "width", js_num(width));
            js_put(rect, "height", js_num(height));
            js_put(rect, "right", js_num(left + width));
            js_put(rect, "bottom", js_num(top + height));
            return js_obj_val(rect);
        }
        case N_SCROLL_INTO_VIEW:
            // The host consumes this each frame and animates the pane's scroll
            // toward it -- `behavior: smooth` for free, instant is just faster.
            doc->scroll_request_y = js_maxf(0.0f, node->layout_y);
            return js_undef();
        case N_FOCUS:
            clear_focus(doc->root);
            node->interaction_focus = true;
            return js_undef();
        case N_BLUR:
            node->interaction_focus = false;
            return js_undef();
        case N_ADD_LISTENER: {
            if (args->len < 2 || args->items[0].type != JS_STRING || args->items[1].type != JS_OBJECT || !args->items[1].obj || !args->items[1].obj->is_function) {
                *threw = true;
                str_set(error, SV_LIT("addEventListener requires type and callback"));
                return js_undef();
            }
            bool capture = false, once = false;
            if (args->len > 2) {
                if (args->items[2].type == JS_BOOLEAN) capture = args->items[2].boolean;
                else if (args->items[2].type == JS_OBJECT && args->items[2].obj) {
                    JsValue configured_capture = js_get(args->items[2].obj, "capture"), configured_once = js_get(args->items[2].obj, "once");
                    capture = js_truthy(configured_capture);
                    once = js_truthy(configured_once);
                }
            }
            JsListenerList *listeners = js_listener_list(js_dom_event_state(doc), node, js_sv(args->items[0].str), true);
            for (size_t i = 0; i < listeners->len; i++)
                if (listeners->items[i].callback == args->items[1].obj && listeners->items[i].capture == capture) return js_undef();
            JsListener listener = {args->items[1].obj, capture, once};
            js_listener_push(listeners, listener);
            return js_undef();
        }
        case N_REMOVE_LISTENER: {
            if (args->len < 2 || args->items[0].type != JS_STRING || args->items[1].type != JS_OBJECT || !args->items[1].obj) return js_undef();
            bool capture = args->len > 2 && args->items[2].type == JS_BOOLEAN && args->items[2].boolean;
            JsListenerList *listeners = js_listener_list(js_dom_event_state(doc), node, js_sv(args->items[0].str), false);
            if (!listeners) return js_undef();
            size_t kept = 0;
            for (size_t i = 0; i < listeners->len; i++)
                if (!(listeners->items[i].callback == args->items[1].obj && listeners->items[i].capture == capture)) listeners->items[kept++] = listeners->items[i];
            listeners->len = kept;
            return js_undef();
        }
        case N_ATTACH_SHADOW:
            if (node->type != DOM_ELEMENT) {
                *threw = true;
                str_set(error, SV_LIT("attachShadow requires an element"));
                return js_undef();
            }
            if (node->shadow_root) {
                *threw = true;
                str_set(error, SV_LIT("shadow root already attached"));
                return js_undef();
            }
            if (args->len && args->items[0].type != JS_OBJECT) {
                *threw = true;
                str_set(error, SV_LIT("attachShadow requires options"));
                return js_undef();
            }
            node->shadow_root = dom_node_new_element(SV_LIT("#shadow-root"));
            node->shadow_root->parent = node;
            return js_wrap_dom_node(doc, node->shadow_root);
        case N_GET_CONTEXT:
            return canvas_get_context(node, args);
        case N_PLAY:
            // Playing again after the end restarts from the beginning, like a real element.
            if (node->media_ended) {
                node->media_ended = false;
                node->media_current_time = 0.0;
            }
            node->media_paused = false;
            return js_undef();
        case N_PAUSE:
            node->media_paused = true;
            return js_undef();
        case N_LOAD:
            node->media_paused = true;
            node->media_ended = false;
            node->media_current_time = 0.0;
            return js_undef();
        case N_CAN_PLAY_TYPE: {
            Str type = args->len == 0 ? str_from_cstr("") : js_str_to_str(js_display(args->items[0]));
            js_lower_ascii(&type);
            size_t semi = sv_find_char(str_view(&type), ';', 0);
            if (semi != SV_NPOS) str_truncate(&type, semi);
            StrView t = str_view(&type);
            bool wav = sv_eq_cstr(t, "audio/wav") || sv_eq_cstr(t, "audio/wave") || sv_eq_cstr(t, "audio/x-wav") || sv_eq_cstr(t, "audio/vnd.wave");
            str_free(&type);
            return js_strc(tag_eq(node, "audio") && wav ? "probably" : "");
        }
        case N_APPEND_CHILD: {
            if (!is_dom_arg(args, 0)) {
                *threw = true;
                str_set(error, SV_LIT("appendChild requires a node"));
                return js_undef();
            }
            DomNode *child = args->items[0].obj->dom_node;
            if (child == node) {
                *threw = true;
                str_set(error, SV_LIT("cannot append node to itself"));
                return js_undef();
            }
            DomNode *owned = js_take_dom_node(doc, child);
            if (!owned) {
                *threw = true;
                str_set(error, SV_LIT("node is not attachable"));
                return js_undef();
            }
            owned->parent = node;
            dom_node_list_push(&node->children, owned);
            return args->items[0];
        }
        case N_INSERT_BEFORE: {
            if (!is_dom_arg(args, 0)) {
                *threw = true;
                str_set(error, SV_LIT("insertBefore requires a node"));
                return js_undef();
            }
            if (args->len < 2 || args->items[1].type == JS_NULL) {
                JsVals one = {NULL, 0, 0};
                js_vals_push(&one, args->items[0]);
                JsObject *fn = js_get(js_wrap_dom_node(doc, node).obj, "appendChild").obj;
                return fn->native(fn->native_cap, &one, threw, error);
            }
            if (!is_dom_arg(args, 1)) {
                *threw = true;
                str_set(error, SV_LIT("insertBefore reference is not a node"));
                return js_undef();
            }
            DomNode *child = args->items[0].obj->dom_node, *before = args->items[1].obj->dom_node;
            size_t position = SIZE_MAX;
            for (size_t i = 0; i < node->children.len; i++)
                if (node->children.items[i] == before) {
                    position = i;
                    break;
                }
            if (position == SIZE_MAX) {
                *threw = true;
                str_set(error, SV_LIT("reference is not a child"));
                return js_undef();
            }
            DomNode *owned = js_take_dom_node(doc, child);
            if (!owned) {
                *threw = true;
                str_set(error, SV_LIT("node is not attachable"));
                return js_undef();
            }
            // Taking `child` out of this same list may have shifted the reference.
            for (size_t i = 0; i < node->children.len; i++)
                if (node->children.items[i] == before) {
                    position = i;
                    break;
                }
            owned->parent = node;
            dom_node_list_insert(&node->children, position, owned);
            return args->items[0];
        }
        case N_REMOVE_CHILD: {
            if (!is_dom_arg(args, 0) || args->items[0].obj->dom_node->parent != node) {
                *threw = true;
                str_set(error, SV_LIT("removeChild requires a child"));
                return js_undef();
            }
            DomNode *owned = js_take_dom_node(doc, args->items[0].obj->dom_node);
            if (owned) dom_node_list_push(&doc->detached_nodes, owned);
            return args->items[0];
        }
        case N_REPLACE_CHILD: {
            if (args->len < 2 || !is_dom_arg(args, 0) || !is_dom_arg(args, 1) || args->items[1].obj->dom_node->parent != node) {
                *threw = true;
                str_set(error, SV_LIT("replaceChild requires new and old child nodes"));
                return js_undef();
            }
            DomNode *old = args->items[1].obj->dom_node;
            DomNode *replacement = js_take_dom_node(doc, args->items[0].obj->dom_node);
            if (!replacement) {
                *threw = true;
                str_set(error, SV_LIT("replacement is not attachable"));
                return js_undef();
            }
            size_t position = SIZE_MAX;
            for (size_t i = 0; i < node->children.len; i++)
                if (node->children.items[i] == old) {
                    position = i;
                    break;
                }
            DomNode *displaced = node->children.items[position];
            node->children.items[position] = replacement;
            replacement->parent = node;
            displaced->parent = NULL;
            dom_node_list_push(&doc->detached_nodes, displaced);
            return args->items[1];
        }
        case N_CLONE_NODE: {
            bool deep = args->len && js_truthy(args->items[0]);
            DomNode *clone = clone_dom_node(node, deep);
            dom_node_list_push(&doc->detached_nodes, clone);
            return js_wrap_dom_node(doc, clone);
        }
        case N_REMOVE: {
            DomNode *owned = js_take_dom_node(doc, node);
            if (owned) dom_node_list_push(&doc->detached_nodes, owned);
            return js_undef();
        }
        case N_SET_ATTRIBUTE:
            if (args->len < 2 || args->items[0].type != JS_STRING) {
                *threw = true;
                str_set(error, SV_LIT("setAttribute requires name and value"));
                return js_undef();
            }
            set_attr_display(node, js_sv(args->items[0].str), args->items[1]);
            js_mark_html_style_dirty();
            return js_undef();
        case N_GET_ATTRIBUTE: {
            if (args->len == 0 || args->items[0].type != JS_STRING) return js_null();
            const Str *it = umap_get(&node->attrs, js_sv(args->items[0].str));
            return it ? js_strs(it) : js_null();
        }
        case N_REMOVE_ATTRIBUTE:
            if (args->len && args->items[0].type == JS_STRING) umap_erase(&node->attrs, js_sv(args->items[0].str));
            return js_undef();
        case N_HAS_ATTRIBUTE:
            return js_bool(args->len && args->items[0].type == JS_STRING && umap_has(&node->attrs, js_sv(args->items[0].str)));
        case N_QUERY_SELECTOR:
            return args->len == 0 ? js_null() : js_wrap_dom_node(doc, html_query_selector(node, js_sv(js_display(args->items[0]))));
        case N_QUERY_SELECTOR_ALL: {
            DomNodePtrList found = {NULL, 0, 0};
            if (args->len) html_query_selector_all(node, js_sv(js_display(args->items[0])), &found);
            JsValue list = make_node_list(doc, &found);
            free(found.items);
            return list;
        }
        case N_APPEND:
        case N_PREPEND:
        case N_REPLACE_CHILDREN: {
            DomNode *first = NULL;
            if (cap->which == N_PREPEND) first = node->children.len ? node->children.items[0] : NULL;
            if (cap->which == N_REPLACE_CHILDREN) js_retire_children(node);
            for (size_t i = 0; i < args->len; i++) {
                insert_at(doc, node, first, as_node(doc, args->items[i]), threw, error);
                if (*threw) break;
            }
            return js_undef();
        }
        case N_BEFORE:
            for (size_t i = 0; i < args->len; i++) {
                insert_at(doc, node->parent, node, as_node(doc, args->items[i]), threw, error);
                if (*threw) break;
            }
            return js_undef();
        case N_AFTER: {
            if (!node->parent) return js_undef();
            DomNode *next = NULL;
            const DomNodeList *siblings = &node->parent->children;
            for (size_t i = 0; i + 1 < siblings->len; ++i)
                if (siblings->items[i] == node) next = siblings->items[i + 1];
            for (size_t i = 0; i < args->len; i++) {
                insert_at(doc, node->parent, next, as_node(doc, args->items[i]), threw, error);
                if (*threw) break;
            }
            return js_undef();
        }
        case N_INSERT_ADJACENT_HTML: {
            if (args->len < 2) return js_undef();
            Str where = js_str_to_str(js_display(args->items[0]));
            js_lower_ascii(&where);
            JsStr *markup = js_display(args->items[1]);
            HtmlDoc fragment;
            html_doc_init(&fragment);
            html_parse(js_sv(markup), &fragment, /*full_document=*/false, true);
            if (!fragment.root) {
                html_doc_free(&fragment);
                str_free(&where);
                return js_undef();
            }
            StrView w = str_view(&where);
            DomNode *parent = (sv_eq_cstr(w, "beforebegin") || sv_eq_cstr(w, "afterend")) ? node->parent : node;
            DomNode *before = NULL;
            if (sv_eq_cstr(w, "beforebegin")) before = node;
            else if (sv_eq_cstr(w, "afterbegin")) before = node->children.len ? node->children.items[0] : NULL;
            else if (sv_eq_cstr(w, "afterend") && node->parent) {
                const DomNodeList *siblings = &node->parent->children;
                for (size_t i = 0; i + 1 < siblings->len; ++i)
                    if (siblings->items[i] == node) before = siblings->items[i + 1];
            }
            str_free(&where);
            DomNodeList incoming = fragment.root->children;
            memset(&fragment.root->children, 0, sizeof fragment.root->children);
            html_doc_free(&fragment);
            size_t i = 0;
            for (; i < incoming.len; i++) {
                DomNode *raw = incoming.items[i];
                raw->parent = NULL;
                dom_node_list_push(&doc->detached_nodes, raw);
                insert_at(doc, parent, before, js_wrap_dom_node(doc, raw), threw, error);
                if (*threw) {
                    i++;
                    break;
                }
            }
            // Children not reached (an insert threw) went away with the fragment.
            for (; i < incoming.len; i++) dom_node_free(incoming.items[i]);
            free(incoming.items);
            return js_undef();
        }
        case N_CLASS_CONTAINS:
            return js_bool(args->len && args->items[0].type == JS_STRING && dom_has_class(node, js_sv(args->items[0].str)));
        case N_CLASS_ADD: {
            Str classes = str_from(dom_node_class(node));
            for (size_t i = 0; i < args->len; i++)
                if (args->items[i].type == JS_STRING && !dom_has_class(node, js_sv(args->items[i].str))) {
                    if (classes.len) str_push(&classes, ' ');
                    str_append(&classes, js_sv(args->items[i].str));
                }
            set_class(node, str_view(&classes));
            str_free(&classes);
            return js_undef();
        }
        case N_CLASS_REMOVE: {
            Str classes = STR_INIT;
            StrView rest = dom_node_class(node), word;
            Str copy = str_from(rest);
            rest = str_view(&copy);
            while (next_word(&rest, &word)) {
                bool removed = false;
                for (size_t i = 0; i < args->len; i++)
                    if (args->items[i].type == JS_STRING && sv_eq(js_sv(args->items[i].str), word)) removed = true;
                if (removed) continue;
                if (classes.len) str_push(&classes, ' ');
                str_append(&classes, word);
            }
            set_class(node, str_view(&classes));
            str_free(&classes);
            str_free(&copy);
            return js_undef();
        }
        case N_CLASS_TOGGLE: {
            if (args->len == 0 || args->items[0].type != JS_STRING) return js_bool(false);
            StrView name = js_sv(args->items[0].str);
            bool had = dom_has_class(node, name);
            // The optional `force` argument (spec: toggle(name, force)) pins the
            // outcome instead of flipping: force=true always adds, force=false
            // always removes. Pages lean on this as an idempotent "sync class to
            // state" call -- ignoring it turned yappopotamus's no-op
            // `toggle('nav-collapsed', contains('nav-collapsed'))` startup sync
            // into an add that collapsed the sidebar on every load.
            bool want = args->len >= 2 ? js_truthy(args->items[1]) : !had;
            if (want == had) return js_bool(had);
            if (had) {
                Str copy = str_from(dom_node_class(node)), classes = STR_INIT;
                StrView rest = str_view(&copy), word;
                while (next_word(&rest, &word))
                    if (!sv_eq(word, name)) {
                        if (classes.len) str_push(&classes, ' ');
                        str_append(&classes, word);
                    }
                umap_set(&node->attrs, SV_LIT("class"), str_view(&classes));
                str_free(&copy);
                str_free(&classes);
            } else {
                // attrs["class"] += (Class().empty() ? "" : " ") + name: the
                // right side (Class() before the slot exists) first.
                Str suffix = STR_INIT;
                if (dom_node_class(node).len) str_push(&suffix, ' ');
                str_append(&suffix, name);
                Str *slot = umap_put(&node->attrs, SV_LIT("class"), NULL);
                str_append(slot, str_view(&suffix));
                str_free(&suffix);
            }
            js_mark_html_style_dirty();
            return js_bool(want);
        }
        case N_STYLE_SET_PROPERTY:
            if (args->len) js_set_prop(style_for(node), js_sv(js_display(args->items[0])), args->len > 1 ? js_str_val(js_display(args->items[1])) : js_strc(""));
            return js_undef();
        case N_STYLE_GET_PROPERTY_VALUE: {
            if (args->len == 0) return js_strc("");
            JsValue v = js_get_prop(style_for(node), js_sv(js_display(args->items[0])));
            return v.type == JS_STRING ? v : js_strc("");
        }
        default:
            if (args->len) js_set_prop(style_for(node), js_sv(js_display(args->items[0])), js_strc(""));
            return js_strc("");
    }
}

JsValue js_wrap_dom_node(HtmlDoc *doc, DomNode *node) {
    if (!node) return js_null();
    JsDomEventState *event_state = js_dom_event_state(doc);
    void **cached = js_node_map_slot(&event_state->wrappers, node, false);
    if (cached && *cached) return js_obj_val((JsObject *)*cached);
    JsObject *wrapper = js_obj_new();
    *js_node_map_slot(&event_state->wrappers, node, true) = wrapper;
    wrapper->dom_node = node;
    wrapper->owner_doc = doc;
    {
        // Which DOM interface this node implements decides its prototype,
        // so `el instanceof HTMLInputElement` and prototype accessors work.
        static const struct {
            const char *tag, *name;
        } kInterfaces[] = {{"input", "HTMLInputElement"},  {"select", "HTMLSelectElement"}, {"textarea", "HTMLTextAreaElement"},
                           {"form", "HTMLFormElement"},    {"button", "HTMLButtonElement"}, {"a", "HTMLAnchorElement"},
                           {"img", "HTMLImageElement"},    {"iframe", "HTMLIFrameElement"}, {"option", "HTMLOptionElement"},
                           {"canvas", "HTMLCanvasElement"}, {"svg", "SVGElement"},          {"#document-fragment", "DocumentFragment"}};
        const char *interface_name = node->type != DOM_ELEMENT ? "Text" : "HTMLElement";
        for (size_t i = 0; i < sizeof kInterfaces / sizeof kInterfaces[0]; i++)
            if (tag_eq(node, kInterfaces[i].tag)) interface_name = kInterfaces[i].name;
        JsValue *proto = js_props_get(&event_state->interface_protos, sv_from_cstr(interface_name));
        if (proto) wrapper->prototype = proto->obj;
    }
    if (event_state->document_object) {
        js_put(wrapper, "ownerDocument", js_obj_val(event_state->document_object));
        js_nonenum_add(wrapper, SV_LIT("ownerDocument"));
    }
    static const struct {
        const char *name;
        int which;
    } kFirst[] = {{"click", N_CLICK},
                  {"matches", N_MATCHES},
                  {"closest", N_CLOSEST},
                  {"contains", N_CONTAINS},
                  {"getElementsByTagName", N_BY_TAG},
                  {"getElementsByClassName", N_BY_CLASS},
                  {"hasChildNodes", N_HAS_CHILD_NODES},
                  {"getBoundingClientRect", N_BOUNDING_RECT},
                  {"scrollIntoView", N_SCROLL_INTO_VIEW}};
    for (size_t i = 0; i < sizeof kFirst / sizeof kFirst[0]; i++) js_put(wrapper, kFirst[i].name, node_native(doc, node, kFirst[i].which));
    if (node->type == DOM_ELEMENT) {
        JsObject *dataset = js_obj_new();
        dataset->dataset_node = node;
        js_put(wrapper, "dataset", js_obj_val(dataset));
    }
    js_put(wrapper, "focus", node_native(doc, node, N_FOCUS));
    js_put(wrapper, "blur", node_native(doc, node, N_BLUR));
    js_put(wrapper, "addEventListener", node_native(doc, node, N_ADD_LISTENER));
    js_put(wrapper, "removeEventListener", node_native(doc, node, N_REMOVE_LISTENER));
    js_put(wrapper, "attachShadow", node_native(doc, node, N_ATTACH_SHADOW));
    if (tag_eq(node, "canvas")) js_put(wrapper, "getContext", node_native(doc, node, N_GET_CONTEXT));
    if (is_media(node)) {
        js_put(wrapper, "play", node_native(doc, node, N_PLAY));
        js_put(wrapper, "pause", node_native(doc, node, N_PAUSE));
        js_put(wrapper, "load", node_native(doc, node, N_LOAD));
        // Only what the in-tree pipeline decodes is reported as playable, so
        // feature-detecting pages pick a supported source honestly.
        js_put(wrapper, "canPlayType", node_native(doc, node, N_CAN_PLAY_TYPE));
    }
    static const struct {
        const char *name;
        int which;
    } kRest[] = {{"appendChild", N_APPEND_CHILD},
                 {"insertBefore", N_INSERT_BEFORE},
                 {"removeChild", N_REMOVE_CHILD},
                 {"replaceChild", N_REPLACE_CHILD},
                 {"cloneNode", N_CLONE_NODE},
                 {"remove", N_REMOVE},
                 {"setAttribute", N_SET_ATTRIBUTE},
                 {"getAttribute", N_GET_ATTRIBUTE},
                 {"removeAttribute", N_REMOVE_ATTRIBUTE},
                 {"hasAttribute", N_HAS_ATTRIBUTE},
                 {"querySelector", N_QUERY_SELECTOR},
                 {"querySelectorAll", N_QUERY_SELECTOR_ALL},
                 // append/prepend/replaceChildren/before/after/insertAdjacent*: all
                 // expressed through this wrapper's own appendChild/insertBefore.
                 {"append", N_APPEND},
                 {"prepend", N_PREPEND},
                 {"replaceChildren", N_REPLACE_CHILDREN},
                 {"before", N_BEFORE},
                 {"after", N_AFTER},
                 {"insertAdjacentHTML", N_INSERT_ADJACENT_HTML}};
    for (size_t i = 0; i < sizeof kRest / sizeof kRest[0]; i++) js_put(wrapper, kRest[i].name, node_native(doc, node, kRest[i].which));
    JsObject *class_list = js_obj_new();
    js_put(class_list, "contains", node_native(doc, node, N_CLASS_CONTAINS));
    js_put(class_list, "add", node_native(doc, node, N_CLASS_ADD));
    js_put(class_list, "remove", node_native(doc, node, N_CLASS_REMOVE));
    js_put(class_list, "toggle", node_native(doc, node, N_CLASS_TOGGLE));
    js_put(wrapper, "classList", js_obj_val(class_list));
    JsObject *style = js_obj_new();
    style->style_node = node;
    // setProperty/getPropertyValue/removeProperty take the CSS name
    // ("--scale", "background-color"), which is what the camelCase
    // property path above already writes; a fresh wrapper per call keeps
    // the functions from holding `style` itself alive.
    js_put(style, "setProperty", node_native(doc, node, N_STYLE_SET_PROPERTY));
    js_put(style, "getPropertyValue", node_native(doc, node, N_STYLE_GET_PROPERTY_VALUE));
    js_put(style, "removeProperty", node_native(doc, node, N_STYLE_REMOVE_PROPERTY));
    js_put(wrapper, "style", js_obj_val(style));
    return js_obj_val(wrapper);
}

// ---------------------------------------------------------------------
// CanvasRenderingContext2D
// ---------------------------------------------------------------------

enum {
    CV_FILL_RECT,
    CV_STROKE_RECT,
    CV_CLEAR_RECT,
    CV_BEGIN_PATH,
    CV_SAVE,
    CV_RESTORE,
    CV_TRANSLATE,
    CV_SCALE,
    CV_ROTATE,
    CV_TRANSFORM,
    CV_SET_TRANSFORM,
    CV_RESET_TRANSFORM,
    CV_GET_TRANSFORM,
    CV_CREATE_LINEAR_GRADIENT,
    CV_CREATE_RADIAL_GRADIENT,
    CV_MOVE_TO,
    CV_LINE_TO,
    CV_RECT,
    CV_QUADRATIC_CURVE_TO,
    CV_BEZIER_CURVE_TO,
    CV_CLOSE_PATH,
    CV_ARC,
    CV_ELLIPSE,
    CV_STROKE,
    CV_FILL,
    CV_IS_POINT_IN_PATH,
    CV_FILL_TEXT,
    CV_MEASURE_TEXT,
    CV_CREATE_IMAGE_DATA,
    CV_PUT_IMAGE_DATA,
    CV_COUNT,
};

static const char *const kCanvasMethods[CV_COUNT] = {
    "fillRect",  "strokeRect", "clearRect",        "beginPath",      "save",          "restore",        "translate",     "scale",
    "rotate",    "transform",  "setTransform",     "resetTransform", "getTransform",  "createLinearGradient", "createRadialGradient",
    "moveTo",    "lineTo",     "rect",             "quadraticCurveTo", "bezierCurveTo", "closePath",    "arc",           "ellipse",
    "stroke",    "fill",       "isPointInPath",    "fillText",       "measureText",   "createImageData", "putImageData"};

typedef struct CanvasCap {
    JsObject *context;
    int which;
} CanvasCap;

static float arg_f(const JsVals *values, size_t i) { return (float)js_to_number(values->items[i]); }

// Geometry is transformed by the current transformation matrix (CTM) as it
// is recorded, exactly like a real canvas: a later translate()/rotate()
// never moves pixels already painted.
static void cv_apply(const JsCanvas *cv, float x, float y, float *ox, float *oy) {
    const float *m = cv->transform;
    *ox = m[0] * x + m[2] * y + m[4];
    *oy = m[1] * x + m[3] * y + m[5];
}

static float cv_length_scale(const JsCanvas *cv) {
    const float *m = cv->transform;
    return sqrtf(fabsf(m[0] * m[3] - m[1] * m[2]));
}

static bool cv_axis_aligned(const JsCanvas *cv) { return cv->transform[1] == 0.0f && cv->transform[2] == 0.0f; }

static void cv_paint(const JsCanvas *cv, CanvasCommand *command, bool stroke) {
    JsObject *gradient = stroke ? cv->stroke_gradient : cv->fill_gradient;
    if (gradient && gradient->is_canvas_gradient) {
        canvas_gradient_assign(&command->gradient, &gradient->gradient->g);
        command->gradient.present = true;
        for (size_t i = 0; i < command->gradient.stops.len; i++) {
            CanvasGradientStop *stop = &command->gradient.stops.items[i];
            stop->a = (unsigned char)((float)stop->a * cv->global_alpha);
        }
    }
    command->r = stroke ? cv->stroke_r : cv->r;
    command->g = stroke ? cv->stroke_g : cv->g;
    command->b = stroke ? cv->stroke_b : cv->b;
    command->a = (unsigned char)((float)(stroke ? cv->stroke_a : cv->a) * cv->global_alpha);
}

static JsFloats *cv_new_subpath(JsCanvas *cv) {
    JsFloats *sub = (JsFloats *)js_gc_alloc(sizeof(JsFloats), JS_GC_SCANNED);
    js_ptrs_push(&cv->subpaths, sub);
    return sub;
}

static JsFloats *cv_back(JsCanvas *cv) { return (JsFloats *)cv->subpaths.items[cv->subpaths.len - 1]; }

static void cv_push_point(JsCanvas *cv, float x, float y) {
    float tx, ty;
    cv_apply(cv, x, y, &tx, &ty);
    if (cv->subpaths.len == 0) cv_new_subpath(cv);
    js_floats_push(cv_back(cv), tx);
    js_floats_push(cv_back(cv), ty);
}

static bool cv_current_point(JsCanvas *cv, float *x, float *y) {
    if (cv->subpaths.len == 0 || cv_back(cv)->len < 2) return false;
    const JsFloats *sub = cv_back(cv);
    *x = sub->items[sub->len - 2];
    *y = sub->items[sub->len - 1];
    return true;
}

static void float_list_set(HtmlFloatList *dst, const float *src, size_t n) {
    dst->len = 0;
    array_reserve(dst, n);
    if (n) memcpy(dst->items, src, n * sizeof(float));
    dst->len = n;
}

static void push_command(DomNode *node, CanvasCommand *command) { array_push(&node->canvas_commands, *command); }

static void clear_commands(DomNode *node) {
    for (size_t i = 0; i < node->canvas_commands.len; i++) canvas_command_free(&node->canvas_commands.items[i]);
    node->canvas_commands.len = 0;
}

static JsValue cv_record(JsObject *context, CanvasCommandKind kind, JsVals *values) {
    JsCanvas *cv = context->canvas;
    DomNode *node = context->canvas_node;
    if (values->len < 4) return js_undef();
    float x = arg_f(values, 0), y = arg_f(values, 1);
    float w = arg_f(values, 2), h = arg_f(values, 3);
    CanvasCommand command;
    canvas_command_init(&command);
    command.kind = kind;
    command.line_width = cv->line_width * cv_length_scale(cv);
    cv_paint(cv, &command, kind == CANVAS_STROKE_RECT);
    if (cv_axis_aligned(cv)) {
        float x0, y0, x1, y1;
        cv_apply(cv, x, y, &x0, &y0);
        cv_apply(cv, x + w, y + h, &x1, &y1);
        command.x = js_minf(x0, x1);
        command.y = js_minf(y0, y1);
        command.w = fabsf(x1 - x0);
        command.h = fabsf(y1 - y0);
    } else {
        // A rotated/skewed rectangle is a general quadrilateral:
        // record it as path geometry instead of a box.
        float corners[10];
        const float pts[8] = {x, y, x + w, y, x + w, y + h, x, y + h};
        for (int i = 0; i < 4; i++) cv_apply(cv, pts[2 * i], pts[2 * i + 1], &corners[2 * i], &corners[2 * i + 1]);
        if (kind == CANVAS_CLEAR_RECT) {
            float min_x = corners[0], min_y = corners[1], max_x = corners[0], max_y = corners[1];
            for (size_t i = 0; i < 8; i += 2) {
                min_x = js_minf(min_x, corners[i]);
                max_x = js_maxf(max_x, corners[i]);
                min_y = js_minf(min_y, corners[i + 1]);
                max_y = js_maxf(max_y, corners[i + 1]);
            }
            command.x = min_x;
            command.y = min_y;
            command.w = max_x - min_x;
            command.h = max_y - min_y;
        } else {
            command.kind = kind == CANVAS_FILL_RECT ? CANVAS_FILL_PATH : CANVAS_STROKE_PATH;
            size_t n = 8;
            if (kind == CANVAS_STROKE_RECT) {
                corners[8] = corners[0];
                corners[9] = corners[1];
                n = 10;
            } else {
                svg_triangulate_polygon(corners, 8, &command.triangles);
            }
            float_list_set(&command.points, corners, n);
        }
    }
    // A full-bitmap clear has a simple exact representation and
    // prevents an unbounded command list for animation loops.
    if (command.kind == CANVAS_CLEAR_RECT && command.x <= 0 && command.y <= 0 && command.w >= (float)node->canvas_width &&
        command.h >= (float)node->canvas_height) {
        clear_commands(node);
        canvas_command_free(&command);
    } else
        push_command(node, &command);
    return js_undef();
}

static void cv_multiply(JsCanvas *cv, float a, float b, float c, float d, float e, float f) {
    float *m = cv->transform;
    float n[6] = {m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * c + m[2] * d, m[1] * c + m[3] * d, m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5]};
    memcpy(m, n, sizeof n);
}

typedef struct GradientCap {
    JsObject *gradient;
} GradientCap;

static JsValue add_color_stop(void *cap_, JsVals *stop_args, bool *threw, Str *error) {
    GradientCap *cap = (GradientCap *)cap_;
    if (stop_args->len < 2) {
        *threw = true;
        str_set(error, SV_LIT("addColorStop requires an offset and a color"));
        return js_undef();
    }
    double offset = js_to_number(stop_args->items[0]);
    if (!(offset >= 0.0 && offset <= 1.0)) {
        *threw = true;
        str_set(error, SV_LIT("IndexSizeError: gradient offset must be between 0 and 1"));
        return js_undef();
    }
    CanvasGradientStop stop;
    stop.offset = (float)offset;
    stop.r = stop.g = stop.b = 0;
    stop.a = 255;
    if (!svg_parse_css_color(js_sv(js_display(stop_args->items[1])), &stop.r, &stop.g, &stop.b, &stop.a)) {
        *threw = true;
        str_set(error, SV_LIT("SyntaxError: unrecognised gradient color"));
        return js_undef();
    }
    CanvasGradientStopList *stops = &cap->gradient->gradient->g.stops;
    size_t place = 0;
    while (place < stops->len && !(stops->items[place].offset > stop.offset)) place++;
    array_insert(stops, place, stop);
    return js_undef();
}

static JsValue make_gradient(bool radial, JsVals *values) {
    JsObject *gradient = js_obj_new();
    gradient->is_canvas_gradient = true;
    gradient->gradient = js_gradient_box_new();
    CanvasGradient *g = &gradient->gradient->g;
    g->present = true;
    g->radial = radial;
#define NUMBER_AT(i) ((i) < values->len ? (float)js_to_number(values->items[(i)]) : 0.0f)
    if (radial) {
        g->x0 = NUMBER_AT(0);
        g->y0 = NUMBER_AT(1);
        g->r0 = NUMBER_AT(2);
        g->x1 = NUMBER_AT(3);
        g->y1 = NUMBER_AT(4);
        g->r1 = NUMBER_AT(5);
    } else {
        g->x0 = NUMBER_AT(0);
        g->y0 = NUMBER_AT(1);
        g->x1 = NUMBER_AT(2);
        g->y1 = NUMBER_AT(3);
    }
#undef NUMBER_AT
    GradientCap *cap = JS_CAP(GradientCap);
    cap->gradient = gradient;
    js_put(gradient, "addColorStop", js_make_native(add_color_stop, cap));
    return js_obj_val(gradient);
}

static void cv_arc_points(JsCanvas *cv, float x, float y, float rx, float ry, float rotation, float start, float end, bool anticlockwise, bool ellipse) {
    const float tau = 6.283185307179586f;
    if (!anticlockwise)
        while (end < start) end += tau;
    else
        while (end > start) end -= tau;
    int segments = js_d2i((double)ceilf(fabsf(end - start) / (tau / 24.0f)));
    if (segments < 1) segments = 1;
    if (!ellipse) {
        for (int i = 0; i <= segments; ++i) {
            float angle = start + (end - start) * (float)i / (float)segments;
            cv_push_point(cv, x + rx * cosf(angle), y + rx * sinf(angle));
        }
        return;
    }
    float cosine = cosf(rotation), sine = sinf(rotation);
    for (int i = 0; i <= segments; ++i) {
        float angle = start + (end - start) * (float)i / (float)segments, ex = rx * cosf(angle), ey = ry * sinf(angle);
        cv_push_point(cv, x + ex * cosine - ey * sine, y + ex * sine + ey * cosine);
    }
}

static JsValue canvas_method(void *cap_, JsVals *values, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    CanvasCap *cap = (CanvasCap *)cap_;
    JsObject *context = cap->context;
    JsCanvas *cv = context->canvas;
    DomNode *node = context->canvas_node;
    switch (cap->which) {
        case CV_FILL_RECT:
            return cv_record(context, CANVAS_FILL_RECT, values);
        case CV_STROKE_RECT:
            return cv_record(context, CANVAS_STROKE_RECT, values);
        case CV_CLEAR_RECT:
            return cv_record(context, CANVAS_CLEAR_RECT, values);
        case CV_BEGIN_PATH:
            cv->subpaths.len = 0;
            return js_undef();
        case CV_SAVE: {
            JsFloats *state = (JsFloats *)js_gc_alloc(sizeof(JsFloats), JS_GC_SCANNED);
            const float fields[11] = {(float)cv->r,        (float)cv->g,        (float)cv->b,        (float)cv->a,
                                      (float)cv->stroke_r, (float)cv->stroke_g, (float)cv->stroke_b, (float)cv->stroke_a,
                                      cv->line_width,      cv->font_size,       cv->global_alpha};
            for (int i = 0; i < 11; i++) js_floats_push(state, fields[i]);
            for (int i = 0; i < 6; i++) js_floats_push(state, cv->transform[i]);
            js_ptrs_push(&cv->state_stack, state);
            js_ptrs_push(&cv->gradient_stack, cv->fill_gradient);
            js_ptrs_push(&cv->gradient_stack, cv->stroke_gradient);
            return js_undef();
        }
        case CV_RESTORE: {
            if (cv->state_stack.len == 0) return js_undef();
            const JsFloats *state = (const JsFloats *)cv->state_stack.items[--cv->state_stack.len];
            const float *s = state->items;
            cv->r = (unsigned char)s[0];
            cv->g = (unsigned char)s[1];
            cv->b = (unsigned char)s[2];
            cv->a = (unsigned char)s[3];
            cv->stroke_r = (unsigned char)s[4];
            cv->stroke_g = (unsigned char)s[5];
            cv->stroke_b = (unsigned char)s[6];
            cv->stroke_a = (unsigned char)s[7];
            cv->line_width = s[8];
            cv->font_size = s[9];
            cv->global_alpha = s[10];
            memcpy(cv->transform, s + 11, 6 * sizeof(float));
            if (cv->gradient_stack.len >= 2) {
                cv->fill_gradient = (JsObject *)cv->gradient_stack.items[cv->gradient_stack.len - 2];
                cv->stroke_gradient = (JsObject *)cv->gradient_stack.items[cv->gradient_stack.len - 1];
                cv->gradient_stack.len -= 2;
            }
            return js_undef();
        }
        case CV_TRANSLATE:
            if (values->len >= 2) cv_multiply(cv, 1, 0, 0, 1, arg_f(values, 0), arg_f(values, 1));
            return js_undef();
        case CV_SCALE:
            if (values->len >= 2) cv_multiply(cv, arg_f(values, 0), 0, 0, arg_f(values, 1), 0, 0);
            return js_undef();
        case CV_ROTATE: {
            if (values->len == 0) return js_undef();
            float angle = arg_f(values, 0), c = cosf(angle), s = sinf(angle);
            cv_multiply(cv, c, s, -s, c, 0, 0);
            return js_undef();
        }
        case CV_TRANSFORM:
            if (values->len < 6) return js_undef();
            cv_multiply(cv, arg_f(values, 0), arg_f(values, 1), arg_f(values, 2), arg_f(values, 3), arg_f(values, 4), arg_f(values, 5));
            return js_undef();
        case CV_SET_TRANSFORM:
            if (values->len < 6) return js_undef();
            for (size_t i = 0; i < 6; ++i) cv->transform[i] = arg_f(values, i);
            return js_undef();
        case CV_RESET_TRANSFORM: {
            const float identity[6] = {1, 0, 0, 1, 0, 0};
            memcpy(cv->transform, identity, sizeof identity);
            return js_undef();
        }
        case CV_GET_TRANSFORM: {
            JsObject *matrix = js_obj_new();
            const char *names[6] = {"a", "b", "c", "d", "e", "f"};
            for (size_t i = 0; i < 6; ++i) js_put(matrix, names[i], js_num((double)cv->transform[i]));
            return js_obj_val(matrix);
        }
        case CV_CREATE_LINEAR_GRADIENT:
            return make_gradient(false, values);
        case CV_CREATE_RADIAL_GRADIENT:
            return make_gradient(true, values);
        case CV_MOVE_TO:
            if (values->len >= 2) {
                cv_new_subpath(cv);
                cv_push_point(cv, arg_f(values, 0), arg_f(values, 1));
            }
            return js_undef();
        case CV_LINE_TO:
            if (values->len >= 2) cv_push_point(cv, arg_f(values, 0), arg_f(values, 1));
            return js_undef();
        case CV_RECT: {
            if (values->len < 4) return js_undef();
            float x = arg_f(values, 0), y = arg_f(values, 1), w = arg_f(values, 2), h = arg_f(values, 3);
            cv_new_subpath(cv);
            cv_push_point(cv, x, y);
            cv_push_point(cv, x + w, y);
            cv_push_point(cv, x + w, y + h);
            cv_push_point(cv, x, y + h);
            cv_push_point(cv, x, y);
            return js_undef();
        }
        case CV_QUADRATIC_CURVE_TO: {
            float x0, y0;
            if (values->len < 4 || !cv_current_point(cv, &x0, &y0)) return js_undef();
            // Affine maps commute with Bezier evaluation, so flattening
            // in transformed space with transformed control points is exact.
            float cx, cy, x1, y1;
            cv_apply(cv, arg_f(values, 0), arg_f(values, 1), &cx, &cy);
            cv_apply(cv, arg_f(values, 2), arg_f(values, 3), &x1, &y1);
            JsFloats *sub = cv_back(cv);
            for (int i = 1; i <= 12; ++i) {
                float t = (float)i / 12.0f, u = 1.0f - t;
                js_floats_push(sub, u * u * x0 + 2.0f * u * t * cx + t * t * x1);
                js_floats_push(sub, u * u * y0 + 2.0f * u * t * cy + t * t * y1);
            }
            return js_undef();
        }
        case CV_BEZIER_CURVE_TO: {
            float x0, y0;
            if (values->len < 6 || !cv_current_point(cv, &x0, &y0)) return js_undef();
            float cx1, cy1, cx2, cy2, x1, y1;
            cv_apply(cv, arg_f(values, 0), arg_f(values, 1), &cx1, &cy1);
            cv_apply(cv, arg_f(values, 2), arg_f(values, 3), &cx2, &cy2);
            cv_apply(cv, arg_f(values, 4), arg_f(values, 5), &x1, &y1);
            JsFloats *sub = cv_back(cv);
            for (int i = 1; i <= 16; ++i) {
                float t = (float)i / 16.0f, u = 1.0f - t;
                js_floats_push(sub, u * u * u * x0 + 3.0f * u * u * t * cx1 + 3.0f * u * t * t * cx2 + t * t * t * x1);
                js_floats_push(sub, u * u * u * y0 + 3.0f * u * u * t * cy1 + 3.0f * u * t * t * cy2 + t * t * t * y1);
            }
            return js_undef();
        }
        case CV_CLOSE_PATH: {
            if (cv->subpaths.len == 0) return js_undef();
            JsFloats *sub = cv_back(cv);
            if (sub->len >= 4) {
                float a = sub->items[0], b = sub->items[1];
                js_floats_push(sub, a);
                js_floats_push(sub, b);
            }
            return js_undef();
        }
        case CV_ARC: {
            if (values->len < 5) return js_undef();
            float x = arg_f(values, 0), y = arg_f(values, 1), radius = js_maxf(0.0f, arg_f(values, 2));
            float start = arg_f(values, 3), end = arg_f(values, 4);
            bool anticlockwise = values->len > 5 && js_truthy(values->items[5]);
            cv_arc_points(cv, x, y, radius, radius, 0, start, end, anticlockwise, false);
            return js_undef();
        }
        case CV_ELLIPSE: {
            if (values->len < 7) return js_undef();
            float x = arg_f(values, 0), y = arg_f(values, 1), rx = js_maxf(0.0f, arg_f(values, 2)), ry = js_maxf(0.0f, arg_f(values, 3)),
                  rotation = arg_f(values, 4);
            float start = arg_f(values, 5), end = arg_f(values, 6);
            bool anticlockwise = values->len > 7 && js_truthy(values->items[7]);
            cv_arc_points(cv, x, y, rx, ry, rotation, start, end, anticlockwise, true);
            return js_undef();
        }
        case CV_STROKE:
            for (size_t i = 0; i < cv->subpaths.len; i++) {
                const JsFloats *sub = (const JsFloats *)cv->subpaths.items[i];
                if (sub->len < 4) continue;
                CanvasCommand command;
                canvas_command_init(&command);
                command.kind = CANVAS_STROKE_PATH;
                float_list_set(&command.points, sub->items, sub->len);
                cv_paint(cv, &command, true);
                command.line_width = cv->line_width * cv_length_scale(cv);
                push_command(node, &command);
            }
            return js_undef();
        case CV_FILL:
            for (size_t i = 0; i < cv->subpaths.len; i++) {
                const JsFloats *sub = (const JsFloats *)cv->subpaths.items[i];
                if (sub->len < 6) continue;
                CanvasCommand command;
                canvas_command_init(&command);
                command.kind = CANVAS_FILL_PATH;
                float_list_set(&command.points, sub->items, sub->len);
                svg_triangulate_polygon(sub->items, sub->len, &command.triangles);
                cv_paint(cv, &command, false);
                push_command(node, &command);
            }
            return js_undef();
        case CV_IS_POINT_IN_PATH: {
            if (values->len < 2) return js_bool(false);
            float x = arg_f(values, 0), y = arg_f(values, 1);
            for (size_t k = 0; k < cv->subpaths.len; k++) {
                const JsFloats *subpath = (const JsFloats *)cv->subpaths.items[k];
                if (subpath->len < 6) continue;
                const float *sub = subpath->items;
                bool inside = false;
                const size_t count = subpath->len / 2;
                for (size_t i = 0, j = count - 1; i < count; j = i++) {
                    float xi = sub[i * 2], yi = sub[i * 2 + 1], xj = sub[j * 2], yj = sub[j * 2 + 1];
                    if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inside = !inside;
                }
                if (inside) return js_bool(true);
            }
            return js_bool(false);
        }
        case CV_FILL_TEXT: {
            if (values->len < 3) return js_undef();
            CanvasCommand command;
            canvas_command_init(&command);
            command.kind = CANVAS_FILL_TEXT;
            str_set(&command.text, js_sv(js_display(values->items[0])));
            cv_apply(cv, arg_f(values, 1), arg_f(values, 2), &command.x, &command.y);
            command.font_size = cv->font_size * cv_length_scale(cv);
            cv_paint(cv, &command, false);
            push_command(node, &command);
            return js_undef();
        }
        case CV_MEASURE_TEXT: {
            JsObject *metrics = js_obj_new();
            JsStr *text = values->len == 0 ? js_str_from_cstr("") : js_display(values->items[0]);
            StrView t = js_sv(text);
            size_t glyphs = 0;
            for (size_t i = 0; i < t.len; i++)
                if (((unsigned char)t.ptr[i] & 0xc0U) != 0x80U) ++glyphs;
            js_put(metrics, "width", js_num((double)glyphs * (double)cv->font_size * 0.6));
            return js_obj_val(metrics);
        }
        case CV_CREATE_IMAGE_DATA: {
            if (values->len < 2) return js_undef();
            int width = js_d2i(js_to_number(values->items[0])), height = js_d2i(js_to_number(values->items[1]));
            if (width < 0) width = 0;
            if (height < 0) height = 0;
            JsObject *image = js_obj_new();
            js_put(image, "width", js_num(width));
            js_put(image, "height", js_num(height));
            JsObject *data = js_obj_new();
            data->is_array = true;
            const size_t length = (size_t)width * (size_t)height * 4U;
            js_put(data, "length", js_num((double)length));
            char buf[24];
            for (size_t i = 0; i < length; ++i) js_props_set(&data->props, js_index_key((long)i, buf), js_num(0));
            js_put(image, "data", js_obj_val(data));
            return js_obj_val(image);
        }
        default: {
            if (values->len < 3 || values->items[0].type != JS_OBJECT || !values->items[0].obj) return js_undef();
            JsValue width = js_get(values->items[0].obj, "width"), height = js_get(values->items[0].obj, "height"), data = js_get(values->items[0].obj, "data");
            if (width.type != JS_NUMBER || height.type != JS_NUMBER || data.type != JS_OBJECT || !data.obj || !data.obj->is_array) return js_undef();
            int w = js_d2i(width.num), h = js_d2i(height.num);
            if (w < 0) w = 0;
            if (h < 0) h = 0;
            CanvasCommand command;
            canvas_command_init(&command);
            command.kind = CANVAS_IMAGE_DATA;
            command.x = arg_f(values, 1);
            command.y = arg_f(values, 2);
            command.w = (float)w;
            command.h = (float)h;
            const size_t length = (size_t)w * (size_t)h * 4U;
            array_reserve(&command.pixels, length);
            char buf[24];
            for (size_t i = 0; i < length; ++i) {
                double v = js_maxd(0.0, js_mind(255.0, js_to_number(js_get_prop(data.obj, js_index_key((long)i, buf)))));
                array_push(&command.pixels, (unsigned char)v);
            }
            push_command(node, &command);
            return js_undef();
        }
    }
}

static JsValue canvas_get_context(DomNode *node, JsVals *args) {
    if (args->len == 0 || !sv_eq_cstr(js_sv(js_display(args->items[0])), "2d")) return js_null();
    JsObject *context = js_obj_new();
    context->is_canvas_context = true;
    context->canvas_node = node;
    JsCanvas *cv = (JsCanvas *)js_gc_alloc(sizeof(JsCanvas), JS_GC_SCANNED);
    cv->a = 255;
    cv->stroke_a = 255;
    cv->line_width = 1.0f;
    cv->font_size = 16.0f;
    cv->global_alpha = 1.0f;
    cv->transform[0] = 1;
    cv->transform[3] = 1;
    context->canvas = cv;
    for (int i = 0; i < CV_COUNT; i++) {
        CanvasCap *cap = JS_CAP(CanvasCap);
        cap->context = context;
        cap->which = i;
        js_put(context, kCanvasMethods[i], js_make_native(canvas_method, cap));
    }
    return js_obj_val(context);
}
