// pdfTeX's primitives for the engine (mep-pdftex.ch calls these): the
// expandable string and file primitives, \pdfprimitive, the font character
// codes, and the commands that make PDF objects and whatsit nodes. The PDF
// file itself is written by tex_pdf_out.c. Written from the pdfTeX
// manual's description of each primitive.

#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE  // gmtime_r, localtime_r, tm_gmtoff, clock_gettime (tex_time.h)
#endif

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/str.h"
#include "pdf_crypt.h"
#include "tex/tex_regex.h"
#include "tex/tex_resolver.h"
#include "tex/tex_time.h"
#include "tex/tex_accessors.h"

enum { kPdfNodeSize = 6 };  // every pdfTeX whatsit: dims at +1..+3, data index at +4, tokens at +5

static void append_hex2(Str *s, unsigned v) {
    static const char kDigits[] = "0123456789ABCDEF";
    str_push(s, kDigits[(v >> 4) & 15]);
    str_push(s, kDigits[v & 15]);
}

// D:YYYYMMDDHHmmSS+HH'mm' (or Z), as pdfTeX writes dates.
static Str pdf_date(time_t t, bool utc) {
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    if (utc) {
        tex_utc_time(t, &tmv);
    } else {
        tex_local_time(t, &tmv);
    }
    char buf[64];
    snprintf(buf, sizeof buf, "D:%04d%02d%02d%02d%02d%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    Str s = str_from_cstr(buf);
    if (utc) {
        str_push(&s, 'Z');
        return s;
    }
    const long off = tex_utc_offset(&tmv);
    if (off == 0) {
        str_push(&s, 'Z');
        return s;
    }
    const long a = off < 0 ? -off : off;
    snprintf(buf, sizeof buf, "%c%02ld'%02ld'", off < 0 ? '-' : '+', a / 3600, (a / 60) % 60);
    str_append_cstr(&s, buf);
    return s;
}

// The time pdfTeX dates things by: SOURCE_DATE_EPOCH when it is set (as
// TeX Live does for the creation date), else now.
static time_t pdf_now(bool *utc) {
    const char *e = getenv("SOURCE_DATE_EPOCH");
    if (e && *e) {
        *utc = true;
        return (time_t)atoll(e);
    }
    *utc = false;
    return time(NULL);
}

// MD5 in uppercase hex, as \pdfmdfivesum gives it.
static Str md5_hex(StrView data) {
    unsigned char d[16];
    pdfcrypt_md5(data, d);
    Str out = STR_INIT;
    for (int k = 0; k < 16; k++) append_hex2(&out, d[k]);
    return out;
}

// Puts a C string back into the input (tex_insert_string for literals).
static void insert_cstr(TexEngine *E, const char *s) { tex_insert_string(E, sv_from_cstr(s)); }

// Puts a number back into the input, as std::to_string spelled it.
static void insert_i64(TexEngine *E, long long v) {
    char buf[32];
    snprintf(buf, sizeof buf, "%lld", v);
    insert_cstr(E, buf);
}

// --- The state ------------------------------------------------------------------------------

void tex_pdf_object_init(TexPdfObject *o) {
    memset(o, 0, sizeof *o);
    o->kind = TEX_PDF_OBJ_RAW;
    o->page = 1;
    o->pages = 1;
}

void tex_pdf_object_free(TexPdfObject *o) {
    str_free(&o->content);
    str_free(&o->attr);
    str_free(&o->resources);
    str_free(&o->file);
}

void tex_pdf_map_entry_init(TexPdfMapEntry *m) {
    memset(m, 0, sizeof *m);
    m->extend = 1;
    m->embed = true;
}

void tex_pdf_map_entry_free(TexPdfMapEntry *m) {
    str_free(&m->tfm);
    str_free(&m->ps_name);
    str_free(&m->font_file);
    str_free(&m->enc_file);
}

static void color_stack_free(TexPdfColorStack *c) {
    strlist_free(&c->stack);
    str_free(&c->initial);
}

static void outline_free(TexPdfOutline *o) {
    str_free(&o->title);
    str_free(&o->attr);
    str_free(&o->action);
}

static void vf_free(TexPdfVirtualFont *v) {
    intmap_free(&v->fonts);
    for (size_t i = 0; i < intmap_len(&v->packets); i++) str_free((Str *)intmap_value_at(&v->packets, i));
    intmap_free(&v->packets);
}

static void free_str_values_s(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) str_free((Str *)strmap_value_at(m, i));
}

static void free_str_values_i(IntMap *m) {
    for (size_t i = 0; i < intmap_len(m); i++) str_free((Str *)intmap_value_at(m, i));
}

void tex_pdf_state_init(TexPdfState *s) {
    memset(s, 0, sizeof *s);
    s->next_obj = 1;
    intmap_init(&s->vf_of_font, sizeof(int32_t));
    strmap_init(&s->glyph_to_unicode, sizeof(Str));
    intmap_init(&s->font_expand, sizeof(TexPdfFontExpand));
    intmap_init(&s->expanded_fonts, sizeof(int32_t));
    intmap_init(&s->expanded_of, sizeof(uint64_t));
    intmap_init(&s->font_copy_of, sizeof(int32_t));
    intmap_init(&s->letterspace, sizeof(int32_t));
    intmap_init(&s->font_char_codes, sizeof(int32_t));
    intmap_init(&s->font_attrs, sizeof(Str));
    intmap_init(&s->page_objs, sizeof(int32_t));
    strmap_init(&s->font_by_tfm, sizeof(int32_t));
    strmap_init(&s->map, sizeof(TexPdfMapEntry));
    strmap_init(&s->named_dests, sizeof(int32_t));
    intmap_init(&s->num_dests, sizeof(int32_t));
    strmap_init(&s->special_names, sizeof(int32_t));
    intmap_init(&s->special_objs, sizeof(Str));
    intmap_init(&s->special_streams, sizeof(TexPdfStream));
    // stack 0 is pdfTeX's own: \pdfcolorstack 0 is always there
    TexPdfColorStack c;
    memset(&c, 0, sizeof c);
    c.page_start = true;
    c.direct = true;
    c.initial = str_from_cstr("0 g 0 G");
    array_push(&s->colorstacks, c);
}

void tex_pdf_state_free(TexPdfState *s) {
    for (size_t i = 0; i < s->objects.len; i++) tex_pdf_object_free(&s->objects.items[i]);
    array_free(&s->objects);
    for (size_t i = 0; i < s->nodes.len; i++) str_free(&s->nodes.items[i].text);
    array_free(&s->nodes);
    array_free(&s->free_nodes);
    for (size_t i = 0; i < s->page_links.len; i++) {
        str_free(&s->page_links.items[i].head);
        str_free(&s->page_links.items[i].tail);
    }
    array_free(&s->page_links);
    intmap_free(&s->vf_of_font);
    for (size_t i = 0; i < s->vfs.len; i++) vf_free(&s->vfs.items[i]);
    array_free(&s->vfs);
    str_free(&s->info);
    str_free(&s->catalog);
    str_free(&s->names);
    str_free(&s->trailer);
    str_free(&s->trailer_id);
    str_free(&s->catalog_openaction);
    for (size_t i = 0; i < s->outlines.len; i++) outline_free(&s->outlines.items[i]);
    array_free(&s->outlines);
    strlist_free(&s->map_lines);
    for (size_t i = 0; i < s->colorstacks.len; i++) color_stack_free(&s->colorstacks.items[i]);
    array_free(&s->colorstacks);
    free_str_values_s(&s->glyph_to_unicode);
    strmap_free(&s->glyph_to_unicode);
    for (size_t i = 0; i < s->matches.len; i++) str_free(&s->matches.items[i].text);
    array_free(&s->matches);
    intmap_free(&s->font_expand);
    intmap_free(&s->expanded_fonts);
    intmap_free(&s->expanded_of);
    intmap_free(&s->font_copy_of);
    intmap_free(&s->letterspace);
    intmap_free(&s->font_char_codes);
    free_str_values_i(&s->font_attrs);
    intmap_free(&s->font_attrs);
    intmap_free(&s->page_objs);
    str_free(&s->out);
    array_free(&s->offsets);
    array_free(&s->page_list);
    strmap_free(&s->font_by_tfm);
    for (size_t i = 0; i < s->fonts.len; i++) str_free(&s->fonts.items[i].tfm);
    array_free(&s->fonts);
    for (size_t i = 0; i < strmap_len(&s->map); i++) tex_pdf_map_entry_free((TexPdfMapEntry *)strmap_value_at(&s->map, i));
    strmap_free(&s->map);
    strmap_free(&s->named_dests);
    intmap_free(&s->num_dests);
    strmap_free(&s->special_names);
    free_str_values_i(&s->special_objs);
    intmap_free(&s->special_objs);
    for (size_t i = 0; i < intmap_len(&s->special_streams); i++) {
        TexPdfStream *st = (TexPdfStream *)intmap_value_at(&s->special_streams, i);
        str_free(&st->dict);
        str_free(&st->data);
    }
    intmap_free(&s->special_streams);
    str_free(&s->catalog_extra);
    str_free(&s->info_extra);
    memset(s, 0, sizeof *s);
}

// --- Small helpers ----------------------------------------------------------------------

Str tex_tokens_to_string(TexEngine *E, int32_t list) {
    const int32_t saved = E->selector;
    E->selector = tc_new_string;
    const int32_t b = E->pool_ptr;
    tex_show_token_list(E, list, tc_null, E->pool_size - E->pool_ptr);
    E->selector = saved;
    Str s = STR_INIT;
    str_reserve(&s, (size_t)(E->pool_ptr - b));
    for (int32_t k = b; k < E->pool_ptr; k++) str_push(&s, (char)TEX_AT(E, str_pool, k));
    E->pool_ptr = b;
    return s;
}

int32_t tex_scan_toks_list(TexEngine *E, bool expand) {
    // scan_toks leaves its list in def_ref, which the command that is
    // expanding us (\message, \edef, \write ...) still needs.
    const int32_t saved = E->def_ref;
    tex_scan_toks(E, false, expand);
    const int32_t r = E->def_ref;
    E->def_ref = saved;
    return r;
}

Str tex_scan_pdf_text(TexEngine *E, bool expand) {
    // A <general text>; the list starts with its reference count.
    const int32_t r = tex_scan_toks_list(E, expand);
    Str s = tex_tokens_to_string(E, link(r));
    tex_flush_list(E, r);
    return s;
}

// tex_scan_pdf_text appended to `out` (followed by `tail`, when not NULL).
static void append_pdf_text(TexEngine *E, Str *out, bool expand, const char *tail) {
    Str t = tex_scan_pdf_text(E, expand);
    str_append(out, str_view(&t));
    if (tail) str_append_cstr(out, tail);
    str_free(&t);
}

void tex_insert_string(TexEngine *E, StrView s) {
    const int32_t b = E->pool_ptr;
    for (size_t i = 0; i < s.len; i++) {
        if (E->pool_ptr >= E->pool_size) break;
        TEX_AT(E, str_pool, E->pool_ptr++) = (uint8_t)s.ptr[i];
    }
    link(garbage()) = tex_str_toks(E, b);
    tex_begin_token_list(E, link(temp_head()), tc_inserted);
}

bool tex_scan_kw(TexEngine *E, const char *kw) { return tex_scan_keyword(E, tex_pool_string(E, kw)); }

void tex_scan_pdf_rule_spec(TexEngine *E, int32_t *w, int32_t *h, int32_t *d) {
    for (;;) {
        if (tex_scan_kw(E, "width")) {
            tex_scan_dimen(E, false, false, false);
            *w = E->cur_val;
        } else if (tex_scan_kw(E, "height")) {
            tex_scan_dimen(E, false, false, false);
            *h = E->cur_val;
        } else if (tex_scan_kw(E, "depth")) {
            tex_scan_dimen(E, false, false, false);
            *d = E->cur_val;
        } else {
            break;
        }
    }
}

int32_t tex_pdf_new_obj(TexEngine *E, TexPdfObjectKind kind) {
    TexPdfState *s = &E->pdf_;
    const int32_t n = s->next_obj++;
    if ((int32_t)s->objects.len <= n) {
        const size_t old = s->objects.len;
        array_resize(&s->objects, (size_t)n + 1);
        for (size_t i = old; i < s->objects.len; i++) tex_pdf_object_init(&s->objects.items[i]);
    }
    TexPdfObject *o = &s->objects.items[n];
    tex_pdf_object_free(o);
    tex_pdf_object_init(o);
    o->kind = kind;
    o->num = n;
    return n;
}

TexPdfObject *tex_pdf_obj(TexEngine *E, int32_t n) {
    if (n <= 0 || n >= (int32_t)E->pdf_.objects.len) return NULL;
    return &E->pdf_.objects.items[n];
}

// A fresh TexPdfNode: one given back by free_pdf_whatsit, else a new one.
static int32_t pdf_node_alloc(TexEngine *E, bool clear) {
    TexPdfState *s = &E->pdf_;
    int32_t k;
    if (s->free_nodes.len > 0) {
        k = array_pop(&s->free_nodes);
        if (clear) {
            str_free(&s->nodes.items[k].text);
            memset(&s->nodes.items[k], 0, sizeof s->nodes.items[k]);
        }
    } else {
        k = (int32_t)s->nodes.len;
        TexPdfNode fresh;
        memset(&fresh, 0, sizeof fresh);
        array_push(&s->nodes, fresh);
    }
    return k;
}

int32_t tex_new_pdf_node(TexEngine *E, int32_t sub) {
    tex_new_whatsit(E, sub, kPdfNodeSize);
    const int32_t p = tail();
    width(p) = tc_null_flag;
    depth(p) = tc_null_flag;
    height(p) = tc_null_flag;
    const int32_t k = pdf_node_alloc(E, true);
    E->pdf_.nodes.items[k].used = true;
    TEX_MEM(p + 4).int_ = k;
    link(p + 5) = tc_null;
    info(p + 5) = 0;
    return p;
}

TexPdfNode *tex_pdf_node(TexEngine *E, int32_t p) { return &E->pdf_.nodes.items[(size_t)TEX_MEM(p + 4).int_]; }

Str tex_find_input_file(TexEngine *E, StrView name) {
    // as kpathsea finds \input files for pdfTeX's file primitives and
    // images: `.tex' added when the name has no extension, then as given
    // (in tex/ and the font trees)
    if (!E->resolver) return str_from(name);
    Str path = tex_resolver_find(E->resolver, name, TEX_RESOLVE_TEX);
    if (path.len == 0) {
        str_free(&path);
        path = tex_resolver_find(E->resolver, name, TEX_RESOLVE_OTHER);
    }
    return path;
}

// --- \pdfprimitive and \ifpdfprimitive ---------------------------------------------------------
//
// Each primitive gets a twin control sequence when it is defined (in
// INITEX, so the twins are in the format): the primitive's name behind a
// prefix no input can produce. \pdfprimitive\foo reads the twin of \foo;
// \ifpdfprimitive\foo asks whether \foo still means what its twin does.

static const char kPrimPrefix[] = "\x7fprim:";

int32_t tex_primitive_twin(TexEngine *E, int32_t cs, bool make) {
    Str full = str_from_cstr(kPrimPrefix);
    if (cs >= tc_single_base && cs < tc_null_cs) {
        str_push(&full, (char)(cs - tc_single_base));
    } else if (cs >= tc_hash_base && cs < tc_undefined_control_sequence) {
        const int32_t s = text(cs);
        if (s <= 0 || s >= E->str_ptr) {
            str_free(&full);
            return tc_undefined_control_sequence;
        }
        for (int32_t k = TEX_AT(E, str_start, s); k < TEX_AT(E, str_start, s + 1); k++)
            str_push(&full, (char)TEX_AT(E, str_pool, k));
    } else {
        str_free(&full);
        return tc_undefined_control_sequence;
    }
    if (E->first + (int32_t)full.len >= E->buf_size) {
        str_free(&full);
        return tc_undefined_control_sequence;
    }
    for (size_t k = 0; k < full.len; k++) TEX_AT(E, buffer, E->first + (int32_t)k) = (uint8_t)full.ptr[k];
    const bool saved = E->no_new_control_sequence;
    E->no_new_control_sequence = !make;
    const int32_t t = tex_id_lookup(E, E->first, (int32_t)full.len);
    E->no_new_control_sequence = saved;
    str_free(&full);
    return t;
}

void tex_store_primitive(TexEngine *E, int32_t cs) {
    const int32_t t = tex_primitive_twin(E, cs, true);
    if (t == tc_undefined_control_sequence) return;
    eq_level(t) = tc_level_one;
    eq_type(t) = eq_type(cs);
    equiv(t) = equiv(cs);
}

void tex_pdf_primitive_expand(TexEngine *E) {
    const int32_t saved = E->scanner_status;
    E->scanner_status = tc_normal;
    tex_get_token(E);
    E->scanner_status = saved;
    if (E->cur_cs != 0) {
        const int32_t t = tex_primitive_twin(E, E->cur_cs, false);
        if (t != tc_undefined_control_sequence && eq_type(t) != tc_undefined_cs) {
            E->cur_tok = tc_cs_token_flag + t;
            tex_back_input(E);
            return;
        }
    }
    tex_print_err_str(E, "Missing primitive name");
    tex_set_help(E, 2, "The control sequence marked <to be read again> does not",
                 "represent any known primitive.");
    tex_back_error(E);
}

bool tex_pdf_if_primitive(TexEngine *E) {
    const int32_t saved = E->scanner_status;
    E->scanner_status = tc_normal;
    tex_get_next(E);
    E->scanner_status = saved;
    if (E->cur_cs == 0) return false;
    const int32_t t = tex_primitive_twin(E, E->cur_cs, false);
    if (t == tc_undefined_control_sequence || eq_type(t) == tc_undefined_cs) return false;
    return eq_type(E->cur_cs) == eq_type(t) && equiv(E->cur_cs) == equiv(t);
}

// --- Font character codes ------------------------------------------------------------------

// The key of (code, font, char) in font_char_codes: code << 40 | font << 8 | char.
static int64_t font_char_key(int32_t code, int32_t fnt, int32_t chr) {
    return (int64_t)((uint64_t)(int64_t)code << 40) | (int64_t)((uint64_t)(int64_t)fnt << 8) | chr;
}

int32_t tex_font_char_code(TexEngine *E, int32_t code, int32_t fnt, int32_t chr) {
    const int32_t *v = (const int32_t *)intmap_get(&E->pdf_.font_char_codes, (uint64_t)font_char_key(code, fnt, chr));
    if (v) return *v;
    return code == tc_ef_code_base ? 1000 : 0;  // \efcode defaults to 1000
}

void tex_set_font_char_code(TexEngine *E, int32_t code, int32_t fnt, int32_t chr, int32_t v) {
    *(int32_t *)intmap_put(&E->pdf_.font_char_codes, (uint64_t)font_char_key(code, fnt, chr), NULL) = v;
}

// --- Printing command names -------------------------------------------------------------------

void tex_print_pdf_convert(TexEngine *E, int32_t chr) {
    const char *n = "pdfstrcmp";
    switch (chr) {
    case tc_expanded_code: n = "expanded"; break;
    case tc_pdftex_revision_code: n = "pdftexrevision"; break;
    case tc_pdftex_banner_code: n = "pdftexbanner"; break;
    case tc_pdf_font_name_code: n = "pdffontname"; break;
    case tc_pdf_font_objnum_code: n = "pdffontobjnum"; break;
    case tc_pdf_font_size_code: n = "pdffontsize"; break;
    case tc_pdf_page_ref_code: n = "pdfpageref"; break;
    case tc_pdf_xform_name_code: n = "pdfxformname"; break;
    case tc_pdf_escape_string_code: n = "pdfescapestring"; break;
    case tc_pdf_escape_name_code: n = "pdfescapename"; break;
    case tc_pdf_escape_hex_code: n = "pdfescapehex"; break;
    case tc_pdf_unescape_hex_code: n = "pdfunescapehex"; break;
    case tc_pdf_creation_date_code: n = "pdfcreationdate"; break;
    case tc_pdf_file_mod_date_code: n = "pdffilemoddate"; break;
    case tc_pdf_file_size_code: n = "pdffilesize"; break;
    case tc_pdf_mdfive_sum_code: n = "pdfmdfivesum"; break;
    case tc_pdf_file_dump_code: n = "pdffiledump"; break;
    case tc_pdf_match_code: n = "pdfmatch"; break;
    case tc_pdf_last_match_code: n = "pdflastmatch"; break;
    case tc_pdf_uniform_deviate_code: n = "pdfuniformdeviate"; break;
    case tc_pdf_normal_deviate_code: n = "pdfnormaldeviate"; break;
    case tc_pdf_colorstack_init_code: n = "pdfcolorstackinit"; break;
    case tc_left_margin_kern_code: n = "leftmarginkern"; break;
    case tc_right_margin_kern_code: n = "rightmarginkern"; break;
    case tc_pdf_ximage_bbox_code: n = "pdfximagebbox"; break;
    case tc_pdf_insert_ht_code: n = "pdfinsertht"; break;
    default: break;
    }
    tex_print_esc_str(E, n);
}

void tex_print_pdf_last_item(TexEngine *E, int32_t chr) {
    const char *n = "pdftexversion";
    switch (chr) {
    case tc_pdf_last_obj_code: n = "pdflastobj"; break;
    case tc_pdf_last_xform_code: n = "pdflastxform"; break;
    case tc_pdf_last_ximage_code: n = "pdflastximage"; break;
    case tc_pdf_last_ximage_pages_code: n = "pdflastximagepages"; break;
    case tc_pdf_last_annot_code: n = "pdflastannot"; break;
    case tc_pdf_last_link_code: n = "pdflastlink"; break;
    case tc_pdf_last_x_pos_code: n = "pdflastxpos"; break;
    case tc_pdf_last_y_pos_code: n = "pdflastypos"; break;
    case tc_pdf_retval_code: n = "pdfretval"; break;
    case tc_pdf_last_ximage_colordepth_code: n = "pdflastximagecolordepth"; break;
    case tc_elapsed_time_code: n = "pdfelapsedtime"; break;
    case tc_pdf_shell_escape_code: n = "pdfshellescape"; break;
    case tc_random_seed_code: n = "pdfrandomseed"; break;
    case tc_meptex_version_code: n = "meptexversion"; break;
    default: break;
    }
    tex_print_esc_str(E, n);
}

void tex_print_pdf_extension(TexEngine *E, int32_t chr) {
    const char *n = "[unknown extension!]";
    switch (chr) {
    case tc_pdf_literal_node: n = "pdfliteral"; break;
    case tc_pdf_refobj_node: n = "pdfrefobj"; break;
    case tc_pdf_refxform_node: n = "pdfrefxform"; break;
    case tc_pdf_refximage_node: n = "pdfrefximage"; break;
    case tc_pdf_annot_node: n = "pdfannot"; break;
    case tc_pdf_start_link_node: n = "pdfstartlink"; break;
    case tc_pdf_end_link_node: n = "pdfendlink"; break;
    case tc_pdf_dest_node: n = "pdfdest"; break;
    case tc_pdf_thread_node: n = "pdfthread"; break;
    case tc_pdf_start_thread_node: n = "pdfstartthread"; break;
    case tc_pdf_end_thread_node: n = "pdfendthread"; break;
    case tc_pdf_save_pos_node: n = "pdfsavepos"; break;
    case tc_pdf_colorstack_node: n = "pdfcolorstack"; break;
    case tc_pdf_setmatrix_node: n = "pdfsetmatrix"; break;
    case tc_pdf_save_node: n = "pdfsave"; break;
    case tc_pdf_restore_node: n = "pdfrestore"; break;
    case tc_pdf_snap_ref_point_node: n = "pdfsnaprefpoint"; break;
    case tc_pdf_snapy_node: n = "pdfsnapy"; break;
    case tc_pdf_snapy_comp_node: n = "pdfsnapycomp"; break;
    case tc_pdf_obj_code: n = "pdfobj"; break;
    case tc_pdf_xform_code: n = "pdfxform"; break;
    case tc_pdf_ximage_code: n = "pdfximage"; break;
    case tc_pdf_outline_code: n = "pdfoutline"; break;
    case tc_pdf_info_code: n = "pdfinfo"; break;
    case tc_pdf_catalog_code: n = "pdfcatalog"; break;
    case tc_pdf_names_code: n = "pdfnames"; break;
    case tc_pdf_trailer_code: n = "pdftrailer"; break;
    case tc_pdf_trailer_id_code: n = "pdftrailerid"; break;
    case tc_pdf_map_file_code: n = "pdfmapfile"; break;
    case tc_pdf_map_line_code: n = "pdfmapline"; break;
    case tc_pdf_font_attr_code: n = "pdffontattr"; break;
    case tc_pdf_font_expand_code: n = "pdffontexpand"; break;
    case tc_pdf_include_chars_code: n = "pdfincludechars"; break;
    case tc_pdf_glyph_to_unicode_code: n = "pdfglyphtounicode"; break;
    case tc_pdf_nobuiltin_tounicode_code: n = "pdfnobuiltintounicode"; break;
    case tc_pdf_no_ligatures_code: n = "pdfnoligatures"; break;
    case tc_pdf_interword_space_on_code: n = "pdfinterwordspaceon"; break;
    case tc_pdf_interword_space_off_code: n = "pdfinterwordspaceoff"; break;
    case tc_pdf_fake_space_code: n = "pdffakespace"; break;
    case tc_pdf_space_font_code: n = "pdfspacefont"; break;
    case tc_pdf_running_link_off_code: n = "pdfrunninglinkoff"; break;
    case tc_pdf_running_link_on_code: n = "pdfrunninglinkon"; break;
    case tc_pdf_reset_timer_code: n = "pdfresettimer"; break;
    case tc_pdf_set_random_seed_code: n = "pdfsetrandomseed"; break;
    case tc_quitvmode_code: n = "quitvmode"; break;
    case tc_partokenname_code: n = "partokenname"; break;
    default:
        tex_print_str(E, n);
        return;
    }
    tex_print_esc_str(E, n);
}

// --- Random numbers and the timer -----------------------------------------------------------

static uint64_t split_mix(uint64_t *s) {
    uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

void tex_pdf_random_init(TexEngine *E) {
    if (E->pdf_.random_init) return;
    E->pdf_.random_seed = (uint64_t)(time(NULL) % 1000000000);
    E->pdf_.random_state = E->pdf_.random_seed;
    E->pdf_.random_init = true;
}

int32_t tex_pdf_uniform(TexEngine *E, int32_t n) {
    tex_pdf_random_init(E);
    if (n == 0) return 0;
    const uint64_t r = split_mix(&E->pdf_.random_state);
    const int64_t m = n < 0 ? -(int64_t)n : n;
    const int64_t v = (int64_t)(r % (uint64_t)m);
    return (int32_t)(n < 0 ? -v : v);
}

int32_t tex_pdf_normal(TexEngine *E) {
    tex_pdf_random_init(E);
    const double u1 = ((double)(split_mix(&E->pdf_.random_state) >> 11) + 1.0) / 9007199254740993.0;
    const double u2 = (double)(split_mix(&E->pdf_.random_state) >> 11) / 9007199254740992.0;
    const double z = sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
    return (int32_t)lround(z * 65536.0);
}

double tex_pdf_clock(TexEngine *E) {
    (void)E;
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);  // what std::chrono::steady_clock reads
#endif
    const long long us = (long long)ts.tv_sec * 1000000LL + (long long)(ts.tv_nsec / 1000);
    return (double)us / 1e6;
}

// --- Last items ------------------------------------------------------------------------------

void tex_fetch_pdf_item(TexEngine *E, int32_t m) {
    TexPdfState *s = &E->pdf_;
    E->cur_val_level = tc_int_val;
    switch (m) {
    case tc_pdftex_version_code: E->cur_val = 140; return;
    case tc_pdf_last_obj_code: E->cur_val = s->last_obj; return;
    case tc_pdf_last_xform_code: E->cur_val = s->last_xform; return;
    case tc_pdf_last_ximage_code: E->cur_val = s->last_ximage; return;
    case tc_pdf_last_ximage_pages_code: E->cur_val = s->last_ximage_pages; return;
    case tc_pdf_last_annot_code: E->cur_val = s->last_annot; return;
    case tc_pdf_last_link_code: E->cur_val = s->last_link; return;
    case tc_pdf_last_x_pos_code: E->cur_val = s->last_x_pos; return;
    case tc_pdf_last_y_pos_code: E->cur_val = s->last_y_pos; return;
    case tc_pdf_retval_code: E->cur_val = s->retval; return;
    case tc_pdf_last_ximage_colordepth_code: E->cur_val = s->last_ximage_colordepth; return;
    case tc_elapsed_time_code: {
        if (s->timer_start == 0) s->timer_start = tex_pdf_clock(E);
        const double secs = tex_pdf_clock(E) - s->timer_start;
        const double v = secs * 65536.0;
        E->cur_val = v > 2147483647.0 ? 2147483647 : (int32_t)v;
        return;
    }
    case tc_pdf_shell_escape_code: E->cur_val = 0; return;
    case tc_meptex_version_code: E->cur_val = 1; return;  // which documents may test for: \ifdefined\meptexversion
    case tc_random_seed_code:
        tex_pdf_random_init(E);
        E->cur_val = (int32_t)s->random_seed;
        return;
    default: E->cur_val = 0; return;
    }
}

// --- Expandable primitives (convert) -------------------------------------------------------

// What print_scaled prints, then `pt`, put back into the input.
static void insert_scaled_pt(TexEngine *E, int32_t v) {
    const int32_t saved = E->selector;
    E->selector = tc_new_string;
    const int32_t b = E->pool_ptr;
    tex_print_scaled(E, v);
    tex_print_str(E, "pt");
    E->selector = saved;
    link(garbage()) = tex_str_toks(E, b);
    tex_begin_token_list(E, link(temp_head()), tc_inserted);
}

// \pdfmatch [icase] [subcount n] {pattern} {subject}: POSIX extended
// regular expressions (tex_regex.h), the groups kept for \pdflastmatch.
static void pdf_match(TexEngine *E) {
    TexPdfState *s = &E->pdf_;
    bool icase = tex_scan_kw(E, "icase");
    int32_t subcount = -1;
    if (tex_scan_kw(E, "subcount")) {
        tex_scan_int(E);
        subcount = E->cur_val;
    }
    Str pattern = tex_scan_pdf_text(E, true);
    Str subject = tex_scan_pdf_text(E, true);
    for (size_t i = 0; i < s->matches.len; i++) str_free(&s->matches.items[i].text);
    array_clear(&s->matches);
    TexRegexGroups groups = ARRAY_INIT;
    const int r = tex_regex_search(str_view(&pattern), icase, str_view(&subject), &groups);
    if (r < 0) {
        insert_cstr(E, "-1");
    } else if (r == 0) {
        insert_cstr(E, "0");
    } else {
        const size_t n = subcount >= 0 && (size_t)subcount < groups.len ? (size_t)subcount : groups.len;
        for (size_t k = 0; k < n; k++) {
            TexPdfMatch mt;
            if (groups.items[k].matched) {
                mt.pos = (int32_t)groups.items[k].start;
                mt.text = str_from(sv_make(subject.ptr + groups.items[k].start,
                                           (size_t)(groups.items[k].end - groups.items[k].start)));
            } else {
                mt.pos = -1;
                str_init(&mt.text);
            }
            array_push(&s->matches, mt);
        }
        insert_cstr(E, "1");
    }
    array_free(&groups);
    str_free(&pattern);
    str_free(&subject);
}

// \pdffilemoddate, \pdffilesize, \pdfmdfivesum, \pdffiledump.
static void pdf_file_convert(TexEngine *E, int32_t code) {
    int64_t offset = 0, length = -1;
    bool as_file = false;
    if (code == tc_pdf_file_dump_code) {
        if (tex_scan_kw(E, "offset")) {
            tex_scan_int(E);
            offset = E->cur_val;
        }
        if (tex_scan_kw(E, "length")) {
            tex_scan_int(E);
            length = E->cur_val;
        }
    }
    if (code == tc_pdf_mdfive_sum_code && tex_scan_kw(E, "file")) as_file = true;
    Str arg = tex_scan_pdf_text(E, true);
    if (code == tc_pdf_mdfive_sum_code && !as_file) {
        Str h = md5_hex(str_view(&arg));
        tex_insert_string(E, str_view(&h));
        str_free(&h);
        str_free(&arg);
        return;
    }
    Str path = tex_find_input_file(E, str_view(&arg));
    str_free(&arg);
    if (path.len == 0 || !fs_is_file(str_cstr(&path))) {
        insert_cstr(E, "");
        str_free(&path);
        return;
    }
    if (code == tc_pdf_file_size_code) {
        uint64_t size = 0;
        fs_file_size(str_cstr(&path), &size);
        char buf[32];
        snprintf(buf, sizeof buf, "%llu", (unsigned long long)size);
        insert_cstr(E, buf);
    } else if (code == tc_pdf_file_mod_date_code) {
        bool utc;
        time_t t = pdf_now(&utc);
        const char *force = getenv("FORCE_SOURCE_DATE");
        if (!(force && strcmp(force, "1") == 0 && utc)) {
            struct stat st;
            memset(&st, 0, sizeof st);
            if (stat(str_cstr(&path), &st) == 0) t = st.st_mtime;
            utc = false;
        }
        Str d = pdf_date(t, utc);
        tex_insert_string(E, str_view(&d));
        str_free(&d);
    } else {
        Str bytes = STR_INIT;
        if (!fs_read_file(str_cstr(&path), &bytes)) str_clear(&bytes);
        Str out = STR_INIT;
        if (code == tc_pdf_mdfive_sum_code) {
            out = md5_hex(str_view(&bytes));
        } else if (offset >= 0 && offset < (int64_t)bytes.len) {
            // (a negative offset read before the file's bytes in the C++: nothing, now)
            const int64_t rest = (int64_t)bytes.len - offset;
            const int64_t n = length < 0 ? 0 : (length < rest ? length : rest);
            for (int64_t k = 0; k < n; k++) append_hex2(&out, (unsigned char)bytes.ptr[offset + k]);
        }
        tex_insert_string(E, str_view(&out));
        str_free(&out);
        str_free(&bytes);
    }
    str_free(&path);
}

void tex_pdf_convert(TexEngine *E, int32_t code) {
    switch (code) {
    case tc_expanded_code: {
        // the expansion of the general text, put back to be read (and so,
        // inside \edef and \message, expanded again: as in pdfTeX)
        const int32_t r = tex_scan_toks_list(E, true);
        const int32_t list = link(r);
        link(r) = tc_null;
        tex_flush_list(E, r);
        if (list != tc_null) tex_begin_token_list(E, list, tc_inserted);
        return;
    }
    case tc_pdf_strcmp_code: {
        Str a = tex_scan_pdf_text(E, true);
        Str b = tex_scan_pdf_text(E, true);
        const int cmp = sv_cmp(str_view(&a), str_view(&b));
        insert_cstr(E, cmp < 0 ? "-1" : cmp > 0 ? "1" : "0");
        str_free(&a);
        str_free(&b);
        return;
    }
    case tc_pdftex_revision_code: insert_cstr(E, "27"); return;
    case tc_pdftex_banner_code: insert_cstr(E, "This is mep-tex, Version 3.141592653-2.6-1.40.27"); return;
    case tc_pdf_escape_string_code: {
        Str s = tex_scan_pdf_text(E, true);
        Str out = STR_INIT;
        for (size_t i = 0; i < s.len; i++) {
            const unsigned char ch = (unsigned char)s.ptr[i];
            if (ch == '(' || ch == ')' || ch == '\\') {
                str_push(&out, '\\');
                str_push(&out, (char)ch);
            } else if (ch <= 32 || ch >= 127) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\%03o", ch);
                str_append_cstr(&out, buf);
            } else {
                str_push(&out, (char)ch);
            }
        }
        tex_insert_string(E, str_view(&out));
        str_free(&out);
        str_free(&s);
        return;
    }
    case tc_pdf_escape_name_code: {
        Str s = tex_scan_pdf_text(E, true);
        Str out = STR_INIT;
        for (size_t i = 0; i < s.len; i++) {
            const unsigned char ch = (unsigned char)s.ptr[i];
            // (strchr finds the terminating NUL too: a NUL byte is escaped)
            if (ch <= 32 || ch >= 127 || strchr("#%()/<>[]{}", ch)) {
                str_push(&out, '#');
                append_hex2(&out, ch);
            } else {
                str_push(&out, (char)ch);
            }
        }
        tex_insert_string(E, str_view(&out));
        str_free(&out);
        str_free(&s);
        return;
    }
    case tc_pdf_escape_hex_code: {
        Str s = tex_scan_pdf_text(E, true);
        Str out = STR_INIT;
        for (size_t i = 0; i < s.len; i++) append_hex2(&out, (unsigned char)s.ptr[i]);
        tex_insert_string(E, str_view(&out));
        str_free(&out);
        str_free(&s);
        return;
    }
    case tc_pdf_unescape_hex_code: {
        Str s = tex_scan_pdf_text(E, true);
        Str out = STR_INIT;
        int nib = -1;
        for (size_t i = 0; i < s.len; i++) {
            const char ch = s.ptr[i];
            int v;
            if (ch >= '0' && ch <= '9') v = ch - '0';
            else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
            else continue;
            if (nib < 0) {
                nib = v;
            } else {
                str_push(&out, (char)(nib * 16 + v));
                nib = -1;
            }
        }
        if (nib >= 0) str_push(&out, (char)(nib * 16));
        tex_insert_string(E, str_view(&out));
        str_free(&out);
        str_free(&s);
        return;
    }
    case tc_pdf_creation_date_code: {
        bool utc;
        const time_t t = pdf_now(&utc);
        Str d = pdf_date(t, utc);
        tex_insert_string(E, str_view(&d));
        str_free(&d);
        return;
    }
    case tc_pdf_file_mod_date_code:
    case tc_pdf_file_size_code:
    case tc_pdf_mdfive_sum_code:
    case tc_pdf_file_dump_code: pdf_file_convert(E, code); return;
    case tc_pdf_match_code: pdf_match(E); return;
    case tc_pdf_last_match_code: {
        tex_scan_int(E);
        const int32_t n = E->cur_val;
        if (n >= 0 && n < (int32_t)E->pdf_.matches.len) {
            const TexPdfMatch *mt = &E->pdf_.matches.items[n];
            Str out = STR_INIT;
            str_appendf(&out, "%d->", (int)mt->pos);
            str_append(&out, str_view(&mt->text));
            tex_insert_string(E, str_view(&out));
            str_free(&out);
        } else {
            insert_cstr(E, "-1->");
        }
        return;
    }
    case tc_pdf_uniform_deviate_code:
        tex_scan_int(E);
        insert_i64(E, tex_pdf_uniform(E, E->cur_val));
        return;
    case tc_pdf_normal_deviate_code: insert_i64(E, tex_pdf_normal(E)); return;
    case tc_pdf_colorstack_init_code: {
        TexPdfColorStack cs;
        memset(&cs, 0, sizeof cs);
        cs.page_start = tex_scan_kw(E, "page");
        cs.direct = tex_scan_kw(E, "direct");
        cs.initial = tex_scan_pdf_text(E, true);
        array_push(&E->pdf_.colorstacks, cs);
        char buf[32];
        snprintf(buf, sizeof buf, "%zu", E->pdf_.colorstacks.len - 1);
        insert_cstr(E, buf);
        return;
    }
    case tc_pdf_font_name_code:
    case tc_pdf_font_objnum_code:
    case tc_pdf_font_size_code: {
        tex_scan_font_ident(E);
        const int32_t fnt = E->cur_val;
        if (code == tc_pdf_font_size_code) {
            insert_scaled_pt(E, TEX_AT(E, font_size, fnt));
        } else if (code == tc_pdf_font_name_code) {
            insert_i64(E, tex_pdf_font_resource_number(E, fnt));
        } else {
            insert_i64(E, tex_pdf_font_object(E, fnt));
        }
        return;
    }
    case tc_pdf_page_ref_code: {
        tex_scan_int(E);
        insert_i64(E, tex_pdf_page_object(E, E->cur_val));
        return;
    }
    case tc_pdf_xform_name_code: {
        tex_scan_int(E);
        insert_i64(E, E->cur_val);
        return;
    }
    case tc_left_margin_kern_code:
    case tc_right_margin_kern_code: {
        tex_scan_eight_bit_int(E);
        const int32_t v = tex_margin_kern_of_box(E, equiv(tc_box_base + E->cur_val), code == tc_right_margin_kern_code);
        insert_scaled_pt(E, v);
        return;
    }
    case tc_pdf_ximage_bbox_code: {
        tex_scan_int(E);
        const int32_t n = E->cur_val;
        tex_scan_int(E);
        const int32_t k = E->cur_val;
        int32_t v = 0;
        const TexPdfObject *o = tex_pdf_obj(E, n);
        if (o && o->kind == TEX_PDF_OBJ_XIMAGE && k >= 1 && k <= 4) v = o->bbox[k - 1];
        insert_scaled_pt(E, v);
        return;
    }
    case tc_pdf_insert_ht_code: {
        tex_scan_eight_bit_int(E);
        insert_cstr(E, "0.0pt");
        return;
    }
    default:
        return;
    }
}

// --- Extensions: commands that make nodes or objects -----------------------------------------------

void tex_scan_pdf_action(TexEngine *E, TexPdfNode *d) {
    // <action spec>: user {..} | goto [file {..}] (page n {..} | num n | name {..}) [newwindow|nonewwindow]
    //               | thread [file {..}] (num n | name {..})
    // (d is a node of pdf_.nodes or a local: scanning makes no nodes)
    Str a = STR_INIT;
    if (tex_scan_kw(E, "user")) {
        str_append_cstr(&a, "user ");
        append_pdf_text(E, &a, true, NULL);
    } else if (tex_scan_kw(E, "goto")) {
        str_append_cstr(&a, "goto");
        if (tex_scan_kw(E, "file")) {
            str_append_cstr(&a, " file{");
            append_pdf_text(E, &a, true, "}");
        }
        if (tex_scan_kw(E, "page")) {
            tex_scan_int(E);
            str_appendf(&a, " page %d {", (int)E->cur_val);
            append_pdf_text(E, &a, true, "}");
        } else if (tex_scan_kw(E, "num")) {
            tex_scan_int(E);
            str_appendf(&a, " num %d", (int)E->cur_val);
        } else if (tex_scan_kw(E, "name")) {
            str_append_cstr(&a, " name{");
            append_pdf_text(E, &a, true, "}");
        }
        if (tex_scan_kw(E, "newwindow")) str_append_cstr(&a, " newwindow");
        else if (tex_scan_kw(E, "nonewwindow")) str_append_cstr(&a, " nonewwindow");
    } else if (tex_scan_kw(E, "thread")) {
        str_append_cstr(&a, "thread");
        if (tex_scan_kw(E, "file")) {
            str_append_cstr(&a, " file{");
            append_pdf_text(E, &a, true, "}");
        }
        if (tex_scan_kw(E, "num")) {
            tex_scan_int(E);
            str_appendf(&a, " num %d", (int)E->cur_val);
        } else if (tex_scan_kw(E, "name")) {
            str_append_cstr(&a, " name{");
            append_pdf_text(E, &a, true, "}");
        }
    } else {
        tex_print_err_str(E, "Action type missing");
        tex_set_help(E, 1, "Allowed action types are `user', `goto', and `thread'.");
        tex_error(E);
    }
    str_free(&d->text);
    d->text = a;
}

// The <rule spec> of an annotation, link, destination or thread node.
static void scan_node_dims(TexEngine *E, int32_t p) {
    int32_t w = tc_null_flag, h = tc_null_flag, dd = tc_null_flag;
    tex_scan_pdf_rule_spec(E, &w, &h, &dd);
    width(p) = w;
    height(p) = h;
    depth(p) = dd;
}

static void do_pdf_dest(TexEngine *E) {
    const int32_t p = tex_new_pdf_node(E, tc_pdf_dest_node);
    if (tex_scan_kw(E, "num")) {
        tex_scan_int(E);
        tex_pdf_node(E, p)->num = E->cur_val;
    } else if (tex_scan_kw(E, "name")) {
        tex_pdf_node(E, p)->named = true;
        Str t = tex_scan_pdf_text(E, true);
        TexPdfNode *d = tex_pdf_node(E, p);
        str_free(&d->text);
        d->text = t;
    } else {
        tex_print_err_str(E, "Destination type missing");
        tex_set_help(E, 1, "A destination needs `num' or `name'.");
        tex_error(E);
    }
    if (tex_scan_kw(E, "xyz")) {
        tex_pdf_node(E, p)->dest_type = 0;
        if (tex_scan_kw(E, "zoom")) {
            tex_scan_int(E);
            tex_pdf_node(E, p)->zoom = E->cur_val;
        }
    } else if (tex_scan_kw(E, "fitbh")) {
        tex_pdf_node(E, p)->dest_type = 5;
    } else if (tex_scan_kw(E, "fitbv")) {
        tex_pdf_node(E, p)->dest_type = 6;
    } else if (tex_scan_kw(E, "fitb")) {
        tex_pdf_node(E, p)->dest_type = 4;
    } else if (tex_scan_kw(E, "fith")) {
        tex_pdf_node(E, p)->dest_type = 2;
    } else if (tex_scan_kw(E, "fitv")) {
        tex_pdf_node(E, p)->dest_type = 3;
    } else if (tex_scan_kw(E, "fitr")) {
        tex_pdf_node(E, p)->dest_type = 7;
        scan_node_dims(E, p);
    } else if (tex_scan_kw(E, "fit")) {
        tex_pdf_node(E, p)->dest_type = 1;
    } else {
        tex_print_err_str(E, "Destination type missing");
        tex_set_help(E, 1, "I'm going to use `xyz'.");
        tex_error(E);
    }
    const int32_t obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_DEST);
    tex_pdf_node(E, p)->obj = obj;
}

static void do_pdf_outline(TexEngine *E) {
    TexPdfOutline o;
    memset(&o, 0, sizeof o);
    if (tex_scan_kw(E, "attr")) o.attr = tex_scan_pdf_text(E, true);
    TexPdfNode d;
    memset(&d, 0, sizeof d);
    tex_scan_pdf_action(E, &d);
    o.action = d.text;
    if (tex_scan_kw(E, "count")) {
        tex_scan_int(E);
        o.count = E->cur_val;
    }
    o.title = tex_scan_pdf_text(E, true);
    o.obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_OUTLINE);
    array_push(&E->pdf_.outlines, o);
}

static int32_t clamp32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : hi < v ? hi : v; }

void tex_do_pdf_extension(TexEngine *E, int32_t chr) {
    TexPdfState *s = &E->pdf_;
    switch (chr) {
    case tc_pdf_literal_node: {
        const int32_t p = tex_new_pdf_node(E, tc_pdf_literal_node);
        TexPdfNode *d = tex_pdf_node(E, p);
        if (tex_scan_kw(E, "direct")) d->mode = 2;
        else if (tex_scan_kw(E, "page")) d->mode = 1;
        else if (tex_scan_kw(E, "raw")) d->mode = 3;
        d->shipout = tex_scan_kw(E, "shipout");
        const int32_t list = tex_scan_toks_list(E, !d->shipout);
        link(p + 5) = list;
        return;
    }
    case tc_pdf_colorstack_node: {
        tex_scan_int(E);
        const int32_t stack = E->cur_val;
        int32_t cmd = -1;
        if (tex_scan_kw(E, "set")) cmd = 0;
        else if (tex_scan_kw(E, "push")) cmd = 1;
        else if (tex_scan_kw(E, "pop")) cmd = 2;
        else if (tex_scan_kw(E, "current")) cmd = 3;
        if (stack < 0 || stack >= (int32_t)s->colorstacks.len) {
            tex_print_err_str(E, "Unknown color stack number ");
            tex_print_int(E, stack);
            tex_set_help(E, 2, "Allocate and initialize a color stack with \\pdfcolorstackinit.",
                         "I'll use the default color stack 0 here.");
            tex_error(E);
        }
        if (cmd < 0) {
            tex_print_err_str(E, "Color stack action is missing");
            tex_set_help(E, 2, "The expected actions for \\pdfcolorstack:", "    set, push, pop, current");
            tex_back_error(E);
            return;
        }
        const int32_t p = tex_new_pdf_node(E, tc_pdf_colorstack_node);
        TexPdfNode *d = tex_pdf_node(E, p);
        d->stack = stack;
        d->mode = cmd;
        if (cmd <= 1) {
            const int32_t list = tex_scan_toks_list(E, true);
            link(p + 5) = list;
        }
        return;
    }
    case tc_pdf_setmatrix_node: {
        const int32_t p = tex_new_pdf_node(E, tc_pdf_setmatrix_node);
        const int32_t list = tex_scan_toks_list(E, true);
        link(p + 5) = list;
        return;
    }
    case tc_pdf_save_node:
    case tc_pdf_restore_node:
    case tc_pdf_save_pos_node:
    case tc_pdf_end_link_node:
    case tc_pdf_end_thread_node:
    case tc_pdf_snap_ref_point_node:
        tex_new_pdf_node(E, chr);
        return;
    case tc_pdf_snapy_node:
    case tc_pdf_snapy_comp_node: {
        tex_new_pdf_node(E, chr);
        if (chr == tc_pdf_snapy_node) {
            tex_scan_glue(E, tc_glue_val);
            tex_delete_glue_ref(E, E->cur_val);
        } else {
            tex_scan_int(E);
        }
        return;
    }
    case tc_pdf_refobj_node: {
        tex_scan_int(E);
        const int32_t n = E->cur_val;
        const int32_t p = tex_new_pdf_node(E, tc_pdf_refobj_node);
        tex_pdf_node(E, p)->obj = n;
        TexPdfObject *o = tex_pdf_obj(E, n);
        if (o) o->referenced = true;
        return;
    }
    case tc_pdf_refxform_node:
    case tc_pdf_refximage_node: {
        tex_scan_int(E);
        const int32_t n = E->cur_val;
        TexPdfObject *o = tex_pdf_obj(E, n);
        const TexPdfObjectKind want = chr == tc_pdf_refxform_node ? TEX_PDF_OBJ_XFORM : TEX_PDF_OBJ_XIMAGE;
        if (!o || o->kind != want) {
            tex_print_err_str(E, chr == tc_pdf_refxform_node ? "Invalid form object" : "Invalid image object");
            tex_set_help(E, 1, "I'm ignoring this reference.");
            tex_error(E);
            return;
        }
        const int32_t p = tex_new_pdf_node(E, chr);
        tex_pdf_node(E, p)->obj = n;
        width(p) = o->width;
        height(p) = o->height;
        depth(p) = o->depth;
        o->referenced = true;
        return;
    }
    case tc_pdf_annot_node: {
        int32_t obj = 0;
        if (tex_scan_kw(E, "reserveobjnum")) {
            s->last_annot = tex_pdf_new_obj(E, TEX_PDF_OBJ_ANNOT);
            tex_pdf_obj(E, s->last_annot)->reserved = true;
            return;
        }
        if (tex_scan_kw(E, "useobjnum")) {
            tex_scan_int(E);
            obj = E->cur_val;
        }
        const int32_t p = tex_new_pdf_node(E, tc_pdf_annot_node);
        scan_node_dims(E, p);
        if (obj == 0) obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_ANNOT);
        tex_pdf_node(E, p)->obj = obj;
        s->last_annot = obj;
        const int32_t list = tex_scan_toks_list(E, true);
        link(p + 5) = list;
        return;
    }
    case tc_pdf_start_link_node: {
        if (abs(mode()) == tc_vmode) {
            tex_print_err_str(E, "\\pdfstartlink cannot be used in vertical mode");
            tex_set_help(E, 1, "I'm ignoring this link.");
            tex_error(E);
            return;
        }
        const int32_t p = tex_new_pdf_node(E, tc_pdf_start_link_node);
        scan_node_dims(E, p);
        if (tex_scan_kw(E, "attr")) {
            const int32_t list = tex_scan_toks_list(E, true);
            link(p + 5) = list;
        }
        tex_scan_pdf_action(E, tex_pdf_node(E, p));
        const int32_t obj = tex_pdf_new_obj(E, TEX_PDF_OBJ_LINK);
        tex_pdf_node(E, p)->obj = obj;
        s->last_link = obj;
        return;
    }
    case tc_pdf_dest_node: do_pdf_dest(E); return;
    case tc_pdf_thread_node:
    case tc_pdf_start_thread_node: {
        const int32_t p = tex_new_pdf_node(E, chr);
        scan_node_dims(E, p);
        if (tex_scan_kw(E, "attr")) {
            const int32_t list = tex_scan_toks_list(E, true);
            link(p + 5) = list;
        }
        if (tex_scan_kw(E, "num")) {
            tex_scan_int(E);
            tex_pdf_node(E, p)->num = E->cur_val;
        } else if (tex_scan_kw(E, "name")) {
            tex_pdf_node(E, p)->named = true;
            Str t = tex_scan_pdf_text(E, true);
            TexPdfNode *d = tex_pdf_node(E, p);
            str_free(&d->text);
            d->text = t;
        }
        return;
    }
    case tc_pdf_obj_code: tex_pdf_scan_obj(E, false); return;
    case tc_pdf_xform_code: tex_pdf_scan_xform(E, false); return;
    case tc_pdf_ximage_code: tex_pdf_scan_ximage(E, false); return;
    case tc_pdf_outline_code: do_pdf_outline(E); return;
    case tc_pdf_info_code: append_pdf_text(E, &s->info, true, " "); return;
    case tc_pdf_catalog_code:
        append_pdf_text(E, &s->catalog, true, " ");
        if (tex_scan_kw(E, "openaction")) {
            TexPdfNode d;
            memset(&d, 0, sizeof d);
            tex_scan_pdf_action(E, &d);
            str_free(&s->catalog_openaction);
            s->catalog_openaction = d.text;
        }
        return;
    case tc_pdf_names_code: append_pdf_text(E, &s->names, true, " "); return;
    case tc_pdf_trailer_code: append_pdf_text(E, &s->trailer, true, " "); return;
    case tc_pdf_trailer_id_code: {
        Str t = tex_scan_pdf_text(E, true);
        str_free(&s->trailer_id);
        s->trailer_id = t;
        return;
    }
    case tc_pdf_map_file_code:
    case tc_pdf_map_line_code: {
        Str l = str_from_cstr(chr == tc_pdf_map_file_code ? "file:" : "line:");
        append_pdf_text(E, &l, true, NULL);
        strlist_push(&s->map_lines, str_view(&l));
        str_free(&l);
        return;
    }
    case tc_pdf_font_attr_code: {
        tex_scan_font_ident(E);
        const int32_t fnt = E->cur_val;
        Str t = tex_scan_pdf_text(E, true);
        Str *slot = (Str *)intmap_put(&s->font_attrs, (uint64_t)(int64_t)fnt, NULL);
        str_free(slot);
        *slot = t;
        return;
    }
    case tc_pdf_font_expand_code: {
        // \pdffontexpand font stretch shrink step [autoexpand]: in thousandths
        tex_scan_font_ident(E);
        const int32_t fnt = E->cur_val;
        tex_scan_int(E);
        int32_t st = clamp32(E->cur_val, 0, 1000);
        tex_scan_int(E);
        int32_t sh = clamp32(E->cur_val, 0, 500);
        tex_scan_int(E);
        const int32_t step = clamp32(E->cur_val, 0, 100);
        tex_scan_kw(E, "autoexpand");
        if (step > 0) {
            st -= st % step;
            sh -= sh % step;
        }
        if (step > 0 && (st > 0 || sh > 0)) {
            const TexPdfFontExpand fe = {st, sh, step};
            *(TexPdfFontExpand *)intmap_put(&s->font_expand, (uint64_t)(int64_t)fnt, NULL) = fe;
        } else {
            intmap_remove(&s->font_expand, (uint64_t)(int64_t)fnt, NULL);
        }
        return;
    }
    case tc_pdf_include_chars_code: {
        tex_scan_font_ident(E);
        Str t = tex_scan_pdf_text(E, true);
        str_free(&t);
        return;
    }
    case tc_pdf_glyph_to_unicode_code: {
        Str glyph = tex_scan_pdf_text(E, true);
        Str uni = tex_scan_pdf_text(E, true);
        Str *slot = (Str *)strmap_put(&s->glyph_to_unicode, str_view(&glyph), NULL);
        str_free(slot);
        *slot = uni;
        str_free(&glyph);
        return;
    }
    case tc_pdf_nobuiltin_tounicode_code:
    case tc_pdf_no_ligatures_code:
        tex_scan_font_ident(E);
        return;
    case tc_pdf_interword_space_on_code:
    case tc_pdf_interword_space_off_code:
    case tc_pdf_fake_space_code:
    case tc_pdf_running_link_off_code:
    case tc_pdf_running_link_on_code:
        return;
    case tc_pdf_space_font_code:
        tex_scan_font_ident(E);
        return;
    case tc_pdf_reset_timer_code: s->timer_start = tex_pdf_clock(E); return;
    case tc_pdf_set_random_seed_code:
        tex_scan_int(E);
        s->random_seed = (uint64_t)(uint32_t)E->cur_val;
        s->random_state = s->random_seed;
        s->random_init = true;
        return;
    case tc_quitvmode_code:
        if (abs(mode()) == tc_vmode) tex_new_graf(E, true);
        return;
    case tc_partokenname_code: {
        tex_get_r_token(E);
        E->par_loc = E->cur_cs;
        E->par_token = tc_cs_token_flag + E->par_loc;
        return;
    }
    default:
        tex_confusion(E, tex_pool_string(E, "ext1"));
        return;
    }
}

void tex_pdf_scan_obj(TexEngine *E, bool immediate) {
    if (tex_scan_kw(E, "reserveobjnum")) {
        const int32_t n = tex_pdf_new_obj(E, TEX_PDF_OBJ_RAW);
        tex_pdf_obj(E, n)->reserved = true;
        E->pdf_.last_obj = n;
        return;
    }
    int32_t n = 0;
    if (tex_scan_kw(E, "useobjnum")) {
        tex_scan_int(E);
        n = E->cur_val;
        if (!tex_pdf_obj(E, n)) n = 0;
    }
    if (n == 0) n = tex_pdf_new_obj(E, TEX_PDF_OBJ_RAW);
    TexPdfObject *o = tex_pdf_obj(E, n);
    o->reserved = false;
    o->immediate = immediate;
    if (tex_scan_kw(E, "stream")) {
        tex_pdf_obj(E, n)->kind = TEX_PDF_OBJ_STREAM;
        if (tex_scan_kw(E, "attr")) {
            Str t = tex_scan_pdf_text(E, true);
            o = tex_pdf_obj(E, n);  // (scanning may have made objects: \pdffontobjnum)
            str_free(&o->attr);
            o->attr = t;
        }
    }
    const bool from_file = tex_scan_kw(E, "file");
    tex_pdf_obj(E, n)->from_file = from_file;
    Str content = tex_scan_pdf_text(E, true);
    o = tex_pdf_obj(E, n);
    str_free(&o->content);
    o->content = content;
    E->pdf_.last_obj = n;
    if (immediate) tex_pdf_write_obj(E, n);
}

void tex_pdf_scan_xform(TexEngine *E, bool immediate) {
    Str attr = STR_INIT, resources = STR_INIT;
    if (tex_scan_kw(E, "attr")) attr = tex_scan_pdf_text(E, true);
    if (tex_scan_kw(E, "resources")) resources = tex_scan_pdf_text(E, true);
    tex_scan_eight_bit_int(E);
    const int32_t b = equiv(tc_box_base + E->cur_val);
    if (b == tc_null) {
        tex_print_err_str(E, "\\pdfxform cannot be used with a void box");
        tex_set_help(E, 1, "I'm ignoring it.");
        tex_error(E);
        str_free(&attr);
        str_free(&resources);
        return;
    }
    const int32_t n = tex_pdf_new_obj(E, TEX_PDF_OBJ_XFORM);
    TexPdfObject *o = tex_pdf_obj(E, n);
    o->attr = attr;
    o->resources = resources;
    o->box = b;
    o->width = width(b);
    o->height = height(b);
    o->depth = depth(b);
    o->immediate = immediate;
    equiv(tc_box_base + E->cur_val) = tc_null;
    E->pdf_.last_xform = n;
    if (immediate) tex_pdf_write_obj(E, n);
}

void tex_pdf_scan_ximage(TexEngine *E, bool immediate) {
    int32_t w = tc_null_flag, h = tc_null_flag, d = tc_null_flag;
    tex_scan_pdf_rule_spec(E, &w, &h, &d);
    Str attr = STR_INIT;
    if (tex_scan_kw(E, "attr")) attr = tex_scan_pdf_text(E, true);
    int32_t page = 1;
    if (tex_scan_kw(E, "named")) {
        Str named = tex_scan_pdf_text(E, true);
        str_free(&named);
    } else if (tex_scan_kw(E, "page")) {
        tex_scan_int(E);
        page = E->cur_val;
    }
    if (tex_scan_kw(E, "colorspace")) tex_scan_int(E);
    static const char *const kBoxes[] = {"mediabox", "cropbox", "bleedbox", "trimbox", "artbox"};
    for (size_t i = 0; i < sizeof kBoxes / sizeof kBoxes[0]; i++) {
        if (tex_scan_kw(E, kBoxes[i])) break;
    }
    Str name = tex_scan_pdf_text(E, true);
    const int32_t n = tex_pdf_new_obj(E, TEX_PDF_OBJ_XIMAGE);
    TexPdfObject *o = tex_pdf_obj(E, n);
    o->attr = attr;
    o->page = page;
    o->immediate = immediate;
    o->file = tex_find_input_file(E, str_view(&name));
    if (o->file.len == 0) str_set(&o->file, str_view(&name));
    str_free(&name);
    tex_pdf_read_image_size(E, o);  // sets o->width/height/depth from the file, pages, bbox
    o = tex_pdf_obj(E, n);
    // explicit dimensions: the missing ones keep the image's aspect ratio
    const int32_t iw = o->width, ih = o->height;
    if (w != tc_null_flag || h != tc_null_flag || d != tc_null_flag) {
        const int32_t hd_given = (h != tc_null_flag ? h : 0) + (d != tc_null_flag ? d : 0);
        if (w == tc_null_flag && (h != tc_null_flag || d != tc_null_flag) && ih != 0) {
            w = (int32_t)((double)iw * hd_given / ih);
        } else if (w != tc_null_flag && h == tc_null_flag && d == tc_null_flag && iw != 0) {
            h = (int32_t)((double)ih * w / iw);
        }
        o->width = w != tc_null_flag ? w : iw;
        o->height = h != tc_null_flag ? h : (d != tc_null_flag ? 0 : ih);
        o->depth = d != tc_null_flag ? d : 0;
    }
    E->pdf_.last_ximage = n;
    E->pdf_.last_ximage_pages = o->pages;
    E->pdf_.last_ximage_colordepth = o->colordepth;
    if (immediate) tex_pdf_write_obj(E, n);
}

bool tex_pdf_immediate_ok(TexEngine *E, int32_t chr) {
    (void)E;
    return chr == tc_pdf_obj_code || chr == tc_pdf_xform_code || chr == tc_pdf_ximage_code ||
           chr == tc_pdf_annot_node || chr == tc_pdf_literal_node;
}

void tex_pdf_immediate(TexEngine *E, int32_t chr) {
    if (chr == tc_pdf_obj_code) {
        tex_pdf_scan_obj(E, true);
    } else if (chr == tc_pdf_xform_code) {
        tex_pdf_scan_xform(E, true);
    } else if (chr == tc_pdf_ximage_code) {
        tex_pdf_scan_ximage(E, true);
    } else {
        // \immediate\pdfannot / \immediate\pdfliteral: made and dropped
        const int32_t p = tail();
        tex_do_pdf_extension(E, chr);
        if (tail() != p) {
            tex_flush_node_list(E, tail());
            tail() = p;
            link(p) = tc_null;
        }
    }
}

// --- Whatsit maintenance --------------------------------------------------------------------------

// A node's (height+depth)x width, as display_pdf_whatsit shows it.
static void print_node_dims(TexEngine *E, int32_t p) {
    tex_print_char(E, '(');
    tex_print_rule_dimen(E, height(p));
    tex_print_char(E, '+');
    tex_print_rule_dimen(E, depth(p));
    tex_print_str(E, ")x");
    tex_print_rule_dimen(E, width(p));
}

void tex_display_pdf_whatsit(TexEngine *E, int32_t p) {
    const TexPdfNode *d = tex_pdf_node(E, p);
    switch (subtype(p)) {
    case tc_pdf_literal_node:
        tex_print_esc_str(E, "pdfliteral");
        if (d->mode == 1) tex_print_str(E, " page");
        else if (d->mode == 2) tex_print_str(E, " direct");
        else if (d->mode == 3) tex_print_str(E, " raw");
        if (d->shipout) tex_print_str(E, " shipout");
        tex_print_mark(E, link(p + 5));
        break;
    case tc_pdf_colorstack_node:
        tex_print_esc_str(E, "pdfcolorstack ");
        tex_print_int(E, d->stack);
        tex_print_str(E, d->mode == 0 ? " set " : d->mode == 1 ? " push " : d->mode == 2 ? " pop" : " current");
        if (d->mode <= 1) tex_print_mark(E, link(p + 5));
        break;
    case tc_pdf_setmatrix_node:
        tex_print_esc_str(E, "pdfsetmatrix");
        tex_print_mark(E, link(p + 5));
        break;
    case tc_pdf_save_node: tex_print_esc_str(E, "pdfsave"); break;
    case tc_pdf_restore_node: tex_print_esc_str(E, "pdfrestore"); break;
    case tc_pdf_save_pos_node: tex_print_esc_str(E, "pdfsavepos"); break;
    case tc_pdf_end_link_node: tex_print_esc_str(E, "pdfendlink"); break;
    case tc_pdf_end_thread_node: tex_print_esc_str(E, "pdfendthread"); break;
    case tc_pdf_snap_ref_point_node: tex_print_esc_str(E, "pdfsnaprefpoint"); break;
    case tc_pdf_snapy_node: tex_print_esc_str(E, "pdfsnapy"); break;
    case tc_pdf_snapy_comp_node: tex_print_esc_str(E, "pdfsnapycomp"); break;
    case tc_pdf_refobj_node:
        tex_print_esc_str(E, "pdfrefobj");
        tex_print_int(E, d->obj);
        break;
    case tc_pdf_refxform_node:
    case tc_pdf_refximage_node:
        tex_print_esc_str(E, subtype(p) == tc_pdf_refxform_node ? "pdfrefxform" : "pdfrefximage");
        print_node_dims(E, p);
        break;
    case tc_pdf_annot_node:
        tex_print_esc_str(E, "pdfannot");
        print_node_dims(E, p);
        tex_print_mark(E, link(p + 5));
        break;
    case tc_pdf_start_link_node:
        tex_print_esc_str(E, "pdfstartlink");
        print_node_dims(E, p);
        if (link(p + 5) != tc_null) {
            tex_print_str(E, " attr");
            tex_print_mark(E, link(p + 5));
        }
        tex_print_str(E, " action ");
        tex_print_str(E, str_cstr(&d->text));
        break;
    case tc_pdf_dest_node:
        tex_print_esc_str(E, "pdfdest");
        if (d->named) {
            tex_print_str(E, " name{");
            tex_print_str(E, str_cstr(&d->text));
            tex_print_char(E, '}');
        } else {
            tex_print_str(E, " num");
            tex_print_int(E, d->num);
        }
        break;
    case tc_pdf_thread_node:
    case tc_pdf_start_thread_node:
        tex_print_esc_str(E, subtype(p) == tc_pdf_thread_node ? "pdfthread" : "pdfstartthread");
        print_node_dims(E, p);
        break;
    default:
        tex_print_str(E, "whatsit?");
        break;
    }
}

int32_t tex_copy_pdf_whatsit(TexEngine *E, int32_t p, int32_t *words) {
    const int32_t r = tex_get_node(E, kPdfNodeSize);
    for (int32_t k = 1; k < kPdfNodeSize; k++) TEX_MEM(r + k) = TEX_MEM(p + k);
    // its own copy of the data, and another reference to the token list
    const int32_t k = pdf_node_alloc(E, false);
    TexPdfNode *dst = &E->pdf_.nodes.items[k];
    const TexPdfNode *src = &E->pdf_.nodes.items[(size_t)TEX_MEM(p + 4).int_];
    Str text = str_from(str_view(&src->text));
    str_free(&dst->text);
    *dst = *src;
    dst->text = text;
    TEX_MEM(r + 4).int_ = k;
    if (link(p + 5) != tc_null) token_ref_count(link(p + 5)) += 1;
    *words = 1;  // copy_node_list copies word 0 (type, subtype)
    return r;
}

void tex_free_pdf_whatsit(TexEngine *E, int32_t p) {
    if (link(p + 5) != tc_null) tex_delete_token_ref(E, link(p + 5));
    const int32_t k = TEX_MEM(p + 4).int_;
    if (k >= 0 && k < (int32_t)E->pdf_.nodes.len && E->pdf_.nodes.items[k].used) {
        E->pdf_.nodes.items[k].used = false;
        array_push(&E->pdf_.free_nodes, k);
    }
    tex_free_node(E, p, kPdfNodeSize);
}

void tex_pdf_out_what_dvi(TexEngine *E, int32_t p) {
    // In DVI mode pdfTeX's nodes have no effect, except that a saved
    // position is still recorded.
    if (subtype(p) == tc_pdf_save_pos_node) {
        E->pdf_.last_x_pos = E->cur_h + 4736287;
        E->pdf_.last_y_pos = tex_cur_page_height_dvi(E) - E->cur_v - 4736287;
    }
}

int32_t tex_cur_page_height_dvi(TexEngine *E) {
    return dimen_par(tc_pdf_page_height_code) != 0 ? dimen_par(tc_pdf_page_height_code) : 0;
}

// --- The format ----------------------------------------------------------------------------------
//
// What pdfTeX's primitives keep outside TeX's memory, when a format sets
// it up -- LaTeX's format loads glyphtounicode.tex, thousands of
// \pdfglyphtounicode -- goes into the format after TeX's own tables:
// strings as a length and then their bytes, four to a word.

enum { kPdfStateMagic = 0x70644631 };  // "pdF1"

static void dump_int(TexEngine *E, int32_t v) {
    E->fmt_file.cur.int_ = v;
    tex_word_put(&E->fmt_file);
}

static void dump_str(TexEngine *E, StrView str) {
    dump_int(E, (int32_t)str.len);
    for (size_t k = 0; k < str.len; k += 4) {
        uint32_t w = 0;
        for (size_t j = 0; j < 4 && k + j < str.len; j++) w |= (uint32_t)(unsigned char)str.ptr[k + j] << (8 * j);
        dump_int(E, (int32_t)w);
    }
}

// font_char_codes' keys in std::map<int64_t> order: signed.
static int cmp_signed_keys(const void *a, const void *b, void *ctx) {
    const IntMap *m = (const IntMap *)ctx;
    const int64_t x = (int64_t)intmap_key_at(m, *(const size_t *)a);
    const int64_t y = (int64_t)intmap_key_at(m, *(const size_t *)b);
    return x < y ? -1 : x > y ? 1 : 0;
}

void tex_pdf_dump_state(TexEngine *E) {
    TexPdfState *s = &E->pdf_;
    dump_int(E, kPdfStateMagic);
    size_t *order = strmap_sorted_order(&s->glyph_to_unicode);  // by name, as a std::map
    dump_int(E, (int32_t)strmap_len(&s->glyph_to_unicode));
    for (size_t i = 0; i < strmap_len(&s->glyph_to_unicode); i++) {
        dump_str(E, strmap_key_at(&s->glyph_to_unicode, order[i]));
        dump_str(E, str_view((const Str *)strmap_value_at(&s->glyph_to_unicode, order[i])));
    }
    free(order);
    dump_int(E, (int32_t)s->map_lines.len);
    for (size_t i = 0; i < s->map_lines.len; i++) dump_str(E, str_view(&s->map_lines.items[i]));
    dump_int(E, (int32_t)s->colorstacks.len);
    for (size_t i = 0; i < s->colorstacks.len; i++) {
        const TexPdfColorStack *cs = &s->colorstacks.items[i];
        dump_int(E, (cs->page_start ? 1 : 0) | (cs->direct ? 2 : 0));
        dump_str(E, str_view(&cs->initial));
    }
    const size_t n = intmap_len(&s->font_char_codes);
    order = (size_t *)xmalloc(xmul(n > 0 ? n : 1, sizeof *order));
    for (size_t i = 0; i < n; i++) order[i] = i;
    sort_stable(order, n, sizeof *order, cmp_signed_keys, &s->font_char_codes);
    dump_int(E, (int32_t)n);
    for (size_t i = 0; i < n; i++) {
        const int64_t key = (int64_t)intmap_key_at(&s->font_char_codes, order[i]);
        dump_int(E, (int32_t)(key >> 32));
        dump_int(E, (int32_t)(key & 0xffffffff));
        dump_int(E, *(const int32_t *)intmap_value_at(&s->font_char_codes, order[i]));
    }
    free(order);
    dump_int(E, kPdfStateMagic);
}

// Reading the format back: `ok` goes false at the end of the file or on a
// count that cannot be right.
typedef struct Undump {
    TexEngine *E;
    bool ok;
} Undump;

static int32_t undump_int(Undump *u) {
    if (tex_word_eof(&u->E->fmt_file)) {
        u->ok = false;
        return 0;
    }
    tex_word_get(&u->E->fmt_file);
    return u->E->fmt_file.cur.int_;
}

static Str undump_str(Undump *u) {
    Str str = STR_INIT;
    const int32_t n = undump_int(u);
    if (n < 0 || n > (1 << 24)) {
        u->ok = false;
        return str;
    }
    str_reserve(&str, (size_t)n);
    for (int32_t k = 0; k < n && u->ok; k += 4) {
        const uint32_t w = (uint32_t)undump_int(u);
        for (int32_t j = 0; j < 4 && k + j < n; j++) str_push(&str, (char)((w >> (8 * j)) & 0xff));
    }
    return str;
}

static int32_t undump_count(Undump *u) {
    const int32_t n = undump_int(u);
    if (n < 0 || n > (1 << 24)) u->ok = false;
    return u->ok ? n : 0;
}

bool tex_pdf_undump_state(TexEngine *E) {
    TexPdfState *s = &E->pdf_;
    Undump u = {E, true};
    if (undump_int(&u) != kPdfStateMagic) return false;
    free_str_values_s(&s->glyph_to_unicode);
    strmap_clear(&s->glyph_to_unicode);
    for (int32_t k = undump_count(&u); k > 0 && u.ok; k--) {
        Str name = undump_str(&u);
        Str uni = undump_str(&u);
        Str *slot = (Str *)strmap_put(&s->glyph_to_unicode, str_view(&name), NULL);
        str_free(slot);
        *slot = uni;
        str_free(&name);
    }
    strlist_free(&s->map_lines);
    for (int32_t k = undump_count(&u); k > 0 && u.ok; k--) {
        Str l = undump_str(&u);
        strlist_push(&s->map_lines, str_view(&l));
        str_free(&l);
    }
    for (size_t i = 0; i < s->colorstacks.len; i++) color_stack_free(&s->colorstacks.items[i]);
    array_clear(&s->colorstacks);
    for (int32_t k = undump_count(&u); k > 0 && u.ok; k--) {
        TexPdfColorStack cs;
        memset(&cs, 0, sizeof cs);
        const int32_t flags = undump_int(&u);
        cs.page_start = (flags & 1) != 0;
        cs.direct = (flags & 2) != 0;
        cs.initial = undump_str(&u);
        array_push(&s->colorstacks, cs);
    }
    intmap_clear(&s->font_char_codes);
    for (int32_t k = undump_count(&u); k > 0 && u.ok; k--) {
        const uint32_t hi = (uint32_t)undump_int(&u);
        const uint32_t lo = (uint32_t)undump_int(&u);
        const int32_t v = undump_int(&u);
        *(int32_t *)intmap_put(&s->font_char_codes, ((uint64_t)hi << 32) | lo, NULL) = v;
    }
    return u.ok && undump_int(&u) == kPdfStateMagic;
}

void tex_print_quoted_job_name(TexEngine *E) {
    Str name = tex_pool_to_string(E, E->job_name);
    const bool spaced = sv_find_char(str_view(&name), ' ', 0) != SV_NPOS;
    str_free(&name);
    if (!spaced) {
        tex_print(E, E->job_name);
        return;
    }
    tex_print_char(E, '"');
    tex_print(E, E->job_name);
    tex_print_char(E, '"');
}

void tex_log_openout(TexEngine *E, int32_t j) {
    if (!E->log_opened) return;  // the first line's \openout: no log yet
    const int32_t saved = E->selector;
    E->selector = int_par(tc_tracing_online_code) <= 0 ? tc_log_only : tc_term_and_log;
    tex_print_nl_str(E, "\\openout");
    tex_print_int(E, j);
    tex_print_str(E, " = `");
    tex_print_file_name(E, E->cur_name, E->cur_area, E->cur_ext);
    tex_print_str(E, "'.");
    tex_print_nl_str(E, "");
    tex_print_ln(E);
    E->selector = saved;
}

// --- \input{...} -----------------------------------------------------------------------------------

void tex_scan_braced_file_name(TexEngine *E) {
    tex_back_input(E);
    const int32_t saved = E->scanner_status;
    E->scanner_status = tc_normal;
    Str name = tex_scan_pdf_text(E, true);
    E->scanner_status = saved;
    E->quoted_filename = true;  // spaces belong to a braced name
    for (size_t i = 0; i < name.len; i++) {
        const char ch = name.ptr[i];
        if (ch == '"') continue;
        tex_more_name(E, (uint8_t)ch);
    }
    E->quoted_filename = false;
    str_free(&name);
}
