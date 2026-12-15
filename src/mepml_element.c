#include "mepml_element.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// ---------------------------------------------------------------------------
// Attributes.

void mepml_attrs_push(MepmlAttrs *a, StrView name, StrView value) {
    MepmlAttr at;
    at.name = str_from(name);
    at.value = str_from(value);
    array_push(a, at);
}

void mepml_attrs_free(MepmlAttrs *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].name);
        str_free(&a->items[i].value);
    }
    array_free(a);
}

void mepml_attrs_copy(MepmlAttrs *dst, const MepmlAttrs *src) {
    if (dst == src) return;
    mepml_attrs_free(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) mepml_attrs_push(dst, str_view(&src->items[i].name), str_view(&src->items[i].value));
}

bool mepml_attrs_equal(const MepmlAttrs *a, const MepmlAttrs *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i].name), str_view(&b->items[i].name)) ||
            !sv_eq(str_view(&a->items[i].value), str_view(&b->items[i].value)))
            return false;
    return true;
}

const Str *mepml_attrs_find(const MepmlAttrs *a, StrView name) {
    for (size_t i = 0; i < a->len; i++)
        if (sv_eq(str_view(&a->items[i].name), name)) return &a->items[i].value;
    return NULL;
}

// The first index whose name is not below `name` (std::lower_bound).
static size_t FieldsLowerBound(const MepmlAttrs *a, StrView name) {
    size_t lo = 0, hi = a->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(str_view(&a->items[mid].name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

const Str *mepml_fields_get(const MepmlAttrs *a, StrView name) {
    const size_t k = FieldsLowerBound(a, name);
    if (k < a->len && sv_eq(str_view(&a->items[k].name), name)) return &a->items[k].value;
    return NULL;
}

Str *mepml_fields_put(MepmlAttrs *a, StrView name) {
    const size_t k = FieldsLowerBound(a, name);
    if (k < a->len && sv_eq(str_view(&a->items[k].name), name)) return &a->items[k].value;
    MepmlAttr at;
    at.name = str_from(name);
    str_init(&at.value);
    array_insert(a, k, at);
    return &a->items[k].value;
}

// ---------------------------------------------------------------------------
// Elements.

void mepml_element_init(MepmlElement *e) {
    str_init(&e->name);
    e->attrs.items = NULL;
    e->attrs.len = 0;
    e->attrs.cap = 0;
    str_init(&e->part);
}

void mepml_element_make(MepmlElement *e, StrView name) {
    mepml_element_init(e);
    str_set(&e->name, name);
}

void mepml_element_make_attr(MepmlElement *e, StrView name, StrView attr, StrView value) {
    mepml_element_make(e, name);
    mepml_attrs_push(&e->attrs, attr, value);
}

void mepml_element_free(MepmlElement *e) {
    str_free(&e->name);
    mepml_attrs_free(&e->attrs);
    str_free(&e->part);
}

void mepml_element_copy(MepmlElement *dst, const MepmlElement *src) {
    if (dst == src) return;
    str_set(&dst->name, str_view(&src->name));
    mepml_attrs_copy(&dst->attrs, &src->attrs);
    str_set(&dst->part, str_view(&src->part));
}

const Str *mepml_element_attr(const MepmlElement *e, StrView attr) { return mepml_attrs_find(&e->attrs, attr); }

MepmlElement *mepml_element_with(MepmlElement *e, StrView attr, StrView value) {
    mepml_attrs_push(&e->attrs, attr, value);
    return e;
}

void mepml_element_part(const MepmlElement *e, StrView part, MepmlElement *out) {
    mepml_element_init(out);
    mepml_element_copy(out, e);
    str_set(&out->part, part);
}

void mepml_elements_free(MepmlElements *l) {
    for (size_t i = 0; i < l->len; i++) mepml_element_free(&l->items[i]);
    array_free(l);
}

// ---------------------------------------------------------------------------
// Element paths.

void mepml_element_paths_init(MepmlElementPaths *p) {
    p->nodes.items = NULL;
    p->nodes.len = 0;
    p->nodes.cap = 0;
    strmap_init(&p->index, sizeof(int));
}

void mepml_element_paths_free(MepmlElementPaths *p) {
    for (size_t i = 0; i < p->nodes.len; i++) mepml_element_free(&p->nodes.items[i].element);
    array_free(&p->nodes);
    strmap_free(&p->index);
}

// An element's key under `parent` -- "parent\x1fname\x1fpart" then
// "\x1fattr=value" per attribute, as the C++ ElementPaths had it -- written
// to buf[0, cap) as far as it fits. Returns its whole length (the caller
// retries with room for it when that is more than `cap`).
static size_t paths_key(int parent, const MepmlElement *element, char *buf, size_t cap) {
    size_t n = 0;
#define KEY_PUT(ptr_, len_)                                     \
    do {                                                        \
        const size_t l_ = (len_);                               \
        if (n + l_ <= cap && l_) memcpy(buf + n, (ptr_), l_);   \
        n += l_;                                                \
    } while (0)
#define KEY_CH(c_)                       \
    do {                                 \
        if (n < cap) buf[n] = (char)(c_); \
        n++;                             \
    } while (0)
    // std::to_string(parent).
    char num[16];
    size_t k = sizeof num;
    unsigned u = parent < 0 ? 0u - (unsigned)parent : (unsigned)parent;
    do {
        num[--k] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (parent < 0) num[--k] = '-';
    KEY_PUT(num + k, sizeof num - k);
    KEY_CH('\x1f');
    KEY_PUT(element->name.ptr, element->name.len);
    KEY_CH('\x1f');
    KEY_PUT(element->part.ptr, element->part.len);
    for (size_t i = 0; i < element->attrs.len; i++) {
        KEY_CH('\x1f');
        KEY_PUT(element->attrs.items[i].name.ptr, element->attrs.items[i].name.len);
        KEY_CH('=');
        KEY_PUT(element->attrs.items[i].value.ptr, element->attrs.items[i].value.len);
    }
#undef KEY_PUT
#undef KEY_CH
    return n;
}

int mepml_element_paths_intern(MepmlElementPaths *p, int parent, const MepmlElement *element) {
    // The key (on the stack: this runs for every element a highlight
    // meets, and keys are short) names the element under its parent.
    char small[256];
    char *buf = small;
    size_t len = paths_key(parent, element, small, sizeof small);
    if (len > sizeof small) {
        buf = (char *)xmalloc(len);
        paths_key(parent, element, buf, len);
    }
    const StrView key = sv_make(buf, len);
    const int *found = (const int *)strmap_get(&p->index, key);
    if (found) {
        if (buf != small) free(buf);
        return *found;
    }
    const int id = (int)p->nodes.len;
    MepmlElementNode node;
    node.parent = parent;
    mepml_element_init(&node.element);
    mepml_element_copy(&node.element, element);
    array_push(&p->nodes, node);
    *(int *)strmap_put(&p->index, key, NULL) = id;
    if (buf != small) free(buf);
    return id;
}

void mepml_element_paths_path(const MepmlElementPaths *p, int node, MepmlElementPtrs *out) {
    const size_t start = out->len;
    for (int n = node; n >= 0 && n < (int)p->nodes.len; n = p->nodes.items[(size_t)n].parent)
        array_push(out, &p->nodes.items[(size_t)n].element);
    // Outermost first.
    for (size_t a = start, b = out->len; a + 1 < b; a++, b--) {
        const MepmlElement *t = out->items[a];
        out->items[a] = out->items[b - 1];
        out->items[b - 1] = t;
    }
}
