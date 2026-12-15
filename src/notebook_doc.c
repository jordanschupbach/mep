#include "notebook_doc.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "embed/kernels/python_kernel.py.h"
#include "embed/kernels/r_kernel.R.h"

// --- Lifetimes -----------------------------------------------------------

void nb_output_init(NbOutput *o) {
    memset(o, 0, sizeof *o);
    o->kind = NB_OUT_STREAM;
    o->execution_count = -1;
    json_init(&o->raw);
}

void nb_output_free(NbOutput *o) {
    str_free(&o->name);
    str_free(&o->text);
    str_free(&o->image_png);
    str_free(&o->image_key);
    str_free(&o->ename);
    str_free(&o->evalue);
    json_free(&o->raw);
    nb_output_init(o);
}

static void outputs_free(NbOutputArray *a) {
    for (size_t i = 0; i < a->len; i++) nb_output_free(&a->items[i]);
    array_free(a);
}

void nb_cell_init(NbCell *c) {
    memset(c, 0, sizeof *c);
    c->type = NB_CELL_CODE;
    json_init(&c->metadata);
    c->execution_count = -1;
    c->run_state = NB_RUN_IDLE;
}

void nb_cell_free(NbCell *c) {
    str_free(&c->id);
    str_free(&c->source);
    json_free(&c->metadata);
    outputs_free(&c->outputs);
    nb_cell_init(c);
}

static void cells_free(NbCellArray *a) {
    for (size_t i = 0; i < a->len; i++) nb_cell_free(&a->items[i]);
    array_free(a);
}

void nb_doc_init(NbDoc *d) {
    memset(d, 0, sizeof *d);
    json_init(&d->metadata);
    d->nbformat = 4;
    d->nbformat_minor = 5;
}

void nb_doc_free(NbDoc *d) {
    cells_free(&d->cells);
    json_free(&d->metadata);
    nb_doc_init(d);
}

void nb_span_init(NbCellSpan *s) {
    memset(s, 0, sizeof *s);
    s->marker_row = -1;
    s->type = NB_CELL_CODE;
    s->close_row = -1;
    s->eval = true;
}

void nb_span_free(NbCellSpan *s) {
    str_free(&s->engine);
    str_free(&s->label);
    str_free(&s->indent);
    nb_span_init(s);
}

void nb_spans_free(NbSpanArray *spans) {
    for (size_t i = 0; i < spans->len; i++) nb_span_free(&spans->items[i]);
    array_free(spans);
}

void nb_output_copy(NbOutput *dst, const NbOutput *src) {
    nb_output_init(dst);
    dst->kind = src->kind;
    dst->name = str_from(str_view(&src->name));
    dst->text = str_from(str_view(&src->text));
    dst->image_png = str_from(str_view(&src->image_png));
    dst->image_key = str_from(str_view(&src->image_key));
    dst->image_width = src->image_width;
    dst->image_height = src->image_height;
    dst->ename = str_from(str_view(&src->ename));
    dst->evalue = str_from(str_view(&src->evalue));
    dst->execution_count = src->execution_count;
    json_copy(&dst->raw, &src->raw);
}

void nb_cell_copy(NbCell *dst, const NbCell *src) {
    nb_cell_init(dst);
    dst->type = src->type;
    dst->id = str_from(str_view(&src->id));
    dst->source = str_from(str_view(&src->source));
    json_copy(&dst->metadata, &src->metadata);
    for (size_t i = 0; i < src->outputs.len; i++) {
        NbOutput o;
        nb_output_copy(&o, &src->outputs.items[i]);
        array_push(&dst->outputs, o);
    }
    dst->execution_count = src->execution_count;
    dst->uid = src->uid;
    dst->run_state = src->run_state;
}

void nb_doc_copy(NbDoc *dst, const NbDoc *src) {
    nb_doc_init(dst);
    for (size_t i = 0; i < src->cells.len; i++) {
        NbCell c;
        nb_cell_copy(&c, &src->cells.items[i]);
        array_push(&dst->cells, c);
    }
    json_copy(&dst->metadata, &src->metadata);
    dst->nbformat = src->nbformat;
    dst->nbformat_minor = src->nbformat_minor;
}

void nb_span_copy(NbCellSpan *dst, const NbCellSpan *src) {
    *dst = *src;
    dst->engine = str_from(str_view(&src->engine));
    dst->label = str_from(str_view(&src->label));
    dst->indent = str_from(str_view(&src->indent));
}

void nb_rmd_header_init(NbRmdChunkHeader *h) {
    memset(h, 0, sizeof *h);
    h->eval = true;
}

void nb_rmd_header_free(NbRmdChunkHeader *h) {
    str_free(&h->engine);
    str_free(&h->label);
    for (size_t i = 0; i < h->options.len; i++) {
        str_free(&h->options.items[i].key);
        str_free(&h->options.items[i].value);
    }
    array_free(&h->options);
    str_free(&h->indent);
    str_free(&h->fence);
    nb_rmd_header_init(h);
}

void nb_kernel_message_init(NbKernelMessage *m) {
    memset(m, 0, sizeof *m);
    m->id = -1;
    m->execution_count = -1;
}

void nb_kernel_message_free(NbKernelMessage *m) {
    str_free(&m->type);
    str_free(&m->name);
    str_free(&m->text);
    str_free(&m->png);
    str_free(&m->ename);
    str_free(&m->evalue);
    strlist_free(&m->traceback);
    str_free(&m->python);
    nb_kernel_message_init(m);
}

// --- JSON reading helpers (the C++ Json accessors' semantics) ------------

static const JsonValue kJsonNull = {0};

// Member `key` of an object (the first, on duplicates), else null.
static const JsonValue *jget(const JsonValue *o, const char *key) {
    const JsonValue *v = json_object_get(o, sv_from_cstr(key));
    return v ? v : &kJsonNull;
}

static bool jis_string(const JsonValue *v) { return v->type == JSON_STRING; }
static bool jis_number(const JsonValue *v) { return v->type == JSON_NUMBER; }
static bool jis_object(const JsonValue *v) { return v->type == JSON_OBJECT; }

// `d` truncated to int; out of int's range (or NaN) it is what the
// x86-64 conversion instruction gives, INT_MIN -- the value the C++
// static_cast<int> produced there, now without the undefined conversion.
static int to_int_x86(double d) {
    if (!(d > (double)INT_MIN - 1.0 && d < (double)INT_MAX + 1.0)) return INT_MIN;
    return (int)d;
}

// A number as an int (to_int_x86), else `fallback`.
static int jint(const JsonValue *v, int fallback) { return v->type == JSON_NUMBER ? to_int_x86(v->number) : fallback; }

static StrView jstr(const JsonValue *v, const char *fallback) {
    return v->type == JSON_STRING ? str_view(&v->string) : sv_from_cstr(fallback);
}

static size_t jlen(const JsonValue *v) { return v->type == JSON_ARRAY ? v->len : 0; }

// --- JSON building helpers ---------------------------------------------------

static JsonValue *jset(JsonValue *obj, const char *key) { return json_object_set(obj, sv_from_cstr(key)); }

static void jset_str(JsonValue *obj, const char *key, StrView s) { json_set_string(jset(obj, key), s); }

static void jset_int_or_null(JsonValue *obj, const char *key, int n) {
    JsonValue *v = jset(obj, key);
    if (n >= 0) json_set_number(v, n);
    else json_set_null(v);
}

// A deep copy of `src` when it is an object, else an empty object.
static void jset_object_copy(JsonValue *obj, const char *key, const JsonValue *src) {
    JsonValue *v = jset(obj, key);
    if (jis_object(src)) json_copy(v, src);
    else json_set_object(v);
}

// --- Small string helpers ------------------------------------------------

static bool is_space(char c) { return isspace((unsigned char)c) != 0; }

// The lowercased extension of `path`'s last component, into *out.
static void lower_ext(StrView path, Str *out) {
    str_clear(out);
    const size_t dot = sv_rfind_char(path, '.');
    const size_t slash = sv_rfind_char(path, '/');
    if (dot == SV_NPOS || (slash != SV_NPOS && dot < slash)) return;
    str_append(out, sv_tail(path, dot + 1));
    for (size_t i = 0; i < out->len; i++) out->ptr[i] = (char)tolower((unsigned char)out->ptr[i]);
}

static bool ext_is(StrView path, const char *ext) {
    Str e = STR_INIT;
    lower_ext(path, &e);
    const bool r = sv_eq_cstr(str_view(&e), ext);
    str_free(&e);
    return r;
}

// nbformat "multiline string": either one string or a list of line
// strings (each usually ending in "\n" except the last). Both forms load
// to the same joined text (appended to *out).
static void join_multiline(const JsonValue *v, Str *out) {
    if (jis_string(v)) {
        str_append(out, str_view(&v->string));
        return;
    }
    for (size_t i = 0; i < jlen(v); i++)
        if (jis_string(&v->items[i])) str_append(out, str_view(&v->items[i].string));
}

static void strip_trailing_newlines(Str *s) {
    while (s->len > 0 && (s->ptr[s->len - 1] == '\n' || s->ptr[s->len - 1] == '\r')) s->len--;
    if (s->ptr) s->ptr[s->len] = '\0';
}

// The inverse: text -> list of lines, every line but the last keeping its
// "\n" (nbformat's own convention, so a round trip through Jupyter is a
// no-op diff). Empty text -> empty list. Makes *arr that array.
static void split_multiline(StrView text, JsonValue *arr) {
    json_set_array(arr);
    size_t start = 0;
    while (start < text.len) {
        const size_t nl = sv_find_char(text, '\n', start);
        if (nl == SV_NPOS) {
            json_set_string(json_array_push(arr), sv_tail(text, start));
            break;
        }
        json_set_string(json_array_push(arr), sv_sub(text, start, nl - start + 1));
        start = nl + 1;
    }
}

// Base64 with whitespace (Jupyter writes PNG data as "....\n", and some
// tools wrap it at 76 columns) stripped, so the key/dimension helpers see
// one clean payload. Appended to *out.
static void strip_whitespace(StrView s, Str *out) {
    str_reserve(out, out->len + s.len);
    for (size_t i = 0; i < s.len; i++)
        if (!is_space(s.ptr[i])) str_push(out, s.ptr[i]);
}

static int base64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

// Decodes at most `max_bytes` (<= 24) bytes from the front of a base64
// payload into `out`; returns how many.
static size_t base64_prefix(StrView b64, unsigned char *out, size_t max_bytes) {
    size_t n = 0;
    int acc = 0, bits = 0;
    for (size_t i = 0; i < b64.len; i++) {
        const char c = b64.ptr[i];
        if (c == '=') break;
        const int v = base64_value(c);
        if (v < 0) continue;
        // Only the low bits matter; masking keeps the shift from
        // overflowing on a long payload (the C++ int overflowed, but its
        // output bytes were the same low bits).
        acc = ((acc << 6) | v) & 0xFFFFFF;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[n++] = (unsigned char)((acc >> bits) & 0xFF);
            if (n >= max_bytes) break;
        }
    }
    return n;
}

// One-space-indented pretty printer matching `json.dump(nb, indent=1)`,
// what Jupyter itself writes -- so a notebook saved here diffs cleanly
// against one saved by Jupyter. json_dump is compact-only.
static void pretty_dump(const JsonValue *v, int depth, Str *out) {
    if (v->type == JSON_ARRAY) {
        if (v->len == 0) {
            str_append_cstr(out, "[]");
            return;
        }
        str_append_cstr(out, "[\n");
        for (size_t i = 0; i < v->len; i++) {
            for (int k = 0; k < depth + 1; k++) str_push(out, ' ');
            pretty_dump(&v->items[i], depth + 1, out);
            str_append_cstr(out, i + 1 < v->len ? ",\n" : "\n");
        }
        for (int k = 0; k < depth; k++) str_push(out, ' ');
        str_push(out, ']');
        return;
    }
    if (v->type == JSON_OBJECT) {
        if (v->nmembers == 0) {
            str_append_cstr(out, "{}");
            return;
        }
        str_append_cstr(out, "{\n");
        for (size_t i = 0; i < v->nmembers; i++) {
            for (int k = 0; k < depth + 1; k++) str_push(out, ' ');
            JsonValue key;
            json_init(&key);
            json_set_string(&key, str_view(&v->members[i].key));
            json_dump(out, &key);
            json_free(&key);
            str_append_cstr(out, ": ");
            pretty_dump(&v->members[i].value, depth + 1, out);
            str_append_cstr(out, i + 1 < v->nmembers ? ",\n" : "\n");
        }
        for (int k = 0; k < depth; k++) str_push(out, ' ');
        str_push(out, '}');
        return;
    }
    json_dump(out, v);
}

static void content_key_into(StrView data, Str *out) {
    char buf[17];
    nb_content_key(data, buf);
    str_set(out, sv_from_cstr(buf));
}

// *out must be initialized.
static void parse_output(const JsonValue *o, NbOutput *out) {
    json_copy(&out->raw, o);
    const StrView type = jstr(jget(o, "output_type"), "");
    if (sv_eq_cstr(type, "stream")) {
        out->kind = NB_OUT_STREAM;
        str_set(&out->name, jstr(jget(o, "name"), "stdout"));
        join_multiline(jget(o, "text"), &out->text);
    } else if (sv_eq_cstr(type, "error")) {
        out->kind = NB_OUT_ERROR;
        str_set(&out->ename, jstr(jget(o, "ename"), ""));
        str_set(&out->evalue, jstr(jget(o, "evalue"), ""));
        const JsonValue *tb = jget(o, "traceback");
        for (size_t i = 0; i < jlen(tb); i++) {
            if (!jis_string(&tb->items[i])) continue;
            if (out->text.len > 0) str_push(&out->text, '\n');
            str_append(&out->text, str_view(&tb->items[i].string));
        }
    } else {
        out->kind = sv_eq_cstr(type, "execute_result") ? NB_OUT_EXECUTE_RESULT : NB_OUT_DISPLAY_DATA;
        const JsonValue *ec = jget(o, "execution_count");
        if (jis_number(ec)) out->execution_count = jint(ec, 0);
        const JsonValue *data = jget(o, "data");
        const JsonValue *plain = json_object_get(data, SV_LIT("text/plain"));
        if (plain) {
            join_multiline(plain, &out->text);
            strip_trailing_newlines(&out->text);
        } else if (jis_object(data)) {
            // No text fallback: name the richest mime type we can't show so
            // the block isn't silently empty.
            for (size_t i = 0; i < data->nmembers; i++) {
                if (!sv_eq_cstr(str_view(&data->members[i].key), "image/png")) {
                    str_clear(&out->text);
                    str_push(&out->text, '<');
                    str_append(&out->text, str_view(&data->members[i].key));
                    str_append_cstr(&out->text, " output>");
                    break;
                }
            }
        }
        const JsonValue *png = json_object_get(data, SV_LIT("image/png"));
        if (png) {
            Str joined = STR_INIT;
            join_multiline(png, &joined);
            str_clear(&out->image_png);
            strip_whitespace(str_view(&joined), &out->image_png);
            str_free(&joined);
            content_key_into(str_view(&out->image_png), &out->image_key);
            nb_png_dimensions_from_base64(str_view(&out->image_png), &out->image_width, &out->image_height);
        }
    }
}

// Fills *o (null) with the output's nbformat JSON.
static void output_to_json(const NbOutput *out, JsonValue *o) {
    if (out->raw.type != JSON_NULL) {
        json_copy(o, &out->raw);
        return;
    }
    json_set_object(o);
    switch (out->kind) {
        case NB_OUT_STREAM:
            jset_str(o, "name", str_view(&out->name));
            jset_str(o, "output_type", SV_LIT("stream"));
            split_multiline(str_view(&out->text), jset(o, "text"));
            break;
        case NB_OUT_ERROR: {
            jset_str(o, "ename", str_view(&out->ename));
            jset_str(o, "evalue", str_view(&out->evalue));
            jset_str(o, "output_type", SV_LIT("error"));
            JsonValue *tb = jset(o, "traceback");
            json_set_array(tb);
            const StrView text = str_view(&out->text);
            if (text.len > 0) {
                size_t start = 0;
                for (;;) {
                    const size_t nl = sv_find_char(text, '\n', start);
                    json_set_string(json_array_push(tb), sv_sub(text, start, nl == SV_NPOS ? SV_NPOS : nl - start));
                    if (nl == SV_NPOS) break;
                    start = nl + 1;
                }
            }
            break;
        }
        case NB_OUT_EXECUTE_RESULT:
        case NB_OUT_DISPLAY_DATA: {
            JsonValue *data = jset(o, "data");
            json_set_object(data);
            if (out->image_png.len > 0) {
                Str png = str_from(str_view(&out->image_png));
                str_push(&png, '\n');
                jset_str(data, "image/png", str_view(&png));
                str_free(&png);
            }
            if (out->text.len > 0 || out->image_png.len == 0) split_multiline(str_view(&out->text), jset(data, "text/plain"));
            if (out->kind == NB_OUT_EXECUTE_RESULT) jset_int_or_null(o, "execution_count", out->execution_count);
            json_set_object(jset(o, "metadata"));
            jset_str(o, "output_type", out->kind == NB_OUT_EXECUTE_RESULT ? SV_LIT("execute_result") : SV_LIT("display_data"));
            break;
        }
    }
}

bool nb_is_ipynb_path(StrView path) { return ext_is(path, "ipynb"); }

// A splitmix64 stream seeded once from the OS (the C++ seeded an
// mt19937 from std::random_device); ids only need to be unlikely to
// collide within a notebook.
static uint64_t g_id_state;
static bool g_id_seeded;

static uint64_t id_next(void) {
    if (!g_id_seeded) {
        if (!os_random_bytes(&g_id_state, sizeof g_id_state)) g_id_state = (uint64_t)(uintptr_t)&g_id_state ^ 0x9E3779B97F4A7C15ULL;
        g_id_seeded = true;
    }
    uint64_t z = (g_id_state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Str nb_new_cell_id(void) {
    static const char kHex[] = "0123456789abcdef";
    Str id = STR_INIT;
    uint64_t r = id_next();
    for (int i = 0; i < 8; i++) {
        str_push(&id, kHex[r & 15u]);
        r >>= 4;
    }
    return id;
}

static void set_error(Str *error, const char *msg) {
    if (error) str_set(error, sv_from_cstr(msg));
}

bool nb_parse(StrView json_text, NbDoc *out, Str *error) {
    JsonValue root;
    json_init(&root);
    if (!json_parse(json_text, &root) || !jis_object(&root)) {
        set_error(error, "not valid JSON");
        json_free(&root);
        return false;
    }
    const JsonValue *cells = jget(&root, "cells");
    if (cells->type != JSON_ARRAY) {
        set_error(error, "no \"cells\" array (not an nbformat 4 notebook)");
        json_free(&root);
        return false;
    }
    NbDoc doc;
    nb_doc_init(&doc);
    doc.nbformat = jint(jget(&root, "nbformat"), 4);
    doc.nbformat_minor = jint(jget(&root, "nbformat_minor"), 5);
    if (jis_object(jget(&root, "metadata"))) json_copy(&doc.metadata, jget(&root, "metadata"));
    else json_set_object(&doc.metadata);
    for (size_t i = 0; i < cells->len; i++) {
        const JsonValue *c = &cells->items[i];
        if (!jis_object(c)) continue;
        NbCell cell;
        nb_cell_init(&cell);
        const StrView type = jstr(jget(c, "cell_type"), "code");
        cell.type = sv_eq_cstr(type, "code") ? NB_CELL_CODE : sv_eq_cstr(type, "markdown") ? NB_CELL_MARKDOWN : NB_CELL_RAW;
        str_set(&cell.id, jstr(jget(c, "id"), ""));
        if (cell.id.len == 0) {
            str_free(&cell.id);
            cell.id = nb_new_cell_id();
        }
        join_multiline(jget(c, "source"), &cell.source);
        strip_trailing_newlines(&cell.source);
        if (jis_object(jget(c, "metadata"))) json_copy(&cell.metadata, jget(c, "metadata"));
        else json_set_object(&cell.metadata);
        if (cell.type == NB_CELL_CODE) {
            const JsonValue *ec = jget(c, "execution_count");
            if (jis_number(ec)) cell.execution_count = jint(ec, 0);
            const JsonValue *outputs = jget(c, "outputs");
            for (size_t k = 0; k < jlen(outputs); k++) {
                if (!jis_object(&outputs->items[k])) continue;
                NbOutput o;
                nb_output_init(&o);
                parse_output(&outputs->items[k], &o);
                array_push(&cell.outputs, o);
            }
        }
        array_push(&doc.cells, cell);
    }
    json_free(&root);
    nb_doc_free(out);
    *out = doc;
    return true;
}

static const char *cell_type_name(NbCellType t) {
    return t == NB_CELL_CODE ? "code" : t == NB_CELL_MARKDOWN ? "markdown" : "raw";
}

void nb_serialize(const NbDoc *doc, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    JsonValue *cells = jset(&root, "cells");
    json_set_array(cells);
    for (size_t i = 0; i < doc->cells.len; i++) {
        const NbCell *cell = &doc->cells.items[i];
        JsonValue *c = json_array_push(cells);
        json_set_object(c);
        jset_str(c, "cell_type", sv_from_cstr(cell_type_name(cell->type)));
        if (cell->type == NB_CELL_CODE) jset_int_or_null(c, "execution_count", cell->execution_count);
        if (cell->id.len == 0) {
            Str id = nb_new_cell_id();
            jset_str(c, "id", str_view(&id));
            str_free(&id);
        } else {
            jset_str(c, "id", str_view(&cell->id));
        }
        jset_object_copy(c, "metadata", &cell->metadata);
        if (cell->type == NB_CELL_CODE) {
            JsonValue *outputs = jset(c, "outputs");
            json_set_array(outputs);
            for (size_t k = 0; k < cell->outputs.len; k++) output_to_json(&cell->outputs.items[k], json_array_push(outputs));
        }
        split_multiline(str_view(&cell->source), jset(c, "source"));
    }
    jset_object_copy(&root, "metadata", &doc->metadata);
    json_set_number(jset(&root, "nbformat"), doc->nbformat);
    json_set_number(jset(&root, "nbformat_minor"), doc->nbformat_minor);
    pretty_dump(&root, 0, out);
    str_push(out, '\n');
    json_free(&root);
}

// --- Text view -----------------------------------------------------------

const char *nb_cell_marker(NbCellType type) {
    switch (type) {
        case NB_CELL_MARKDOWN: return "# %% [markdown]";
        case NB_CELL_RAW: return "# %% [raw]";
        case NB_CELL_CODE: break;
    }
    return "# %%";
}

bool nb_parse_marker(StrView line, NbCellType *type) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    if (!sv_eq_cstr(sv_sub(line, i, 4), "# %%")) return false;
    const size_t after = i + 4;
    if (after < line.len && !is_space(line.ptr[after])) return false;
    const StrView rest = sv_tail(line, after);
    NbCellType t = NB_CELL_CODE;
    if (sv_find(rest, SV_LIT("[markdown]"), 0) != SV_NPOS || sv_find(rest, SV_LIT("[md]"), 0) != SV_NPOS) {
        t = NB_CELL_MARKDOWN;
    } else if (sv_find(rest, SV_LIT("[raw]"), 0) != SV_NPOS) {
        t = NB_CELL_RAW;
    }
    if (type) *type = t;
    return true;
}

void nb_to_lines(const NbDoc *doc, StrList *lines) {
    const size_t before = lines->len;
    for (size_t i = 0; i < doc->cells.len; i++) {
        const NbCell *cell = &doc->cells.items[i];
        if (i > 0) strlist_push(lines, SV_LIT(""));
        strlist_push_cstr(lines, nb_cell_marker(cell->type));
        const StrView src = str_view(&cell->source);
        if (src.len > 0) {
            size_t start = 0;
            for (;;) {
                const size_t nl = sv_find_char(src, '\n', start);
                strlist_push(lines, sv_sub(src, start, nl == SV_NPOS ? SV_NPOS : nl - start));
                if (nl == SV_NPOS) break;
                start = nl + 1;
            }
        }
    }
    if (lines->len == before) strlist_push_cstr(lines, nb_cell_marker(NB_CELL_CODE));
}

// Index of the first byte at or after `from` not in `set`, or SV_NPOS
// (std::string::find_first_not_of).
static size_t find_not_of(StrView s, const char *set, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (!strchr(set, s.ptr[i])) return i;
    return SV_NPOS;
}

static bool blank_from(StrView line, size_t from) {
    return from >= line.len || find_not_of(line, " \t\r", from) == SV_NPOS;
}

void nb_scan_cells(const StrView *lines, size_t nlines, NbSpanArray *out) {
    const int n = (int)nlines;
    int first_marker = -1;
    for (int r = 0; r < n; r++) {
        if (nb_parse_marker(lines[r], NULL)) {
            first_marker = r;
            break;
        }
    }
    const int lead_end = first_marker < 0 ? n : first_marker;
    bool lead_has_content = false;
    for (int r = 0; r < lead_end; r++) {
        if (!blank_from(lines[r], 0)) {
            lead_has_content = true;
            break;
        }
    }
    if (lead_has_content) {
        NbCellSpan s;
        nb_span_init(&s);
        s.marker_row = -1;
        s.first_row = 0;
        s.end_row = lead_end;
        s.type = NB_CELL_CODE;
        array_push(out, s);
    }
    if (first_marker < 0) return;
    int r = first_marker;
    while (r < n) {
        NbCellSpan s;
        nb_span_init(&s);
        s.marker_row = r;
        nb_parse_marker(lines[r], &s.type);
        s.first_row = r + 1;
        int e = r + 1;
        while (e < n && !nb_parse_marker(lines[e], NULL)) e++;
        s.end_row = e;
        array_push(out, s);
        r = e;
    }
}

// A body row of `span` with the chunk opener's prefix stripped.
static StrView span_body(const StrView *lines, const NbCellSpan *span, StrView bare, int r) {
    const StrView l = lines[r];
    const StrView indent = str_view(&span->indent);
    if (indent.len > 0 && sv_starts_with(l, indent)) return sv_tail(l, indent.len);
    if (bare.len > 0 && sv_starts_with(l, bare)) return sv_tail(l, bare.len);
    return l;
}

void nb_span_source(const StrView *lines, size_t nlines, const NbCellSpan *span, Str *out) {
    (void)nlines;
    // An indented or blockquoted chunk's code loses its opener's prefix,
    // as knitr's parse_block strips it (or the prefix without its trailing
    // spaces, for a bare `>` line).
    StrView bare = str_view(&span->indent);
    while (bare.len > 0 && (bare.ptr[bare.len - 1] == ' ' || bare.ptr[bare.len - 1] == '\t')) bare.len--;
    int end = span->end_row;
    while (end > span->first_row && blank_from(span_body(lines, span, bare, end - 1), 0)) end--;
    for (int r = span->first_row; r < end; r++) {
        if (r > span->first_row) str_push(out, '\n');
        str_append(out, span_body(lines, span, bare, r));
    }
}

int nb_span_at_row(const NbCellSpan *spans, size_t n, int row) {
    for (size_t i = 0; i < n; i++) {
        const int start = spans[i].marker_row >= 0 ? spans[i].marker_row : spans[i].first_row;
        int end = spans[i].end_row > start + 1 ? spans[i].end_row : start + 1;
        if (spans[i].close_row >= 0 && spans[i].close_row + 1 > end) end = spans[i].close_row + 1;
        if (row >= start && row < end) return (int)i;
    }
    return -1;
}

int nb_span_last_row(const NbCellSpan *span) {
    if (span->close_row >= 0) return span->close_row;
    if (span->end_row > span->first_row) return span->end_row - 1;
    return span->marker_row >= 0 ? span->marker_row : span->first_row;
}

// A new cell for `span` (source moved in), inheriting `above`'s kernel.
static NbCell fresh_cell(const NbCellSpan *span, Str *source, const NbCell *above, int *next_uid) {
    NbCell c;
    nb_cell_init(&c);
    c.type = span->type;
    c.id = nb_new_cell_id();
    c.source = *source;
    *source = (Str)STR_INIT;
    json_set_object(&c.metadata);
    c.uid = (*next_uid)++;
    // A new block runs on the previous block's kernel (see the header
    // comment); a cell with no explicit kernel passes that on too.
    if (above) {
        const StrView kernel = nb_cell_kernel(above);
        if (kernel.len > 0) nb_set_cell_kernel(&c, kernel);
    }
    return c;
}

// Takes `span`'s source (moved in) and type.
static void apply_span(NbCell *c, const NbCellSpan *span, Str *source) {
    str_free(&c->source);
    c->source = *source;
    *source = (Str)STR_INIT;
    if (c->type != span->type) {
        c->type = span->type;
        if (span->type != NB_CELL_CODE) {
            outputs_free(&c->outputs);
            c->execution_count = -1;
        }
    }
}

void nb_sync_from_lines(NbDoc *doc, const StrView *lines, size_t nlines, const NbCellSpan *spans, size_t nspans,
                        int *next_uid) {
    if (nspans == doc->cells.len) {
        for (size_t i = 0; i < nspans; i++) {
            Str source = STR_INIT;
            nb_span_source(lines, nlines, &spans[i], &source);
            apply_span(&doc->cells.items[i], &spans[i], &source);
            if (doc->cells.items[i].uid == 0) doc->cells.items[i].uid = (*next_uid)++;
        }
        return;
    }
    NbCellArray old = doc->cells;
    doc->cells = (NbCellArray)ARRAY_INIT;
    bool *used = (bool *)xcalloc(old.len ? old.len : 1, sizeof(bool));
    NbCellArray fresh = ARRAY_INIT;
    size_t search_from = 0;
    for (size_t s = 0; s < nspans; s++) {
        const NbCellSpan *span = &spans[s];
        Str source = STR_INIT;
        nb_span_source(lines, nlines, span, &source);
        bool matched = false;
        for (size_t i = search_from; i < old.len; i++) {
            if (used[i] || old.items[i].type != span->type || !sv_eq(str_view(&old.items[i].source), str_view(&source))) continue;
            used[i] = true;
            search_from = i + 1;
            array_push(&fresh, old.items[i]);
            nb_cell_init(&old.items[i]);  // moved out
            if (array_last(&fresh).uid == 0) array_last(&fresh).uid = (*next_uid)++;
            matched = true;
            break;
        }
        if (!matched) {
            NbCell c = fresh_cell(span, &source, fresh.len == 0 ? NULL : &array_last(&fresh), next_uid);
            array_push(&fresh, c);
        }
        str_free(&source);
    }
    free(used);
    cells_free(&old);
    doc->cells = fresh;
}

// --- R Markdown (.Rmd) ---------------------------------------------------

bool nb_is_rmd_path(StrView path) { return ext_is(path, "rmd"); }

static StrView trim_ascii(StrView s) {
    while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\r')) {
        s.ptr++;
        s.len--;
    }
    while (s.len > 0 && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r')) s.len--;
    return s;
}

static StrView unquote(StrView s) {
    if (s.len >= 2 && (s.ptr[0] == '"' || s.ptr[0] == '\'') && s.ptr[s.len - 1] == s.ptr[0]) return sv_sub(s, 1, s.len - 2);
    return s;
}

// knitr option lists are R argument lists: split on commas outside
// (), [], {} and quotes, so `fig.dim=c(5, 3)` stays one option. Each part
// trimmed, appended to *parts.
static void split_chunk_options(StrView s, StrList *parts) {
    Str cur = STR_INIT;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (quote) {
            str_push(&cur, c);
            if (c == '\\' && i + 1 < s.len) {
                str_push(&cur, s.ptr[++i]);
            } else if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            depth++;
        } else if ((c == ')' || c == ']' || c == '}') && depth > 0) {
            depth--;
        } else if (c == ',' && depth == 0) {
            strlist_push(parts, trim_ascii(str_view(&cur)));
            str_clear(&cur);
            continue;
        }
        str_push(&cur, c);
    }
    strlist_push(parts, trim_ascii(str_view(&cur)));
    str_free(&cur);
}

// knitr's chunk prefix: the indentation, tabs or blockquote markers
// (`[\t >]*`) before a fence's backticks, and where they end.
static size_t rmd_fence_prefix_end(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t' || line.ptr[i] == '>')) i++;
    return i;
}

// knitr's chunk.end: `[\t >]*` then three or more backticks and nothing
// else. `*opener` receives the prefix and backticks (the part a matching
// close must repeat exactly).
static bool is_rmd_fence_line(StrView line, StrView *opener) {
    const size_t i = rmd_fence_prefix_end(line);
    size_t j = i;
    while (j < line.len && line.ptr[j] == '`') j++;
    if (j - i < 3 || !blank_from(line, j)) return false;
    if (opener) *opener = sv_sub(line, 0, j);
    return true;
}

bool nb_parse_rmd_chunk_header(StrView line, NbRmdChunkHeader *out, int *fence_len) {
    // knitr's chunk.begin, `^[\t >]*```+\s*\{([a-zA-Z0-9_]+( *[ ,].*)?)\}\s*$`.
    const size_t prefix_end = rmd_fence_prefix_end(line);
    size_t after = prefix_end;
    while (after < line.len && line.ptr[after] == '`') after++;
    const int run = (int)(after - prefix_end);
    if (run < 3) return false;
    size_t i = after;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    if (i >= line.len || line.ptr[i] != '{') return false;
    const size_t close = sv_rfind_char(line, '}');
    if (close == SV_NPOS || close < i || !blank_from(line, close + 1)) return false;
    const StrView inner = sv_sub(line, i + 1, close - i - 1);
    size_t e = 0;
    while (e < inner.len && (isalnum((unsigned char)inner.ptr[e]) || inner.ptr[e] == '_')) e++;
    if (e == 0) return false;
    // The engine ends the braces or is followed by a space or comma:
    // `{r.x}` or `{r-1}` are not chunks to knitr.
    if (e < inner.len && inner.ptr[e] != ' ' && inner.ptr[e] != ',') return false;
    NbRmdChunkHeader h;
    nb_rmd_header_init(&h);
    str_set(&h.engine, sv_sub(inner, 0, e));
    str_set(&h.indent, sv_sub(line, 0, prefix_end));
    str_set(&h.fence, sv_sub(line, 0, after));
    // `{r label, ...}` and `{r, label, ...}` both name the chunk: drop
    // one leading comma so the label (if any) is the first option.
    StrView rest = trim_ascii(sv_tail(inner, e));
    if (rest.len > 0 && rest.ptr[0] == ',') rest = trim_ascii(sv_tail(rest, 1));
    if (rest.len > 0) {
        StrList parts = STRLIST_INIT;
        split_chunk_options(rest, &parts);
        for (size_t k = 0; k < parts.len; k++) {
            const StrView part = str_view(&parts.items[k]);
            if (part.len == 0) continue;
            const size_t eq = sv_find_char(part, '=', 0);
            if (eq == SV_NPOS) {
                if (k == 0) str_set(&h.label, unquote(part));
                continue;
            }
            const StrView key = trim_ascii(sv_sub(part, 0, eq));
            const StrView value = trim_ascii(sv_tail(part, eq + 1));
            if (sv_eq_cstr(key, "label")) str_set(&h.label, unquote(value));
            if (sv_eq_cstr(key, "eval") && (sv_eq_cstr(value, "FALSE") || sv_eq_cstr(value, "F"))) h.eval = false;
            NbOption opt = {str_from(key), str_from(value)};
            array_push(&h.options, opt);
        }
        strlist_free(&parts);
    }
    if (out) {
        nb_rmd_header_free(out);
        *out = h;
    } else {
        nb_rmd_header_free(&h);
    }
    if (fence_len) *fence_len = run;
    return true;
}

// A chunk opener at `row` whose prefix + backticks are exactly `fence`
// (knitr's match_chunk_begin); `more_ticks` also allows longer runs.
static bool opens_with(const StrView *lines, int row, StrView fence, bool more_ticks) {
    NbRmdChunkHeader h;
    nb_rmd_header_init(&h);
    bool r = false;
    if (nb_parse_rmd_chunk_header(lines[row], &h, NULL)) {
        const StrView f = str_view(&h.fence);
        if (more_ticks) {
            r = sv_starts_with(f, fence);
            for (size_t k = fence.len; r && k < f.len; k++)
                if (f.ptr[k] != '`') r = false;
        } else {
            r = sv_eq(f, fence);
        }
    }
    nb_rmd_header_free(&h);
    return r;
}

static bool exact_close(const StrView *lines, int row, StrView fence) {
    StrView f;
    return is_rmd_fence_line(lines[row], &f) && sv_eq(f, fence);
}

// Appends a Markdown span for rows [start, end) if any of them has text.
static void flush_prose(const StrView *lines, int start, int end, NbSpanArray *out) {
    bool content = false;
    for (int r = start; r < end && !content; r++) content = !blank_from(lines[r], 0);
    if (!content) return;
    NbCellSpan s;
    nb_span_init(&s);
    s.marker_row = -1;
    s.first_row = start;
    s.end_row = end;
    s.type = NB_CELL_MARKDOWN;
    array_push(out, s);
}

// Which lines are chunks is decided exactly as knitr's own splitter
// (knitr:::group_indices, 1.51) decides it, so what mep runs is what a knit
// runs -- including where that surprises: knitr knows nothing of plain
// fences, so a ```{r} quoted inside a ```` or ~~~ block *is* a chunk (the
// knitr way to show one literally is `r ''` before it). A chunk ends at a
// fence with exactly its opener's prefix and backticks; another fence
// line is part of the code if such a close follows (with no new chunk
// before it). A new opener with the same prefix and backticks inside a
// chunk starts a new chunk, leaving the first unclosed. Where knitr stops
// with "does not match the opening fence", any fence line closes the chunk.
void nb_scan_rmd_chunks(const StrView *lines, size_t nlines, NbSpanArray *out) {
    const int n = (int)nlines;
    int prose_start = 0;
    int r = 0;
    while (r < n) {
        NbRmdChunkHeader h;
        nb_rmd_header_init(&h);
        if (!nb_parse_rmd_chunk_header(lines[r], &h, NULL)) {
            r++;
            continue;
        }
        flush_prose(lines, prose_start, r, out);
        NbCellSpan s;
        nb_span_init(&s);
        s.marker_row = r;
        s.first_row = r + 1;
        s.type = NB_CELL_CODE;
        s.engine = h.engine;
        h.engine = (Str)STR_INIT;
        s.label = h.label;
        h.label = (Str)STR_INIT;
        s.eval = h.eval;
        s.indent = str_from(str_view(&h.indent));
        const StrView fence = str_view(&h.fence);
        int e = r + 1;
        int next = n;  // where scanning resumes
        bool closed = false;
        for (; e < n; e++) {
            if (opens_with(lines, e, fence, false)) {
                next = e;  // a new chunk; this one stays unclosed
                break;
            }
            if (!is_rmd_fence_line(lines[e], NULL)) continue;
            if (exact_close(lines, e, fence)) {
                closed = true;
                break;
            }
            int k = e + 1;
            while (k < n && !exact_close(lines, k, fence)) k++;
            if (k < n) {
                bool begin_between = false;
                for (int b = e + 1; b < k && !begin_between; b++) begin_between = opens_with(lines, b, fence, true);
                if (k == e + 1 || !begin_between) continue;  // just a line of code
            }
            closed = true;  // knitr would stop here; take it as the close
            break;
        }
        if (closed) {
            s.end_row = e;
            s.close_row = e;
            next = e + 1;
        } else {
            s.end_row = next;
            s.close_row = r > next - 1 ? r : next - 1;
        }
        array_push(out, s);
        nb_rmd_header_free(&h);
        r = next;
        prose_start = r;
    }
    flush_prose(lines, prose_start, n, out);
}

static void mask_rows(StrList *out, bool *masked, int n, int first, int last) {
    for (int r = first > 0 ? first : 0; r <= last && r < n; r++) {
        if (out->items[r].len) memset(out->items[r].ptr, ' ', out->items[r].len);
        masked[r] = true;
    }
}

void nb_mask_rmd_for_math(const StrView *lines, size_t nlines, StrList *result) {
    const int n = (int)nlines;
    StrList out = STRLIST_INIT;
    for (int r = 0; r < n; r++) strlist_push(&out, lines[r]);
    bool *masked = (bool *)xcalloc(nlines ? nlines : 1, sizeof(bool));
    // YAML front matter.
    if (n > 0 && sv_eq_cstr(trim_ascii(lines[0]), "---")) {
        int e = 1;
        while (e < n && !sv_eq_cstr(trim_ascii(lines[e]), "---") && !sv_eq_cstr(trim_ascii(lines[e]), "...")) e++;
        if (e < n) mask_rows(&out, masked, n, 0, e);
    }
    // Chunks, fences included.
    NbSpanArray spans = ARRAY_INIT;
    nb_scan_rmd_chunks(lines, nlines, &spans);
    for (size_t i = 0; i < spans.len; i++) {
        const NbCellSpan *sp = &spans.items[i];
        if (sp->type == NB_CELL_CODE)
            mask_rows(&out, masked, n, sp->marker_row, sp->close_row > sp->end_row - 1 ? sp->close_row : sp->end_row - 1);
    }
    nb_spans_free(&spans);
    // Plain ``` / ~~~ code shown in the prose.
    for (int r = 0; r < n; r++) {
        if (masked[r]) continue;
        const StrView l = lines[r];
        const size_t i = find_not_of(l, " \t>", 0);
        if (i == SV_NPOS || (l.ptr[i] != '`' && l.ptr[i] != '~')) continue;
        const char fence = l.ptr[i];
        size_t j = i;
        while (j < l.len && l.ptr[j] == fence) j++;
        if (j - i < 3) continue;
        int e = r + 1;
        for (; e < n; e++) {
            const StrView c = lines[e];
            const size_t a = find_not_of(c, " \t>", 0);
            size_t b = a;
            while (b != SV_NPOS && b < c.len && c.ptr[b] == fence) b++;
            if (a != SV_NPOS && b - a >= j - i && blank_from(c, b)) break;
        }
        mask_rows(&out, masked, n, r, e);
        r = e;
    }
    // Inline code: a run of N backticks to the next run of exactly N
    // (`r expr` included -- R, not math, whatever its $s).
    for (int r = 0; r < n; r++) {
        if (masked[r]) continue;
        Str *l = &out.items[r];
        size_t i = 0;
        while (i < l->len) {
            if (l->ptr[i] != '`') {
                i++;
                continue;
            }
            size_t j = i;
            while (j < l->len && l->ptr[j] == '`') j++;
            const size_t run = j - i;
            size_t k = j;
            size_t close = SV_NPOS;
            while (k < l->len) {
                if (l->ptr[k] != '`') {
                    k++;
                    continue;
                }
                size_t m = k;
                while (m < l->len && l->ptr[m] == '`') m++;
                if (m - k == run) {
                    close = m;
                    break;
                }
                k = m;
            }
            if (close == SV_NPOS) {
                i = j;  // an unmatched run is literal backticks
                continue;
            }
            memset(l->ptr + i, ' ', close - i);
            i = close;
        }
    }
    free(masked);
    for (size_t r = 0; r < out.len; r++) {
        array_push(result, out.items[r]);
    }
    free(out.items);
}

void nb_serialize_output_cache(const NbDoc *doc, const NbCellSpan *spans, size_t nspans, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    json_set_number(jset(&root, "version"), 1);
    JsonValue *cells = jset(&root, "cells");
    json_set_array(cells);
    for (size_t i = 0; i < doc->cells.len; i++) {
        const NbCell *cell = &doc->cells.items[i];
        if (cell->type != NB_CELL_CODE) continue;
        if (cell->outputs.len == 0 && cell->execution_count < 0) continue;
        JsonValue *c = json_array_push(cells);
        json_set_object(c);
        char hash[17];
        nb_content_key(str_view(&cell->source), hash);
        jset_str(c, "hash", sv_from_cstr(hash));
        jset_str(c, "label", i < nspans ? str_view(&spans[i].label) : SV_LIT(""));
        jset_int_or_null(c, "execution_count", cell->execution_count);
        JsonValue *outputs = jset(c, "outputs");
        json_set_array(outputs);
        for (size_t k = 0; k < cell->outputs.len; k++) output_to_json(&cell->outputs.items[k], json_array_push(outputs));
    }
    json_dump(out, &root);
    json_free(&root);
}

int nb_apply_output_cache(NbDoc *doc, StrView json_text) {
    JsonValue root;
    json_init(&root);
    if (json_text.len == 0 || !json_parse(json_text, &root) || !jis_object(&root)) {
        json_free(&root);
        return 0;
    }
    if (jint(jget(&root, "version"), 0) != 1) {
        json_free(&root);
        return 0;
    }
    const JsonValue *entries = jget(&root, "cells");
    const size_t nentries = jlen(entries);
    bool *used = (bool *)xcalloc(nentries ? nentries : 1, sizeof(bool));
    int restored = 0;
    for (size_t i = 0; i < doc->cells.len; i++) {
        NbCell *cell = &doc->cells.items[i];
        if (cell->type != NB_CELL_CODE) continue;
        char hash[17];
        nb_content_key(str_view(&cell->source), hash);
        size_t pick = nentries;
        for (size_t k = 0; k < nentries && pick == nentries; k++)
            if (!used[k] && sv_eq_cstr(jstr(jget(&entries->items[k], "hash"), ""), hash)) pick = k;
        if (pick == nentries) continue;
        used[pick] = true;
        const JsonValue *e = &entries->items[pick];
        outputs_free(&cell->outputs);
        const JsonValue *outputs = jget(e, "outputs");
        for (size_t k = 0; k < jlen(outputs); k++) {
            if (!jis_object(&outputs->items[k])) continue;
            NbOutput o;
            nb_output_init(&o);
            parse_output(&outputs->items[k], &o);
            array_push(&cell->outputs, o);
        }
        const JsonValue *ec = jget(e, "execution_count");
        cell->execution_count = jis_number(ec) ? jint(ec, 0) : -1;
        restored++;
    }
    free(used);
    json_free(&root);
    return restored;
}

// --- Per-cell kernels ----------------------------------------------------

StrView nb_metadata_kernel(const JsonValue *metadata) { return jstr(jget(metadata, NB_CELL_KERNEL_KEY), ""); }

StrView nb_cell_kernel(const NbCell *cell) { return nb_metadata_kernel(&cell->metadata); }

void nb_set_cell_kernel(NbCell *cell, StrView name) {
    if (!jis_object(&cell->metadata)) json_set_object(&cell->metadata);
    // `name` may point into the metadata being edited: copy it first.
    Str copy = str_from(name);
    json_set_string(jset(&cell->metadata, NB_CELL_KERNEL_KEY), str_view(&copy));
    str_free(&copy);
}

int nb_find_kernel(const NbKernelSpec *specs, size_t n, StrView name) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq(str_view(&specs[i].name), name)) return (int)i;
    return -1;
}

StrView nb_kernel_language_name(const NbKernelSpec *spec) {
    const StrView lang = str_view(&spec->language);
    if (sv_eq_cstr(lang, "py") || sv_eq_cstr(lang, "python")) return SV_LIT("python");
    if (sv_eq_cstr(lang, "js") || sv_eq_cstr(lang, "javascript")) return SV_LIT("javascript");
    if (sv_eq_cstr(lang, "r") || sv_eq_cstr(lang, "R")) return SV_LIT("r");
    if (lang.len > 0) return lang;
    return str_view(&spec->name);
}

static Str lower_ascii(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

Str nb_default_kernel(const JsonValue *doc_metadata, const NbKernelSpec *specs, size_t n) {
    const JsonValue *kernelspec = jget(doc_metadata, "kernelspec");
    const StrView name = jstr(jget(kernelspec, "name"), "");
    if (name.len > 0 && nb_find_kernel(specs, n, name) >= 0) return str_from(name);
    Str language = lower_ascii(jstr(jget(kernelspec, "language"), ""));
    if (language.len == 0) {
        str_free(&language);
        language = lower_ascii(jstr(jget(jget(doc_metadata, "language_info"), "name"), ""));
    }
    if (language.len > 0) {
        for (size_t i = 0; i < n; i++) {
            Str lang_name = lower_ascii(nb_kernel_language_name(&specs[i]));
            Str spec_name = lower_ascii(str_view(&specs[i].name));
            const bool hit = sv_eq(str_view(&lang_name), str_view(&language)) || sv_eq(str_view(&spec_name), str_view(&language));
            str_free(&lang_name);
            str_free(&spec_name);
            if (hit) {
                str_free(&language);
                return str_from(str_view(&specs[i].name));
            }
        }
    }
    str_free(&language);
    if (n > 0) return str_from(str_view(&specs[0].name));
    return str_from_cstr("python3");
}

bool nb_script_exit_output(int exit_code, StrView command, NbOutput *out) {
    if (exit_code == 0) return false;
    out->kind = NB_OUT_ERROR;
    if (exit_code < 0) {
        str_set(&out->ename, SV_LIT("KernelError"));
        str_set(&out->evalue, SV_LIT("could not start "));
        str_append(&out->evalue, command);
    } else {
        str_set(&out->ename, SV_LIT("ExitStatus"));
        str_set(&out->evalue, command);
        str_appendf(&out->evalue, " exited with status %d", exit_code);
    }
    str_set(&out->text, str_view(&out->ename));
    str_append_cstr(&out->text, ": ");
    str_append(&out->text, str_view(&out->evalue));
    return true;
}

void nb_append_script_exit(NbCell *cell, int exit_code, StrView command) {
    NbOutput err;
    nb_output_init(&err);
    if (nb_script_exit_output(exit_code, command, &err)) nb_append_output(cell, &err);
    nb_output_free(&err);
}

// --- Output display ------------------------------------------------------

void nb_strip_ansi(StrView s, Str *out) {
    str_reserve(out, out->len + s.len);
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '\x1b' && i + 1 < s.len && s.ptr[i + 1] == '[') {
            size_t j = i + 2;
            while (j < s.len && !(s.ptr[j] >= 0x40 && s.ptr[j] <= 0x7E)) j++;
            i = j;  // skip the final byte too
            continue;
        }
        if (s.ptr[i] != '\r') str_push(out, s.ptr[i]);
    }
}

// The display lines of `text` (when `lines` is non-null) and their count,
// truncation line included.
static int text_display(StrView raw, StrList *lines) {
    Str text = STR_INIT;
    nb_strip_ansi(raw, &text);
    int count = 0;
    if (text.len > 0) {
        const StrView t = str_view(&text);
        size_t start = 0;
        int total = 0;
        while (start <= t.len) {
            const size_t nl = sv_find_char(t, '\n', start);
            const StrView line = sv_sub(t, start, nl == SV_NPOS ? SV_NPOS : nl - start);
            const bool last = nl == SV_NPOS;
            // A stream's trailing newline (print's own) isn't an extra blank
            // display line.
            if (!(last && line.len == 0 && total > 0)) {
                if (total < NB_MAX_OUTPUT_LINES) {
                    if (lines) strlist_push(lines, line);
                    count++;
                }
                total++;
            }
            if (last) break;
            start = nl + 1;
        }
        if (total > NB_MAX_OUTPUT_LINES) {
            if (lines) {
                Str more = STR_INIT;
                str_appendf(&more, "... (%d more lines)", total - NB_MAX_OUTPUT_LINES);
                strlist_push(lines, str_view(&more));
                str_free(&more);
            }
            count++;
        }
    }
    str_free(&text);
    return count;
}

void nb_text_display_lines(StrView text, StrList *lines) { text_display(text, lines); }

void nb_output_display_lines(const NbOutput *out, StrList *lines) {
    if (out->image_png.len > 0) return;
    text_display(str_view(&out->text), lines);
}

int nb_image_slots(int width, int height, double char_aspect) {
    if (width <= 0 || height <= 0) return 20;
    if (char_aspect <= 0.0) char_aspect = NB_DEFAULT_CHAR_ASPECT;
    // Height at NB_IMAGE_WIDTH_CHARS wide, in line-heights.
    const double h_chars = (double)NB_IMAGE_WIDTH_CHARS * char_aspect * (double)height / (double)width;
    const int slots = to_int_x86(h_chars + 0.999);
    const int capped = slots < NB_IMAGE_MAX_SLOTS ? slots : NB_IMAGE_MAX_SLOTS;
    return capped > NB_IMAGE_MIN_SLOTS ? capped : NB_IMAGE_MIN_SLOTS;
}

int nb_text_output_slots(StrView text) { return text_display(text, NULL); }

int nb_output_slots(const NbOutput *out, double char_aspect) {
    if (out->image_png.len > 0) return nb_image_slots(out->image_width, out->image_height, char_aspect);
    return nb_text_output_slots(str_view(&out->text));
}

int nb_cell_output_slots(const NbCell *cell, double char_aspect) {
    if (cell->type != NB_CELL_CODE) return 0;
    int total = 0;
    for (size_t i = 0; i < cell->outputs.len; i++) total += nb_output_slots(&cell->outputs.items[i], char_aspect);
    return total;
}

bool nb_png_dimensions_from_base64(StrView b64, int *width, int *height) {
    unsigned char head[24];
    static const unsigned char kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (base64_prefix(b64, head, 24) < 24) return false;
    if (memcmp(head, kSig, 8) != 0) return false;
    if (head[12] != 'I' || head[13] != 'H' || head[14] != 'D' || head[15] != 'R') return false;
    const uint32_t w = ((uint32_t)head[16] << 24) | ((uint32_t)head[17] << 16) | ((uint32_t)head[18] << 8) | head[19];
    const uint32_t h = ((uint32_t)head[20] << 24) | ((uint32_t)head[21] << 16) | ((uint32_t)head[22] << 8) | head[23];
    if (w == 0 || h == 0 || w > 65535 || h > 65535) return false;
    if (width) *width = (int)w;
    if (height) *height = (int)h;
    return true;
}

void nb_content_key(StrView data, char buf[17]) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < data.len; i++) {
        hash ^= (unsigned char)data.ptr[i];
        hash *= 1099511628211ULL;
    }
    snprintf(buf, 17, "%016llx", (unsigned long long)hash);
}

bool nb_stream_merges(NbOutputKind last_kind, StrView last_name, bool last_raw_null, NbOutputKind kind, StrView name) {
    return kind == NB_OUT_STREAM && last_kind == NB_OUT_STREAM && sv_eq(last_name, name) && last_raw_null;
}

size_t nb_stream_keep(size_t have_len, size_t add_len, bool *note) {
    *note = false;
    if (have_len >= NB_MAX_STREAM_BYTES) return 0;  // already truncated
    if (have_len + add_len > NB_MAX_STREAM_BYTES) {
        *note = true;
        return NB_MAX_STREAM_BYTES - have_len;
    }
    return add_len;
}

void nb_append_output(NbCell *cell, NbOutput *out) {
    if (cell->outputs.len > 0) {
        NbOutput *last = &array_last(&cell->outputs);
        if (nb_stream_merges(last->kind, str_view(&last->name), last->raw.type == JSON_NULL, out->kind, str_view(&out->name))) {
            bool note = false;
            const size_t keep = nb_stream_keep(last->text.len, out->text.len, &note);
            str_append_n(&last->text, out->text.ptr, keep);
            if (note) str_append_cstr(&last->text, NB_STREAM_TRUNCATED_NOTE);
            nb_output_free(out);
            return;
        }
    }
    if (out->kind == NB_OUT_STREAM) {
        bool note = false;
        str_truncate(&out->text, nb_stream_keep(0, out->text.len, &note));
        if (note) str_append_cstr(&out->text, NB_STREAM_TRUNCATED_NOTE);
    }
    array_push(&cell->outputs, *out);
    nb_output_init(out);
}

// --- Kernel wire protocol ------------------------------------------------

bool nb_parse_kernel_message(StrView line, NbKernelMessage *out) {
    JsonValue j;
    json_init(&j);
    if (!json_parse(line, &j) || !jis_object(&j)) {
        json_free(&j);
        return false;
    }
    NbKernelMessage m;
    nb_kernel_message_init(&m);
    str_set(&m.type, jstr(jget(&j, "type"), ""));
    if (m.type.len == 0) {
        nb_kernel_message_free(&m);
        json_free(&j);
        return false;
    }
    if (jis_number(jget(&j, "id"))) m.id = jint(jget(&j, "id"), 0);
    str_set(&m.name, jstr(jget(&j, "name"), ""));
    str_set(&m.text, jstr(jget(&j, "text"), ""));
    strip_whitespace(jstr(jget(&j, "png"), ""), &m.png);
    str_set(&m.ename, jstr(jget(&j, "ename"), ""));
    str_set(&m.evalue, jstr(jget(&j, "evalue"), ""));
    const JsonValue *tb = jget(&j, "traceback");
    for (size_t i = 0; i < jlen(tb); i++)
        if (jis_string(&tb->items[i])) strlist_push(&m.traceback, str_view(&tb->items[i].string));
    if (jis_number(jget(&j, "execution_count"))) m.execution_count = jint(jget(&j, "execution_count"), 0);
    str_set(&m.python, jstr(jget(&j, "python"), ""));
    json_free(&j);
    nb_kernel_message_free(out);
    *out = m;
    return true;
}

void nb_kernel_execute_request(int id, StrView code, Str *out) {
    JsonValue j;
    json_init(&j);
    json_set_object(&j);
    jset_str(&j, "op", SV_LIT("execute"));
    json_set_number(jset(&j, "id"), id);
    jset_str(&j, "code", code);
    json_dump(out, &j);
    str_push(out, '\n');
    json_free(&j);
}

const char *nb_kernel_shutdown_request(void) { return "{\"op\":\"shutdown\"}\n"; }

// src/embed/kernels/python_kernel.py, embedded at configure time. Kept
// dependency-free (stdlib only); matplotlib is optional and only touched
// once user code has imported it.
const char *nb_kernel_script(void) { return kEmbed_kernels_python_kernel_py; }

// src/embed/kernels/r_kernel.R, like nb_kernel_script(). Needs only base R
// plus jsonlite (which rmarkdown itself depends on, so any setup that can
// knit an .Rmd has it); exits with a stderr line naming it otherwise,
// which KernelProc::last_error puts on the status line.
const char *nb_r_kernel_script(void) { return kEmbed_kernels_r_kernel_R; }
