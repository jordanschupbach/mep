// mepml -> OpenDocument text (.odt). See mepml_export.h.
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "mepml_element.h"
#include "mepml_export_internal.h"
#include "mepml_export.h"
#include "zip_archive.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

// (int)d as x86 computes it: INT_MIN for NaN and for what does not fit.
static int x86_int(double d) {
    if (!(d > -2147483649.0 && d < 2147483648.0)) return INT32_MIN;
    return (int)d;
}

typedef struct OdtFmt {
    bool b, i, u, strike, sup, sub, mono, mark;
    char color[16];
    StrView font;
    double pt;
    MepmlSheetLook sheet;  // what the document's style sheets change of the run (not part of the key)
} OdtFmt;

static OdtFmt odt_fmt(void) {
    OdtFmt f;
    memset(&f, 0, sizeof f);
    mepml_ex_sheet_look_init(&f.sheet);
    return f;
}

static void odt_key(const OdtFmt *f, Str *k) {
    str_clear(k);
    if (f->b) str_push(k, 'b');
    if (f->i) str_push(k, 'i');
    if (f->u) str_push(k, 'u');
    if (f->strike) str_push(k, 's');
    if (f->sup) str_push(k, '^');
    if (f->sub) str_push(k, '_');
    if (f->mono) str_push(k, 'm');
    if (f->mark) str_push(k, 'h');
    str_push(k, '|');
    str_append_cstr(k, f->color);
    str_push(k, '|');
    str_append(k, f->font);
    str_appendf(k, "|%f", f->pt);
}

typedef struct OdtWriter {
    const MepmlDocument *doc;
    StrView base_dir;
    StrList style_keys;  // OdtFmt key of T<n+1>
    Str auto_styles;
    ZipEntries pictures;
    int note_n, pic_n, code_n, markup_n;
    MepmlExportTextStyler *styler;
    MepmlSheetStyles sheet_styles;  // the "MepSheet_..." styles the body uses
} OdtWriter;

static void odt_style_for(OdtWriter *w, const OdtFmt *f, const Str *key, Str *name) {
    for (size_t i = 0; i < w->style_keys.len; i++) {
        if (sv_eq(sv_of(&w->style_keys.items[i]), sv_of(key))) {
            str_appendf(name, "T%zu", i + 1);
            return;
        }
    }
    str_appendf(name, "T%zu", w->style_keys.len + 1);
    Str props = STR_INIT;
    if (f->b) str_append_cstr(&props, " fo:font-weight=\"bold\"");
    if (f->i) str_append_cstr(&props, " fo:font-style=\"italic\"");
    if (f->u) str_append_cstr(&props, " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"");
    if (f->strike) str_append_cstr(&props, " style:text-line-through-style=\"solid\"");
    if (f->sup) str_append_cstr(&props, " style:text-position=\"super 58%\"");
    if (f->sub) str_append_cstr(&props, " style:text-position=\"sub 58%\"");
    if (f->mono) {
        str_append_cstr(&props, " style:font-name=\"Liberation Mono\" fo:font-family=\"'Liberation Mono'\"");
    } else if (f->font.len > 0) {
        str_append_cstr(&props, " fo:font-family=\"");
        mepml_ex_xml_esc(&props, f->font);
        str_push(&props, '"');
    }
    if (f->mark) str_append_cstr(&props, " fo:background-color=\"#fff3a3\"");
    if (f->color[0]) str_appendf(&props, " fo:color=\"#%s\"", f->color);
    if (f->pt > 0) str_appendf(&props, " fo:font-size=\"%dpt\"", x86_int(f->pt));
    str_append_cstr(&w->auto_styles, "<style:style style:name=\"");
    str_append(&w->auto_styles, sv_of(name));
    str_append_cstr(&w->auto_styles, "\" style:family=\"text\"><style:text-properties");
    str_append(&w->auto_styles, sv_of(&props));
    str_append_cstr(&w->auto_styles, "/></style:style>");
    strlist_push(&w->style_keys, sv_of(key));
    str_free(&props);
}

static void odt_run(OdtWriter *w, Str *o, StrView text, const OdtFmt *f) {
    if (text.len == 0) return;
    Str t = STR_INIT;
    // Runs of spaces and tabs need ODF's own elements.
    for (size_t k = 0; k < text.len; ++k) {
        const char c = text.ptr[k];
        if (c == '\t') {
            str_append_cstr(&t, "<text:tab/>");
        } else if (c == '\n' || c == '\r') {
            str_push(&t, ' ');  // ODF text is whitespace-collapsed anyway
        } else if (c == ' ' && (k == 0 || (k + 1 < text.len && text.ptr[k + 1] == ' '))) {
            // ODF drops leading spaces and folds runs of them: those are
            // written as <text:s/>.
            size_t n = 0;
            while (k < text.len && text.ptr[k] == ' ') {
                ++n;
                ++k;
            }
            --k;
            str_appendf(&t, "<text:s text:c=\"%zu\"/>", n);
        } else {
            mepml_ex_xml_esc(&t, sv_make(&c, 1));
        }
    }
    Str key = STR_INIT, plain_key = STR_INIT;
    const OdtFmt plain = odt_fmt();
    odt_key(f, &key);
    odt_key(&plain, &plain_key);
    if (!sv_eq(sv_of(&key), sv_of(&plain_key))) {
        Str name = STR_INIT, wrapped = str_from_cstr("<text:span text:style-name=\"");
        odt_style_for(w, f, &key, &name);
        str_append(&wrapped, sv_of(&name));
        str_append_cstr(&wrapped, "\">");
        str_append(&wrapped, sv_of(&t));
        str_append_cstr(&wrapped, "</text:span>");
        str_free(&t);
        t = wrapped;
        str_free(&name);
    }
    // The sheets' look round the run's own, as a named style.
    if (mepml_ex_sheet_look_any(&f->sheet)) {
        mepml_ex_sheet_styles_put(&w->sheet_styles, &f->sheet, '_');
        str_append_cstr(o, "<text:span text:style-name=\"");
        mepml_ex_sheet_look_id(&f->sheet, '_', o);
        str_append_cstr(o, "\">");
        str_append(o, sv_of(&t));
        str_append_cstr(o, "</text:span>");
    } else {
        str_append(o, sv_of(&t));
    }
    str_free(&key);
    str_free(&plain_key);
    str_free(&t);
}

static void odt_node(OdtWriter *w, const MepmlInline *x, OdtFmt f, Str *o);

static void odt_inl(OdtWriter *w, const MepmlInlines *ins, const OdtFmt *f, Str *o) {
    for (size_t i = 0; i < ins->len; i++) odt_node(w, &ins->items[i], *f, o);
}

static void odt_node(OdtWriter *w, const MepmlInline *x, OdtFmt f, Str *o) {
    const bool styled = mepml_export_text_styler_active(w->styler) && x->kind != MEPML_INLINE_TEXT;
    MepmlStyleChange change;
    mepml_style_change_init(&change);
    if (styled) mepml_export_text_styler_enter(w->styler, x, &change);
    const OdtFmt plain = odt_fmt();
    bool container = false;
    switch (x->kind) {
        case MEPML_INLINE_TEXT: odt_run(w, o, sv_of(&x->text), &f); break;
        case MEPML_INLINE_BOLD: f.b = true; container = true; break;
        case MEPML_INLINE_ITALIC: f.i = true; container = true; break;
        case MEPML_INLINE_UNDERLINE: f.u = true; container = true; break;
        case MEPML_INLINE_SUPERSCRIPT: f.sup = true; container = true; break;
        case MEPML_INLINE_SUBSCRIPT: f.sub = true; container = true; break;
        case MEPML_INLINE_SMALL: f.pt = 9; container = true; break;
        case MEPML_INLINE_BIG: f.pt = 15; container = true; break;
        case MEPML_INLINE_MONO: f.mono = true; container = true; break;
        case MEPML_INLINE_HIGHLIGHT: f.mark = true; container = true; break;
        case MEPML_INLINE_STRIKE: f.strike = true; container = true; break;
        case MEPML_INLINE_INSERT:
            f.u = true;
            snprintf(f.color, sizeof f.color, "2e7d32");
            container = true;
            break;
        case MEPML_INLINE_DELETE:
            f.strike = true;
            snprintf(f.color, sizeof f.color, "c62828");
            container = true;
            break;
        case MEPML_INLINE_VERBATIM:
            str_append_cstr(o, "<text:span text:style-name=\"Source_20_Text\">");
            odt_run(w, o, sv_of(&x->text), &plain);
            str_append_cstr(o, "</text:span>");
            break;
        case MEPML_INLINE_FONT: f.font = sv_of(&x->arg); container = true; break;
        case MEPML_INLINE_FONT_SIZE: f.pt = atof(str_cstr(&x->arg)); container = true; break;
        // A text style named for the class (the styles define one per class,
        // in the look the document's sheets give it).
        case MEPML_INLINE_CLASS:
            if (!mepml_is_box_kind_name(sv_of(&x->arg))) {
                container = true;
                break;
            }
            str_append_cstr(o, "<text:span text:style-name=\"MepClass_");
            str_append(o, sv_of(&x->arg));
            str_append_cstr(o, "\">");
            odt_inl(w, &x->children, &f, o);
            str_append_cstr(o, "</text:span>");
            break;
        case MEPML_INLINE_COLOR: {
            uint32_t rgb = 0;
            if (mepml_parse_color(sv_of(&x->arg), &rgb)) snprintf(f.color, sizeof f.color, "%06x", rgb);
            container = true;
            break;
        }
        case MEPML_INLINE_LINK: {
            Str target = STR_INIT;
            mepml_link_target(sv_of(&x->arg), &target);
            str_append_cstr(o, "<text:a xlink:type=\"simple\" xlink:href=\"");
            mepml_ex_xml_esc(o, sv_of(&target));
            str_append_cstr(o, "\">");
            odt_inl(w, &x->children, &f, o);
            str_append_cstr(o, "</text:a>");
            str_free(&target);
            break;
        }
        case MEPML_INLINE_FOOTNOTE: {
            const int n = ++w->note_n;
            str_appendf(o, "<text:note text:id=\"ftn%d\" text:note-class=\"footnote\"><text:note-citation>%d</text:note-citation><text:note-body><text:p text:style-name=\"Footnote\">",
                        n, n);
            odt_inl(w, &x->children, &plain, o);
            str_append_cstr(o, "</text:p></text:note-body></text:note>");
            break;
        }
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: {
            // A link to the entry's bookmark; its title says which kind.
            const bool p = x->kind == MEPML_INLINE_CITEP;
            Str label = STR_INIT;
            mepml_cite_label(w->doc, sv_of(&x->text), p, &label);
            str_append_cstr(o, "<text:a xlink:type=\"simple\" xlink:href=\"#ref_");
            mepml_ex_xml_esc(o, sv_of(&x->text));
            str_append_cstr(o, "\" office:title=\"");
            str_append_cstr(o, p ? "\\citep" : "\\cite");
            str_append_cstr(o, "\">");
            odt_run(w, o, sv_of(&label), &f);
            str_append_cstr(o, "</text:a>");
            str_free(&label);
            break;
        }
        case MEPML_INLINE_MATH:
            str_append_cstr(o, "<text:span text:style-name=\"Math\">");
            odt_run(w, o, sv_of(&x->text), &plain);
            str_append_cstr(o, "</text:span>");
            break;
        case MEPML_INLINE_COMMENT: break;
        case MEPML_INLINE_RAW: str_append(o, sv_of(&x->text)); break;  // ODF inline XML, as written
        case MEPML_INLINE_COMMAND: {
            Str call = STR_INIT;
            str_push(&call, '\\');
            str_append(&call, sv_of(&x->arg));
            str_push(&call, '(');
            str_append(&call, sv_of(&x->text));
            str_push(&call, ')');
            odt_run(w, o, sv_of(&call), &f);
            str_free(&call);
            break;
        }
        default: container = true; break;
    }
    if (container) {
        mepml_ex_sheet_look_take_for(&f.sheet, x, &change, f.color);  // (after the kind's own look: a sheet's rule for it wins)
        odt_inl(w, &x->children, &f, o);
    }
    str_free(&change.color);
    if (styled) mepml_export_text_styler_leave(w->styler);
}

static void odt_p(Str *o, const char *style, StrView body) {
    str_append_cstr(o, "<text:p");
    if (style[0]) str_appendf(o, " text:style-name=\"%s\"", style);
    str_push(o, '>');
    str_append(o, body);
    str_append_cstr(o, "</text:p>");
}

// `result`: a picture a code block printed, named "resultN" rather than
// "imageN" so the importer gives it back to the block.
static void odt_picture(OdtWriter *w, Str *o, StrView path, StrView alt, bool decorative, bool result) {
    Str resolved = STR_INIT, bytes = STR_INIT;
    const char *ext = "";
    int wd = 0, ht = 0;
    // A picture that cannot be read is linked (ODF paths are relative to
    // the package, hence ../), not embedded.
    mepml_ex_resolve_rel(w->base_dir, path, &resolved);
    const bool linked = !mepml_ex_read_binary(str_cstr(&resolved), &bytes) || !mepml_ex_image_size(sv_of(&bytes), &wd, &ht, &ext) ||
                        wd <= 0 || ht <= 0;
    if (linked) {
        wd = 384;
        ht = 288;
    }
    const bool relative = path.len > 0 && path.ptr[0] != '/' && sv_find(path, sv_from_cstr("://"), 0) == SV_NPOS;
    Str name = STR_INIT;
    if (linked) {
        if (relative) str_append_cstr(&name, "../");
        str_append(&name, path);
    } else {
        str_appendf(&name, "Pictures/image%d.%s", w->pic_n + 1, strcmp(ext, "png") == 0 ? "png" : "jpg");
    }
    ++w->pic_n;
    if (!linked) zip_entries_push(&w->pictures, sv_of(&name), sv_of(&bytes), true);
    // 96 dpi, at most 16 cm wide.
    double wcm = wd / 96.0 * 2.54, hcm = ht / 96.0 * 2.54;
    if (wcm > 16.0) {
        hcm *= 16.0 / wcm;
        wcm = 16.0;
    }
    char size[96];
    snprintf(size, sizeof size, "svg:width=\"%.2fcm\" svg:height=\"%.2fcm\"", wcm, hcm);
    Str body = STR_INIT;
    str_appendf(&body, "<draw:frame draw:name=\"%s%d\" text:anchor-type=\"as-char\" %s", result ? "result" : "image", w->pic_n, size);
    if (decorative) str_append_cstr(&body, " loext:decorative=\"true\"");
    str_append_cstr(&body, "><draw:image xlink:href=\"");
    mepml_ex_xml_esc(&body, sv_of(&name));
    str_append_cstr(&body, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/>");
    if (alt.len > 0) {
        str_append_cstr(&body, "<svg:desc>");
        mepml_ex_xml_esc(&body, alt);
        str_append_cstr(&body, "</svg:desc>");
    }
    str_append_cstr(&body, "</draw:frame>");
    odt_p(o, "Figure", sv_of(&body));
    str_free(&body);
    str_free(&name);
    str_free(&bytes);
    str_free(&resolved);
}

// A figure: its picture, or -- for a video -- a line naming the file.
static void odt_figure(OdtWriter *w, Str *o, StrView path, StrView alt, bool decorative, bool result) {
    if (!mepml_is_video_path(path)) {
        odt_picture(w, o, path, alt, decorative, result);
        return;
    }
    Str stand = STR_INIT, runs = STR_INIT;
    mepml_ex_video_stand_in(&stand, path, result);
    const OdtFmt f = odt_fmt();
    odt_run(w, &runs, sv_of(&stand), &f);
    odt_p(o, "", sv_of(&runs));
    str_free(&runs);
    str_free(&stand);
}

static void odt_caption(OdtWriter *w, Str *o, const Str *label, const MepmlInlines *cap) {
    if (cap->len == 0) return;
    OdtFmt bold = odt_fmt();
    bold.b = true;
    const OdtFmt plain = odt_fmt();
    Str runs = STR_INIT;
    if (label->len > 0) {
        Str l = str_from(sv_of(label));
        str_append_cstr(&l, ": ");
        odt_run(w, &runs, sv_of(&l), &bold);
        str_free(&l);
    }
    odt_inl(w, cap, &plain, &runs);
    odt_p(o, "Caption", sv_of(&runs));
    str_free(&runs);
}

static void odt_list_open(Str *body, bool numbered) {
    str_appendf(body, "<text:list text:style-name=\"%s\">", numbered ? "LNum" : "LBullet");
}

static void odt_list(OdtWriter *w, const MepmlBlock *b, const OdtFmt *none, Str *body) {
    // Nested <text:list>s by indent.
    const bool ordered = b->items.len > 0 && b->items.items[0].ordered;
    ARRAY(int) depth = ARRAY_INIT;
    odt_list_open(body, ordered);
    bool top_ordered = ordered;
    array_push(&depth, b->items.len == 0 ? 0 : b->items.items[0].indent);
    bool open_item = false;
    Str runs = STR_INIT;
    for (size_t i = 0; i < b->items.len; i++) {
        const MepmlListItem *it = &b->items.items[i];
        while (depth.len > 1 && it->indent < array_last(&depth)) {
            str_append_cstr(body, "</text:list-item></text:list>");
            depth.len--;
        }
        // Bullets turning into numbers (or back) at the top: a new list.
        if (depth.len == 1 && open_item && it->indent <= array_last(&depth) && it->ordered != top_ordered) {
            str_append_cstr(body, "</text:list-item></text:list>");
            odt_list_open(body, it->ordered);
            top_ordered = it->ordered;
            open_item = false;
        }
        if (it->indent > array_last(&depth) && open_item) {
            odt_list_open(body, it->ordered);
            array_push(&depth, it->indent);
            open_item = false;
        } else if (open_item) {
            str_append_cstr(body, "</text:list-item>");
        }
        const char *lead = it->checkbox < 0 ? "" : it->checkbox ? "\xE2\x98\x92 " : "\xE2\x98\x90 ";
        str_clear(&runs);
        odt_run(w, &runs, sv_from_cstr(lead), none);
        odt_inl(w, &it->content, none, &runs);
        str_append_cstr(body, "<text:list-item>");
        odt_p(body, "ListText", sv_of(&runs));
        open_item = true;
    }
    for (size_t d = 0; d < depth.len; ++d) {
        if (open_item || d) str_append_cstr(body, "</text:list-item>");
        str_append_cstr(body, "</text:list>");
    }
    str_free(&runs);
    array_free(&depth);
}

static void odt_table(OdtWriter *w, const MepmlBlock *b, size_t bi, const Str *label, Str *body) {
    size_t cols = 0;
    for (size_t r = 0; r < b->rows.len; r++)
        if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
    if (cols == 0) return;
    str_appendf(body, "<table:table table:name=\"Table%zu\" table:style-name=\"Grid\">", bi);
    if (b->alt.len > 0) {
        str_append_cstr(body, "<table:desc>");
        mepml_ex_xml_esc(body, sv_of(&b->alt));
        str_append_cstr(body, "</table:desc>");
    }
    str_appendf(body, "<table:table-column table:number-columns-repeated=\"%zu\"/>", cols);
    Str cell = STR_INIT;
    for (size_t r = 0; r < b->rows.len; ++r) {
        const bool head = (int)r < b->header_rows;
        if (head && r == 0) str_append_cstr(body, "<table:table-header-rows>");
        str_append_cstr(body, "<table:table-row>");
        OdtFmt f = odt_fmt();
        f.b = head;
        for (size_t c = 0; c < cols; ++c) {
            const MepmlAlign a = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
            const char *ps = a == MEPML_ALIGN_CENTER  ? "TableCenter"
                             : a == MEPML_ALIGN_RIGHT ? "TableRight"
                             : a == MEPML_ALIGN_LEFT  ? "TableLeft"
                                                      : "TableContents";
            str_clear(&cell);
            if (c < b->rows.items[r].len) odt_inl(w, &b->rows.items[r].items[c].content, &f, &cell);
            str_append_cstr(body, "<table:table-cell table:style-name=\"Cell\" office:value-type=\"string\">");
            odt_p(body, ps, sv_of(&cell));
            str_append_cstr(body, "</table:table-cell>");
        }
        str_append_cstr(body, "</table:table-row>");
        if (head && (int)r + 1 == b->header_rows) str_append_cstr(body, "</table:table-header-rows>");
    }
    str_append_cstr(body, "</table:table>");
    odt_caption(w, body, label, &b->caption_inlines);
    str_free(&cell);
}

static void odt_code(OdtWriter *w, const MepmlBlock *b, bool show_code, bool show_results, const OdtFmt *none, const Str *label, Str *body) {
    const size_t before = body->len;
    Str runs = STR_INIT;
    if (show_code) {
        Str mark = str_printf("<text:bookmark text:name=\"mepml_code_%d\"/>", ++w->code_n);
        StrView rest = sv_of(&b->code), l;
        while (mepml_ex_next_line(&rest, &l)) {
            str_clear(&runs);
            str_append(&runs, sv_of(&mark));
            odt_run(w, &runs, l, none);
            odt_p(body, "Preformatted_20_Text", sv_of(&runs));
            str_clear(&mark);
        }
        if (mark.len > 0) odt_p(body, "Preformatted_20_Text", sv_of(&mark));
        str_free(&mark);
    }
    OdtFmt out = odt_fmt();
    snprintf(out.color, sizeof out.color, "555555");
    if (show_results) {
        StrList rls = STRLIST_INIT;
        mepml_ex_result_text_lines(b, &rls);
        Str img = STR_INIT;
        for (size_t i = 0; i < rls.len; i++) {
            const StrView rl = sv_of(&rls.items[i]);
            if (b->result_format.len > 0 || !mepml_ex_result_image(rl, &img)) {
                str_clear(&runs);
                odt_run(w, &runs, rl, &out);
                odt_p(body, "Preformatted_20_Text", sv_of(&runs));
            }
        }
        str_free(&img);
        strlist_free(&rls);
        for (size_t i = 0; i < b->result_images.len; i++)
            odt_figure(w, body, sv_of(&b->result_images.items[i].text), sv_of(&b->alt), mepml_ex_decorative(b), true);
    }
    if (body->len > before) odt_caption(w, body, label, &b->caption_inlines);
    str_free(&runs);
}

static void odt_body(OdtWriter *w, Str *body) {
    const MepmlDocument *doc = w->doc;
    OdtFmt none = odt_fmt();
    Str runs = STR_INIT;
    if (doc->title.len > 0) {
        odt_run(w, &runs, sv_of(&doc->title), &none);
        odt_p(body, "Title", sv_of(&runs));
    }
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &hidden);
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (hidden.items[bi]) continue;
        // (The block's own text: what the document's sheets change of it.)
        none = odt_fmt();
        MepmlStyleChange ch;
        mepml_style_change_init(&ch);
        mepml_export_text_styler_for_block(w->styler, b, &ch);
        mepml_ex_sheet_look_take(&none.sheet, &ch);
        str_free(&ch.color);
        bool show_code = true, show_results = true;
        if (b->kind == MEPML_BLOCK_CODE) mepml_code_exports(doc, b, &show_code, &show_results, sv_from_cstr("both"));
        const Str *label = &labels.items[bi];
        str_clear(&runs);
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                odt_inl(w, &b->inlines, &none, &runs);
                if (mepml_ex_only_raw(&b->inlines)) str_append(body, sv_of(&runs));
                else odt_p(body, "", sv_of(&runs));
                break;
            case MEPML_BLOCK_HEADING: {
                const int lvl = b->level < 1 ? 1 : b->level > 6 ? 6 : b->level;
                str_appendf(body, "<text:h text:style-name=\"Heading_20_%d\" text:outline-level=\"%d\">", lvl, lvl);
                odt_inl(w, &b->inlines, &none, body);
                str_append_cstr(body, "</text:h>");
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append_cstr(&runs, "<text:span text:style-name=\"Math\">");
                odt_run(w, &runs, mepml_ex_trim(sv_of(&b->code)), &none);
                str_append_cstr(&runs, "</text:span>");
                odt_p(body, "Math_20_Display", sv_of(&runs));
                odt_caption(w, body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_CODE: odt_code(w, b, show_code, show_results, &none, label, body); break;
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                odt_figure(w, body, sv_of(&b->value), sv_of(&b->alt), mepml_ex_decorative(b), false);
                odt_caption(w, body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML: {
                // (Its markup rides along in the properties.)
                Str stand = STR_INIT;
                str_appendf(&runs, "<text:bookmark text:name=\"mepml_markup_%d\"/>", ++w->markup_n);
                mepml_ex_markup_stand_in(b, &stand);
                odt_run(w, &runs, sv_of(&stand), &none);
                odt_p(body, "", sv_of(&runs));
                odt_caption(w, body, label, &b->caption_inlines);
                str_free(&stand);
                break;
            }
            case MEPML_BLOCK_TABLE: odt_table(w, b, bi, label, body); break;
            case MEPML_BLOCK_LIST: odt_list(w, b, &none, body); break;
            case MEPML_BLOCK_RULE: odt_p(body, "Rule", sv_make("", 0)); break;
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                str_append_cstr(body, "<text:h text:style-name=\"Heading_20_1\" text:outline-level=\"1\"><text:bookmark "
                                      "text:name=\"mepml_bibliography\"/>References</text:h>");
                int n = 0;
                OdtFmt itf = odt_fmt();
                itf.i = true;
                for (size_t k = 0; k < doc->cite_order.len; k++) {
                    const StrView key = sv_of(&doc->cite_order.items[k]);
                    const MepmlCitation *c = mepml_ex_find_citation(doc, key);
                    if (!c) abort();  // (std::map::at threw)
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(c, &e);
                    Str lead = str_printf("[%d] ", ++n);
                    str_append(&lead, sv_of(&e.lead));
                    str_clear(&runs);
                    str_append_cstr(&runs, "<text:bookmark text:name=\"ref_");
                    mepml_ex_xml_esc(&runs, key);
                    str_append_cstr(&runs, "\"/>");
                    odt_run(w, &runs, sv_of(&lead), &none);
                    odt_run(w, &runs, sv_of(&e.title), &itf);
                    odt_run(w, &runs, sv_of(&e.rest), &none);
                    odt_p(body, "Bibliography", sv_of(&runs));
                    str_free(&lead);
                    mepml_bib_entry_parts_free(&e);
                }
                break;
            }
            case MEPML_BLOCK_TABLE_OF_CONTENTS:
                str_append_cstr(body, "<text:h text:style-name=\"Contents_20_Heading\" text:outline-level=\"1\">Contents</text:h>");
                for (size_t k = 0; k < doc->blocks.len; k++) {
                    const MepmlBlock *h = &doc->blocks.items[k];
                    if (h->kind != MEPML_BLOCK_HEADING) continue;
                    char style[32];
                    snprintf(style, sizeof style, "Contents_20_%d", h->level < 6 ? h->level : 6);
                    Str plain = STR_INIT;
                    mepml_inline_plain_text(&h->inlines, &plain);
                    str_clear(&runs);
                    odt_run(w, &runs, sv_of(&plain), &none);
                    odt_p(body, style, sv_of(&runs));
                    str_free(&plain);
                }
                break;
            case MEPML_BLOCK_ABSTRACT: {
                odt_run(w, &runs, sv_from_cstr("Abstract"), &none);
                odt_p(body, "Abstract_20_Title", sv_of(&runs));
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    str_clear(&runs);
                    odt_inl(w, &paras.items[k], &none, &runs);
                    odt_p(body, "Abstract", sv_of(&runs));
                }
                mepml_inlines_list_free(&paras);
                break;
            }
            case MEPML_BLOCK_BOX_BEGIN: {
                // A heading paragraph in the box's own style.
                const MepmlBoxKind *k = mepml_find_box_kind(sv_of(&b->keyword));
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, sv_of(&b->keyword), &look);
                Str head = str_from(sv_of(&look.label));
                if (b->caption_inlines.len > 0) str_append_cstr(&head, ": ");
                odt_run(w, &runs, sv_of(&head), &none);
                if (b->caption_inlines.len > 0) odt_inl(w, &b->caption_inlines, &none, &runs);
                char style[64];
                snprintf(style, sizeof style, "Box_20_%s", k ? k->label : "Definition");
                odt_p(body, style, sv_of(&runs));
                if (b->inlines.len > 0) {
                    str_clear(&runs);
                    odt_inl(w, &b->inlines, &none, &runs);
                    odt_p(body, "", sv_of(&runs));
                }
                str_free(&head);
                mepml_box_look_free(&look);
                break;
            }
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    odt_inl(w, &tt, &none, &runs);
                    mepml_inlines_free(&tt);
                    odt_p(body, "", sv_of(&runs));
                }
                break;
            case MEPML_BLOCK_RAW: str_append(body, sv_of(&b->code)); break;
            case MEPML_BLOCK_COMMAND:
                odt_run(w, &runs, sv_of(&b->text), &none);
                odt_p(body, "", sv_of(&runs));
                break;
            default: break;
        }
    }
    free(hidden.items);
    strlist_free(&labels);
    str_free(&runs);
}

static const char *kOdtNs =
    "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
    "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" "
    "xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
    "xmlns:xlink=\"http://www.w3.org/1999/xlink\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
    "xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\" xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" "
    "xmlns:loext=\"urn:org:documentfoundation:names:experimental:office:xmlns:loext:1.0\" "
    "office:version=\"1.3\"";

static void odt_text_props(Str *s, const MepmlExportTextLook *look) {
    const double raw = (double)look->font_size * 11.0;
    const double sz = 8.0 < raw ? raw : 8.0;  // std::max(8.0, raw)
    str_appendf(s, "<style:text-properties fo:font-size=\"%.1fpt\"", sz);
    if (look->bold) str_append_cstr(s, " fo:font-weight=\"bold\"");
    if (look->italic) str_append_cstr(s, " fo:font-style=\"italic\"");
    if (look->color.len == 7) {
        str_append_cstr(s, " fo:color=\"");
        str_append(s, sv_of(&look->color));
        str_push(s, '"');
    }
    str_append_cstr(s, "/>");
}

static void odt_look_for(const MepmlDocument *doc, const MepmlElement *chain, size_t n, MepmlExportTextLook *out) {
    out->color = (Str)STR_INIT;
    out->bold = out->italic = out->underline = false;
    out->font_size = 1.0f;
    mepml_export_look_for(doc, chain, n, out);
}

static void odt_list_margin(Str *s, int l) {
    char buf[64];
    snprintf(buf, sizeof buf, "%f", l * 0.8);
    str_append_n(s, buf, strlen(buf) < 4 ? strlen(buf) : 4);
}

static void odt_styles(const MepmlDocument *doc, const MepmlSheetStyles *sheet_styles, Str *s) {
    str_appendf(s,
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-styles %s><office:font-face-decls><style:font-face style:name=\"Liberation Mono\" "
                "svg:font-family=\"'Liberation Mono'\" style:font-pitch=\"fixed\"/></office:font-face-decls><office:styles>"
                "<style:default-style style:family=\"paragraph\"><style:paragraph-properties fo:margin-bottom=\"0.2cm\"/><style:text-properties "
                "fo:font-size=\"11pt\"/></style:default-style>"
                "<style:style style:name=\"Standard\" style:family=\"paragraph\" style:class=\"text\"/>",
                kOdtNs);
    // The title's and the headings' size, weight and colour are the sheets'.
    MepmlElement chain[2];
    mepml_element_init(&chain[0]);
    mepml_element_init(&chain[1]);
    MepmlExportTextLook look;
    mepml_element_make(&chain[0], sv_from_cstr("header"));
    mepml_element_make_attr(&chain[1], sv_from_cstr("meta"), sv_from_cstr("key"), sv_from_cstr("title"));
    odt_look_for(doc, chain, 2, &look);
    str_append_cstr(s, "<style:style style:name=\"Title\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties "
                       "fo:text-align=\"center\" fo:margin-bottom=\"0.5cm\"/>");
    odt_text_props(s, &look);
    str_append_cstr(s, "</style:style>");
    str_free(&look.color);
    for (int i = 1; i <= 6; ++i) {
        char lv[8];
        snprintf(lv, sizeof lv, "%d", i);
        mepml_element_free(&chain[0]);
        mepml_element_init(&chain[0]);
        mepml_element_make_attr(&chain[0], sv_from_cstr("heading"), sv_from_cstr("level"), sv_from_cstr(lv));
        odt_look_for(doc, chain, 1, &look);
        str_appendf(s,
                    "<style:style style:name=\"Heading_20_%d\" style:display-name=\"Heading %d\" style:family=\"paragraph\" style:parent-style-name=\"Standard\" "
                    "style:default-outline-level=\"%d\" style:class=\"text\"><style:paragraph-properties fo:margin-top=\"0.4cm\" fo:margin-bottom=\"0.2cm\" "
                    "fo:keep-with-next=\"always\"/>",
                    i, i, i);
        odt_text_props(s, &look);
        str_append_cstr(s, "</style:style>");
        str_free(&look.color);
    }
    mepml_element_free(&chain[0]);
    mepml_element_free(&chain[1]);
    str_append_cstr(s, "<style:style style:name=\"Source_20_Text\" style:display-name=\"Source Text\" style:family=\"text\"><style:text-properties "
                       "style:font-name=\"Liberation Mono\" fo:font-family=\"'Liberation Mono'\"/></style:style>");
    str_append_cstr(s, "<style:style style:name=\"Math\" style:family=\"text\"><style:text-properties fo:font-style=\"italic\"/></style:style>"
                       "<style:style style:name=\"Math_20_Display\" style:display-name=\"Math Display\" style:family=\"paragraph\" "
                       "style:parent-style-name=\"Standard\"><style:paragraph-properties fo:text-align=\"center\"/></style:style>");
    str_append_cstr(s, "<style:style style:name=\"Contents_20_Heading\" style:display-name=\"Contents Heading\" style:family=\"paragraph\" "
                       "style:parent-style-name=\"Heading_20_1\"/>");
    for (int i = 1; i <= 6; ++i)
        str_appendf(s,
                    "<style:style style:name=\"Contents_20_%d\" style:display-name=\"Contents %d\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">"
                    "<style:paragraph-properties fo:margin-left=\"%dcm\" fo:margin-bottom=\"0.05cm\"/></style:style>",
                    i, i, i - 1);
    str_append_cstr(
        s,
        "<style:style style:name=\"Preformatted_20_Text\" style:display-name=\"Preformatted Text\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:margin-bottom=\"0cm\" fo:margin-left=\"0.6cm\" fo:background-color=\"#f2f2f2\"/><style:text-properties style:font-name=\"Liberation Mono\" fo:font-family=\"'Liberation Mono'\" fo:font-size=\"9.5pt\"/></style:style>"
        "<style:style style:name=\"Quotations\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:margin-left=\"0.6cm\" fo:border-left=\"0.1cm solid #61afef\" fo:padding-left=\"0.3cm\"/></style:style>"
        "<style:style style:name=\"Caption\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:text-align=\"center\"/><style:text-properties fo:font-style=\"italic\" fo:font-size=\"10pt\"/></style:style>"
        "<style:style style:name=\"Figure\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:text-align=\"center\"/></style:style>"
        "<style:style style:name=\"ListText\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:margin-bottom=\"0.05cm\"/></style:style>"
        "<style:style style:name=\"TableContents\" style:display-name=\"Table Contents\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"/>"
        "<style:style style:name=\"TableLeft\" style:family=\"paragraph\" style:parent-style-name=\"TableContents\"><style:paragraph-properties fo:text-align=\"start\"/></style:style>"
        "<style:style style:name=\"TableCenter\" style:family=\"paragraph\" style:parent-style-name=\"TableContents\"><style:paragraph-properties fo:text-align=\"center\"/></style:style>"
        "<style:style style:name=\"TableRight\" style:family=\"paragraph\" style:parent-style-name=\"TableContents\"><style:paragraph-properties fo:text-align=\"end\"/></style:style>"
        "<style:style style:name=\"Footnote\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:text-properties fo:font-size=\"9pt\"/></style:style>"
        "<style:style style:name=\"Bibliography\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:margin-left=\"0.8cm\" fo:text-indent=\"-0.8cm\"/></style:style>"
        "<style:style style:name=\"Rule\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:border-bottom=\"0.05pt solid #000000\"/></style:style>"
        "<style:style style:name=\"Abstract_20_Title\" style:display-name=\"Abstract Title\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:text-align=\"center\" fo:margin-top=\"0.4cm\" fo:keep-with-next=\"always\"/><style:text-properties fo:font-weight=\"bold\"/></style:style>"
        "<style:style style:name=\"Abstract\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"><style:paragraph-properties fo:margin-left=\"1.25cm\" fo:margin-right=\"1.25cm\"/><style:text-properties fo:font-size=\"10pt\"/></style:style>");
    // What the document's style sheets change of the text: a text style
    // for each change the body uses.
    for (size_t i = 0; i < sheet_styles->len; i++) {
        const MepmlSheetLook *l = &sheet_styles->items[i].look;
        str_append_cstr(s, "<style:style style:name=\"");
        str_append(s, sv_of(&sheet_styles->items[i].id));
        str_append_cstr(s, "\" style:family=\"text\"><style:text-properties");
        if (l->bold >= 0) str_appendf(s, " fo:font-weight=\"%s\"", l->bold ? "bold" : "normal");
        if (l->italic >= 0) str_appendf(s, " fo:font-style=\"%s\"", l->italic ? "italic" : "normal");
        if (l->color[0]) str_appendf(s, " fo:color=\"#%s\"", l->color);
        str_append_cstr(s, "/></style:style>");
    }
    // \class(name, ...): a text style each.
    StrList classes = STRLIST_INIT;
    mepml_class_names(doc, &classes);
    for (size_t i = 0; i < classes.len; i++) {
        const StrView name = sv_of(&classes.items[i]);
        MepmlClassLook cl = {STR_INIT, false, false};
        mepml_export_class_look(doc, name, &cl);
        str_append_cstr(s, "<style:style style:name=\"MepClass_");
        str_append(s, name);
        str_append_cstr(s, "\" style:display-name=\"mep class ");
        str_append(s, name);
        str_append_cstr(s, "\" style:family=\"text\"><style:text-properties");
        if (cl.bold) str_append_cstr(s, " fo:font-weight=\"bold\"");
        if (cl.italic) str_append_cstr(s, " fo:font-style=\"italic\"");
        if (cl.color.len > 0) {
            str_append_cstr(s, " fo:color=\"");
            str_append(s, sv_of(&cl.color));
            str_push(s, '"');
        }
        str_append_cstr(s, "/></style:style>");
        str_free(&cl.color);
    }
    strlist_free(&classes);
    size_t kind_count = 0;
    const MepmlBoxKind *kinds = mepml_box_kinds(&kind_count);
    for (size_t i = 0; i < kind_count; i++) {
        // (The style keeps the kind's own name -- the importer reads boxes
        // back by it; its colours are the sheets' where they give any.)
        MepmlBoxLook bl = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
        mepml_export_box_look(doc, sv_from_cstr(kinds[i].name), &bl);
        str_appendf(s,
                    "<style:style style:name=\"Box_20_%s\" style:display-name=\"%s Box\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">"
                    "<style:paragraph-properties fo:margin-top=\"0.35cm\" fo:keep-with-next=\"always\" fo:border-left=\"0.1cm solid ",
                    kinds[i].label, kinds[i].label);
        str_append(s, sv_of(&bl.color));
        str_append_cstr(s, "\" fo:padding-left=\"0.25cm\" fo:background-color=\"");
        str_append(s, sv_of(&bl.tint));
        str_append_cstr(s, "\"/><style:text-properties fo:font-weight=\"bold\" fo:color=\"");
        str_append(s, sv_of(&bl.color));
        str_append_cstr(s, "\"/></style:style>");
        mepml_box_look_free(&bl);
    }
    str_append_cstr(s, "<text:list-style style:name=\"LBullet\">");
    for (int l = 1; l <= 10; ++l) {
        str_appendf(s,
                    "<text:list-level-style-bullet text:level=\"%d\" text:bullet-char=\"%s\"><style:list-level-properties "
                    "text:list-level-position-and-space-mode=\"label-alignment\"><style:list-level-label-alignment text:label-followed-by=\"listtab\" "
                    "fo:text-indent=\"-0.5cm\" fo:margin-left=\"",
                    l, l % 2 ? "\xE2\x80\xA2" : "\xE2\x97\xA6");
        odt_list_margin(s, l);
        str_append_cstr(s, "cm\"/></style:list-level-properties></text:list-level-style-bullet>");
    }
    str_append_cstr(s, "</text:list-style><text:list-style style:name=\"LNum\">");
    for (int l = 1; l <= 10; ++l) {
        str_appendf(s,
                    "<text:list-level-style-number text:level=\"%d\" style:num-suffix=\".\" style:num-format=\"1\"><style:list-level-properties "
                    "text:list-level-position-and-space-mode=\"label-alignment\"><style:list-level-label-alignment text:label-followed-by=\"listtab\" "
                    "fo:text-indent=\"-0.5cm\" fo:margin-left=\"",
                    l);
        odt_list_margin(s, l);
        str_append_cstr(s, "cm\"/></style:list-level-properties></text:list-level-style-number>");
    }
    str_append_cstr(s, "</text:list-style></office:styles></office:document-styles>");
}

bool mepml_write_odt(const MepmlDocument *doc, const char *path, StrView base_dir, Str *error) {
    OdtWriter w;
    memset(&w, 0, sizeof w);
    w.doc = doc;
    w.base_dir = base_dir;
    w.styler = mepml_export_text_styler_new(doc);
    Str body = STR_INIT;
    odt_body(&w, &body);
    Str content = str_printf("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-content %s><office:automatic-styles>"
                             "<style:style style:name=\"Grid\" style:family=\"table\"><style:table-properties table:border-model=\"collapsing\"/></style:style>"
                             "<style:style style:name=\"Cell\" style:family=\"table-cell\"><style:table-cell-properties fo:padding=\"0.1cm\" fo:border=\"0.5pt "
                             "solid #000000\"/></style:style>",
                             kOdtNs);
    str_append(&content, sv_of(&w.auto_styles));
    str_append_cstr(&content, "</office:automatic-styles><office:body><office:text>");
    str_append(&content, sv_of(&body));
    str_append_cstr(&content, "</office:text></office:body></office:document-content>");
    StrView author = sv_make("", 0);
    for (size_t i = 0; i < doc->meta.len; i++)
        if (mepml_ex_lower_eq(sv_of(&doc->meta.items[i].name), "author")) author = sv_of(&doc->meta.items[i].value);
    Str lang = STR_INIT;
    mepml_document_language(doc, &lang);
    Str meta = str_printf("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-meta %s><office:meta><meta:generator>mep</meta:generator><dc:title>", kOdtNs);
    mepml_ex_xml_esc(&meta, sv_of(&doc->title));
    str_append_cstr(&meta, "</dc:title>");
    if (lang.len > 0) {
        str_append_cstr(&meta, "<dc:language>");
        str_append(&meta, sv_of(&lang));
        str_append_cstr(&meta, "</dc:language>");
    }
    if (author.len > 0) {
        str_append_cstr(&meta, "<dc:creator>");
        mepml_ex_xml_esc(&meta, author);
        str_append_cstr(&meta, "</dc:creator>");
    }
    MepmlAttrs props = {NULL, 0, 0};
    mepml_ex_office_props(doc, &props);
    for (size_t i = 0; i < props.len; i++) {
        str_append_cstr(&meta, "<meta:user-defined meta:name=\"");
        mepml_ex_xml_esc(&meta, sv_of(&props.items[i].name));
        str_append_cstr(&meta, "\">");
        mepml_ex_xml_esc(&meta, sv_of(&props.items[i].value));
        str_append_cstr(&meta, "</meta:user-defined>");
    }
    mepml_attrs_free(&props);
    str_append_cstr(&meta, "</office:meta></office:document-meta>");
    Str manifest = str_from_cstr(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:media-type=\"application/vnd.oasis.opendocument.text\" manifest:version=\"1.3\"/>"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/>");
    for (size_t i = 0; i < w.pictures.len; i++) {
        const StrView name = sv_of(&w.pictures.items[i].name);
        str_append_cstr(&manifest, "<manifest:file-entry manifest:full-path=\"");
        str_append(&manifest, name);
        str_append_cstr(&manifest, "\" manifest:media-type=\"");
        str_append_cstr(&manifest, name.len > 4 && sv_ends_with(name, sv_from_cstr(".png")) ? "image/png" : "image/jpeg");
        str_append_cstr(&manifest, "\"/>");
    }
    str_append_cstr(&manifest, "</manifest:manifest>");
    Str styles = STR_INIT;
    odt_styles(doc, &w.sheet_styles, &styles);
    // The mimetype entry first and stored, as ODF requires.
    ZipEntries entries = {NULL, 0, 0};
    zip_entries_push(&entries, sv_from_cstr("mimetype"), sv_from_cstr("application/vnd.oasis.opendocument.text"), true);
    zip_entries_push(&entries, sv_from_cstr("META-INF/manifest.xml"), sv_of(&manifest), false);
    zip_entries_push(&entries, sv_from_cstr("content.xml"), sv_of(&content), false);
    zip_entries_push(&entries, sv_from_cstr("styles.xml"), sv_of(&styles), false);
    zip_entries_push(&entries, sv_from_cstr("meta.xml"), sv_of(&meta), false);
    for (size_t i = 0; i < w.pictures.len; i++)
        zip_entries_push(&entries, sv_of(&w.pictures.items[i].name), sv_of(&w.pictures.items[i].data), w.pictures.items[i].store);
    const bool ok = mepml_ex_write_package(path, &entries, error);
    zip_entries_free(&entries);
    str_free(&styles);
    str_free(&manifest);
    str_free(&meta);
    str_free(&lang);
    str_free(&content);
    str_free(&body);
    mepml_export_text_styler_free(w.styler);
    mepml_ex_sheet_styles_free(&w.sheet_styles);
    strlist_free(&w.style_keys);
    str_free(&w.auto_styles);
    zip_entries_free(&w.pictures);
    return ok;
}
