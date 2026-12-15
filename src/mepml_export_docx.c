// mepml -> Word (.docx). See mepml_export.h.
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

// --- shared with the Writer export -----------------------------------------

void mepml_ex_xml_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '&': str_append_cstr(o, "&amp;"); break;
            case '<': str_append_cstr(o, "&lt;"); break;
            case '>': str_append_cstr(o, "&gt;"); break;
            case '"': str_append_cstr(o, "&quot;"); break;
            case '\n': str_push(o, ' '); break;
            default: str_push(o, c);
        }
    }
}

void mepml_ex_sheet_look_take(MepmlSheetLook *l, const MepmlStyleChange *ch) {
    if (ch->color.len > 0) snprintf(l->color, sizeof l->color, "%.*s", (int)ch->color.len, ch->color.ptr);
    if (ch->bold >= 0) l->bold = ch->bold;
    if (ch->italic >= 0) l->italic = ch->italic;
}

bool mepml_ex_sheet_look_any(const MepmlSheetLook *l) { return l->color[0] || l->bold >= 0 || l->italic >= 0; }

// +inserted+ and !deleted! text is written in a colour of its own; a
// sheet's colour for it replaces that one (`run_color` is the run's).
void mepml_ex_sheet_look_take_for(MepmlSheetLook *l, const MepmlInline *x, const MepmlStyleChange *ch, char *run_color) {
    mepml_ex_sheet_look_take(l, ch);
    if (ch->color.len == 0 || (x->kind != MEPML_INLINE_INSERT && x->kind != MEPML_INLINE_DELETE)) return;
    run_color[0] = '\0';
    snprintf(l->tag, sizeof l->tag, "%s", x->kind == MEPML_INLINE_INSERT ? "ins" : "del");
}

void mepml_ex_sheet_look_id(const MepmlSheetLook *l, char sep, Str *out) {
    str_append_cstr(out, "MepSheet");
    if (l->tag[0]) str_appendf(out, "%c%s", sep, l->tag);
    if (l->color[0]) str_appendf(out, "%cc%s", sep, l->color);
    if (l->bold >= 0) str_appendf(out, "%c%s", sep, l->bold ? "b1" : "b0");
    if (l->italic >= 0) str_appendf(out, "%c%s", sep, l->italic ? "i1" : "i0");
}

void mepml_ex_sheet_look_init(MepmlSheetLook *l) {
    memset(l, 0, sizeof(*l));
    l->bold = -1;
    l->italic = -1;
}

// The sheet styles a body uses, kept sorted by id (as a std::map).
void mepml_ex_sheet_styles_put(MepmlSheetStyles *s, const MepmlSheetLook *look, char sep) {
    Str id = STR_INIT;
    mepml_ex_sheet_look_id(look, sep, &id);
    size_t lo = 0, hi = s->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = sv_cmp(sv_of(&s->items[mid].id), sv_of(&id));
        if (c == 0) {
            s->items[mid].look = *look;
            str_free(&id);
            return;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    MepmlSheetStyle e = {id, *look};
    array_insert(s, lo, e);
}

void mepml_ex_sheet_styles_free(MepmlSheetStyles *s) {
    for (size_t i = 0; i < s->len; i++) str_free(&s->items[i].id);
    array_free(s);
}

// ===========================================================================
// DOCX
// ===========================================================================

typedef struct DocxRunFmt {
    bool b, i, u, strike, sup, sub, mono, mark;
    char color[16];  // RRGGBB
    StrView font;
    const char *style;    // rStyle ("" for none) ...
    StrView style_arg;    // ... and what follows it ("MepClass-" + name)
    int half_points;
    bool keep_spaces;     // code: indentation is meaning, not layout
    MepmlSheetLook sheet;  // what the document's style sheets change of the run
} DocxRunFmt;

static DocxRunFmt docx_fmt(void) {
    DocxRunFmt f;
    memset(&f, 0, sizeof f);
    f.style = "";
    mepml_ex_sheet_look_init(&f.sheet);
    return f;
}

typedef struct DocxWriter {
    const MepmlDocument *doc;
    StrView base_dir;
    StrList rels;  // extra relationship XML
    ZipEntries media;
    StrList footnotes;  // <w:footnote> XML
    ARRAY(int) list_nums;  // numId -> abstractNum (0 bullet, 1 decimal)
    int next_rel, next_pic;
    int code_n, mark_n, markup_n;
    MepmlExportTextStyler *styler;
    MepmlSheetStyles sheet_styles;  // the "MepSheet-..." styles the body uses
} DocxWriter;

// A bookmark around nothing: a named point in the text.
static void docx_bookmark(DocxWriter *w, Str *o, StrView name) {
    const int id = ++w->mark_n;
    str_appendf(o, "<w:bookmarkStart w:id=\"%d\" w:name=\"", id);
    mepml_ex_xml_esc(o, name);
    str_appendf(o, "\"/><w:bookmarkEnd w:id=\"%d\"/>", id);
}

// TeX as an Office Math run: shown as-is by Word, read back as maths.
static void docx_omath(Str *o, StrView tex) {
    str_append_cstr(o, "<m:oMath><m:r><m:t xml:space=\"preserve\">");
    mepml_ex_xml_esc(o, tex);
    str_append_cstr(o, "</m:t></m:r></m:oMath>");
}

static void docx_run(DocxWriter *w, Str *o, StrView text, const DocxRunFmt *f) {
    if (text.len == 0) return;
    Str pr = STR_INIT;
    if (f->style[0] || f->style_arg.len > 0) {
        str_append_cstr(&pr, "<w:rStyle w:val=\"");
        str_append_cstr(&pr, f->style);
        str_append(&pr, f->style_arg);
        str_append_cstr(&pr, "\"/>");
    } else if (mepml_ex_sheet_look_any(&f->sheet)) {
        // (A run has one character style: a class's or a link's comes first.)
        mepml_ex_sheet_styles_put(&w->sheet_styles, &f->sheet, '-');
        str_append_cstr(&pr, "<w:rStyle w:val=\"");
        mepml_ex_sheet_look_id(&f->sheet, '-', &pr);
        str_append_cstr(&pr, "\"/>");
    }
    if (f->mono) {
        str_append_cstr(&pr, "<w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\" w:cs=\"Courier New\"/>");
    } else if (f->font.len > 0) {
        str_append_cstr(&pr, "<w:rFonts w:ascii=\"");
        mepml_ex_xml_esc(&pr, f->font);
        str_append_cstr(&pr, "\" w:hAnsi=\"");
        mepml_ex_xml_esc(&pr, f->font);
        str_append_cstr(&pr, "\"/>");
    }
    if (f->b) str_append_cstr(&pr, "<w:b/>");
    if (f->i) str_append_cstr(&pr, "<w:i/>");
    if (f->strike) str_append_cstr(&pr, "<w:strike/>");
    if (f->color[0]) str_appendf(&pr, "<w:color w:val=\"%s\"/>", f->color);
    if (f->half_points > 0) str_appendf(&pr, "<w:sz w:val=\"%d\"/>", f->half_points);
    if (f->mark) str_append_cstr(&pr, "<w:highlight w:val=\"yellow\"/>");
    if (f->u) str_append_cstr(&pr, "<w:u w:val=\"single\"/>");
    if (f->sup) str_append_cstr(&pr, "<w:vertAlign w:val=\"superscript\"/>");
    if (f->sub) str_append_cstr(&pr, "<w:vertAlign w:val=\"subscript\"/>");
    // A source line break is a space, and (as everywhere but code) runs of
    // spaces are one.
    Str t = STR_INIT;
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (c == '\n' || c == '\r') c = ' ';
        if (c == ' ' && t.len > 0 && t.ptr[t.len - 1] == ' ' && !f->mono && !f->keep_spaces) continue;
        str_push(&t, c);
    }
    str_append_cstr(o, "<w:r>");
    if (pr.len > 0) {
        str_append_cstr(o, "<w:rPr>");
        str_append(o, sv_of(&pr));
        str_append_cstr(o, "</w:rPr>");
    }
    str_append_cstr(o, "<w:t xml:space=\"preserve\">");
    mepml_ex_xml_esc(o, sv_of(&t));
    str_append_cstr(o, "</w:t></w:r>");
    str_free(&t);
    str_free(&pr);
}

static void docx_run_c(DocxWriter *w, Str *o, const char *text, const DocxRunFmt *f) { docx_run(w, o, sv_from_cstr(text), f); }

static void docx_node(DocxWriter *w, const MepmlInline *x, DocxRunFmt f, Str *o);

static void docx_inl(DocxWriter *w, const MepmlInlines *ins, const DocxRunFmt *f, Str *o) {
    for (size_t i = 0; i < ins->len; i++) docx_node(w, &ins->items[i], *f, o);
}

static void docx_node(DocxWriter *w, const MepmlInline *x, DocxRunFmt f, Str *o) {
    const bool styled = mepml_export_text_styler_active(w->styler) && x->kind != MEPML_INLINE_TEXT;
    MepmlStyleChange change;
    mepml_style_change_init(&change);
    if (styled) mepml_export_text_styler_enter(w->styler, x, &change);
    bool container = false;
    switch (x->kind) {
        case MEPML_INLINE_TEXT: docx_run(w, o, sv_of(&x->text), &f); break;
        case MEPML_INLINE_BOLD: f.b = true; container = true; break;
        case MEPML_INLINE_ITALIC: f.i = true; container = true; break;
        case MEPML_INLINE_UNDERLINE: f.u = true; container = true; break;
        case MEPML_INLINE_SUPERSCRIPT: f.sup = true; container = true; break;
        case MEPML_INLINE_SUBSCRIPT: f.sub = true; container = true; break;
        case MEPML_INLINE_SMALL: f.half_points = 18; container = true; break;
        case MEPML_INLINE_BIG: f.half_points = 30; container = true; break;
        case MEPML_INLINE_MONO: f.mono = true; container = true; break;
        case MEPML_INLINE_HIGHLIGHT: f.mark = true; container = true; break;
        case MEPML_INLINE_STRIKE: f.strike = true; container = true; break;
        case MEPML_INLINE_INSERT:
            f.u = true;
            snprintf(f.color, sizeof f.color, "2E7D32");
            container = true;
            break;
        case MEPML_INLINE_DELETE:
            f.strike = true;
            snprintf(f.color, sizeof f.color, "C62828");
            container = true;
            break;
        case MEPML_INLINE_VERBATIM:
            f.mono = true;
            f.style = "VerbatimChar";
            f.style_arg = sv_make("", 0);
            docx_run(w, o, sv_of(&x->text), &f);
            break;
        case MEPML_INLINE_FONT: f.font = sv_of(&x->arg); container = true; break;
        case MEPML_INLINE_FONT_SIZE: f.half_points = (int)(atof(str_cstr(&x->arg)) * 2.0); container = true; break;
        // A character style named for the class (the styles define one per
        // class, in the look the document's sheets give it).
        case MEPML_INLINE_CLASS:
            if (mepml_is_box_kind_name(sv_of(&x->arg))) {
                f.style = "MepClass-";
                f.style_arg = sv_of(&x->arg);
            }
            container = true;
            break;
        case MEPML_INLINE_COLOR: {
            uint32_t rgb = 0;
            if (mepml_parse_color(sv_of(&x->arg), &rgb)) snprintf(f.color, sizeof f.color, "%06X", rgb);
            container = true;
            break;
        }
        case MEPML_INLINE_LINK: {
            const int id = w->next_rel++;
            Str target = STR_INIT, rel = STR_INIT;
            mepml_link_target(sv_of(&x->arg), &target);
            str_appendf(&rel, "<Relationship Id=\"rId%d\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"", id);
            mepml_ex_xml_esc(&rel, sv_of(&target));
            str_append_cstr(&rel, "\" TargetMode=\"External\"/>");
            strlist_push(&w->rels, sv_of(&rel));
            str_free(&rel);
            str_free(&target);
            f.style = "Hyperlink";
            f.style_arg = sv_make("", 0);
            str_appendf(o, "<w:hyperlink r:id=\"rId%d\">", id);
            docx_inl(w, &x->children, &f, o);
            str_append_cstr(o, "</w:hyperlink>");
            break;
        }
        case MEPML_INLINE_FOOTNOTE: {
            // (The id is taken before the footnote's own content is written:
            // a footnote inside it gets the same one, as it always did.)
            const int id = (int)w->footnotes.len + 1;
            const DocxRunFmt plain = docx_fmt();
            Str fn = str_printf("<w:footnote w:id=\"%d\"><w:p><w:pPr><w:pStyle w:val=\"FootnoteText\"/></w:pPr><w:r><w:rPr><w:rStyle "
                                "w:val=\"FootnoteReference\"/></w:rPr><w:footnoteRef/></w:r>",
                                id);
            docx_run_c(w, &fn, " ", &plain);
            docx_inl(w, &x->children, &plain, &fn);
            str_append_cstr(&fn, "</w:p></w:footnote>");
            strlist_push(&w->footnotes, sv_of(&fn));
            str_free(&fn);
            str_appendf(o, "<w:r><w:rPr><w:rStyle w:val=\"FootnoteReference\"/></w:rPr><w:footnoteReference w:id=\"%d\"/></w:r>", id);
            break;
        }
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: {
            // An internal link to the entry's bookmark; the tooltip says
            // which kind of citation it is.
            const bool p = x->kind == MEPML_INLINE_CITEP;
            Str label = STR_INIT;
            mepml_cite_label(w->doc, sv_of(&x->text), p, &label);
            str_append_cstr(o, "<w:hyperlink w:anchor=\"ref_");
            mepml_ex_xml_esc(o, sv_of(&x->text));
            str_append_cstr(o, "\" w:tooltip=\"");
            str_append_cstr(o, p ? "\\citep" : "\\cite");
            str_append_cstr(o, "\">");
            docx_run(w, o, sv_of(&label), &f);
            str_append_cstr(o, "</w:hyperlink>");
            str_free(&label);
            break;
        }
        case MEPML_INLINE_MATH: docx_omath(o, sv_of(&x->text)); break;
        case MEPML_INLINE_COMMENT: break;
        case MEPML_INLINE_RAW: str_append(o, sv_of(&x->text)); break;  // WordprocessingML runs, as written
        case MEPML_INLINE_COMMAND: {
            Str call = STR_INIT;
            str_push(&call, '\\');
            str_append(&call, sv_of(&x->arg));
            str_push(&call, '(');
            str_append(&call, sv_of(&x->text));
            str_push(&call, ')');
            docx_run(w, o, sv_of(&call), &f);
            str_free(&call);
            break;
        }
        default: container = true; break;
    }
    if (container) {
        mepml_ex_sheet_look_take_for(&f.sheet, x, &change, f.color);  // (after the kind's own look: a sheet's rule for it wins)
        docx_inl(w, &x->children, &f, o);
    }
    str_free(&change.color);
    if (styled) mepml_export_text_styler_leave(w->styler);
}

static void docx_p(Str *o, StrView ppr, StrView runs) {
    str_append_cstr(o, "<w:p>");
    if (ppr.len > 0) {
        str_append_cstr(o, "<w:pPr>");
        str_append(o, ppr);
        str_append_cstr(o, "</w:pPr>");
    }
    str_append(o, runs);
    str_append_cstr(o, "</w:p>");
}

static void docx_style(Str *o, const char *s) { str_appendf(o, "<w:pStyle w:val=\"%s\"/>", s); }

static void docx_p_style(Str *o, const char *style, StrView runs) {
    Str ppr = STR_INIT;
    docx_style(&ppr, style);
    docx_p(o, sv_of(&ppr), runs);
    str_free(&ppr);
}

// `result`: a picture a code block printed, named "Result N" rather than
// "Picture N" so the importer gives it back to the block.
static void docx_picture(DocxWriter *w, Str *o, StrView path, StrView alt, bool decorative, bool result) {
    Str resolved = STR_INIT, bytes = STR_INIT;
    const char *ext = "";
    int wd = 0, ht = 0;
    // A picture that cannot be read is linked, not embedded.
    mepml_ex_resolve_rel(w->base_dir, path, &resolved);
    const bool linked = !mepml_ex_read_binary(str_cstr(&resolved), &bytes) || !mepml_ex_image_size(sv_of(&bytes), &wd, &ht, &ext) ||
                        wd <= 0 || ht <= 0;
    if (linked) {
        wd = 384;
        ht = 288;
    }
    const int n = w->next_pic++;
    Str name = STR_INIT;
    if (linked) str_set(&name, path);
    else str_appendf(&name, "image%d.%s", n, strcmp(ext, "png") == 0 ? "png" : "jpeg");
    if (!linked) {
        Str zip_name = str_from_cstr("word/media/");
        str_append(&zip_name, sv_of(&name));
        zip_entries_push(&w->media, sv_of(&zip_name), sv_of(&bytes), true);
        str_free(&zip_name);
    }
    const int id = w->next_rel++;
    Str rel = str_printf("<Relationship Id=\"rId%d\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"", id);
    if (linked) {
        mepml_ex_xml_esc(&rel, path);
        str_append_cstr(&rel, "\" TargetMode=\"External");
    } else {
        str_append_cstr(&rel, "media/");
        str_append(&rel, sv_of(&name));
    }
    str_append_cstr(&rel, "\"/>");
    strlist_push(&w->rels, sv_of(&rel));
    str_free(&rel);
    // 9525 EMU per pixel at 96 dpi, at most 6 inches wide.
    double cx = wd * 9525.0, cy = ht * 9525.0;
    const double max_cx = 6.0 * 914400.0;
    if (cx > max_cx) {
        cy *= max_cx / cx;
        cx = max_cx;
    }
    char ext_xml[96];
    snprintf(ext_xml, sizeof ext_xml, "cx=\"%lld\" cy=\"%lld\"", (long long)cx, (long long)cy);
    Str runs = STR_INIT;
    str_appendf(&runs, "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent %s/><wp:docPr id=\"%d\" name=\"%s%d\" descr=\"",
                ext_xml, n, result ? "Result " : "Picture ", n);
    mepml_ex_xml_esc(&runs, alt);
    str_push(&runs, '"');
    // (Word's "mark as decorative": a picture a screen reader passes over.)
    str_append_cstr(&runs, decorative ? "><a:extLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
                                        "<a:ext uri=\"{C183D7F6-B498-43B3-948B-1728B52AA6E4}\">"
                                        "<adec:decorative xmlns:adec=\"http://schemas.microsoft.com/office/drawing/2017/decorative\" val=\"1\"/>"
                                        "</a:ext></a:extLst></wp:docPr>"
                                      : "/>");
    str_appendf(&runs,
                "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"><a:graphicData "
                "uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:pic "
                "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:nvPicPr><pic:cNvPr id=\"%d\" name=\"",
                n);
    mepml_ex_xml_esc(&runs, sv_of(&name));
    str_appendf(&runs,
                "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip %s=\"rId%d\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off "
                "x=\"0\" y=\"0\"/><a:ext %s/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>",
                linked ? "r:link" : "r:embed", id, ext_xml);
    docx_p(o, sv_from_cstr("<w:jc w:val=\"center\"/>"), sv_of(&runs));
    str_free(&runs);
    str_free(&name);
    str_free(&bytes);
    str_free(&resolved);
}

// A figure: its picture, or -- for a video -- a centred line naming the file.
static void docx_figure(DocxWriter *w, Str *o, StrView path, StrView alt, bool decorative, bool result) {
    if (!mepml_is_video_path(path)) {
        docx_picture(w, o, path, alt, decorative, result);
        return;
    }
    Str stand = STR_INIT, runs = STR_INIT;
    mepml_ex_video_stand_in(&stand, path, result);
    const DocxRunFmt f = docx_fmt();
    docx_run(w, &runs, sv_of(&stand), &f);
    docx_p(o, sv_from_cstr("<w:jc w:val=\"center\"/>"), sv_of(&runs));
    str_free(&runs);
    str_free(&stand);
}

static void docx_caption(DocxWriter *w, Str *o, const Str *label, const MepmlInlines *cap) {
    if (cap->len == 0) return;
    const DocxRunFmt f = docx_fmt();
    DocxRunFmt bold = docx_fmt();
    bold.b = true;
    Str runs = STR_INIT;
    if (label->len > 0) {
        Str l = str_from(sv_of(label));
        str_append_cstr(&l, ": ");
        docx_run(w, &runs, sv_of(&l), &bold);
        str_free(&l);
    }
    docx_inl(w, cap, &f, &runs);
    docx_p_style(o, "Caption", sv_of(&runs));
    str_free(&runs);
}

static void docx_code(DocxWriter *w, const MepmlBlock *b, bool show_code, bool show_results, const DocxRunFmt *none, const Str *label,
                      Str *body) {
    const size_t before = body->len;
    DocxRunFmt code_fmt = docx_fmt();
    code_fmt.keep_spaces = true;
    Str runs = STR_INIT;
    // (A blank line is an empty paragraph -- Word shows it as one -- not a
    // space, which a reader would keep.)
    if (show_code) {
        Str mark = STR_INIT, name = str_printf("mepml_code_%d", ++w->code_n);
        docx_bookmark(w, &mark, sv_of(&name));
        str_free(&name);
        StrView rest = sv_of(&b->code), l;
        while (mepml_ex_next_line(&rest, &l)) {
            str_clear(&runs);
            str_append(&runs, sv_of(&mark));
            docx_run(w, &runs, l, &code_fmt);
            docx_p_style(body, "SourceCode", sv_of(&runs));
            str_clear(&mark);
        }
        if (mark.len > 0) {
            str_clear(&runs);
            str_append(&runs, sv_of(&mark));
            docx_run_c(w, &runs, " ", none);
            docx_p_style(body, "SourceCode", sv_of(&runs));
        }
        str_free(&mark);
    }
    DocxRunFmt out = docx_fmt();
    snprintf(out.color, sizeof out.color, "555555");
    out.keep_spaces = true;
    if (show_results) {
        StrList rls = STRLIST_INIT;
        mepml_ex_result_text_lines(b, &rls);
        Str img = STR_INIT;
        for (size_t i = 0; i < rls.len; i++) {
            const StrView rl = sv_of(&rls.items[i]);
            if (b->result_format.len > 0 || !mepml_ex_result_image(rl, &img)) {
                str_clear(&runs);
                docx_run(w, &runs, rl, &out);
                docx_p_style(body, "SourceCode", sv_of(&runs));
            }
        }
        str_free(&img);
        strlist_free(&rls);
        for (size_t i = 0; i < b->result_images.len; i++)
            docx_figure(w, body, sv_of(&b->result_images.items[i].text), sv_of(&b->alt), mepml_ex_decorative(b), true);
    }
    if (body->len > before) docx_caption(w, body, label, &b->caption_inlines);
    str_free(&runs);
}

static void docx_table(DocxWriter *w, const MepmlBlock *b, const Str *label, Str *body) {
    size_t cols = 0;
    for (size_t r = 0; r < b->rows.len; r++)
        if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
    if (cols == 0) return;
    if (b->caption_inlines.len > 0) docx_caption(w, body, label, &b->caption_inlines);
    // (Its \alttext is Word's table description.)
    str_append_cstr(body, "<w:tbl><w:tblPr><w:tblStyle w:val=\"TableGrid\"/><w:tblW w:w=\"0\" w:type=\"auto\"/>");
    if (b->alt.len > 0) {
        str_append_cstr(body, "<w:tblDescription w:val=\"");
        mepml_ex_xml_esc(body, sv_of(&b->alt));
        str_append_cstr(body, "\"/>");
    }
    str_append_cstr(body, "</w:tblPr><w:tblGrid>");
    for (size_t c = 0; c < cols; ++c) str_appendf(body, "<w:gridCol w:w=\"%zu\"/>", (size_t)9000 / cols);
    str_append_cstr(body, "</w:tblGrid>");
    Str cell = STR_INIT;
    for (size_t r = 0; r < b->rows.len; ++r) {
        const bool head = (int)r < b->header_rows;
        str_append_cstr(body, "<w:tr>");
        if (head) str_append_cstr(body, "<w:trPr><w:tblHeader/></w:trPr>");
        DocxRunFmt f = docx_fmt();
        f.b = head;
        for (size_t c = 0; c < cols; ++c) {
            const MepmlAlign a = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
            const char *jc = a == MEPML_ALIGN_CENTER  ? "<w:jc w:val=\"center\"/>"
                             : a == MEPML_ALIGN_RIGHT ? "<w:jc w:val=\"right\"/>"
                             : a == MEPML_ALIGN_LEFT  ? "<w:jc w:val=\"left\"/>"
                                                      : "";
            str_clear(&cell);
            if (c < b->rows.items[r].len) docx_inl(w, &b->rows.items[r].items[c].content, &f, &cell);
            str_append_cstr(body, "<w:tc>");
            docx_p(body, sv_from_cstr(jc), sv_of(&cell));
            str_append_cstr(body, "</w:tc>");
        }
        str_append_cstr(body, "</w:tr>");
    }
    str_append_cstr(body, "</w:tbl>");
    str_free(&cell);
}

static void docx_body(DocxWriter *w, Str *body) {
    const MepmlDocument *doc = w->doc;
    DocxRunFmt none = docx_fmt();
    Str runs = STR_INIT;
    if (doc->title.len > 0) {
        docx_run(w, &runs, sv_of(&doc->title), &none);
        docx_p_style(body, "Title", sv_of(&runs));
    }
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &hidden);
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (hidden.items[bi]) continue;
        // (The block's own text: what the document's sheets change of it.)
        none = docx_fmt();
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
                docx_inl(w, &b->inlines, &none, &runs);
                if (mepml_ex_only_raw(&b->inlines)) str_append(body, sv_of(&runs));
                else docx_p(body, sv_make("", 0), sv_of(&runs));
                break;
            case MEPML_BLOCK_HEADING: {
                char style[16];
                snprintf(style, sizeof style, "Heading%d", b->level < 1 ? 1 : b->level > 6 ? 6 : b->level);
                docx_inl(w, &b->inlines, &none, &runs);
                docx_p_style(body, style, sv_of(&runs));
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append_cstr(&runs, "<m:oMathPara>");
                docx_omath(&runs, mepml_ex_trim(sv_of(&b->code)));
                str_append_cstr(&runs, "</m:oMathPara>");
                docx_p(body, sv_from_cstr("<w:jc w:val=\"center\"/>"), sv_of(&runs));
                docx_caption(w, body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_CODE: docx_code(w, b, show_code, show_results, &none, label, body); break;
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                docx_figure(w, body, sv_of(&b->value), sv_of(&b->alt), mepml_ex_decorative(b), false);
                docx_caption(w, body, label, &b->caption_inlines);
                break;
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML: {
                // (Its markup rides along in the properties.)
                Str name = str_printf("mepml_markup_%d", ++w->markup_n), stand = STR_INIT;
                docx_bookmark(w, &runs, sv_of(&name));
                mepml_ex_markup_stand_in(b, &stand);
                docx_run(w, &runs, sv_of(&stand), &none);
                docx_p(body, sv_make("", 0), sv_of(&runs));
                docx_caption(w, body, label, &b->caption_inlines);
                str_free(&stand);
                str_free(&name);
                break;
            }
            case MEPML_BLOCK_TABLE: docx_table(w, b, label, body); break;
            case MEPML_BLOCK_LIST: {
                // One numbering instance per list and kind (so each numbered
                // list starts at its own first number).
                int num_ids[2] = {0, 0};
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    const int kind = it->ordered ? 1 : 0;
                    if (num_ids[kind] == 0) {
                        array_push(&w->list_nums, kind);
                        num_ids[kind] = (int)w->list_nums.len;
                    }
                    const int lvl = it->indent / 2 < 8 ? it->indent / 2 : 8;
                    const char *lead = it->checkbox < 0 ? "" : it->checkbox ? "\xE2\x98\x92 " : "\xE2\x98\x90 ";
                    Str ppr = STR_INIT;
                    docx_style(&ppr, "ListParagraph");
                    str_appendf(&ppr, "<w:numPr><w:ilvl w:val=\"%d\"/><w:numId w:val=\"%d\"/></w:numPr>", lvl, num_ids[kind]);
                    str_clear(&runs);
                    docx_run_c(w, &runs, lead, &none);
                    docx_inl(w, &it->content, &none, &runs);
                    docx_p(body, sv_of(&ppr), sv_of(&runs));
                    str_free(&ppr);
                }
                break;
            }
            case MEPML_BLOCK_RULE:
                docx_p(body, sv_from_cstr("<w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\" w:space=\"1\" w:color=\"auto\"/></w:pBdr>"), sv_make("", 0));
                break;
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                docx_bookmark(w, &runs, sv_from_cstr("mepml_bibliography"));
                docx_run_c(w, &runs, "References", &none);
                docx_p_style(body, "Heading1", sv_of(&runs));
                int n = 0;
                DocxRunFmt itf = docx_fmt();
                itf.i = true;
                for (size_t k = 0; k < doc->cite_order.len; k++) {
                    const StrView key = sv_of(&doc->cite_order.items[k]);
                    const MepmlCitation *c = mepml_ex_find_citation(doc, key);
                    if (!c) abort();  // (std::map::at threw)
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(c, &e);
                    Str name = str_from_cstr("ref_"), lead = str_printf("[%d]\t", ++n);
                    str_append(&name, key);
                    str_append(&lead, sv_of(&e.lead));
                    str_clear(&runs);
                    docx_bookmark(w, &runs, sv_of(&name));
                    docx_run(w, &runs, sv_of(&lead), &none);
                    docx_run(w, &runs, sv_of(&e.title), &itf);
                    docx_run(w, &runs, sv_of(&e.rest), &none);
                    docx_p_style(body, "Bibliography", sv_of(&runs));
                    str_free(&lead);
                    str_free(&name);
                    mepml_bib_entry_parts_free(&e);
                }
                break;
            }
            case MEPML_BLOCK_TABLE_OF_CONTENTS:
                docx_run_c(w, &runs, "Contents", &none);
                docx_p_style(body, "TOCHeading", sv_of(&runs));
                for (size_t k = 0; k < doc->blocks.len; k++) {
                    const MepmlBlock *h = &doc->blocks.items[k];
                    if (h->kind != MEPML_BLOCK_HEADING) continue;
                    char style[16];
                    snprintf(style, sizeof style, "TOC%d", h->level < 1 ? 1 : h->level > 6 ? 6 : h->level);
                    Str plain = STR_INIT;
                    mepml_inline_plain_text(&h->inlines, &plain);
                    str_clear(&runs);
                    docx_run(w, &runs, sv_of(&plain), &none);
                    docx_p_style(body, style, sv_of(&runs));
                    str_free(&plain);
                }
                break;
            case MEPML_BLOCK_ABSTRACT: {
                // pandoc's style names, so its reader (and mep's) knows the part.
                docx_run_c(w, &runs, "Abstract", &none);
                docx_p_style(body, "AbstractTitle", sv_of(&runs));
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    str_clear(&runs);
                    docx_inl(w, &paras.items[k], &none, &runs);
                    docx_p_style(body, "Abstract", sv_of(&runs));
                }
                mepml_inlines_list_free(&paras);
                break;
            }
            case MEPML_BLOCK_BOX_BEGIN: {
                // A heading paragraph in the box's own style.
                const MepmlBoxKind *k = mepml_find_box_kind(sv_of(&b->keyword));
                const char *name = k ? k->name : "definition";
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, sv_of(&b->keyword), &look);
                Str head = str_from(sv_of(&look.label));
                if (b->caption_inlines.len > 0) str_append_cstr(&head, ": ");
                docx_run(w, &runs, sv_of(&head), &none);
                if (b->caption_inlines.len > 0) docx_inl(w, &b->caption_inlines, &none, &runs);
                char style[64];
                snprintf(style, sizeof style, "Box%c%s", (char)toupper((unsigned char)name[0]), name[0] ? name + 1 : "");
                docx_p_style(body, style, sv_of(&runs));
                if (b->inlines.len > 0) {
                    str_clear(&runs);
                    docx_inl(w, &b->inlines, &none, &runs);
                    docx_p(body, sv_make("", 0), sv_of(&runs));
                }
                str_free(&head);
                mepml_box_look_free(&look);
                break;
            }
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    docx_inl(w, &tt, &none, &runs);
                    mepml_inlines_free(&tt);
                    docx_p(body, sv_make("", 0), sv_of(&runs));
                }
                break;
            case MEPML_BLOCK_RAW: str_append(body, sv_of(&b->code)); break;
            case MEPML_BLOCK_COMMAND:
                docx_run(w, &runs, sv_of(&b->text), &none);
                docx_p(body, sv_make("", 0), sv_of(&runs));
                break;
            default: break;
        }
    }
    free(hidden.items);
    strlist_free(&labels);
    str_free(&runs);
}

static void docx_look_rpr(Str *s, const MepmlExportTextLook *look) {
    str_append_cstr(s, "<w:rPr>");
    if (look->bold) str_append_cstr(s, "<w:b/>");
    if (look->italic) str_append_cstr(s, "<w:i/>");
    if (look->color.len == 7) {
        str_append_cstr(s, "<w:color w:val=\"");
        str_append(s, sv_tail(sv_of(&look->color), 1));
        str_append_cstr(s, "\"/>");
    }
    long sz = lround((double)look->font_size * 22.0);
    if (sz < 16L) sz = 16L;
    str_appendf(s, "<w:sz w:val=\"%ld\"/></w:rPr>", sz);
}

// The look of `chain` (one or two elements).
static void look_for_chain(const MepmlDocument *doc, const MepmlElement *chain, size_t n, MepmlExportTextLook *out) {
    out->color = (Str)STR_INIT;
    out->bold = out->italic = out->underline = false;
    out->font_size = 1.0f;
    mepml_export_look_for(doc, chain, n, out);
}

static void docx_styles(const MepmlDocument *doc, const MepmlSheetStyles *sheet_styles, Str *s) {
    Str lang = STR_INIT;
    mepml_document_language(doc, &lang);
    str_append_cstr(s, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                       "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                       "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\"/><w:sz w:val=\"22\"/>");
    // (The document's language: a screen reader's voice, the spelling checker's dictionary.)
    if (lang.len > 0) {
        str_append_cstr(s, "<w:lang w:val=\"");
        str_append(s, sv_of(&lang));
        str_append_cstr(s, "\"/>");
    }
    str_append_cstr(s, "</w:rPr></w:rPrDefault>"
                       "<w:pPrDefault><w:pPr><w:spacing w:after=\"160\" w:line=\"264\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
                       "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>");
    // The title's and the headings' size, weight and colour are the sheets'.
    MepmlElement chain[2];
    mepml_element_init(&chain[0]);
    mepml_element_init(&chain[1]);
    MepmlExportTextLook look;
    mepml_element_make(&chain[0], sv_from_cstr("header"));
    mepml_element_make_attr(&chain[1], sv_from_cstr("meta"), sv_from_cstr("key"), sv_from_cstr("title"));
    look_for_chain(doc, chain, 2, &look);
    str_append_cstr(s, "<w:style w:type=\"paragraph\" w:styleId=\"Title\"><w:name w:val=\"Title\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:jc "
                       "w:val=\"center\"/><w:spacing w:after=\"320\"/></w:pPr>");
    docx_look_rpr(s, &look);
    str_append_cstr(s, "</w:style>");
    str_free(&look.color);
    for (int i = 1; i <= 6; ++i) {
        char lv[8];
        snprintf(lv, sizeof lv, "%d", i);
        mepml_element_free(&chain[0]);
        mepml_element_init(&chain[0]);
        mepml_element_make_attr(&chain[0], sv_from_cstr("heading"), sv_from_cstr("level"), sv_from_cstr(lv));
        look_for_chain(doc, chain, 1, &look);
        str_appendf(s,
                    "<w:style w:type=\"paragraph\" w:styleId=\"Heading%d\"><w:name w:val=\"heading %d\"/><w:basedOn w:val=\"Normal\"/><w:next "
                    "w:val=\"Normal\"/><w:qFormat/><w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"80\"/><w:outlineLvl w:val=\"%d\"/></w:pPr>",
                    i, i, i - 1);
        docx_look_rpr(s, &look);
        str_append_cstr(s, "</w:style>");
        str_free(&look.color);
    }
    str_append_cstr(
        s,
        "<w:style w:type=\"paragraph\" w:styleId=\"SourceCode\"><w:name w:val=\"Source Code\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:spacing w:after=\"0\"/><w:ind w:left=\"360\"/><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"F2F2F2\"/></w:pPr><w:rPr><w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\"/><w:sz w:val=\"19\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Caption\"><w:name w:val=\"caption\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:jc w:val=\"center\"/></w:pPr><w:rPr><w:i/><w:sz w:val=\"20\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Quote\"><w:name w:val=\"Quote\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"8\" w:color=\"61AFEF\"/></w:pBdr><w:ind w:left=\"360\"/></w:pPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"ListParagraph\"><w:name w:val=\"List Paragraph\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:spacing w:after=\"40\"/></w:pPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"TOCHeading\"><w:name w:val=\"TOC Heading\"/><w:basedOn w:val=\"Heading1\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Bibliography\"><w:name w:val=\"Bibliography\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:ind w:left=\"567\" w:hanging=\"567\"/></w:pPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"AbstractTitle\"><w:name w:val=\"Abstract Title\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Abstract\"/><w:pPr><w:keepNext/><w:jc w:val=\"center\"/><w:spacing w:before=\"240\" w:after=\"80\"/></w:pPr><w:rPr><w:b/><w:sz w:val=\"22\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Abstract\"><w:name w:val=\"Abstract\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:ind w:left=\"720\" w:right=\"720\"/></w:pPr><w:rPr><w:sz w:val=\"20\"/></w:rPr></w:style>");
    // What the document's style sheets change of the text: a character
    // style for each change the body uses.
    for (size_t i = 0; i < sheet_styles->len; i++) {
        const MepmlSheetLook *l = &sheet_styles->items[i].look;
        const StrView id = sv_of(&sheet_styles->items[i].id);
        str_append_cstr(s, "<w:style w:type=\"character\" w:customStyle=\"1\" w:styleId=\"");
        str_append(s, id);
        str_append_cstr(s, "\"><w:name w:val=\"");
        str_append(s, id);
        str_append_cstr(s, "\"/><w:rPr>");
        str_append_cstr(s, l->bold == 1 ? "<w:b/>" : l->bold == 0 ? "<w:b w:val=\"0\"/>" : "");
        str_append_cstr(s, l->italic == 1 ? "<w:i/>" : l->italic == 0 ? "<w:i w:val=\"0\"/>" : "");
        if (l->color[0]) str_appendf(s, "<w:color w:val=\"%s\"/>", l->color);
        str_append_cstr(s, "</w:rPr></w:style>");
    }
    // \class(name, ...): a character style each.
    StrList classes = STRLIST_INIT;
    mepml_class_names(doc, &classes);
    for (size_t i = 0; i < classes.len; i++) {
        const StrView name = sv_of(&classes.items[i]);
        MepmlClassLook cl = {STR_INIT, false, false};
        mepml_export_class_look(doc, name, &cl);
        str_append_cstr(s, "<w:style w:type=\"character\" w:customStyle=\"1\" w:styleId=\"MepClass-");
        str_append(s, name);
        str_append_cstr(s, "\"><w:name w:val=\"mep class ");
        str_append(s, name);
        str_append_cstr(s, "\"/><w:rPr>");
        if (cl.bold) str_append_cstr(s, "<w:b/>");
        if (cl.italic) str_append_cstr(s, "<w:i/>");
        if (cl.color.len > 0) {
            str_append_cstr(s, "<w:color w:val=\"");
            str_append(s, sv_tail(sv_of(&cl.color), 1));
            str_append_cstr(s, "\"/>");
        }
        str_append_cstr(s, "</w:rPr></w:style>");
        str_free(&cl.color);
    }
    strlist_free(&classes);
    // mepml's boxes: a heading per kind ("Definition Box"), bold in its
    // colour, ruled down the left on its paper.
    size_t kind_count = 0;
    const MepmlBoxKind *kinds = mepml_box_kinds(&kind_count);
    for (size_t i = 0; i < kind_count; i++) {
        MepmlBoxLook bl = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
        mepml_export_box_look(doc, sv_from_cstr(kinds[i].name), &bl);  // (the style sheets' colours, where they give any)
        const StrView colour = sv_tail(sv_of(&bl.color), 1), tint = sv_tail(sv_of(&bl.tint), 1);
        str_appendf(s, "<w:style w:type=\"paragraph\" w:styleId=\"Box%c%s\"><w:name w:val=\"%s Box\"/><w:basedOn w:val=\"Normal\"/>"
                       "<w:pPr><w:keepNext/><w:pBdr><w:left w:val=\"single\" w:sz=\"24\" w:space=\"6\" w:color=\"",
                    (char)toupper((unsigned char)kinds[i].name[0]), kinds[i].name + 1, kinds[i].label);
        str_append(s, colour);
        str_append_cstr(s, "\"/></w:pBdr><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
        str_append(s, tint);
        str_append_cstr(s, "\"/><w:spacing w:before=\"200\" w:after=\"80\"/><w:ind w:left=\"120\"/></w:pPr><w:rPr><w:b/><w:color w:val=\"");
        str_append(s, colour);
        str_append_cstr(s, "\"/></w:rPr></w:style>");
        mepml_box_look_free(&bl);
    }
    for (int i = 1; i <= 6; ++i)
        str_appendf(s,
                    "<w:style w:type=\"paragraph\" w:styleId=\"TOC%d\"><w:name w:val=\"toc %d\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:spacing "
                    "w:after=\"60\"/><w:ind w:left=\"%d\"/></w:pPr></w:style>",
                    i, i, 240 * (i - 1));
    str_append_cstr(
        s,
        "<w:style w:type=\"paragraph\" w:styleId=\"FootnoteText\"><w:name w:val=\"footnote text\"/><w:basedOn w:val=\"Normal\"/><w:rPr><w:sz w:val=\"18\"/></w:rPr></w:style>"
        "<w:style w:type=\"character\" w:styleId=\"FootnoteReference\"><w:name w:val=\"footnote reference\"/><w:rPr><w:vertAlign w:val=\"superscript\"/></w:rPr></w:style>"
        "<w:style w:type=\"character\" w:styleId=\"VerbatimChar\"><w:name w:val=\"Verbatim Char\"/><w:rPr><w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\"/></w:rPr></w:style>"
        "<w:style w:type=\"character\" w:styleId=\"Hyperlink\"><w:name w:val=\"Hyperlink\"/><w:rPr><w:color w:val=\"");
    // (A link's colour: the sheets' `link`.)
    mepml_element_free(&chain[0]);
    mepml_element_free(&chain[1]);
    mepml_element_init(&chain[0]);
    mepml_element_init(&chain[1]);
    mepml_element_make(&chain[0], sv_from_cstr("paragraph"));
    mepml_element_make(&chain[1], sv_from_cstr("link"));
    look_for_chain(doc, chain, 2, &look);
    if (look.color.len == 7) str_append(s, sv_tail(sv_of(&look.color), 1));
    else str_append_cstr(s, "1A5FB4");
    str_free(&look.color);
    str_append_cstr(
        s,
        "\"/><w:u w:val=\"single\"/></w:rPr></w:style>"
        "<w:style w:type=\"table\" w:styleId=\"TableGrid\"><w:name w:val=\"Table Grid\"/><w:tblPr><w:tblBorders>"
        "<w:top w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/><w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/>"
        "<w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/><w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/>"
        "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/><w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"auto\"/>"
        "</w:tblBorders></w:tblPr></w:style></w:styles>");
    mepml_element_free(&chain[0]);
    mepml_element_free(&chain[1]);
    str_free(&lang);
}

static void docx_numbering(const DocxWriter *w, Str *s) {
    str_append_cstr(s, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                       "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">");
    for (int a = 0; a < 2; ++a) {
        str_appendf(s, "<w:abstractNum w:abstractNumId=\"%d\"><w:multiLevelType w:val=\"hybridMultilevel\"/>", a);
        for (int l = 0; l < 9; ++l) {
            str_appendf(s, "<w:lvl w:ilvl=\"%d\"><w:start w:val=\"1\"/><w:numFmt w:val=\"%s\"/><w:lvlText w:val=\"", l, a == 0 ? "bullet" : "decimal");
            if (a == 0) str_append_cstr(s, l % 2 ? "\xE2\x97\xA6" : "\xE2\x80\xA2");
            else str_appendf(s, "%%%d.", l + 1);
            str_appendf(s, "\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"%d\" w:hanging=\"360\"/></w:pPr></w:lvl>", 720 * (l + 1));
        }
        str_append_cstr(s, "</w:abstractNum>");
    }
    for (size_t i = 0; i < w->list_nums.len; ++i)
        str_appendf(s,
                    "<w:num w:numId=\"%zu\"><w:abstractNumId w:val=\"%d\"/><w:lvlOverride w:ilvl=\"0\"><w:startOverride "
                    "w:val=\"1\"/></w:lvlOverride></w:num>",
                    i + 1, w->list_nums.items[i]);
    str_append_cstr(s, "</w:numbering>");
}

// Writes `zip` to `path`; false with *error when the file cannot be opened.
bool mepml_ex_write_package(const char *path, const ZipEntries *entries, Str *error) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        if (error) {
            str_set(error, sv_from_cstr("cannot write "));
            str_append_cstr(error, path);
        }
        return false;
    }
    Str zip = STR_INIT;
    zip_build_archive(entries->items, entries->len, &zip);
    const bool ok = zip.len == 0 || fwrite(zip.ptr, 1, zip.len, f) == zip.len;
    fclose(f);
    str_free(&zip);
    return ok;
}

bool mepml_write_docx(const MepmlDocument *doc, const char *path, StrView base_dir, Str *error) {
    DocxWriter w;
    memset(&w, 0, sizeof w);
    w.doc = doc;
    w.base_dir = base_dir;
    w.next_rel = 10;
    w.next_pic = 1;
    w.styler = mepml_export_text_styler_new(doc);
    Str body = STR_INIT;
    docx_body(&w, &body);
    static const char *ns =
        "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" "
        "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\"";
    Str document = str_printf("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:document %s><w:body>", ns);
    str_append(&document, sv_of(&body));
    str_append_cstr(&document, "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/><w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\" "
                               "w:header=\"708\" w:footer=\"708\" w:gutter=\"0\"/></w:sectPr></w:body></w:document>");
    Str footnotes = str_printf("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:footnotes %s>"
                               "<w:footnote w:type=\"separator\" w:id=\"-1\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
                               "<w:footnote w:type=\"continuationSeparator\" w:id=\"0\"><w:p><w:r><w:continuationSeparator/></w:r></w:p></w:footnote>",
                               ns);
    for (size_t i = 0; i < w.footnotes.len; i++) str_append(&footnotes, sv_of(&w.footnotes.items[i]));
    str_append_cstr(&footnotes, "</w:footnotes>");
    Str doc_rels = str_from_cstr(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" Target=\"numbering.xml\"/>"
        "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes\" Target=\"footnotes.xml\"/>"
        "<Relationship Id=\"rId4\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings\" Target=\"settings.xml\"/>");
    for (size_t i = 0; i < w.rels.len; i++) str_append(&doc_rels, sv_of(&w.rels.items[i]));
    str_append_cstr(&doc_rels, "</Relationships>");
    Str core = str_from_cstr("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<cp:coreProperties "
                             "xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
                             "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>");
    mepml_ex_xml_esc(&core, sv_of(&doc->title));
    str_append_cstr(&core, "</dc:title><dc:creator>mep</dc:creator></cp:coreProperties>");
    Str custom = str_from_cstr(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
        "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">");
    MepmlAttrs props = {NULL, 0, 0};
    mepml_ex_office_props(doc, &props);
    int pid = 2;
    for (size_t i = 0; i < props.len; i++) {
        str_appendf(&custom, "<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"%d\" name=\"", pid++);
        mepml_ex_xml_esc(&custom, sv_of(&props.items[i].name));
        str_append_cstr(&custom, "\"><vt:lpwstr>");
        mepml_ex_xml_esc(&custom, sv_of(&props.items[i].value));
        str_append_cstr(&custom, "</vt:lpwstr></property>");
    }
    str_append_cstr(&custom, "</Properties>");
    mepml_attrs_free(&props);
    Str styles = STR_INIT, numbering = STR_INIT;
    docx_styles(doc, &w.sheet_styles, &styles);
    docx_numbering(&w, &numbering);
    ZipEntries entries = {NULL, 0, 0};
    zip_entries_push(
        &entries, sv_from_cstr("[Content_Types].xml"),
        sv_from_cstr(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Default Extension=\"png\" ContentType=\"image/png\"/>"
            "<Default Extension=\"jpeg\" ContentType=\"image/jpeg\"/>"
            "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
            "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
            "<Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>"
            "<Override PartName=\"/word/footnotes.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml\"/>"
            "<Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>"
            "<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>"
            "<Override PartName=\"/docProps/custom.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.custom-properties+xml\"/>"
            "</Types>"),
        false);
    zip_entries_push(
        &entries, sv_from_cstr("_rels/.rels"),
        sv_from_cstr(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
            "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
            "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/custom-properties\" Target=\"docProps/custom.xml\"/>"
            "</Relationships>"),
        false);
    zip_entries_push(&entries, sv_from_cstr("docProps/core.xml"), sv_of(&core), false);
    zip_entries_push(&entries, sv_from_cstr("docProps/custom.xml"), sv_of(&custom), false);
    zip_entries_push(&entries, sv_from_cstr("word/document.xml"), sv_of(&document), false);
    zip_entries_push(&entries, sv_from_cstr("word/_rels/document.xml.rels"), sv_of(&doc_rels), false);
    zip_entries_push(&entries, sv_from_cstr("word/styles.xml"), sv_of(&styles), false);
    zip_entries_push(&entries, sv_from_cstr("word/numbering.xml"), sv_of(&numbering), false);
    zip_entries_push(&entries, sv_from_cstr("word/footnotes.xml"), sv_of(&footnotes), false);
    zip_entries_push(&entries, sv_from_cstr("word/settings.xml"),
                     sv_from_cstr("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<w:settings "
                                  "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                                  "<w:footnotePr><w:footnote w:id=\"-1\"/><w:footnote w:id=\"0\"/></w:footnotePr></w:settings>"),
                     false);
    for (size_t i = 0; i < w.media.len; i++) zip_entries_push(&entries, sv_of(&w.media.items[i].name), sv_of(&w.media.items[i].data), w.media.items[i].store);
    const bool ok = mepml_ex_write_package(path, &entries, error);
    zip_entries_free(&entries);
    str_free(&styles);
    str_free(&numbering);
    str_free(&custom);
    str_free(&core);
    str_free(&doc_rels);
    str_free(&footnotes);
    str_free(&document);
    str_free(&body);
    mepml_export_text_styler_free(w.styler);
    mepml_ex_sheet_styles_free(&w.sheet_styles);
    strlist_free(&w.rels);
    zip_entries_free(&w.media);
    strlist_free(&w.footnotes);
    array_free(&w.list_nums);
    return ok;
}
