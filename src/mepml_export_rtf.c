// mepml -> RTF, and the custom properties every office export carries.
// See mepml_export.h.
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "mepml_element.h"
#include "mepml_export_internal.h"
#include "mepml_export.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

// --- shared with the other office exports ----------------------------------

void mepml_ex_resolve_rel(StrView base_dir, StrView p, Str *out) {
    str_clear(out);
    if (p.len == 0 || p.ptr[0] == '/' || base_dir.len == 0) {
        str_set(out, p);
        return;
    }
    StrView q = p;
    while (sv_starts_with(q, sv_from_cstr("./"))) q = sv_tail(q, 2);
    str_set(out, base_dir);
    str_push(out, '/');
    str_append(out, q);
}

bool mepml_ex_read_binary(const char *path, Str *out) {
    // (An ifstream opens a directory and reads nothing from it.)
    if (fs_is_dir(path)) {
        str_clear(out);
        return true;
    }
    return fs_read_file(path, out);
}

static unsigned byte_at(StrView b, size_t i) { return i < b.len ? (unsigned)(unsigned char)b.ptr[i] : 0u; }

bool mepml_ex_image_size(StrView b, int *w, int *h, const char **ext) {
    if (b.len > 24 && sv_eq_cstr(sv_sub(b, 1, 3), "PNG")) {
        *w = (int)((byte_at(b, 16) << 24) | (byte_at(b, 17) << 16) | (byte_at(b, 18) << 8) | byte_at(b, 19));
        *h = (int)((byte_at(b, 20) << 24) | (byte_at(b, 21) << 16) | (byte_at(b, 22) << 8) | byte_at(b, 23));
        *ext = "png";
        return true;
    }
    if (b.len > 4 && byte_at(b, 0) == 0xFF && byte_at(b, 1) == 0xD8) {
        size_t i = 2;
        while (i + 9 < b.len) {
            if (byte_at(b, i) != 0xFF) return false;
            const unsigned marker = byte_at(b, i + 1);
            const size_t len = (byte_at(b, i + 2) << 8) | byte_at(b, i + 3);
            if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
                *h = (int)((byte_at(b, i + 5) << 8) | byte_at(b, i + 6));
                *w = (int)((byte_at(b, i + 7) << 8) | byte_at(b, i + 8));
                *ext = "jpeg";
                return true;
            }
            i += 2 + len;
        }
    }
    return false;
}

void mepml_ex_video_stand_in(Str *o, StrView path, bool result) {
    str_append_cstr(o, result ? "[video output: " : "[video: ");
    str_append(o, path);
    str_push(o, ']');
}

// A paragraph of nothing but \raw text: its text is the export's own
// markup, so it gets no paragraph around it.
static bool only_raw(const MepmlInlines *ins) {
    bool any = false;
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_RAW) {
            any = true;
            continue;
        }
        if (x->kind != MEPML_INLINE_TEXT) return false;
        for (size_t k = 0; k < x->text.len; k++)
            if (x->text.ptr[k] != ' ' && x->text.ptr[k] != '\t' && x->text.ptr[k] != '\n') return false;
    }
    return any;
}

bool mepml_ex_only_raw(const MepmlInlines *ins) { return only_raw(ins); }

bool mepml_ex_decorative(const MepmlBlock *b) { return b->alt_line >= 0 && b->alt.len == 0; }

// What mepml knows that an office package has no element for -- //?
// metadata, each code block's language and options, the bibliography's
// fields -- rides along as custom document properties, which mep's
// importer reads back. Values are single-line: newline, tab and backslash
// are written \n, \t, \\.
static void prop_esc(Str *v) {
    Str o = STR_INIT;
    for (size_t i = 0; i < v->len; i++) {
        const char c = v->ptr[i];
        if (c == '\n') str_append_cstr(&o, "\\n");
        else if (c == '\t') str_append_cstr(&o, "\\t");
        else if (c == '\\') str_append_cstr(&o, "\\\\");
        else str_push(&o, c);
    }
    str_free(v);
    *v = o;
}

static void props_push(MepmlAttrs *p, Str *name, Str *value) {
    mepml_attrs_push(p, sv_of(name), sv_of(value));
    str_free(name);
    str_free(value);
}

void mepml_ex_office_props(const MepmlDocument *doc, MepmlAttrs *p) {
    int n = 0;
    for (size_t i = 0; i < doc->meta.len; i++) {  // (an import's content is inlined in the package already)
        const StrView k = sv_of(&doc->meta.items[i].name);
        if (mepml_ex_lower_eq(k, "title") || mepml_ex_lower_eq(k, "import") || mepml_ex_is_build_key(k)) continue;
        Str name = str_printf("mepml.meta.%d", ++n), value = str_from(k);
        str_append_cstr(&value, ": ");
        str_append(&value, sv_of(&doc->meta.items[i].value));
        props_push(p, &name, &value);
    }
    n = 0;
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &hidden);
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->kind != MEPML_BLOCK_CODE || hidden.items[bi]) continue;
        bool show_code = true, show_results = true;
        mepml_code_exports(doc, b, &show_code, &show_results, sv_from_cstr("both"));
        if (!show_code) continue;  // (its bookmark is not in the body either)
        Str v = str_from(sv_of(&b->lang));
        for (size_t k = 0; k < b->options.len; k++) {
            str_push(&v, '\n');
            str_append(&v, sv_of(&b->options.items[k].name));
            str_push(&v, '\t');
            str_append(&v, sv_of(&b->options.items[k].value.s));
        }
        Str name = str_printf("mepml.code.%d", ++n);
        props_push(p, &name, &v);
        // An html result is shown as its text in the package; its markup
        // rides along so an import gets the HTML itself back.
        if (sv_eq_cstr(sv_of(&b->result_format), "html")) {
            Str rn = str_printf("mepml.result.%d", n), rv = STR_INIT;
            mepml_ex_join(&rv, &b->result_lines, "\n");
            props_push(p, &rn, &rv);
        }
    }
    // SVG and HTML blocks, numbered in document order and marked by a
    // bookmark "mepml_markup_N" on the paragraph standing in for each.
    n = 0;
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if ((b->kind != MEPML_BLOCK_SVG && b->kind != MEPML_BLOCK_HTML) || hidden.items[bi]) continue;
        Str name = str_printf("mepml.markup.%d", ++n), v = str_from(sv_of(&b->code));
        props_push(p, &name, &v);
        if (b->alt_line >= 0) {
            Str an = str_printf("mepml.markup-alt.%d", n), av = str_from(sv_of(&b->alt));
            props_push(p, &an, &av);
        }
    }
    free(hidden.items);
    for (size_t ci = 0; ci < doc->citations.len; ci++) {
        const MepmlCitation *c = &doc->citations.items[ci];
        Str v = STR_INIT;
        for (size_t f = 0; f < c->field_order.len; f++) {
            const StrView fname = sv_of(&c->field_order.items[f]);
            const Str *fv = mepml_fields_get(&c->fields, fname);
            if (!fv) abort();  // (std::map::at threw)
            str_append(&v, fname);
            str_push(&v, '\t');
            str_append(&v, sv_of(fv));
            str_push(&v, '\n');
        }
        Str name = str_from_cstr("mepml.cite.");
        str_append(&name, sv_of(&c->key));
        props_push(p, &name, &v);
    }
    for (size_t i = 0; i < p->len; i++) prop_esc(&p->items[i].value);
}

// ===========================================================================
// RTF
// ===========================================================================

enum { kBlack = 1, kBlue = 2, kGreen = 3, kRed = 4, kYellow = 5, kGray = 6 };

typedef struct RtfWriter {
    const MepmlDocument *doc;
    StrView base_dir;
    StrList classes;  // \class names met, in order: \cs40, \cs41 ...
    StrList fonts;
    ARRAY(uint32_t) colors;
    int code_n, markup_n;
    ARRAY(bool) lists;  // \lsN (N = index + 1) -> numbered?
} RtfWriter;

static bool ascii_ieq(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++)
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    return true;
}

static int rtf_font_index(RtfWriter *w, StrView name) {
    for (size_t i = 0; i < w->fonts.len; ++i)
        if (ascii_ieq(sv_of(&w->fonts.items[i]), name)) return (int)i;
    strlist_push(&w->fonts, name);
    return (int)(w->fonts.len - 1);
}

static int rtf_color_index(RtfWriter *w, StrView name) {
    uint32_t rgb = 0;
    if (!mepml_parse_color(name, &rgb)) return kBlack;
    for (size_t i = 0; i < w->colors.len; ++i)
        if (w->colors.items[i] == rgb) return (int)i + 1;
    array_push(&w->colors, rgb);
    return (int)w->colors.len;
}

// Text with RTF's three specials escaped and non-ASCII as \uN?.
static void rtf_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len;) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c < 0x80) {
            if (c == '\\' || c == '{' || c == '}') str_push(o, '\\');
            str_push(o, c == '\n' ? ' ' : (char)c);
            ++i;
            continue;
        }
        const int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        uint32_t cp = c & (n == 4 ? 0x07u : n == 3 ? 0x0Fu : 0x1Fu);
        for (int k = 1; k < n && i + (size_t)k < s.len; ++k) cp = (cp << 6) | ((unsigned char)s.ptr[i + (size_t)k] & 0x3Fu);
        i += (size_t)n;
        if (cp > 0xFFFF) cp = '?';
        str_appendf(o, "\\u%d?", cp > 0x7FFF ? (int)cp - 0x10000 : (int)cp);
    }
}

static void rtf_inl(RtfWriter *w, const MepmlInlines *ins, Str *o);

static void rtf_wrap(Str *o, const char *open, const Str *in) {
    str_append_cstr(o, open);
    str_append(o, sv_of(in));
    str_push(o, '}');
}

static void rtf_node(RtfWriter *w, const MepmlInline *x, Str *o) {
    Str in = STR_INIT;
    rtf_inl(w, &x->children, &in);
    switch (x->kind) {
        case MEPML_INLINE_TEXT: rtf_esc(o, sv_of(&x->text)); break;
        case MEPML_INLINE_BOLD: rtf_wrap(o, "{\\b ", &in); break;
        case MEPML_INLINE_ITALIC: rtf_wrap(o, "{\\i ", &in); break;
        case MEPML_INLINE_UNDERLINE: rtf_wrap(o, "{\\ul ", &in); break;
        case MEPML_INLINE_SUPERSCRIPT: rtf_wrap(o, "{\\super ", &in); break;
        case MEPML_INLINE_SUBSCRIPT: rtf_wrap(o, "{\\sub ", &in); break;
        case MEPML_INLINE_SMALL: rtf_wrap(o, "{\\fs18 ", &in); break;
        case MEPML_INLINE_BIG: rtf_wrap(o, "{\\fs30 ", &in); break;
        case MEPML_INLINE_MONO: rtf_wrap(o, "{\\f2 ", &in); break;
        case MEPML_INLINE_HIGHLIGHT:
            str_appendf(o, "{\\highlight%d ", kYellow);
            rtf_wrap(o, "", &in);
            break;
        case MEPML_INLINE_STRIKE: rtf_wrap(o, "{\\strike ", &in); break;
        case MEPML_INLINE_INSERT:
            str_appendf(o, "{\\ul\\cf%d ", kGreen);
            rtf_wrap(o, "", &in);
            break;
        case MEPML_INLINE_DELETE:
            str_appendf(o, "{\\strike\\cf%d ", kRed);
            rtf_wrap(o, "", &in);
            break;
        case MEPML_INLINE_VERBATIM:
            str_append_cstr(o, "{\\cs30\\f2 ");
            rtf_esc(o, sv_of(&x->text));
            str_push(o, '}');
            break;
        case MEPML_INLINE_LINK: {
            Str target = STR_INIT;
            mepml_link_target(sv_of(&x->arg), &target);
            str_append_cstr(o, "{\\field{\\*\\fldinst{HYPERLINK \"");
            rtf_esc(o, sv_of(&target));
            str_appendf(o, "\"}}{\\fldrslt{\\ul\\cf%d ", kBlue);
            str_append(o, sv_of(&in));
            str_append_cstr(o, "}}}");
            str_free(&target);
            break;
        }
        case MEPML_INLINE_FONT:
            str_appendf(o, "{\\f%d ", rtf_font_index(w, sv_of(&x->arg)));
            rtf_wrap(o, "", &in);
            break;
        case MEPML_INLINE_FONT_SIZE: {
            const int half = (int)(atof(str_cstr(&x->arg)) * 2.0);
            str_appendf(o, "{\\fs%d ", half > 0 ? half : 24);
            rtf_wrap(o, "", &in);
            break;
        }
        case MEPML_INLINE_COLOR:
            str_appendf(o, "{\\cf%d ", rtf_color_index(w, sv_of(&x->arg)));
            rtf_wrap(o, "", &in);
            break;
        // A character style named for the class (the stylesheet lists them).
        case MEPML_INLINE_CLASS: {
            if (!mepml_is_box_kind_name(sv_of(&x->arg))) {
                str_append(o, sv_of(&in));
                break;
            }
            size_t at = 0;
            while (at < w->classes.len && !sv_eq(sv_of(&w->classes.items[at]), sv_of(&x->arg))) at++;
            if (at == w->classes.len) strlist_push(&w->classes, sv_of(&x->arg));
            str_appendf(o, "{\\cs%d ", 40 + (int)at);
            rtf_wrap(o, "", &in);
            break;
        }
        case MEPML_INLINE_FOOTNOTE:
            str_append_cstr(o, "{\\super\\chftn}{\\footnote\\pard\\plain\\fs20 {\\super\\chftn} ");
            rtf_wrap(o, "", &in);
            break;
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: {
            // A link to the entry's bookmark; the tip says which kind.
            const bool p = x->kind == MEPML_INLINE_CITEP;
            Str label = STR_INIT;
            mepml_cite_label(w->doc, sv_of(&x->text), p, &label);
            str_append_cstr(o, "{\\field{\\*\\fldinst{HYPERLINK \\\\l \"ref_");
            rtf_esc(o, sv_of(&x->text));
            str_append_cstr(o, "\" \\\\o \"");
            str_append_cstr(o, p ? "\\\\citep" : "\\\\cite");
            str_append_cstr(o, "\"}}{\\fldrslt{");
            rtf_esc(o, sv_of(&label));
            str_append_cstr(o, "}}}");
            str_free(&label);
            break;
        }
        case MEPML_INLINE_MATH:
            str_append_cstr(o, "{\\cs31\\i ");
            rtf_esc(o, sv_of(&x->text));
            str_push(o, '}');
            break;
        case MEPML_INLINE_COMMENT: break;
        case MEPML_INLINE_RAW: str_append(o, sv_of(&x->text)); break;
        case MEPML_INLINE_COMMAND: {
            Str call = STR_INIT;
            str_push(&call, '\\');
            str_append(&call, sv_of(&x->arg));
            str_push(&call, '(');
            str_append(&call, sv_of(&x->text));
            str_push(&call, ')');
            rtf_esc(o, sv_of(&call));
            str_free(&call);
            break;
        }
        default: str_append(o, sv_of(&in)); break;
    }
    str_free(&in);
}

static void rtf_inl(RtfWriter *w, const MepmlInlines *ins, Str *o) {
    for (size_t i = 0; i < ins->len; i++) rtf_node(w, &ins->items[i], o);
}

static void rtf_para(Str *out, StrView props, StrView body) {
    str_append_cstr(out, "{\\pard\\plain\\sa160\\fs22");
    str_append(out, props);
    str_push(out, ' ');
    str_append(out, body);
    str_append_cstr(out, "\\par}\n");
}

static void rtf_para_c(Str *out, const char *props, StrView body) { rtf_para(out, sv_from_cstr(props), body); }

static void rtf_bookmark(Str *o, StrView name) {
    str_append_cstr(o, "{\\*\\bkmkstart ");
    str_append(o, name);
    str_append_cstr(o, "}{\\*\\bkmkend ");
    str_append(o, name);
    str_push(o, '}');
}

// `result`: a picture a code block printed, marked by an optional
// destination readers skip.
static void rtf_picture(RtfWriter *w, Str *out, StrView path, StrView alt, bool result) {
    const char *mark = result ? "{\\*\\mepmlresult}" : "";
    Str resolved = STR_INIT, bytes = STR_INIT, body = STR_INIT;
    const char *ext = "";
    int wd = 0, ht = 0;
    mepml_ex_resolve_rel(w->base_dir, path, &resolved);
    if (!mepml_ex_read_binary(str_cstr(&resolved), &bytes) || !mepml_ex_image_size(sv_of(&bytes), &wd, &ht, &ext) || wd <= 0 || ht <= 0) {
        // Not readable: linked, the way Word links a picture.
        Str p = STR_INIT;
        for (size_t i = 0; i < path.len; i++) {
            if (path.ptr[i] == '\\') str_append_cstr(&p, "\\\\\\\\");
            else str_push(&p, path.ptr[i]);
        }
        str_append_cstr(&body, mark);
        str_append_cstr(&body, "{\\field{\\*\\fldinst{INCLUDEPICTURE \"");
        rtf_esc(&body, sv_of(&p));
        str_append_cstr(&body, "\" \\\\d}}{\\fldrslt{");
        rtf_esc(&body, alt);
        str_append_cstr(&body, "}}}");
        rtf_para_c(out, "\\qc", sv_of(&body));
        str_free(&p);
    } else {
        // At most 6 inches wide (8640 twips); 15 twips per pixel at 96 dpi.
        double scale = 8640.0 / (wd * 15.0);
        if (!(scale < 1.0)) scale = 1.0;  // std::min(1.0, x)
        static const char *digits = "0123456789abcdef";
        str_append_cstr(&body, mark);
        str_append_cstr(&body, "{\\pict");
        if (alt.len > 0) {
            str_append_cstr(&body, "{\\*\\picprop{\\sp{\\sn wzDescription}{\\sv ");
            rtf_esc(&body, alt);
            str_append_cstr(&body, "}}}");
        }
        // (w * 15 is an int product, as it was: it wraps like x86's imul.)
        const int w15 = (int)((unsigned)wd * 15u), h15 = (int)((unsigned)ht * 15u);
        str_appendf(&body, "\\%s\\picw%d\\pich%d\\picwgoal%d\\pichgoal%d\n", strcmp(ext, "png") == 0 ? "pngblip" : "jpegblip", wd, ht,
                    (int)(w15 * scale), (int)(h15 * scale));
        for (size_t i = 0; i < bytes.len; ++i) {
            const unsigned char c = (unsigned char)bytes.ptr[i];
            str_push(&body, digits[c >> 4]);
            str_push(&body, digits[c & 15]);
            if (i % 64 == 63) str_push(&body, '\n');
        }
        str_push(&body, '}');
        rtf_para_c(out, "\\qc", sv_of(&body));
    }
    str_free(&body);
    str_free(&bytes);
    str_free(&resolved);
}

// A figure: its picture, or -- for a video, which RTF cannot hold -- a
// centred line naming the file.
static void rtf_figure(RtfWriter *w, Str *out, StrView path, StrView alt, bool result) {
    if (!mepml_is_video_path(path)) {
        rtf_picture(w, out, path, alt, result);
        return;
    }
    Str body = STR_INIT, stand = STR_INIT;
    if (result) str_append_cstr(&body, "{\\*\\mepmlresult}");
    mepml_ex_video_stand_in(&stand, path, result);
    rtf_esc(&body, sv_of(&stand));
    rtf_para_c(out, "\\qc", sv_of(&body));
    str_free(&stand);
    str_free(&body);
}

static void rtf_caption(RtfWriter *w, Str *out, const Str *label, const MepmlInlines *cap) {
    if (cap->len == 0) return;
    Str body = STR_INIT;
    if (label->len > 0) {
        str_append_cstr(&body, "{\\b ");
        rtf_esc(&body, sv_of(label));
        str_append_cstr(&body, ": }");
    }
    rtf_inl(w, cap, &body);
    rtf_para_c(out, "\\s10\\qc\\fs20\\i", sv_of(&body));
    str_free(&body);
}

static void rtf_code_block(RtfWriter *w, const MepmlBlock *b, bool show_code, bool show_results, const Str *label, Str *body) {
    // A paragraph per line, the first marked with the block's number (its
    // header is in \userprops); results in gray.
    const size_t before = body->len;
    const char *style = "\\s8\\li360\\sa0\\f2\\fs20";
    Str line = STR_INIT;
    if (show_code) {
        Str mark = STR_INIT, name = str_printf("mepml_code_%d", ++w->code_n);
        rtf_bookmark(&mark, sv_of(&name));
        str_free(&name);
        StrView rest = sv_of(&b->code), l;
        while (mepml_ex_next_line(&rest, &l)) {
            str_clear(&line);
            str_append(&line, sv_of(&mark));
            rtf_esc(&line, l);
            rtf_para_c(body, style, sv_of(&line));
            str_clear(&mark);
        }
        if (mark.len > 0) rtf_para_c(body, style, sv_of(&mark));
        str_free(&mark);
    }
    Str gray = str_printf("%s\\cf%d", style, rtf_color_index(w, sv_from_cstr("#555555")));
    if (show_results) {
        StrList rls = STRLIST_INIT;
        mepml_ex_result_text_lines(b, &rls);
        Str img = STR_INIT;
        for (size_t i = 0; i < rls.len; i++) {
            const StrView rl = sv_of(&rls.items[i]);
            if (b->result_format.len > 0 || !mepml_ex_result_image(rl, &img)) {
                str_clear(&line);
                rtf_esc(&line, rl);
                rtf_para(body, sv_of(&gray), sv_of(&line));
            }
        }
        str_free(&img);
        strlist_free(&rls);
        for (size_t i = 0; i < b->result_images.len; i++)
            rtf_figure(w, body, sv_of(&b->result_images.items[i].text), sv_of(&b->alt), true);
    }
    if (body->len > before) rtf_caption(w, body, label, &b->caption_inlines);
    str_free(&gray);
    str_free(&line);
}

static void rtf_table(RtfWriter *w, const MepmlBlock *b, const Str *label, Str *body) {
    size_t cols = 0;
    for (size_t r = 0; r < b->rows.len; r++)
        if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
    if (cols == 0) return;
    const int cw = (int)(8640 / cols);
    for (size_t r = 0; r < b->rows.len; ++r) {
        str_append_cstr(body, "\\trowd\\trgaph108");
        if ((int)r < b->header_rows) str_append_cstr(body, "\\trhdr");
        for (size_t c = 0; c < cols; ++c)
            str_appendf(body, "\\clbrdrt\\brdrs\\clbrdrl\\brdrs\\clbrdrb\\brdrs\\clbrdrr\\brdrs\\cellx%d", (int)((unsigned)cw * (unsigned)(c + 1)));
        str_append_cstr(body, "\n");
        for (size_t c = 0; c < cols; ++c) {
            Str t = STR_INIT;
            if (c < b->rows.items[r].len) rtf_inl(w, &b->rows.items[r].items[c].content, &t);
            const MepmlAlign a = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
            str_append_cstr(body, "\\pard\\plain\\intbl\\fs22");
            str_append_cstr(body, a == MEPML_ALIGN_CENTER ? "\\qc" : a == MEPML_ALIGN_RIGHT ? "\\qr" : a == MEPML_ALIGN_LEFT ? "\\ql" : "");
            str_append_cstr(body, (int)r < b->header_rows ? "\\b " : " ");
            str_append(body, sv_of(&t));
            str_append_cstr(body, "\\cell\n");
            str_free(&t);
        }
        str_append_cstr(body, "\\row\n");
    }
    rtf_caption(w, body, label, &b->caption_inlines);
}

typedef struct IndentCount {
    int indent, count;
} IndentCount;

static void rtf_list(RtfWriter *w, const MepmlBlock *b, Str *body) {
    // Items numbered per level and kind, as they display; one list
    // definition per list and kind, so numbering restarts.
    ARRAY(IndentCount) count = ARRAY_INIT;
    int ls[2] = {0, 0};
    for (size_t i = 0; i < b->items.len; i++) {
        const MepmlListItem *it = &b->items.items[i];
        int *id = &ls[it->ordered ? 1 : 0];
        if (*id == 0) {
            array_push(&w->lists, it->ordered);
            *id = (int)w->lists.len;
        }
        Str text = STR_INIT;
        str_append_cstr(&text, "{\\listtext ");
        if (it->ordered) {
            size_t k = 0;
            while (k < count.len && count.items[k].indent != it->indent) k++;
            if (k == count.len) {
                IndentCount ic = {it->indent, 0};
                array_push(&count, ic);
            }
            str_appendf(&text, "%d.", ++count.items[k].count);
        } else {
            str_append_cstr(&text, "\\bullet");
        }
        str_append_cstr(&text, "\\tab}");
        if (it->checkbox >= 0) str_append_cstr(&text, it->checkbox ? "\\u9746? " : "\\u9744? ");
        rtf_inl(w, &it->content, &text);
        const int lvl = it->indent / 2 < 8 ? it->indent / 2 : 8;
        Str props = str_printf("\\s20\\ls%d\\ilvl%d\\fi-360\\li%d\\sa60", *id, lvl, 360 * (lvl + 2));
        rtf_para(body, sv_of(&props), sv_of(&text));
        str_free(&props);
        str_free(&text);
    }
    array_free(&count);
}

static void rtf_write(RtfWriter *w, Str *result) {
    const MepmlDocument *doc = w->doc;
    Str body = STR_INIT, t = STR_INIT;
    if (doc->title.len > 0) {
        rtf_esc(&t, sv_of(&doc->title));
        rtf_para_c(&body, "\\s7\\qc\\sa320\\b\\fs40", sv_of(&t));
    }
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    static const int kHeadSize[] = {36, 32, 28, 26, 24, 24};
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &hidden);
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (hidden.items[bi]) continue;
        bool show_code = true, show_results = true;
        if (b->kind == MEPML_BLOCK_CODE) mepml_code_exports(doc, b, &show_code, &show_results, sv_from_cstr("both"));
        const Str *label = &labels.items[bi];
        str_clear(&t);
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                rtf_inl(w, &b->inlines, &t);
                if (only_raw(&b->inlines)) str_append(&body, sv_of(&t));
                else rtf_para_c(&body, "", sv_of(&t));
                break;
            case MEPML_BLOCK_HEADING: {
                const int lvl = b->level < 1 ? 1 : b->level > 6 ? 6 : b->level;
                Str props = str_printf("\\s%d\\sb240\\keepn\\b\\outlinelevel%d\\fs%d", lvl, lvl - 1, kHeadSize[lvl - 1]);
                rtf_inl(w, &b->inlines, &t);
                rtf_para(&body, sv_of(&props), sv_of(&t));
                str_free(&props);
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append_cstr(&t, "{\\cs31\\i ");
                rtf_esc(&t, mepml_ex_trim(sv_of(&b->code)));
                str_push(&t, '}');
                rtf_para_c(&body, "\\s18\\qc", sv_of(&t));
                rtf_caption(w, &body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_CODE: rtf_code_block(w, b, show_code, show_results, label, &body); break;
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                rtf_figure(w, &body, sv_of(&b->value), sv_of(&b->alt), false);
                rtf_caption(w, &body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML: {
                // (Its markup rides along in the properties: office props.)
                Str name = str_printf("mepml_markup_%d", ++w->markup_n), stand = STR_INIT;
                rtf_bookmark(&t, sv_of(&name));
                mepml_ex_markup_stand_in(b, &stand);
                rtf_esc(&t, sv_of(&stand));
                rtf_para_c(&body, "", sv_of(&t));
                rtf_caption(w, &body, label, &b->caption_inlines);
                str_free(&stand);
                str_free(&name);
                break;
            }
            case MEPML_BLOCK_TABLE: rtf_table(w, b, label, &body); break;
            case MEPML_BLOCK_LIST: rtf_list(w, b, &body); break;
            case MEPML_BLOCK_RULE: str_append_cstr(&body, "{\\pard\\brdrb\\brdrs\\brdrw10\\brsp20 \\par}\n"); break;
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                rtf_bookmark(&t, sv_from_cstr("mepml_bibliography"));
                str_append_cstr(&t, "References");
                rtf_para_c(&body, "\\s1\\sb240\\keepn\\b\\outlinelevel0\\fs36", sv_of(&t));
                int n = 0;
                for (size_t k = 0; k < doc->cite_order.len; k++) {
                    const StrView key = sv_of(&doc->cite_order.items[k]);
                    const MepmlCitation *c = mepml_ex_find_citation(doc, key);
                    if (!c) abort();  // (std::map::at threw)
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(c, &e);
                    Str name = str_from_cstr("ref_"), entry = STR_INIT;
                    str_append(&name, key);
                    rtf_bookmark(&entry, sv_of(&name));
                    str_appendf(&entry, "[%d]\\tab ", ++n);
                    rtf_esc(&entry, sv_of(&e.lead));
                    if (e.title.len > 0) {
                        str_append_cstr(&entry, "{\\i ");
                        rtf_esc(&entry, sv_of(&e.title));
                        str_push(&entry, '}');
                    }
                    rtf_esc(&entry, sv_of(&e.rest));
                    rtf_para_c(&body, "\\s17\\fi-360\\li360\\sa60", sv_of(&entry));
                    str_free(&entry);
                    str_free(&name);
                    mepml_bib_entry_parts_free(&e);
                }
                break;
            }
            case MEPML_BLOCK_TABLE_OF_CONTENTS:
                rtf_para_c(&body, "\\s19\\sb240\\keepn\\b\\fs28", sv_from_cstr("Contents"));
                for (size_t k = 0; k < doc->blocks.len; k++) {
                    const MepmlBlock *h = &doc->blocks.items[k];
                    if (h->kind != MEPML_BLOCK_HEADING) continue;
                    const int lv = h->level < 1 ? 1 : h->level > 6 ? 6 : h->level;
                    Str props = str_printf("\\s%d\\li%d\\sa40", 10 + lv, 360 * h->level), plain = STR_INIT, e = STR_INIT;
                    mepml_inline_plain_text(&h->inlines, &plain);
                    rtf_esc(&e, sv_of(&plain));
                    rtf_para(&body, sv_of(&props), sv_of(&e));
                    str_free(&e);
                    str_free(&plain);
                    str_free(&props);
                }
                break;
            case MEPML_BLOCK_ABSTRACT: {
                rtf_para_c(&body, "\\s22\\qc\\sb240\\keepn\\b\\fs22", sv_from_cstr("Abstract"));
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    str_clear(&t);
                    rtf_inl(w, &paras.items[k], &t);
                    rtf_para_c(&body, "\\s21\\li720\\ri720\\fs20", sv_of(&t));
                }
                mepml_inlines_list_free(&paras);
                break;
            }
            case MEPML_BLOCK_BOX_BEGIN: {
                // A heading paragraph ruled down its left in the box's
                // colour, on its paper.
                const MepmlBoxKind *k = mepml_find_box_kind(sv_of(&b->keyword));
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, sv_of(&b->keyword), &look);
                const int rule = rtf_color_index(w, k ? sv_of(&look.color) : sv_from_cstr("#2c7fb8"));
                const int tint = rtf_color_index(w, k ? sv_of(&look.tint) : sv_from_cstr("#eef5fb"));
                rtf_esc(&t, sv_of(&look.label));
                if (b->caption_inlines.len > 0) {
                    str_append_cstr(&t, ": ");
                    rtf_inl(w, &b->caption_inlines, &t);
                }
                Str props = str_printf("\\s23\\keepn\\sb200\\li120\\brdrl\\brdrs\\brdrw40\\brsp100\\brdrcf%d\\cbpat%d", rule, tint);
                rtf_para(&body, sv_of(&props), sv_of(&t));
                str_free(&props);
                if (b->inlines.len > 0) {
                    str_clear(&t);
                    rtf_inl(w, &b->inlines, &t);
                    rtf_para_c(&body, "", sv_of(&t));
                }
                mepml_box_look_free(&look);
                break;
            }
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    rtf_inl(w, &tt, &t);
                    mepml_inlines_free(&tt);
                    rtf_para_c(&body, "\\keepn", sv_of(&t));
                }
                break;
            case MEPML_BLOCK_RAW:
                str_append(&body, sv_of(&b->code));
                str_push(&body, '\n');
                break;
            case MEPML_BLOCK_COMMAND:
                rtf_esc(&t, sv_of(&b->text));
                rtf_para_c(&body, "", sv_of(&t));
                break;
            default: break;
        }
    }
    free(hidden.items);
    strlist_free(&labels);
    Str *out = result;
    str_append_cstr(out, "{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n{\\fonttbl");
    for (size_t i = 0; i < w->fonts.len; ++i) {
        const char *fam = i == 0 ? "froman" : i == 2 ? "fmodern" : "fswiss";
        str_appendf(out, "{\\f%d\\%s ", (int)i, fam);
        str_append(out, sv_of(&w->fonts.items[i]));
        str_append_cstr(out, ";}");
    }
    str_append_cstr(out, "}\n{\\colortbl;");
    for (size_t i = 0; i < w->colors.len; i++) {
        const uint32_t c = w->colors.items[i];
        str_appendf(out, "\\red%u\\green%u\\blue%u;", (unsigned)((c >> 16) & 255), (unsigned)((c >> 8) & 255), (unsigned)(c & 255));
    }
    str_append_cstr(out, "}\n");
    // Named styles, so other programs (and mep's reader) know each
    // paragraph's role.
    str_append_cstr(out, "{\\stylesheet{\\s0\\fs22 Normal;}");
    for (int l = 1; l <= 6; ++l) str_appendf(out, "{\\s%d\\outlinelevel%d\\sbasedon0\\snext0 heading %d;}", l, l - 1, l);
    str_append_cstr(out, "{\\s7\\sbasedon0 Title;}{\\s8\\sbasedon0 Source Code;}{\\s9\\sbasedon0 Quote;}{\\s10\\sbasedon0 caption;}");
    for (int l = 1; l <= 6; ++l) str_appendf(out, "{\\s%d\\sbasedon0 toc %d;}", 10 + l, l);
    str_append_cstr(out, "{\\s17\\sbasedon0 Bibliography;}{\\s18\\sbasedon0 Math Display;}{\\s19\\sbasedon0 TOC Heading;}{\\s20\\sbasedon0 List Paragraph;}"
                         "{\\s21\\sbasedon0 Abstract;}{\\s22\\sbasedon0 Abstract Title;}{\\s23\\sbasedon0 Box Title;}"
                         "{\\*\\cs30 Verbatim Char;}{\\*\\cs31 Math;}");  // (bare: some readers apply a character style's look to paragraphs)
    for (size_t i = 0; i < w->classes.len; ++i) {
        str_appendf(out, "{\\*\\cs%d mep class ", 40 + (int)i);
        str_append(out, sv_of(&w->classes.items[i]));
        str_append_cstr(out, ";}");
    }
    str_append_cstr(out, "}\n");
    if (w->lists.len > 0) {
        Str table = str_from_cstr("{\\*\\listtable"), overrides = str_from_cstr("{\\*\\listoverridetable");
        for (size_t i = 0; i < w->lists.len; ++i) {
            const int id = (int)(i + 1);
            str_appendf(&table, "{\\list\\listtemplateid%d\\listhybrid", id);
            for (int l = 0; l < 9; ++l) {
                if (w->lists.items[i])
                    str_appendf(&table, "{\\listlevel\\levelnfc0\\levelnfcn0\\leveljc0\\levelstartat1\\levelfollow0{\\leveltext\\'02\\'%02x.;}{\\levelnumbers\\'01;}",
                                l);
                else
                    str_appendf(&table, "{\\listlevel\\levelnfc23\\levelnfcn23\\leveljc0\\levelstartat1\\levelfollow0{\\leveltext\\'01%s;}{\\levelnumbers;}",
                                l % 2 ? "\\u9702 ?" : "\\u8226 ?");
                str_appendf(&table, "\\fi-360\\li%d}", 360 * (l + 2));
            }
            str_appendf(&table, "\\listid%d}", id);
            str_appendf(&overrides, "{\\listoverride\\listid%d\\listoverridecount0\\ls%d}", id, id);
        }
        str_append(out, sv_of(&table));
        str_append_cstr(out, "}\n");
        str_append(out, sv_of(&overrides));
        str_append_cstr(out, "}\n");
        str_free(&table);
        str_free(&overrides);
    }
    if (doc->title.len > 0) {
        str_append_cstr(out, "{\\info{\\title ");
        rtf_esc(out, sv_of(&doc->title));
        str_append_cstr(out, "}}\n");
    }
    MepmlAttrs props = {NULL, 0, 0};
    mepml_ex_office_props(doc, &props);
    if (props.len > 0) {
        str_append_cstr(out, "{\\*\\userprops");
        for (size_t i = 0; i < props.len; i++) {
            str_append_cstr(out, "{\\propname ");
            rtf_esc(out, sv_of(&props.items[i].name));
            str_append_cstr(out, "}\\proptype30{\\staticval ");
            rtf_esc(out, sv_of(&props.items[i].value));
            str_append_cstr(out, "}\n");
        }
        str_append_cstr(out, "}\n");
    }
    mepml_attrs_free(&props);
    str_append(out, sv_of(&body));
    str_append_cstr(out, "}\n");
    str_free(&t);
    str_free(&body);
}

void mepml_to_rtf(const MepmlDocument *doc, StrView base_dir, Str *out) {
    RtfWriter w;
    memset(&w, 0, sizeof(w));
    w.doc = doc;
    w.base_dir = base_dir;
    strlist_push_cstr(&w.fonts, "Times New Roman");
    strlist_push_cstr(&w.fonts, "Helvetica");
    strlist_push_cstr(&w.fonts, "Courier New");
    static const uint32_t kColors[] = {0x000000, 0x1a5fb4, 0x2e7d32, 0xc62828, 0xfff3a3, 0x6b6b6b};
    for (size_t i = 0; i < sizeof(kColors) / sizeof(kColors[0]); i++) array_push(&w.colors, kColors[i]);
    rtf_write(&w, out);
    strlist_free(&w.classes);
    strlist_free(&w.fonts);
    array_free(&w.colors);
    array_free(&w.lists);
}
