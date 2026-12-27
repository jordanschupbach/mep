// Values, strings, property tables and environments of the embedded JS
// engine (see js_engine_internal.h), plus the conversions every other part
// shares: Number-to-String, ToString/ToNumber, strict equality, property
// keys and enumeration order.

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/mem.h"
#include "base/sort.h"
#include "js_engine_internal.h"
#include "platform_compat.h"

// ---------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------

// Below this many bytes a concatenation is copied flat right away: a rope
// cell only pays for itself on long strings.
#define JS_ROPE_MIN 256

uint32_t js_hash_bytes(const char *p, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)p[i];
        h *= 16777619u;
    }
    return h ? h : 1;
}

JsStr *js_str_new(const char *p, size_t len) {
    JsStr *s = (JsStr *)js_gc_alloc(sizeof(JsStr) + len + 1, JS_GC_ATOMIC);
    s->len = len;
    if (p && len) memcpy(s->data, p, len);
    s->data[len] = '\0';
    return s;
}

JsStr *js_str_from_sv(StrView v) { return js_str_new(v.ptr, v.len); }
JsStr *js_str_from_cstr(const char *c) { return js_str_new(c, c ? strlen(c) : 0); }
JsStr *js_str_from_str(const Str *s) { return js_str_new(s->ptr, s->len); }

static JsStr *flatten(JsStr *r) {
    if (r->flat) return r->flat;
    JsStr *flat = js_str_new(NULL, r->len);
    JsStr **stack = NULL;
    size_t n = 0, cap = 0, at = 0;
#define PUSH_PART(x)                                                              \
    do {                                                                          \
        if (n == cap) {                                                           \
            cap = cap ? cap * 2 : 16;                                             \
            stack = (JsStr **)xrealloc(stack, cap * sizeof(JsStr *));             \
        }                                                                         \
        stack[n++] = (x);                                                         \
    } while (0)
    PUSH_PART(r->right);
    PUSH_PART(r->left);
    while (n) {
        JsStr *part = stack[--n];
        if (!part || !part->len) continue;
        if (part->rope && !part->flat) {
            PUSH_PART(part->right);
            PUSH_PART(part->left);
            continue;
        }
        const JsStr *src = part->rope ? part->flat : part;
        memcpy(flat->data + at, src->data, src->len);
        at += src->len;
    }
#undef PUSH_PART
    free(stack);
    r->flat = flat;
    r->left = NULL;
    r->right = NULL;
    return flat;
}

static JsStr *flat_of(JsStr *s) { return s->rope ? flatten(s) : s; }

JsStr *js_str_concat(JsStr *a, JsStr *b) {
    if (!a || !a->len) return b ? b : js_str_new(NULL, 0);
    if (!b || !b->len) return a;
    size_t len = a->len + b->len;
    if (len < JS_ROPE_MIN) {
        JsStr *fa = flat_of(a), *fb = flat_of(b);
        JsStr *s = js_str_new(NULL, len);
        memcpy(s->data, fa->data, fa->len);
        memcpy(s->data + fa->len, fb->data, fb->len);
        return s;
    }
    JsStr *r = (JsStr *)js_gc_alloc(sizeof(JsStr), JS_GC_SCANNED);
    r->len = len;
    r->rope = true;
    r->left = a;
    r->right = b;
    return r;
}

const char *js_str_chars(JsStr *s) {
    if (!s) return "";
    return flat_of(s)->data;
}

StrView js_sv(JsStr *s) {
    if (!s) return sv_make("", 0);
    return sv_make(flat_of(s)->data, s->len);
}

bool js_str_eq(JsStr *a, JsStr *b) {
    if (a == b) return true;
    size_t la = js_str_len(a), lb = js_str_len(b);
    if (la != lb) return false;
    if (!la) return true;
    return memcmp(js_str_chars(a), js_str_chars(b), la) == 0;
}

uint32_t js_str_hash(JsStr *s) {
    if (!s) return js_hash_bytes("", 0);
    JsStr *f = flat_of(s);
    if (!f->hash) f->hash = js_hash_bytes(f->data, f->len);
    return f->hash;
}

Str js_str_to_str(JsStr *s) { return str_from(js_sv(s)); }

JsValue js_strv(StrView s) { return js_str_val(js_str_from_sv(s)); }
JsValue js_strc(const char *c) { return js_str_val(js_str_from_cstr(c)); }
JsValue js_strs(const Str *s) { return js_str_val(js_str_from_str(s)); }
JsValue js_str_take(Str *s) {
    JsValue v = js_strs(s);
    str_free(s);
    return v;
}

/**
 * @brief Computes this value's JS-style truthiness (ToBoolean).
 * @return false for undefined/null, false for 0/NaN numbers, false for an empty string, and true for any object.
 */
bool js_truthy(JsValue v) {
    switch (v.type) {
        case JS_UNDEFINED:
        case JS_NULL:
            return false;
        case JS_BOOLEAN:
            return v.boolean;
        case JS_NUMBER:
            return v.num != 0 && !isnan(v.num);
        case JS_STRING:
            return js_str_len(v.str) != 0;
        case JS_OBJECT:
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------
// GC lists
// ---------------------------------------------------------------------

void js_vals_reserve(JsVals *a, size_t n) {
    if (n <= a->cap) return;
    size_t cap = a->cap ? a->cap * 2 : 4;
    while (cap < n) cap *= 2;
    JsValue *items = (JsValue *)js_gc_alloc(cap * sizeof(JsValue), JS_GC_SCANNED);
    if (a->len) memcpy(items, a->items, a->len * sizeof(JsValue));
    a->items = items;
    a->cap = cap;
}

void js_vals_push(JsVals *a, JsValue v) {
    js_vals_reserve(a, a->len + 1);
    a->items[a->len++] = v;
}

void js_vals_insert(JsVals *a, size_t at, JsValue v) {
    js_vals_reserve(a, a->len + 1);
    memmove(a->items + at + 1, a->items + at, (a->len - at) * sizeof(JsValue));
    a->items[at] = v;
    a->len++;
}

void js_vals_erase(JsVals *a, size_t at) {
    memmove(a->items + at, a->items + at + 1, (a->len - at - 1) * sizeof(JsValue));
    a->len--;
}

void js_vals_copy(JsVals *dst, const JsVals *src) {
    JsVals fresh = {NULL, 0, 0};
    js_vals_reserve(&fresh, src->len);
    if (src->len) memcpy(fresh.items, src->items, src->len * sizeof(JsValue));
    fresh.len = src->len;
    *dst = fresh;
}

JsVals *js_vals_new(void) { return (JsVals *)js_gc_alloc(sizeof(JsVals), JS_GC_SCANNED); }

static void ptrs_reserve(JsPtrs *a, size_t n) {
    if (n <= a->cap) return;
    size_t cap = a->cap ? a->cap * 2 : 4;
    while (cap < n) cap *= 2;
    void **items = (void **)js_gc_alloc(cap * sizeof(void *), JS_GC_SCANNED);
    if (a->len) memcpy(items, a->items, a->len * sizeof(void *));
    a->items = items;
    a->cap = cap;
}

void js_ptrs_push(JsPtrs *a, void *p) {
    ptrs_reserve(a, a->len + 1);
    a->items[a->len++] = p;
}

void js_ptrs_insert(JsPtrs *a, size_t at, void *p) {
    ptrs_reserve(a, a->len + 1);
    memmove(a->items + at + 1, a->items + at, (a->len - at) * sizeof(void *));
    a->items[at] = p;
    a->len++;
}

void js_ptrs_erase(JsPtrs *a, size_t at) {
    memmove(a->items + at, a->items + at + 1, (a->len - at - 1) * sizeof(void *));
    a->len--;
}

void js_floats_push(JsFloats *a, float f) {
    if (a->len == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 8;
        float *items = (float *)js_gc_alloc(cap * sizeof(float), JS_GC_ATOMIC);
        if (a->len) memcpy(items, a->items, a->len * sizeof(float));
        a->items = items;
        a->cap = cap;
    }
    a->items[a->len++] = f;
}

// ---------------------------------------------------------------------
// Property tables
// ---------------------------------------------------------------------

#define PROPS_DELETED UINT32_MAX

static bool key_matches(JsStr *key, StrView v) { return key->len == v.len && (v.len == 0 || memcmp(key->data, v.ptr, v.len) == 0); }

static void props_index_insert(JsProps *p, uint32_t hash, size_t entry) {
    size_t mask = p->index_cap - 1, i = hash & mask;
    while (p->index[i] != 0 && p->index[i] != PROPS_DELETED) i = (i + 1) & mask;
    if (p->index[i] == 0) p->index_used++;
    p->index[i] = (uint32_t)(entry + 1);
}

static void props_reindex(JsProps *p, size_t min_cap) {
    size_t cap = 8;
    while (cap < min_cap * 2 + 2) cap *= 2;
    p->index = (uint32_t *)js_gc_alloc(cap * sizeof(uint32_t), JS_GC_ATOMIC);
    p->index_cap = cap;
    p->index_used = 0;
    for (size_t e = 0; e < p->len; e++)
        if (p->entries[e].alive) props_index_insert(p, p->entries[e].key->hash, e);
}

// The index slot holding `key`'s entry, or SIZE_MAX.
static size_t props_lookup(const JsProps *p, StrView key, uint32_t hash) {
    if (!p->index_cap) return SIZE_MAX;
    size_t mask = p->index_cap - 1, i = hash & mask;
    while (p->index[i] != 0) {
        if (p->index[i] != PROPS_DELETED) {
            JsPropEntry *e = &p->entries[p->index[i] - 1];
            if (e->key->hash == hash && key_matches(e->key, key)) return i;
        }
        i = (i + 1) & mask;
    }
    return SIZE_MAX;
}

size_t js_props_find(const JsProps *p, StrView key) {
    if (!p->live) return SIZE_MAX;
    size_t slot = props_lookup(p, key, js_hash_bytes(key.ptr, key.len));
    return slot == SIZE_MAX ? SIZE_MAX : p->index[slot] - 1;
}

JsValue *js_props_get(const JsProps *p, StrView key) {
    size_t e = js_props_find(p, key);
    return e == SIZE_MAX ? NULL : &p->entries[e].value;
}

static JsValue *props_insert(JsProps *p, JsStr *key) {
    if (p->len == p->cap) {
        size_t cap = p->cap ? p->cap * 2 : 4;
        JsPropEntry *entries = (JsPropEntry *)js_gc_alloc(cap * sizeof(JsPropEntry), JS_GC_SCANNED);
        if (p->len) memcpy(entries, p->entries, p->len * sizeof(JsPropEntry));
        p->entries = entries;
        p->cap = cap;
    }
    size_t e = p->len++;
    p->entries[e].key = key;
    p->entries[e].value = js_undef();
    p->entries[e].alive = true;
    p->live++;
    if ((p->index_used + 1) * 2 > p->index_cap) props_reindex(p, p->live);
    else props_index_insert(p, key->hash, e);
    return &p->entries[e].value;
}

JsValue *js_props_slot(JsProps *p, StrView key) {
    uint32_t hash = js_hash_bytes(key.ptr, key.len);
    size_t slot = props_lookup(p, key, hash);
    if (slot != SIZE_MAX) return &p->entries[p->index[slot] - 1].value;
    JsStr *k = js_str_new(key.ptr, key.len);
    k->hash = hash;
    return props_insert(p, k);
}

JsValue *js_props_slot_str(JsProps *p, JsStr *key) {
    JsStr *flat = key ? flat_of(key) : js_str_new(NULL, 0);
    uint32_t hash = js_str_hash(flat);
    StrView v = sv_make(flat->data, flat->len);
    size_t slot = props_lookup(p, v, hash);
    if (slot != SIZE_MAX) return &p->entries[p->index[slot] - 1].value;
    return props_insert(p, flat);
}

void js_props_set(JsProps *p, StrView key, JsValue v) {
    JsValue *slot = js_props_slot(p, key);
    *slot = v;
}

static void props_compact(JsProps *p) {
    size_t kept = 0;
    JsPropEntry *entries = (JsPropEntry *)js_gc_alloc((p->live ? p->live : 1) * sizeof(JsPropEntry), JS_GC_SCANNED);
    for (size_t i = 0; i < p->len; i++)
        if (p->entries[i].alive) entries[kept++] = p->entries[i];
    p->entries = entries;
    p->len = kept;
    p->cap = p->live ? p->live : 1;
    props_reindex(p, p->live);
}

bool js_props_erase(JsProps *p, StrView key) {
    if (!p->live) return false;
    size_t slot = props_lookup(p, key, js_hash_bytes(key.ptr, key.len));
    if (slot == SIZE_MAX) return false;
    size_t e = p->index[slot] - 1;
    p->entries[e].alive = false;
    p->entries[e].value = js_undef();
    p->index[slot] = PROPS_DELETED;
    p->live--;
    if (p->len > 32 && p->live * 2 < p->len) props_compact(p);
    return true;
}

void js_props_clear(JsProps *p) { memset(p, 0, sizeof *p); }

void js_props_copy(JsProps *dst, const JsProps *src) {
    JsProps fresh;
    memset(&fresh, 0, sizeof fresh);
    if (src->len) {
        fresh.entries = (JsPropEntry *)js_gc_alloc(src->len * sizeof(JsPropEntry), JS_GC_SCANNED);
        memcpy(fresh.entries, src->entries, src->len * sizeof(JsPropEntry));
        fresh.len = fresh.cap = src->len;
        fresh.live = src->live;
        props_reindex(&fresh, fresh.live);
    }
    *dst = fresh;
}

// ---------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------

JsObject *js_obj_new(void) { return (JsObject *)js_gc_alloc(sizeof(JsObject), JS_GC_SCANNED); }

static JsProps *props_dup(const JsProps *p) {
    if (!p) return NULL;
    JsProps *copy = (JsProps *)js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
    js_props_copy(copy, p);
    return copy;
}

static void ptrs_dup(JsPtrs *dst, const JsPtrs *src) {
    JsPtrs fresh = {NULL, 0, 0};
    ptrs_reserve(&fresh, src->len);
    if (src->len) memcpy(fresh.items, src->items, src->len * sizeof(void *));
    fresh.len = src->len;
    *dst = fresh;
}

static void gradient_box_fin(void *cell) { canvas_gradient_free(&((JsGradientBox *)cell)->g); }

JsGradientBox *js_gradient_box_new(void) {
    JsGradientBox *box = (JsGradientBox *)js_gc_alloc_finalized(sizeof(JsGradientBox), gradient_box_fin);
    canvas_gradient_init(&box->g);
    return box;
}

JsObject *js_obj_clone(const JsObject *src) {
    JsObject *o = js_obj_new();
    *o = *src;
    js_props_copy(&o->props, &src->props);
    o->getters = props_dup(src->getters);
    o->setters = props_dup(src->setters);
    o->non_enumerable = props_dup(src->non_enumerable);
    ptrs_dup(&o->private_field_names, &src->private_field_names);
    ptrs_dup(&o->promise_reactions, &src->promise_reactions);
    ptrs_dup(&o->regexp_group_names, &src->regexp_group_names);
    js_vals_copy(&o->collection_entries, &src->collection_entries);
    o->collection_index = NULL;
    if (src->canvas) {
        o->canvas = (JsCanvas *)js_gc_alloc(sizeof(JsCanvas), JS_GC_SCANNED);
        *o->canvas = *src->canvas;
        ptrs_dup(&o->canvas->subpaths, &src->canvas->subpaths);
        ptrs_dup(&o->canvas->state_stack, &src->canvas->state_stack);
        ptrs_dup(&o->canvas->gradient_stack, &src->canvas->gradient_stack);
    }
    if (src->gradient) {
        o->gradient = js_gradient_box_new();
        canvas_gradient_assign(&o->gradient->g, &src->gradient->g);
    }
    return o;
}

void *js_cap_new(size_t size) { return js_gc_alloc(size, JS_GC_SCANNED); }

JsValue js_make_native(JsNativeFn fn, void *cap) {
    JsObject *o = js_obj_new();
    o->is_function = true;
    o->native = fn;
    o->native_cap = cap;
    return js_obj_val(o);
}

bool js_nonenum_has(const JsObject *o, StrView key) { return o->non_enumerable && js_props_has(o->non_enumerable, key); }

void js_nonenum_add(JsObject *o, StrView key) {
    if (!o->non_enumerable) o->non_enumerable = (JsStrSet *)js_gc_alloc(sizeof(JsStrSet), JS_GC_SCANNED);
    (void)js_props_slot(o->non_enumerable, key);
}

void js_nonenum_erase(JsObject *o, StrView key) {
    if (o->non_enumerable) js_props_erase(o->non_enumerable, key);
}

JsObject *js_accessor_get(JsProps *m, StrView key) {
    if (!m) return NULL;
    JsValue *v = js_props_get(m, key);
    return v ? v->obj : NULL;
}

void js_accessor_set(JsProps **m, StrView key, JsObject *fn) {
    if (!*m) *m = (JsProps *)js_gc_alloc(sizeof(JsProps), JS_GC_SCANNED);
    js_props_set(*m, key, js_obj_val(fn));
}

// ---------------------------------------------------------------------
// Environments
// ---------------------------------------------------------------------

JsEnv *js_env_new(JsEnv *parent) {
    JsEnv *e = (JsEnv *)js_gc_alloc(sizeof(JsEnv), JS_GC_SCANNED);
    e->parent = parent;
    return e;
}

JsEnv *js_env_function_scope(JsEnv *e) {
    while (!e->is_function_scope && e->parent) e = e->parent;
    return e;
}

static JsBinding *env_lookup(const JsEnv *e, StrView name, uint32_t hash) {
    if (!e->nbuckets) return NULL;
    for (JsBinding *b = e->buckets[hash & (e->nbuckets - 1)]; b; b = b->next)
        if (b->name->hash == hash && key_matches(b->name, name)) return b;
    return NULL;
}

JsValue *js_env_vars_get(JsEnv *e, StrView name) {
    JsBinding *b = env_lookup(e, name, js_hash_bytes(name.ptr, name.len));
    return b ? &b->value : NULL;
}

static JsAlias *env_alias(const JsEnv *e, StrView name) {
    for (JsAlias *a = e->aliases; a; a = a->next)
        if (key_matches(a->name, name)) return a;
    return NULL;
}

JsValue *js_env_find_own(JsEnv *e, StrView name, int depth) {
    JsValue *v = js_env_vars_get(e, name);
    if (v) return v;
    JsAlias *alias = env_alias(e, name);
    if (alias && depth < 32) return js_env_find_own(alias->env, js_sv(alias->target), depth + 1);
    return NULL;
}

JsValue *js_env_find(JsEnv *e, StrView name) {
    uint32_t hash = js_hash_bytes(name.ptr, name.len);
    for (; e != NULL; e = e->parent) {
        JsBinding *b = env_lookup(e, name, hash);
        if (b) return &b->value;
        if (e->aliases) {
            JsAlias *alias = env_alias(e, name);
            if (alias) return js_env_find_own(alias->env, js_sv(alias->target), 0);
        }
    }
    return NULL;
}

static void env_grow(JsEnv *e) {
    size_t n = e->nbuckets ? e->nbuckets * 2 : 4;
    JsBinding **buckets = (JsBinding **)js_gc_alloc(n * sizeof(JsBinding *), JS_GC_SCANNED);
    for (size_t i = 0; i < e->nbuckets; i++) {
        JsBinding *b = e->buckets[i];
        while (b) {
            JsBinding *next = b->next;
            size_t at = b->name->hash & (n - 1);
            b->next = buckets[at];
            buckets[at] = b;
            b = next;
        }
    }
    e->buckets = buckets;
    e->nbuckets = n;
}

void js_env_define(JsEnv *e, StrView name, JsValue v) {
    uint32_t hash = js_hash_bytes(name.ptr, name.len);
    JsBinding *b = env_lookup(e, name, hash);
    if (b) {
        b->value = v;
        return;
    }
    if (e->count + 1 > e->nbuckets) env_grow(e);
    b = (JsBinding *)js_gc_alloc(sizeof(JsBinding), JS_GC_SCANNED);
    b->name = js_str_new(name.ptr, name.len);
    b->name->hash = hash;
    b->value = v;
    size_t at = hash & (e->nbuckets - 1);
    b->next = e->buckets[at];
    e->buckets[at] = b;
    e->count++;
}

void js_env_copy_vars(JsEnv *dst, const JsEnv *src) {
    for (size_t i = 0; i < src->nbuckets; i++)
        for (JsBinding *b = src->buckets[i]; b; b = b->next) js_env_define(dst, js_sv(b->name), b->value);
}

void js_env_add_alias(JsEnv *e, StrView name, JsEnv *target_env, StrView target) {
    JsAlias *a = env_alias(e, name);
    if (!a) {
        a = (JsAlias *)js_gc_alloc(sizeof(JsAlias), JS_GC_SCANNED);
        a->name = js_str_from_sv(name);
        a->next = e->aliases;
        e->aliases = a;
    }
    a->env = target_env;
    a->target = js_str_from_sv(target);
}

// ---------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------

long js_d2l(double d) {
    if (!(d >= (double)LONG_MIN && d < -(double)LONG_MIN)) return LONG_MIN;
    return (long)d;
}

int js_d2i(double d) {
    if (!(d > -2147483649.0 && d < 2147483648.0)) return INT_MIN;
    return (int)d;
}

time_t js_d2time(double d) {
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return (time_t)INT64_MIN;
    return (time_t)(int64_t)d;
}

size_t js_d2size(double d) {
    if (d >= 9223372036854775808.0 && d < 18446744073709551616.0) return (size_t)d;
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return (size_t)1 << 63;
    return (size_t)(long long)d;
}

/**
 * @brief Appends a JS number's display string, matching JS's own Number-to-String rules for the common cases:
 * "NaN"/"Infinity"/"-Infinity" for those special values, an integer literal for whole numbers under 9e18 in
 * magnitude, otherwise the shortest of 15..17 significant digits that reads back as the same number.
 */
void js_number_append(Str *out, double d) {
    if (isnan(d)) {
        str_append_cstr(out, "NaN");
        return;
    }
    if (isinf(d)) {
        str_append_cstr(out, d > 0 ? "Infinity" : "-Infinity");
        return;
    }
    // JS ToString renders -0 as "0" too (no sign), unlike most other
    // negative numbers -- this isn't a sign-handling bug, both branches
    // are deliberately the same string.
    if (d == 0) {
        str_push(out, '0');
        return;
    }
    if (fabs(d) < 9e18 && d == (double)(long long)d) {
        str_appendf(out, "%lld", (long long)d);
        return;
    }
    char buf[64];
    for (int precision = 15; precision <= 17; ++precision) {
        snprintf(buf, sizeof buf, "%.*g", precision, d);
        if (strtod(buf, NULL) == d) break;
    }
    str_append_cstr(out, buf);
}

JsStr *js_number_to_jsstr(double d) {
    Str s = STR_INIT;
    js_number_append(&s, d);
    JsStr *r = js_str_from_str(&s);
    str_free(&s);
    return r;
}

void js_append_long(Str *out, long v) { str_appendf(out, "%ld", v); }

StrView js_index_key(long i, char buf[24]) {
    int n = snprintf(buf, 24, "%ld", i);
    return sv_make(buf, (size_t)n);
}

long js_array_length(const JsObject *obj) {
    JsValue *it = js_own(obj, "length");
    if (!it) return 0;
    return (long)it->num;
}

/**
 * @brief Joins an array object's elements (index 0..length-1) into a comma-separated display string, matching JS's default Array.toString().
 */
static void join_array_for_display(const JsObject *obj, Str *out) {
    long len = js_array_length(obj);
    for (long i = 0; i < len; i++) {
        if (i) str_push(out, ',');
        char buf[24];
        JsValue *it = js_props_get(&obj->props, js_index_key(i, buf));
        if (it) js_display_append(out, *it);
    }
}

/**
 * @brief Appends what JS's implicit ToString/template-literal coercion would produce for `v`:
 * "undefined"/"null"/"true"/"false", the number via js_number_append, the string itself, or an object rendering
 * ("[object HTMLElement]", the joined array, "function", or "[object Object]").
 */
void js_display_append(Str *out, JsValue v) {
    switch (v.type) {
        case JS_UNDEFINED:
            str_append_cstr(out, "undefined");
            return;
        case JS_NULL:
            str_append_cstr(out, "null");
            return;
        case JS_BOOLEAN:
            str_append_cstr(out, v.boolean ? "true" : "false");
            return;
        case JS_NUMBER:
            js_number_append(out, v.num);
            return;
        case JS_STRING:
            str_append(out, js_sv(v.str));
            return;
        case JS_OBJECT: {
            JsObject *o = v.obj;
            if (!o) {
                str_append_cstr(out, "null");
                return;
            }
            if (o->dom_node) {
                str_append_cstr(out, "[object HTMLElement]");
                return;
            }
            if (o->is_array) {
                join_array_for_display(o, out);
                return;
            }
            if (o->is_function) {
                str_append_cstr(out, "function");
                return;
            }
            if (o->is_date) {
                js_date_to_iso(out, o->date_ms);
                return;
            }
            if (o->is_symbol) {
                JsValue *d = js_own(o, "description");
                str_append_cstr(out, "Symbol(");
                if (d) js_display_append(out, *d);
                str_push(out, ')');
                return;
            }
            if (o->is_regexp) {
                JsValue *src = js_own(o, "source");
                str_push(out, '/');
                if (src) js_display_append(out, *src);
                str_push(out, '/');
                return;
            }
            // An Error (anywhere on the chain: class X extends Error) reads "Name: message".
            if (js_has_own(o, "message") && js_has_own(o, "stack")) {
                JsValue name = js_undef();
                for (JsObject *cur = o; cur && name.type == JS_UNDEFINED; cur = cur->prototype) {
                    JsValue *found = js_own(cur, "name");
                    if (found) name = *found;
                }
                Str message = STR_INIT;
                js_display_append(&message, *js_own(o, "message"));
                if (name.type == JS_UNDEFINED) str_append_cstr(out, "Error");
                else js_display_append(out, name);
                if (message.len) {
                    str_append_cstr(out, ": ");
                    str_append(out, str_view(&message));
                }
                str_free(&message);
                return;
            }
            str_append_cstr(out, "[object Object]");
            return;
        }
    }
}

JsStr *js_display(JsValue v) {
    if (v.type == JS_STRING) return v.str ? v.str : js_str_new(NULL, 0);
    Str s = STR_INIT;
    js_display_append(&s, v);
    JsStr *r = js_str_from_str(&s);
    str_free(&s);
    return r;
}

/**
 * @brief Converts a value to a number, matching JS's ToNumber for the value kinds this engine has:
 * 0/1 for booleans, 0 for null, NaN for undefined and for objects (a Date's time value aside), the number itself,
 * and for strings the parsed number (0 for an empty string, NaN if any non-numeric/non-trailing-whitespace text remains).
 */
double js_to_number(JsValue v) {
    switch (v.type) {
        case JS_NUMBER:
            return v.num;
        case JS_BOOLEAN:
            return v.boolean ? 1 : 0;
        case JS_NULL:
            return 0;
        case JS_UNDEFINED:
            return nan("");
        case JS_STRING: {
            if (!js_str_len(v.str)) return 0;
            const char *s = js_str_chars(v.str);
            char *end = NULL;
            double d = strtod(s, &end);
            if (end == s) return nan("");
            while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') end++;
            return (*end == '\0') ? d : nan("");
        }
        case JS_OBJECT:
            if (v.obj && v.obj->is_date) return v.obj->date_ms;
            return nan("");
    }
    return nan("");
}

/**
 * @brief Strict (type-and-value) equality: false for different types; undefined/null always equal their own type;
 * a plain comparison for boolean/number/string, pointer identity for objects.
 */
bool js_strict_equals(JsValue a, JsValue b) {
    if (a.type != b.type) return false;
    switch (a.type) {
        case JS_UNDEFINED:
        case JS_NULL:
            return true;
        case JS_BOOLEAN:
            return a.boolean == b.boolean;
        case JS_NUMBER:
            return a.num == b.num;
        case JS_STRING:
            return js_str_eq(a.str, b.str);
        case JS_OBJECT:
            return a.obj == b.obj;
    }
    return false;
}

// Equal keys (js_strict_equals) hash equal.
static uint32_t key_hash(JsValue v) {
    uint64_t h = 0;
    if (v.type == JS_STRING) h = js_str_hash(v.str);
    else if (v.type == JS_BOOLEAN) h = v.boolean;
    else if (v.type == JS_OBJECT) h = (uint64_t)(uintptr_t)v.obj;
    else if (v.type == JS_NUMBER) {
        const double d = v.num == 0 ? 0.0 : v.num;  // -0 is 0
        memcpy(&h, &d, sizeof h);
    }
    h = (h ^ (uint64_t)v.type) * 0x9E3779B97F4A7C15ULL;
    return (uint32_t)(h >> 32);
}

enum { COLLECTION_INDEX_MIN = 8 };  // pairs; scanning fewer is as fast
#define SLOT_DELETED UINT32_MAX

// Brings the index up to date with pairs added since the last lookup.
static JsCollectionIndex *collection_index(JsObject *c) {
    const JsVals *entries = &c->collection_entries;
    const size_t pairs = entries->len / 2;
    JsCollectionIndex *ix = c->collection_index;
    if (!ix) ix = c->collection_index = (JsCollectionIndex *)js_gc_alloc(sizeof *ix, JS_GC_SCANNED);
    if (ix->pairs == pairs) return ix;
    if ((ix->used + (pairs - ix->pairs)) * 2 > ix->cap) {
        size_t cap = 32;
        while (cap < pairs * 4) cap *= 2;
        ix->slots = (uint32_t *)js_gc_alloc(cap * sizeof *ix->slots, JS_GC_ATOMIC);
        memset(ix->slots, 0, cap * sizeof *ix->slots);
        ix->cap = cap;
        ix->used = ix->pairs = 0;
        ix->duplicates = false;
    }
    for (; ix->pairs < pairs; ix->pairs++) {
        const JsValue key = entries->items[ix->pairs * 2];
        size_t i = key_hash(key) & (ix->cap - 1);
        while (ix->slots[i] &&
               (ix->slots[i] == SLOT_DELETED || !js_strict_equals(entries->items[(ix->slots[i] - 1) * 2], key)))
            i = (i + 1) & (ix->cap - 1);
        if (ix->slots[i]) {
            ix->duplicates = true;
            continue;
        }
        ix->slots[i] = (uint32_t)(ix->pairs + 1);
        ix->used++;
    }
    return ix;
}

size_t js_collection_find(JsObject *collection, JsValue key) {
    const JsVals *entries = &collection->collection_entries;
    if (entries->len / 2 <= COLLECTION_INDEX_MIN) {
        for (size_t i = 0; i + 1 < entries->len; i += 2)
            if (js_strict_equals(entries->items[i], key)) return i;
        return SIZE_MAX;
    }
    const JsCollectionIndex *ix = collection_index(collection);
    for (size_t i = key_hash(key) & (ix->cap - 1); ix->slots[i]; i = (i + 1) & (ix->cap - 1))
        if (ix->slots[i] != SLOT_DELETED && js_strict_equals(entries->items[(ix->slots[i] - 1) * 2], key))
            return ((size_t)ix->slots[i] - 1) * 2;
    return SIZE_MAX;
}

void js_collection_erase(JsObject *collection, size_t at) {
    JsVals *entries = &collection->collection_entries;
    JsCollectionIndex *ix = collection->collection_index;
    if (ix) {
        const uint32_t slot = (uint32_t)(at / 2 + 1);
        if (ix->duplicates || at / 2 >= ix->pairs) {
            collection->collection_index = NULL;  // a pair it left out may be the key's first now
        } else {
            for (size_t i = 0; i < ix->cap; i++) {
                const uint32_t s = ix->slots[i];
                ix->slots[i] = s == slot ? SLOT_DELETED : s > slot && s != SLOT_DELETED ? s - 1 : s;
            }
            ix->pairs--;
        }
    }
    js_vals_erase(entries, at);
    js_vals_erase(entries, at);
}

/**
 * @brief Whether a property key is a non-negative-integer array index (only digits); `*idx` gets its value
 * (strtol's, clamped) when it is, and is left untouched otherwise.
 */
bool js_is_array_index_key(StrView key, long *idx) {
    if (key.len == 0) return false;
    for (size_t i = 0; i < key.len; i++)
        if (key.ptr[i] < '0' || key.ptr[i] > '9') return false;
    char buf[64];
    if (key.len < sizeof buf) {
        memcpy(buf, key.ptr, key.len);
        buf[key.len] = '\0';
        *idx = strtol(buf, NULL, 10);
    } else {
        char *copy = xstrndup(key.ptr, key.len);
        *idx = strtol(copy, NULL, 10);
        free(copy);
    }
    return true;
}

// The string a value names a property by. A Symbol gets a key no string
// can collide with ("@@..."), which enumeration then leaves out. The view
// is into the value's own string or into `scratch` (which the caller frees).
StrView js_property_key(JsValue v, Str *scratch) {
    if (v.type == JS_NUMBER) {
        str_clear(scratch);
        js_number_append(scratch, v.num);
        return str_view(scratch);
    }
    if (v.type == JS_OBJECT && v.obj && v.obj->is_symbol) {
        if (!js_str_len(v.obj->symbol_key)) {
            static long next_symbol = 0;
            char buf[48];
            snprintf(buf, sizeof buf, "@@sym:%ld", ++next_symbol);
            v.obj->symbol_key = js_str_from_cstr(buf);
        }
        return js_sv(v.obj->symbol_key);
    }
    if (v.type == JS_STRING) return js_sv(v.str);
    str_clear(scratch);
    js_display_append(scratch, v);
    return str_view(scratch);
}

JsStr *js_property_key_str(JsValue v) {
    if (v.type == JS_STRING) return v.str ? v.str : js_str_new(NULL, 0);
    Str scratch = STR_INIT;
    StrView key = js_property_key(v, &scratch);
    JsStr *r = js_str_from_sv(key);
    str_free(&scratch);
    return r;
}

bool js_is_hidden_key(StrView key) { return key.len > 1 && key.ptr[0] == '@' && key.ptr[1] == '@'; }

typedef struct IndexKey {
    long index;
    JsStr *key;
} IndexKey;

static int index_key_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const IndexKey *x = (const IndexKey *)a, *y = (const IndexKey *)b;
    if (x->index != y->index) return x->index < y->index ? -1 : 1;
    return sv_cmp(js_sv(x->key), js_sv(y->key));
}

// Own enumerable string keys in specification order: array indices
// ascending, then the rest in insertion order. Skips an array's `length`,
// symbol keys and anything defineProperty made non-enumerable.
void js_enumerable_keys(const JsObject *obj, JsPtrs *out) {
    out->items = NULL;
    out->len = out->cap = 0;
    if (!obj) return;
    IndexKey *indices = NULL;
    size_t nindices = 0;
    JsPtrs names = {NULL, 0, 0};
    for (size_t i = 0; i < obj->props.len; i++) {
        const JsPropEntry *entry = &obj->props.entries[i];
        if (!entry->alive) continue;
        StrView key = js_sv(entry->key);
        if ((obj->is_array && sv_eq_cstr(key, "length")) || js_is_hidden_key(key) || js_nonenum_has(obj, key)) continue;
        if (obj->is_function && sv_eq_cstr(key, "prototype")) continue;
        long index = 0;
        if (js_is_array_index_key(key, &index)) {
            indices = (IndexKey *)xrealloc(indices, (nindices + 1) * sizeof(IndexKey));
            indices[nindices].index = index;
            indices[nindices].key = entry->key;
            nindices++;
        } else {
            js_ptrs_push(&names, entry->key);
        }
    }
    // The keys are distinct, so (index, key) is a total order and any sort gives the C++ result.
    if (nindices > 1) sort_stable(indices, nindices, sizeof(IndexKey), index_key_cmp, NULL);
    ptrs_reserve(out, nindices + names.len);
    for (size_t i = 0; i < nindices; i++) js_ptrs_push(out, indices[i].key);
    for (size_t i = 0; i < names.len; i++) js_ptrs_push(out, names.items[i]);
    free(indices);
}

JsValue js_make_array(const JsValue *values, size_t n) {
    JsObject *array = js_obj_new();
    array->is_array = true;
    for (size_t i = 0; i < n; ++i) {
        char buf[24];
        js_props_set(&array->props, js_index_key((long)i, buf), values[i]);
    }
    js_put(array, "length", js_num((double)n));
    return js_obj_val(array);
}

// The `this` a native was called with (natives take only their arguments).
MEP_TLS_DEFINE(, const JsValue *, g_js_native_this)
JsValue js_native_this(void) { return g_js_native_this ? *g_js_native_this : js_undef(); }

typedef struct ListIterCap {
    JsVals *items;
    size_t position;
} ListIterCap;

static JsValue list_iter_next(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    ListIterCap *cap = (ListIterCap *)cap_;
    JsObject *result = js_obj_new();
    const bool done = cap->position >= cap->items->len;
    js_put(result, "value", done ? js_undef() : cap->items->items[cap->position++]);
    js_put(result, "done", js_bool(done));
    return js_obj_val(result);
}

static JsValue native_return_this(void *cap, JsVals *args, bool *threw, Str *err) {
    (void)cap;
    (void)args;
    (void)threw;
    (void)err;
    return js_native_this();
}

// An iterator object ({next(), [Symbol.iterator]()}) over a fixed list.
JsValue js_make_list_iterator(JsVals *values) {
    JsObject *iterator = js_obj_new();
    ListIterCap *cap = JS_CAP(ListIterCap);
    cap->items = js_vals_new();
    *cap->items = *values;
    js_put(iterator, "next", js_make_native(list_iter_next, cap));
    js_put(iterator, "@@iterator", js_make_native(native_return_this, NULL));
    iterator->is_list_iterator = true;
    return js_obj_val(iterator);
}

JsValue js_make_iter_result(JsValue value, bool done) {
    JsObject *result = js_obj_new();
    js_put(result, "value", value);
    js_put(result, "done", js_bool(done));
    return js_obj_val(result);
}

static void regex_box_fin(void *cell) { regex_free(&((JsRegexBox *)cell)->re); }

static bool hex_at(StrView pattern, size_t from, size_t count, unsigned *out) {
    if (from + count > pattern.len) return false;
    *out = 0;
    for (size_t k = 0; k < count; ++k) {
        const char h = pattern.ptr[from + k];
        if (!isxdigit((unsigned char)h)) return false;
        *out = *out * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : tolower(h) - 'a' + 10);
    }
    return true;
}

static bool sv_has_char(StrView s, char c) { return sv_find_char(s, c, 0) != SV_NPOS; }

// A RegExp object for `pattern`/`flags`. With `defer_errors` (a literal),
// a pattern mep_regex can't compile still yields the object -- its source
// and flags are valid to read -- and matching with it throws instead.
JsValue js_new_regexp(JsObject *prototype, StrView pattern, StrView flags, bool defer_errors, bool *threw, Str *err) {
    // Named groups become plain capturing groups for the matcher; the
    // names are kept by group number for exec()'s `groups`. Escapes the
    // matcher doesn't know (\/, \xHH, \uHHHH) are rewritten to literals.
    JsPtrs group_names = {NULL, 0, 0};
    js_ptrs_push(&group_names, NULL);
    const char *unsupported = NULL;
    Str plain = STR_INIT;
    bool in_class = false;
    for (size_t i = 0; i < pattern.len; ++i) {
        const char c = pattern.ptr[i];
        if (c == '\\' && i + 1 < pattern.len) {
            const char e = pattern.ptr[i + 1];
            unsigned cp = 0;
            size_t used = 0;
            if (e == 'x' && hex_at(pattern, i + 2, 2, &cp)) used = 4;
            else if (e == 'u' && hex_at(pattern, i + 2, 4, &cp)) used = 6;
            if (used) {
                if (cp < 0x80) {
                    if (cp != 0 && strchr("\\^$.|?*+()[]{}-/", (int)cp)) str_push(&plain, '\\');
                    else if (cp == 0) {
                        // strchr finds the terminator for NUL: the C++ escaped it too.
                        str_push(&plain, '\\');
                    }
                    str_push(&plain, (char)cp);
                } else if (cp < 0x800) {
                    str_push(&plain, (char)(0xC0 | (cp >> 6)));
                    str_push(&plain, (char)(0x80 | (cp & 0x3F)));
                } else {
                    str_push(&plain, (char)(0xE0 | (cp >> 12)));
                    str_push(&plain, (char)(0x80 | ((cp >> 6) & 0x3F)));
                    str_push(&plain, (char)(0x80 | (cp & 0x3F)));
                }
                i += used - 1;
                continue;
            }
            if (e == '/') {
                str_push(&plain, '/');
                ++i;
                continue;
            }
            // Unicode property escapes (\p{L}) would compile as literals
            // and silently match the wrong thing: refuse them instead.
            if ((e == 'p' || e == 'P') && i + 2 < pattern.len && pattern.ptr[i + 2] == '{') unsupported = "Unicode property escapes (\\p{...}) are not supported";
            str_push(&plain, c);
            str_push(&plain, e);
            ++i;
            continue;
        }
        if (c == '[') in_class = true;
        else if (c == ']') in_class = false;
        if (!in_class && c == '(') {
            const bool non_capturing = i + 1 < pattern.len && pattern.ptr[i + 1] == '?';
            const bool named = non_capturing && i + 2 < pattern.len && pattern.ptr[i + 2] == '<' && i + 3 < pattern.len && pattern.ptr[i + 3] != '=' &&
                               pattern.ptr[i + 3] != '!';
            if (named) {
                const size_t close = sv_find_char(pattern, '>', i + 3);
                if (close != SV_NPOS) {
                    js_ptrs_push(&group_names, js_str_new(pattern.ptr + i + 3, close - i - 3));
                    str_push(&plain, '(');
                    i = close;
                    continue;
                }
            }
            if (!non_capturing) js_ptrs_push(&group_names, NULL);
        }
        str_push(&plain, c);
    }
    JsRegexBox *box = (JsRegexBox *)js_gc_alloc_finalized(sizeof(JsRegexBox), regex_box_fin);
    regex_init(&box->re, str_view(&plain), sv_has_char(flags, 'i'));
    str_free(&plain);
    JsObject *value = js_obj_new();
    Str problem = STR_INIT;
    if (unsupported) str_append_cstr(&problem, unsupported);
    else if (!box->re.ok) str_append(&problem, str_view(&box->re.error));
    if (problem.len) {
        if (!defer_errors) {
            *threw = true;
            str_clear(err);
            str_append_cstr(err, "invalid RegExp: ");
            str_append(err, str_view(&problem));
            str_free(&problem);
            return js_undef();
        }
        Str message = STR_INIT;
        str_append_cstr(&message, "invalid RegExp: ");
        str_append(&message, str_view(&problem));
        value->regexp_error = js_str_from_str(&message);
        str_free(&message);
    }
    value->is_regexp = true;
    value->regexp_global = sv_has_char(flags, 'g');
    value->regexp_group_names = group_names;
    js_put(value, "lastIndex", js_num(0));
    js_put(value, "source", js_strv(pattern));
    js_put(value, "flags", js_strv(flags));
    js_put(value, "global", js_bool(value->regexp_global));
    js_put(value, "ignoreCase", js_bool(sv_has_char(flags, 'i')));
    js_put(value, "multiline", js_bool(sv_has_char(flags, 'm')));
    static const char *const kHidden[] = {"lastIndex", "source", "flags", "global", "ignoreCase", "multiline"};
    for (size_t i = 0; i < sizeof kHidden / sizeof kHidden[0]; i++) js_nonenum_add(value, sv_from_cstr(kHidden[i]));
    if (!problem.len) value->regexp = box;
    str_free(&problem);
    value->prototype = prototype;
    return js_obj_val(value);
}

void js_date_to_iso(Str *out, double ms) {
    if (isnan(ms)) {
        str_append_cstr(out, "Invalid Date");
        return;
    }
    const time_t seconds = js_d2time(floor(ms / 1000.0));
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    gmtime_r(&seconds, &tm);
    char buf[64];
    snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
             js_d2i(ms - floor(ms / 1000.0) * 1000.0));
    str_append_cstr(out, buf);
}
