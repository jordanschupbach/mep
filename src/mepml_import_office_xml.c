// DOCX and ODT -> mepml, read directly (styles, lists, links, footnotes,
// images), and the office-document model's reading as the fallback
// (mepml_convert.h's FromOffice). See mepml_import.h.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "mepml_doc.h"
#include "mepml_import.h"
#include "mepml_import_internal.h"
#include "office_doc.h"
#include "office_math.h"
#include "xml_doc.h"
#include "zip_archive.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)
#define NPOS SV_NPOS

// How the office readers hand on "this picture is marked as decoration" in
// place of its (then empty) alternative text ...
static const char *const kDecorativeAlt = "\x01" "decorative";
// ... and "this picture is one a code block printed", as a prefix.
static const char *const kResultAlt = "\x02" "result:";

static bool starts(StrView s, const char *p) { return sv_starts_with(s, SV(p)); }

static StrView sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static void zip_entry(StrView bytes, const char *name, Str *out) {
    str_clear(out);
    zip_extract((const unsigned char *)bytes.ptr, bytes.len, name, out);
}

static bool load_xml(XmlDocument *d, StrView bytes, const char *name) {
    Str text = STR_INIT;
    zip_entry(bytes, name, &text);
    bool ok = false;
    if (text.len > 0) ok = xml_document_load(d, text.ptr, text.len, NULL);
    str_free(&text);
    return ok;
}

static StrView attr(const XmlNode *n, const char *name) {
    const char *v = xml_attr_as_string(n, xml_node_attribute(n, name), "");
    return sv_from_cstr(v);
}

static int attr_int(const XmlNode *n, const char *name, int def) { return xml_attr_as_int(n, xml_node_attribute(n, name), def); }

static bool name_is(const XmlNode *n, const char *name) { return n && sv_eq_cstr(sv_from_cstr(xml_node_name(n)), name); }

static const XmlNode *child(const XmlNode *n, const char *name) { return xml_node_child(n, name); }

static StrView text_of(const XmlNode *n) { return sv_from_cstr(xml_text_get(n)); }

static const XmlNode *next_element(const XmlNode *n) {
    for (n = xml_node_next_sibling(n); n && xml_node_type(n) != XML_NODE_ELEMENT; n = xml_node_next_sibling(n)) {
    }
    return n;
}

static const XmlNode *first_element(const XmlNode *n) {
    if (!n) return NULL;
    for (size_t i = 0; i < n->nchildren; i++)
        if (n->children[i]->type == XML_NODE_ELEMENT) return n->children[i];
    return NULL;
}

static void lower_of(StrView s, Str *out) { im_lower(s, out); }

// --- a little string map, insertion-ordered (lookups only) ----------------

typedef struct SMapE {
    Str k, v;
} SMapE;
typedef struct SMap {
    SMapE *items;
    size_t len, cap;
} SMap;

static const Str *smap_get(const SMap *m, StrView k) {
    for (size_t i = m->len; i-- > 0;)
        if (sv_eq(sv_of(&m->items[i].k), k)) return &m->items[i].v;
    return NULL;
}

static void smap_put(SMap *m, StrView k, StrView v) {
    for (size_t i = 0; i < m->len; i++) {
        if (sv_eq(sv_of(&m->items[i].k), k)) {
            str_set(&m->items[i].v, v);
            return;
        }
    }
    SMapE e = {str_from(k), str_from(v)};
    array_push(m, e);
}

static void smap_free(SMap *m) {
    for (size_t i = 0; i < m->len; i++) {
        str_free(&m->items[i].k);
        str_free(&m->items[i].v);
    }
    array_free(m);
}

// --- the shared assembly ----------------------------------------------------

typedef struct Assembler {
    MepmlImportOutput out;
    MepmlOfficeAssembly assembly;
} Assembler;

static void plain_of(const ImSegs *segs, Str *t) {
    str_clear(t);
    for (size_t i = 0; i < segs->len; i++) {
        if (segs->items[i].kind == MEPML_IMPORT_BREAK) str_push(t, '\n');
        else str_append(t, sv_of(&segs->items[i].text));
    }
}

static bool plain_blank(const ImSegs *segs) {
    Str t = STR_INIT;
    plain_of(segs, &t);
    const bool blank = im_trim(sv_of(&t)).len == 0;
    str_free(&t);
    return blank;
}

static void as_para(Assembler *as, MepmlOfficeParagraphKind kind, int level, const ImSegs *segs, bool gray) {
    MepmlImportRun *runs = calloc(segs->len ? segs->len : 1, sizeof *runs);
    im_native_runs(segs, runs);
    mepml_office_paragraph(&as->assembly, &as->out, kind, level, runs, segs->len, gray);
    free(runs);
}

static void as_item(Assembler *as, const ImItem *it) {
    MepmlImportRun *runs = calloc(it->segs.len ? it->segs.len : 1, sizeof *runs);
    im_native_runs(&it->segs, runs);
    const MepmlImportListItem item = {sv_make(NULL, 0), it->indent, it->number, it->checkbox, it->ordered};
    mepml_office_item(&as->assembly, &as->out, item, runs, it->segs.len);
    free(runs);
}

static void as_hold_caption(Assembler *as, const ImSegs *segs) {
    MepmlImportRun *runs = calloc(segs->len ? segs->len : 1, sizeof *runs);
    im_native_runs(segs, runs);
    mepml_office_defer_caption(&as->assembly, &as->out, runs, segs->len);
    free(runs);
}

// A paragraph's mep bookmarks: the start of code block N (its header from
// the properties), an SVG/HTML block, or mep's own References heading
// (true: the paragraph itself is consumed).
static bool marks(const StrList *bookmarks, const StrMap *props, Assembler *as) {
    for (size_t i = 0; i < bookmarks->len; i++) {
        const StrView b = sv_of(&bookmarks->items[i]);
        if (sv_eq_cstr(b, "mepml_bibliography")) {
            mepml_office_bibliography(&as->assembly, &as->out);
            return true;
        }
        if (starts(b, "mepml_markup_")) {
            const int n = atoi(bookmarks->items[i].ptr + 13);
            const Str *markup = mepml_office_prop(props, "mepml.markup.", n);
            const Str *description = mepml_office_prop(props, "mepml.markup-alt.", n);
            if (markup && markup->len > 0) {
                mepml_office_markup(&as->assembly, &as->out, sv_of(markup), description ? sv_of(description) : sv_make("", 0), description != NULL);
                return true;
            }
        }
        if (starts(b, "mepml_code_")) {
            const int n = atoi(bookmarks->items[i].ptr + 11);
            MepmlOfficeCode code;
            memset(&code, 0, sizeof code);
            if (!mepml_office_code(props, n, &code)) {
                code.lang = sv_make("", 0);
                code.options = NULL;
                code.count = 0;
            }
            const Str *result = mepml_office_prop(props, "mepml.result.", n);
            mepml_office_start_code(&as->assembly, &as->out, code.lang, code.options, code.count, result ? sv_of(result) : sv_make("", 0));
            free(code.options);
        }
    }
    return false;
}

typedef struct Media {
    Str dir, rel;
    int n;
} Media;

static void media_save(Media *m, StrView bytes, StrView ext, Str *path) {
    str_clear(path);
    mepml_office_save_media(sv_of(&m->dir), sv_of(&m->rel), &m->n, bytes, ext, path);
}

typedef struct PendingImage {
    Str path, alt;
} PendingImage;
typedef ARRAY(PendingImage) PendingImages;

static void pending_clear(PendingImages *p) {
    for (size_t i = 0; i < p->len; i++) {
        str_free(&p->items[i].path);
        str_free(&p->items[i].alt);
    }
    p->len = 0;
}

static void footnote_seg(ImSegs *body, ImSegs *segs) {
    im_coalesce(body);
    Str rendered = STR_INIT;
    im_render(body, &rendered);
    ImSeg *fn = im_segs_push(segs);
    fn->kind = MEPML_IMPORT_FOOTNOTE;
    fn->text = str_from(im_trim(sv_of(&rendered)));
    for (size_t i = 0; i < fn->text.len; i++)
        if (fn->text.ptr[i] == '\n') fn->text.ptr[i] = ' ';
    str_free(&rendered);
}

static void push_space(ImSegs *segs) { im_segs_push_text(segs, SV(" "), NULL); }

// ===========================================================================
// DOCX
// ===========================================================================

typedef struct NumFmt {
    Str abstract;
    int level;
    Str fmt;
} NumFmt;

typedef struct DocxReader {
    StrView bytes;
    Media media;
    Assembler as;
    SMap style_name;  // styleId -> lowercased name
    SMap style_base;  // styleId -> basedOn
    SMap style_outline;  // styleId -> outline level (0-based), as text
    SMap rels;           // rId -> target
    StrList external;    // rIds with TargetMode="External"
    struct {
        Str *ids;
        const XmlNode **nodes;
        size_t len;
    } fns;
    SMap num_abstract;  // numId -> abstractNumId
    ARRAY(NumFmt) abstract_fmt;
    StrMap props;
    StrList bookmarks;  // named in the paragraph being read
    int default_sz;     // half-points
    PendingImages pending_images;
    bool hr;
} DocxReader;

static const XmlNode *docx_footnote(const DocxReader *r, StrView id) {
    for (size_t i = r->fns.len; i-- > 0;)
        if (sv_eq(sv_of(&r->fns.ids[i]), id)) return r->fns.nodes[i];
    return NULL;
}

static StrView docx_num_fmt(const DocxReader *r, StrView abstract, int level) {
    for (size_t i = 0; i < r->abstract_fmt.len; i++)
        if (sv_eq(sv_of(&r->abstract_fmt.items[i].abstract), abstract) && r->abstract_fmt.items[i].level == level) return sv_of(&r->abstract_fmt.items[i].fmt);
    return sv_make("", 0);
}

static bool style_word(StrView n) {
    return starts(n, "heading") || sv_eq_cstr(n, "title") || sv_eq_cstr(n, "subtitle") || sv_find(n, SV("code"), 0) != NPOS ||
           sv_find(n, SV("preformatted"), 0) != NPOS || sv_find(n, SV("quote"), 0) != NPOS || sv_eq_cstr(n, "caption") || starts(n, "toc") ||
           sv_eq_cstr(n, "block text") || sv_eq_cstr(n, "plain text") || sv_eq_cstr(n, "verbatim") || sv_eq_cstr(n, "bibliography") ||
           sv_eq_cstr(n, "author") || sv_eq_cstr(n, "date") || sv_eq_cstr(n, "abstract") || sv_eq_cstr(n, "abstract title");
}

static void docx_style_name(const DocxReader *r, StrView id0, Str *out) {
    Str id = str_from(id0);
    str_clear(out);
    for (int guard = 0; guard < 8 && id.len > 0; ++guard) {
        const Str *it = smap_get(&r->style_name, sv_of(&id));
        if (it) str_set(out, sv_of(it));
        else lower_of(sv_of(&id), out);
        if (style_word(sv_of(out))) {
            str_free(&id);
            return;
        }
        const Str *b = smap_get(&r->style_base, sv_of(&id));
        if (!b) {
            str_free(&id);
            return;
        }
        str_set(&id, sv_of(b));
    }
    str_clear(out);
    str_free(&id);
}

static void docx_image(DocxReader *r, const XmlNode *drawing, Str *path, Str *alt);

typedef struct DrawingWalk {
    Str rid, alt;
    bool decorative, result;
} DrawingWalk;

static void drawing_walk(const XmlNode *n, DrawingWalk *w) {
    if (name_is(n, "a:blip")) str_set(&w->rid, attr(n, "r:embed").len == 0 ? attr(n, "r:link") : attr(n, "r:embed"));
    if (name_is(n, "v:imagedata")) str_set(&w->rid, attr(n, "r:id"));
    if (name_is(n, "wp:docPr")) {
        str_set(&w->alt, attr(n, "descr"));
        w->result = starts(attr(n, "name"), "Result ");
    }
    if (name_is(n, "adec:decorative") && sv_eq_cstr(attr(n, "val"), "1")) w->decorative = true;
    for (size_t i = 0; i < n->nchildren; i++) drawing_walk(n->children[i], w);
}

static void docx_image(DocxReader *r, const XmlNode *drawing, Str *path, Str *alt) {
    DrawingWalk w;
    memset(&w, 0, sizeof w);
    drawing_walk(drawing, &w);
    if (w.decorative && w.alt.len == 0) str_set(&w.alt, SV(kDecorativeAlt));
    if (w.result) str_insert(&w.alt, 0, SV(kResultAlt));
    str_clear(path);
    str_clear(alt);
    const Str *target = smap_get(&r->rels, sv_of(&w.rid));
    if (target) {
        bool ext_link = false;
        for (size_t i = 0; i < r->external.len; i++)
            if (sv_eq(sv_of(&r->external.items[i]), sv_of(&w.rid))) ext_link = true;
        if (ext_link) {
            // A linked picture: the path stays a path.
            StrView t = sv_of(target);
            if (starts(t, "file:///")) t = sv_tail(t, 7);
            str_set(path, t);
            str_set(alt, sv_of(&w.alt));
        } else {
            Str name = STR_INIT;
            if (starts(sv_of(target), "/")) str_set(&name, sv_tail(sv_of(target), 1));
            else {
                str_append_cstr(&name, "word/");
                str_append(&name, sv_of(target));
            }
            Str data = STR_INIT, ext = STR_INIT;
            zip_entry(r->bytes, str_cstr(&name), &data);
            const size_t dot = sv_rfind_char(sv_of(&name), '.');
            if (dot == NPOS) str_set(&ext, SV("png"));
            else lower_of(sv_tail(sv_of(&name), dot + 1), &ext);
            if (sv_eq_cstr(sv_of(&ext), "jpeg")) str_set(&ext, SV("jpg"));
            media_save(&r->media, sv_of(&data), sv_of(&ext), path);
            str_set(alt, sv_of(&w.alt));
            str_free(&ext);
            str_free(&data);
            str_free(&name);
        }
    }
    str_free(&w.rid);
    str_free(&w.alt);
}

// A run property: -1 absent, else 0 / 1 as its w:val says.
static int prop_on(const XmlNode *pr, const char *tag) {
    const XmlNode *t = child(pr, tag);
    if (!t) return -1;
    const StrView v = attr(t, "w:val");
    return (sv_eq_cstr(v, "0") || sv_eq_cstr(v, "false") || sv_eq_cstr(v, "none")) ? 0 : 1;
}

static void docx_runs(DocxReader *r, const XmlNode *parent, const ImFmt *f, ImSegs *segs, Str *field_url, int *field_state);

static void docx_run(DocxReader *r, const XmlNode *c, const ImFmt *f, ImSegs *segs, Str *field_url, int *field_state) {
    ImFmt rf;
    im_fmt_init(&rf);
    im_fmt_copy(&rf, f);
    bool verbatim = false;
    const XmlNode *pr = child(c, "w:rPr");
    if (pr) {
        if (prop_on(pr, "w:b") >= 0) rf.b = prop_on(pr, "w:b") == 1;
        if (prop_on(pr, "w:i") >= 0) rf.i = prop_on(pr, "w:i") == 1;
        if (prop_on(pr, "w:u") >= 0) rf.u = prop_on(pr, "w:u") == 1;
        if (prop_on(pr, "w:strike") >= 0) rf.s = prop_on(pr, "w:strike") == 1;
        if (prop_on(pr, "w:dstrike") >= 0) rf.s = prop_on(pr, "w:dstrike") == 1;
        const StrView va = attr(child(pr, "w:vertAlign"), "w:val");
        if (sv_eq_cstr(va, "superscript")) rf.sup = true;
        if (sv_eq_cstr(va, "subscript")) rf.sub = true;
        const StrView col = attr(child(pr, "w:color"), "w:val");
        if (col.len > 0 && !sv_eq_cstr(col, "auto") && !sv_eq_cstr(col, "000000") && col.len == 6) {
            Str l = STR_INIT;
            lower_of(col, &l);
            str_set(&rf.color, SV("#"));
            str_append(&rf.color, sv_of(&l));
            str_free(&l);
        }
        const StrView hl = attr(child(pr, "w:highlight"), "w:val");
        if (hl.len > 0 && !sv_eq_cstr(hl, "none")) rf.mark = true;
        const StrView face = attr(child(pr, "w:rFonts"), "w:ascii");
        Str font = STR_INIT;
        lower_of(face, &font);
        if (sv_find(sv_of(&font), SV("courier"), 0) != NPOS || sv_find(sv_of(&font), SV("mono"), 0) != NPOS ||
            sv_find(sv_of(&font), SV("consolas"), 0) != NPOS)
            rf.mono = true;
        else if (face.len > 0)
            str_set(&rf.font, face);
        str_free(&font);
        const int sz = attr_int(child(pr, "w:sz"), "w:val", 0);
        if (sz > 0 && sz != r->default_sz) {
            char buf[16];
            snprintf(buf, sizeof buf, "%g", sz / 2.0);
            str_set(&rf.size, SV(buf));
        }
        // mep's own class styles (\class(name, ...): "MepClass-name").
        const StrView raw_rs = attr(child(pr, "w:rStyle"), "w:val");
        if (starts(raw_rs, "MepClass-") && mepml_is_box_kind_name(sv_tail(raw_rs, 9))) str_set(&rf.cls, sv_tail(raw_rs, 9));
        if (starts(raw_rs, "MepSheet-ins")) str_set(&rf.sheet_tag, SV("ins"));
        else if (starts(raw_rs, "MepSheet-del")) str_set(&rf.sheet_tag, SV("del"));
        Str rs = STR_INIT;
        lower_of(raw_rs, &rs);
        if (sv_find(sv_of(&rs), SV("verbatim"), 0) != NPOS || sv_find(sv_of(&rs), SV("code"), 0) != NPOS) rf.mono = true;
        verbatim = sv_eq_cstr(sv_of(&rs), "verbatimchar");
        str_free(&rs);
    }
    if (field_url->len > 0 && *field_state == 2) str_set(&rf.link, sv_of(field_url));
    for (size_t i = 0; i < c->nchildren; i++) {
        const XmlNode *k = c->children[i];
        if (name_is(k, "w:t") || name_is(k, "w:delText")) {
            ImSeg *sg = im_segs_push(segs);
            sg->text = str_from(text_of(k));
            im_fmt_copy(&sg->f, &rf);
            if (verbatim) {
                sg->kind = MEPML_IMPORT_CODE;
                sg->f.mono = false;
            }
            if (name_is(k, "w:delText")) sg->f.del = true;
        } else if (name_is(k, "w:tab")) {
            im_segs_push_text(segs, SV(" "), &rf);
        } else if (name_is(k, "w:br") || name_is(k, "w:cr")) {
            im_segs_push(segs)->kind = MEPML_IMPORT_BREAK;
        } else if (name_is(k, "w:fldChar")) {
            const StrView t = attr(k, "w:fldCharType");
            if (sv_eq_cstr(t, "begin")) {
                *field_state = 1;
                str_clear(field_url);
            } else if (sv_eq_cstr(t, "separate")) {
                *field_state = 2;
            } else if (sv_eq_cstr(t, "end")) {
                *field_state = 0;
                str_clear(field_url);
            }
        } else if (name_is(k, "w:instrText")) {
            const StrView instr = text_of(k);
            const size_t h = sv_find(instr, SV("HYPERLINK"), 0);
            if (h != NPOS) {
                const size_t q1 = sv_find_char(instr, '"', h);
                const size_t q2 = q1 == NPOS ? q1 : sv_find_char(instr, '"', q1 + 1);
                if (q2 != NPOS) str_set(field_url, sv_sub(instr, q1 + 1, q2 - q1 - 1));
            }
        } else if (name_is(k, "w:footnoteReference") || name_is(k, "w:endnoteReference")) {
            const XmlNode *fnode = docx_footnote(r, attr(k, "w:id"));
            if (fnode) {
                ImSegs body = {NULL, 0, 0};
                for (size_t j = 0; j < fnode->nchildren; j++) {
                    const XmlNode *fp = fnode->children[j];
                    if (fp->type != XML_NODE_ELEMENT || !name_is(fp, "w:p")) continue;
                    Str u = STR_INIT;
                    int st = 0;
                    if (body.len > 0) push_space(&body);
                    docx_runs(r, fp, &(ImFmt){0}, &body, &u, &st);
                    str_free(&u);
                }
                footnote_seg(&body, segs);
                im_segs_free(&body);
            }
        } else if (name_is(k, "w:pict") && sv_eq_cstr(attr(child(k, "v:rect"), "o:hr"), "t")) {
            r->hr = true;  // Word's horizontal line shape
        } else if (name_is(k, "w:drawing") || name_is(k, "w:pict")) {
            PendingImage img = {STR_INIT, STR_INIT};
            docx_image(r, k, &img.path, &img.alt);
            array_push(&r->pending_images, img);
        }
    }
    im_fmt_free(&rf);
}

static void docx_runs(DocxReader *r, const XmlNode *parent, const ImFmt *f, ImSegs *segs, Str *field_url, int *field_state) {
    if (!parent) return;
    for (size_t i = 0; i < parent->nchildren; i++) {
        const XmlNode *c = parent->children[i];
        if (name_is(c, "w:r")) {
            docx_run(r, c, f, segs, field_url, field_state);
        } else if (name_is(c, "w:bookmarkStart")) {
            strlist_push(&r->bookmarks, attr(c, "w:name"));
        } else if (name_is(c, "w:hyperlink") && starts(attr(c, "w:anchor"), "ref_") &&
                   (sv_eq_cstr(attr(c, "w:tooltip"), "\\cite") || sv_eq_cstr(attr(c, "w:tooltip"), "\\citep"))) {
            // mep's own citation: a link to its bibliography entry.
            ImSeg *cite = im_segs_push(segs);
            cite->kind = sv_eq_cstr(attr(c, "w:tooltip"), "\\citep") ? MEPML_IMPORT_CITE_P : MEPML_IMPORT_CITE;
            cite->text = str_from(sv_tail(attr(c, "w:anchor"), 4));
        } else if (name_is(c, "w:hyperlink")) {
            ImFmt lf;
            im_fmt_init(&lf);
            im_fmt_copy(&lf, f);
            const Str *t = smap_get(&r->rels, attr(c, "r:id"));
            if (t) str_set(&lf.link, sv_of(t));
            docx_runs(r, c, &lf, segs, field_url, field_state);
            im_fmt_free(&lf);
        } else if (name_is(c, "m:oMath") || name_is(c, "m:oMathPara")) {
            Str tex = office_omml_to_tex(c);
            ImSeg *sg = im_segs_push(segs);
            sg->kind = name_is(c, "m:oMathPara") ? MEPML_IMPORT_DISPLAY_MATH : MEPML_IMPORT_MATH;
            sg->text = str_from(im_trim(sv_of(&tex)));
            str_free(&tex);
        } else if (name_is(c, "w:ins") || name_is(c, "w:del") || name_is(c, "w:smartTag") || name_is(c, "w:sdt") || name_is(c, "w:sdtContent") ||
                   name_is(c, "w:fldSimple") || name_is(c, "w:customXml")) {
            ImFmt inner;
            im_fmt_init(&inner);
            im_fmt_copy(&inner, f);
            if (name_is(c, "w:ins")) inner.ins = true;
            if (name_is(c, "w:fldSimple")) {
                const StrView instr = attr(c, "w:instr");
                const size_t q1 = sv_find_char(instr, '"', 0);
                if (sv_find(instr, SV("HYPERLINK"), 0) != NPOS && q1 != NPOS) {
                    const size_t q2 = sv_find_char(instr, '"', q1 + 1);
                    str_set(&inner.link, sub(instr, q1 + 1, q2 - q1 - 1));
                }
            }
            docx_runs(r, c, &inner, segs, field_url, field_state);
            im_fmt_free(&inner);
        }
    }
}

static MepmlOfficeParagraphKind docx_kind(DocxReader *r, const XmlNode *p, int *level) {
    const XmlNode *ppr = child(p, "w:pPr");
    const StrView id = attr(child(ppr, "w:pStyle"), "w:val");
    Str nstr = STR_INIT;
    docx_style_name(r, id, &nstr);
    const StrView n = sv_of(&nstr);
    *level = 0;
    const XmlNode *ol = child(ppr, "w:outlineLvl");
    if (ol) *level = attr_int(ol, "w:val", 9) + 1;
    if (*level == 0) {
        Str sid = str_from(id);
        for (int g = 0; g < 8 && sid.len > 0; ++g) {
            const Str *o = smap_get(&r->style_outline, sv_of(&sid));
            if (o) {
                *level = atoi(str_cstr(o)) + 1;
                break;
            }
            const Str *b = smap_get(&r->style_base, sv_of(&sid));
            if (!b) break;
            str_set(&sid, sv_of(b));
        }
        str_free(&sid);
    }
    MepmlOfficeParagraphKind kind = MEPML_OFFICE_BODY;
    if (starts(n, "heading")) {
        if (*level == 0 || *level > 9) *level = atoi(nstr.ptr + 7);
        if (*level <= 0) *level = 1;
        kind = MEPML_OFFICE_HEADING;
    } else if (sv_eq_cstr(n, "title")) kind = MEPML_OFFICE_TITLE;
    else if (sv_eq_cstr(n, "subtitle")) kind = MEPML_OFFICE_SUBTITLE;
    else if (sv_eq_cstr(n, "author")) kind = MEPML_OFFICE_AUTHOR;
    else if (sv_eq_cstr(n, "date")) kind = MEPML_OFFICE_DATE;
    else if (sv_find(n, SV("toc heading"), 0) != NPOS) kind = MEPML_OFFICE_TOC_HEADING;
    else if (starts(n, "toc")) kind = MEPML_OFFICE_TOC;
    else if (sv_eq_cstr(n, "abstract title")) kind = MEPML_OFFICE_ABSTRACT_TITLE;
    else if (sv_eq_cstr(n, "abstract")) kind = MEPML_OFFICE_ABSTRACT;
    else if (sv_find(n, SV("code"), 0) != NPOS || sv_find(n, SV("preformatted"), 0) != NPOS || sv_eq_cstr(n, "plain text") || sv_eq_cstr(n, "verbatim"))
        kind = MEPML_OFFICE_CODE;
    else if (sv_find(n, SV("quote"), 0) != NPOS || sv_eq_cstr(n, "block text")) kind = MEPML_OFFICE_QUOTE;
    else if (sv_eq_cstr(n, "caption")) kind = MEPML_OFFICE_CAPTION;
    else if (sv_eq_cstr(n, "bibliography")) kind = MEPML_OFFICE_BIBLIOGRAPHY;
    else if (*level > 0 && *level <= 6) kind = MEPML_OFFICE_HEADING;
    str_free(&nstr);
    return kind;
}

static void docx_para_segs(DocxReader *r, const XmlNode *p, ImSegs *segs) {
    Str url = STR_INIT;
    int st = 0;
    docx_runs(r, p, &(ImFmt){0}, segs, &url, &st);
    str_free(&url);
}

static bool all_gray(const ImSegs *segs) {
    bool gray = segs->len > 0;
    for (size_t i = 0; i < segs->len; i++) gray = gray && sv_eq_cstr(sv_of(&segs->items[i].f.color), "#555555");
    return gray;
}

static void flush_images(Assembler *as, const PendingImages *imgs) {
    for (size_t i = 0; i < imgs->len; i++)
        if (imgs->items[i].path.len > 0) mepml_office_image(&as->assembly, &as->out, sv_of(&imgs->items[i].path), sv_of(&imgs->items[i].alt));
}

static void docx_table(DocxReader *r, const XmlNode *c) {
    ImRows rows = {NULL, 0, 0};
    ARRAY(MepmlImportAlignment) aligns = ARRAY_INIT;
    int header = 0;
    for (size_t i = 0; i < c->nchildren; i++) {
        const XmlNode *tr = c->children[i];
        if (tr->type != XML_NODE_ELEMENT || !name_is(tr, "w:tr")) continue;
        ImRow *row = im_rows_push(&rows);
        size_t col = 0;
        for (size_t j = 0; j < tr->nchildren; j++) {
            const XmlNode *tc = tr->children[j];
            if (tc->type != XML_NODE_ELEMENT || !name_is(tc, "w:tc")) continue;
            ImSegs *cell = im_row_push(&rows.items[rows.len - 1]);
            for (size_t q = 0; q < tc->nchildren; q++) {
                const XmlNode *p = tc->children[q];
                if (p->type != XML_NODE_ELEMENT || !name_is(p, "w:p")) continue;
                if (cell->len > 0) push_space(cell);
                ImSegs ps = {NULL, 0, 0};
                docx_para_segs(r, p, &ps);
                im_segs_append(cell, &ps);
                im_segs_free(&ps);
                const StrView jc = attr(child(child(p, "w:pPr"), "w:jc"), "w:val");
                while (aligns.len <= col) array_push(&aligns, MEPML_IMPORT_ALIGN_DEFAULT);
                if (sv_eq_cstr(jc, "center")) aligns.items[col] = MEPML_IMPORT_ALIGN_CENTER;
                else if (sv_eq_cstr(jc, "right") || sv_eq_cstr(jc, "end")) aligns.items[col] = MEPML_IMPORT_ALIGN_RIGHT;
                else if (sv_eq_cstr(jc, "left") || sv_eq_cstr(jc, "start")) aligns.items[col] = MEPML_IMPORT_ALIGN_LEFT;
            }
            ++col;
        }
        row = &rows.items[rows.len - 1];
        if (child(child(tr, "w:trPr"), "w:tblHeader") && (int)rows.len - 1 == header) {
            ++header;
            for (size_t k = 0; k < row->len; k++)
                for (size_t s = 0; s < row->items[k].len; s++) row->items[k].items[s].f.b = false;  // header rows are bold by their role
        }
    }
    im_table(&r->as.out, &rows, header, aligns.items, aligns.len, &r->as.assembly, attr(child(child(c, "w:tblPr"), "w:tblDescription"), "w:val"));
    im_rows_free(&rows);
    array_free(&aligns);
}

static void docx_body(DocxReader *r, const XmlNode *body) {
    if (!body) return;
    for (size_t i = 0; i < body->nchildren; i++) {
        const XmlNode *c = body->children[i];
        if (name_is(c, "w:p")) {
            int level = 0;
            const MepmlOfficeParagraphKind kind = docx_kind(r, c, &level);
            pending_clear(&r->pending_images);
            strlist_free(&r->bookmarks);
            r->hr = false;
            ImSegs segs = {NULL, 0, 0};
            docx_para_segs(r, c, &segs);
            if (marks(&r->bookmarks, &r->props, &r->as)) {
                im_segs_free(&segs);
                continue;
            }
            if (r->hr && plain_blank(&segs)) {
                as_para(&r->as, MEPML_OFFICE_RULE, 0, &segs, false);
                im_segs_free(&segs);
                continue;
            }
            const XmlNode *numpr = child(child(c, "w:pPr"), "w:numPr");
            const bool gray = all_gray(&segs);
            if (kind == MEPML_OFFICE_BODY && child(child(child(c, "w:pPr"), "w:pBdr"), "w:bottom") && plain_blank(&segs) && r->pending_images.len == 0) {
                as_para(&r->as, MEPML_OFFICE_RULE, 0, &segs, false);
                im_segs_free(&segs);
                continue;
            }
            if (numpr && kind == MEPML_OFFICE_BODY) {
                ImItem it;
                memset(&it, 0, sizeof it);
                it.checkbox = -1;
                const int ilvl = attr_int(child(numpr, "w:ilvl"), "w:val", 0);
                const StrView num = attr(child(numpr, "w:numId"), "w:val");
                const Str *abs = smap_get(&r->num_abstract, num);
                const StrView fmt = docx_num_fmt(r, abs ? sv_of(abs) : sv_make("", 0), ilvl);
                it.indent = ilvl * 2;
                it.ordered = fmt.len > 0 && !sv_eq_cstr(fmt, "bullet") && !sv_eq_cstr(fmt, "none");
                it.number = mepml_office_list_number(&r->as.assembly, it.indent, true);
                it.segs = segs;
                if (!plain_blank(&segs)) as_item(&r->as, &it);
            } else if (kind == MEPML_OFFICE_CAPTION && name_is(next_element(c), "w:tbl")) {
                as_hold_caption(&r->as, &segs);
            } else {
                as_para(&r->as, kind, level, &segs, gray);
            }
            flush_images(&r->as, &r->pending_images);
            im_segs_free(&segs);
        } else if (name_is(c, "w:tbl")) {
            docx_table(r, c);
        } else if (name_is(c, "w:sdt")) {
            const XmlNode *content = child(c, "w:sdtContent");
            if (content) docx_body(r, content);
        }
    }
}

static bool docx_read(DocxReader *r, Str *out, Str *error) {
    XmlDocument document, styles, rel_doc, num_doc, fn_doc, custom;
    xml_document_init(&document);
    xml_document_init(&styles);
    xml_document_init(&rel_doc);
    xml_document_init(&num_doc);
    xml_document_init(&fn_doc);
    xml_document_init(&custom);
    bool ok = true;
    if (!load_xml(&document, r->bytes, "word/document.xml")) {
        if (error) str_set(error, SV("not a .docx (no readable word/document.xml)"));
        ok = false;
        goto done;
    }
    if (load_xml(&styles, r->bytes, "word/styles.xml")) {
        const XmlNode *root = xml_node_child(styles.root, "w:styles");
        const XmlNode *dsz = child(child(child(child(root, "w:docDefaults"), "w:rPrDefault"), "w:rPr"), "w:sz");
        r->default_sz = dsz ? attr_int(dsz, "w:val", 20) : 20;
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *st = root->children[i];
            if (st->type != XML_NODE_ELEMENT || !name_is(st, "w:style")) continue;
            const StrView id = attr(st, "w:styleId");
            Str lname = STR_INIT;
            lower_of(attr(child(st, "w:name"), "w:val"), &lname);
            smap_put(&r->style_name, id, sv_of(&lname));
            str_free(&lname);
            const StrView base = attr(child(st, "w:basedOn"), "w:val");
            if (base.len > 0) smap_put(&r->style_base, id, base);
            const XmlNode *ol = child(child(st, "w:pPr"), "w:outlineLvl");
            if (ol) {
                char buf[16];
                snprintf(buf, sizeof buf, "%d", attr_int(ol, "w:val", 9));
                smap_put(&r->style_outline, id, SV(buf));
            }
        }
    }
    if (load_xml(&rel_doc, r->bytes, "word/_rels/document.xml.rels")) {
        const XmlNode *root = xml_node_child(rel_doc.root, "Relationships");
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *rel = root->children[i];
            if (rel->type != XML_NODE_ELEMENT || !name_is(rel, "Relationship")) continue;
            smap_put(&r->rels, attr(rel, "Id"), attr(rel, "Target"));
            if (sv_eq_cstr(attr(rel, "TargetMode"), "External")) strlist_push(&r->external, attr(rel, "Id"));
        }
    }
    if (load_xml(&fn_doc, r->bytes, "word/footnotes.xml")) {
        const XmlNode *root = xml_node_child(fn_doc.root, "w:footnotes");
        size_t n = 0;
        for (size_t i = 0; root && i < root->nchildren; i++) n++;
        r->fns.ids = calloc(n ? n : 1, sizeof *r->fns.ids);
        r->fns.nodes = calloc(n ? n : 1, sizeof *r->fns.nodes);
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *fn = root->children[i];
            if (fn->type != XML_NODE_ELEMENT || !name_is(fn, "w:footnote")) continue;
            r->fns.ids[r->fns.len] = str_from(attr(fn, "w:id"));
            r->fns.nodes[r->fns.len++] = fn;
        }
    }
    if (load_xml(&num_doc, r->bytes, "word/numbering.xml")) {
        const XmlNode *root = xml_node_child(num_doc.root, "w:numbering");
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *a = root->children[i];
            if (a->type != XML_NODE_ELEMENT || !name_is(a, "w:abstractNum")) continue;
            for (size_t j = 0; j < a->nchildren; j++) {
                const XmlNode *lvl = a->children[j];
                if (lvl->type != XML_NODE_ELEMENT || !name_is(lvl, "w:lvl")) continue;
                const StrView abs = attr(a, "w:abstractNumId");
                const int level = attr_int(lvl, "w:ilvl", 0);
                const StrView fmt = attr(child(lvl, "w:numFmt"), "w:val");
                bool found = false;
                for (size_t k = 0; k < r->abstract_fmt.len && !found; k++) {
                    NumFmt *e = &r->abstract_fmt.items[k];
                    if (sv_eq(sv_of(&e->abstract), abs) && e->level == level) {
                        str_set(&e->fmt, fmt);
                        found = true;
                    }
                }
                if (!found) {
                    NumFmt e = {str_from(abs), level, str_from(fmt)};
                    array_push(&r->abstract_fmt, e);
                }
            }
        }
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *n = root->children[i];
            if (n->type != XML_NODE_ELEMENT || !name_is(n, "w:num")) continue;
            smap_put(&r->num_abstract, attr(n, "w:numId"), attr(child(n, "w:abstractNumId"), "w:val"));
        }
    }
    if (load_xml(&custom, r->bytes, "docProps/custom.xml")) {
        const XmlNode *root = xml_node_child(custom.root, "Properties");
        for (size_t i = 0; root && i < root->nchildren; i++) {
            const XmlNode *pr = root->children[i];
            if (pr->type != XML_NODE_ELEMENT || !name_is(pr, "property")) continue;
            mepml_office_props_set(&r->props, attr(pr, "name"), text_of(xml_node_first_child(pr)));
        }
    }
    docx_body(r, child(xml_node_child(document.root, "w:document"), "w:body"));
    mepml_office_props_apply(&r->props, &r->as.out, &r->as.assembly.citations);
    mepml_office_finish(&r->as.assembly, &r->as.out);
    mepml_import_assemble(&r->as.out, out);
done:
    xml_document_free(&document);
    xml_document_free(&styles);
    xml_document_free(&rel_doc);
    xml_document_free(&num_doc);
    xml_document_free(&fn_doc);
    xml_document_free(&custom);
    return ok;
}

static void docx_free(DocxReader *r) {
    smap_free(&r->style_name);
    smap_free(&r->style_base);
    smap_free(&r->style_outline);
    smap_free(&r->rels);
    strlist_free(&r->external);
    for (size_t i = 0; i < r->fns.len; i++) str_free(&r->fns.ids[i]);
    free(r->fns.ids);
    free(r->fns.nodes);
    smap_free(&r->num_abstract);
    for (size_t i = 0; i < r->abstract_fmt.len; i++) {
        str_free(&r->abstract_fmt.items[i].abstract);
        str_free(&r->abstract_fmt.items[i].fmt);
    }
    array_free(&r->abstract_fmt);
    mepml_office_props_free(&r->props);
    strlist_free(&r->bookmarks);
    pending_clear(&r->pending_images);
    array_free(&r->pending_images);
    mepml_office_assembly_free(&r->as.assembly);
    mepml_import_output_free(&r->as.out);
}

// ===========================================================================
// ODT
// ===========================================================================

// ODF whitespace (§6.1.2): within a paragraph, runs of spaces -- across
// element boundaries too -- are one, and leading and trailing ones are not
// there at all; <text:s/> and <text:tab/> (hard segments) are kept.
static void odf_spaces(ImSegs *segs) {
    bool space = true;  // the paragraph start swallows spaces
    for (size_t i = 0; i < segs->len; i++) {
        ImSeg *sg = &segs->items[i];
        if (sg->kind != MEPML_IMPORT_TEXT || sg->hard) {
            space = sg->kind == MEPML_IMPORT_BREAK;
            if (sg->hard) space = false;
            continue;
        }
        Str o = STR_INIT;
        for (size_t k = 0; k < sg->text.len; k++) {
            const char c = sg->text.ptr[k];
            if (c == ' ') {
                if (space) continue;
                space = true;
            } else {
                space = false;
            }
            str_push(&o, c);
        }
        str_free(&sg->text);
        sg->text = o;
    }
    for (size_t i = segs->len; i-- > 0;) {
        ImSeg *sg = &segs->items[i];
        if (sg->kind != MEPML_IMPORT_TEXT || sg->hard) break;
        while (sg->text.len > 0 && sg->text.ptr[sg->text.len - 1] == ' ') str_truncate(&sg->text, sg->text.len - 1);
        if (sg->text.len > 0) break;
    }
}

typedef struct TextStyle {
    Str name;
    ImFmt f;
    Str parent, display;
    int outline;
    bool center, right, left;
} TextStyle;

typedef struct OdtReader {
    StrView bytes;
    Media media;
    Assembler as;
    ARRAY(TextStyle) styles;  // style:name -> properties
    StrList numbered_lists;   // list styles whose level 1 is a number
    StrMap props;
    StrList bookmarks;  // named in the paragraph being read
    double default_pt;
    PendingImages pending_images;
} OdtReader;

static TextStyle *odt_style(const OdtReader *r, StrView name) {
    for (size_t i = 0; i < r->styles.len; i++)
        if (sv_eq(sv_of(&r->styles.items[i].name), name)) return &r->styles.items[i];
    return NULL;
}

static void text_style_free(TextStyle *t) {
    str_free(&t->name);
    im_fmt_free(&t->f);
    str_free(&t->parent);
    str_free(&t->display);
}

static void odt_read_styles(OdtReader *r, const XmlNode *container) {
    if (!container) return;
    for (size_t i = 0; i < container->nchildren; i++) {
        const XmlNode *st = container->children[i];
        if (name_is(st, "text:list-style")) {
            const XmlNode *first = first_element(st);
            if (first && name_is(first, "text:list-level-style-number")) strlist_push(&r->numbered_lists, attr(st, "style:name"));
            continue;
        }
        if (name_is(st, "style:default-style") && sv_eq_cstr(attr(st, "style:family"), "paragraph")) {
            const double pt = atof(xml_attr_as_string(child(st, "style:text-properties"), xml_node_attribute(child(st, "style:text-properties"), "fo:font-size"), ""));
            if (pt > 0) r->default_pt = pt;
            continue;
        }
        if (!name_is(st, "style:style")) continue;
        TextStyle ts;
        memset(&ts, 0, sizeof ts);
        ts.parent = str_from(attr(st, "style:parent-style-name"));
        // Without a display name, the name is the display name with spaces
        // encoded (_20_) -- or, from some writers, as plain _.
        Str disp = str_from(attr(st, "style:display-name"));
        if (disp.len == 0) {
            str_set(&disp, attr(st, "style:name"));
            for (size_t at = sv_find(sv_of(&disp), SV("_20_"), 0); at != NPOS; at = sv_find(sv_of(&disp), SV("_20_"), 0)) {
                str_erase(&disp, at, 4);
                str_insert(&disp, at, SV(" "));
            }
            for (size_t k = 0; k < disp.len; k++)
                if (disp.ptr[k] == '_') disp.ptr[k] = ' ';
        }
        lower_of(sv_of(&disp), &ts.display);
        str_free(&disp);
        ts.outline = attr_int(st, "style:default-outline-level", 0);
        const XmlNode *tp = child(st, "style:text-properties");
        if (tp) {
            ts.f.b = sv_eq_cstr(attr(tp, "fo:font-weight"), "bold");
            ts.f.i = sv_eq_cstr(attr(tp, "fo:font-style"), "italic");
            const StrView ul = attr(tp, "style:text-underline-style");
            ts.f.u = ul.len > 0 && !sv_eq_cstr(ul, "none");
            const StrView lt = attr(tp, "style:text-line-through-style");
            ts.f.s = lt.len > 0 && !sv_eq_cstr(lt, "none");
            const char *pos_c = xml_attr_as_string(tp, xml_node_attribute(tp, "style:text-position"), "");
            const StrView pos = sv_from_cstr(pos_c);
            ts.f.sup = starts(pos, "super") || (pos.len > 0 && atof(pos_c) > 0);
            ts.f.sub = starts(pos, "sub") || (pos.len > 0 && atof(pos_c) < 0);
            const StrView bg = attr(tp, "fo:background-color");
            ts.f.mark = bg.len > 0 && !sv_eq_cstr(bg, "transparent");
            const StrView col = attr(tp, "fo:color");
            Str lcol = STR_INIT;
            lower_of(col, &lcol);
            if (col.len > 0 && !sv_eq_cstr(sv_of(&lcol), "#000000")) str_set(&ts.f.color, sv_of(&lcol));
            str_free(&lcol);
            Str fontraw = str_from(attr(tp, "style:font-name")), font = STR_INIT;
            str_push(&fontraw, ' ');
            str_append(&fontraw, attr(tp, "fo:font-family"));
            lower_of(sv_of(&fontraw), &font);
            if (sv_find(sv_of(&font), SV("mono"), 0) != NPOS || sv_find(sv_of(&font), SV("courier"), 0) != NPOS) {
                ts.f.mono = true;
            } else {
                StrView face = attr(tp, "fo:font-family");
                if (face.len == 0) face = attr(tp, "style:font-name");
                if (face.len >= 2 && (face.ptr[0] == '\'' || face.ptr[0] == '"')) face = sv_sub(face, 1, face.len - 2);
                str_set(&ts.f.font, face);
            }
            str_free(&fontraw);
            str_free(&font);
            const double pt = atof(xml_attr_as_string(tp, xml_node_attribute(tp, "fo:font-size"), ""));
            if (pt > 0 && fabs(pt - r->default_pt) > 0.01) {
                char buf[16];
                snprintf(buf, sizeof buf, "%g", pt);
                str_set(&ts.f.size, SV(buf));
            }
        }
        // mep's box headings ("Definition Box"): their bold and colour are
        // the heading's look, not the words'.
        size_t kind_count = 0;
        const MepmlBoxKind *kinds = mepml_box_kinds(&kind_count);
        for (size_t k = 0; k < kind_count; k++) {
            Str want = str_from_cstr(kinds[k].label), wl = STR_INIT;
            str_append_cstr(&want, " box");
            lower_of(sv_of(&want), &wl);
            if (sv_eq(sv_of(&ts.display), sv_of(&wl))) {
                im_fmt_free(&ts.f);
                im_fmt_init(&ts.f);
            }
            str_free(&want);
            str_free(&wl);
        }
        // mep's class styles ("MepClass_name"): the name is what comes back.
        const StrView own_name = attr(st, "style:name");
        if (starts(own_name, "MepClass_") && mepml_is_box_kind_name(sv_tail(own_name, 9))) {
            im_fmt_free(&ts.f);
            im_fmt_init(&ts.f);
            str_set(&ts.f.cls, sv_tail(own_name, 9));
        }
        // ... and the look a style sheet gave some text ("MepSheet_...").
        if (starts(own_name, "MepSheet")) {
            im_fmt_free(&ts.f);
            im_fmt_init(&ts.f);
            if (starts(own_name, "MepSheet_ins")) str_set(&ts.f.sheet_tag, SV("ins"));
            else if (starts(own_name, "MepSheet_del")) str_set(&ts.f.sheet_tag, SV("del"));
        }
        const XmlNode *pp = child(st, "style:paragraph-properties");
        if (pp) {
            const StrView al = attr(pp, "fo:text-align");
            ts.center = sv_eq_cstr(al, "center");
            ts.right = sv_eq_cstr(al, "end") || sv_eq_cstr(al, "right");
            ts.left = sv_eq_cstr(al, "start") || sv_eq_cstr(al, "left");
        }
        TextStyle *existing = odt_style(r, own_name);
        if (existing) {
            text_style_free(existing);
            *existing = ts;
            existing->name = str_from(own_name);
        } else {
            ts.name = str_from(own_name);
            array_push(&r->styles, ts);
        }
    }
}

static bool role_word(StrView d) {
    return starts(d, "heading") || sv_eq_cstr(d, "title") || sv_eq_cstr(d, "subtitle") || sv_eq_cstr(d, "author") || sv_eq_cstr(d, "date") ||
           sv_find(d, SV("preformatted"), 0) != NPOS || sv_find(d, SV("quotation"), 0) != NPOS || sv_find(d, SV("quote"), 0) != NPOS ||
           sv_eq_cstr(d, "caption") || starts(d, "contents") || sv_eq_cstr(d, "source text") || sv_eq_cstr(d, "code") ||
           sv_eq_cstr(d, "math display") || sv_eq_cstr(d, "bibliography") || sv_eq_cstr(d, "rule") || sv_eq_cstr(d, "horizontal line") ||
           sv_eq_cstr(d, "abstract") || sv_eq_cstr(d, "abstract title");
}

// The paragraph style's role, following parents.
static void odt_role(const OdtReader *r, StrView name0, Str *out) {
    Str name = str_from(name0);
    str_clear(out);
    for (int g = 0; g < 8 && name.len > 0; ++g) {
        const TextStyle *it = odt_style(r, sv_of(&name));
        if (it) str_set(out, sv_of(&it->display));
        else lower_of(sv_of(&name), out);
        if (role_word(sv_of(out)) || !it) {
            str_free(&name);
            return;
        }
        str_set(&name, sv_of(&it->parent));
    }
    str_clear(out);
    str_free(&name);
}

static void odt_apply(const OdtReader *r, ImFmt *f, StrView style) {
    const TextStyle *it = odt_style(r, style);
    if (!it) return;
    const ImFmt *s = &it->f;
    f->b = f->b || s->b;
    f->i = f->i || s->i;
    f->u = f->u || s->u;
    f->s = f->s || s->s;
    f->sup = f->sup || s->sup;
    f->sub = f->sub || s->sub;
    f->mark = f->mark || s->mark;
    f->mono = f->mono || s->mono;
    if (s->color.len > 0) str_set(&f->color, sv_of(&s->color));
    if (s->size.len > 0) str_set(&f->size, sv_of(&s->size));
    if (s->font.len > 0) str_set(&f->font, sv_of(&s->font));
    if (s->cls.len > 0) str_set(&f->cls, sv_of(&s->cls));
    if (s->sheet_tag.len > 0) str_set(&f->sheet_tag, sv_of(&s->sheet_tag));
}

static void math_all(const XmlNode *n, Str *text) {
    for (const XmlNode *k = xml_node_first_child(n); k; k = xml_node_next_sibling(k)) {
        if (xml_node_type(k) == XML_NODE_PCDATA) {
            str_append_cstr(text, xml_node_value(k));
        } else if (name_is(k, "text:s")) {
            int c = attr_int(k, "text:c", 1);
            if (c < 1) c = 1;
            for (int s = 0; s < c; s++) str_push(text, ' ');
        } else {
            math_all(k, text);
        }
    }
}

static void odt_runs(OdtReader *r, const XmlNode *parent, const ImFmt *f, ImSegs *segs) {
    if (!parent) return;
    for (size_t ci = 0; ci < parent->nchildren; ci++) {
        const XmlNode *c = parent->children[ci];
        if (c->type == XML_NODE_PCDATA) {
            // ODF collapses runs of whitespace to one space.
            ImSeg *sg = im_segs_push(segs);
            for (const char *p = xml_node_value(c); *p; ++p) {
                if (im_is_sp(*p)) {
                    if (sg->text.len == 0 || sg->text.ptr[sg->text.len - 1] != ' ') str_push(&sg->text, ' ');
                } else {
                    str_push(&sg->text, *p);
                }
            }
            im_fmt_copy(&sg->f, f);
            continue;
        }
        const TextStyle *styled = odt_style(r, attr(c, "text:style-name"));
        if (name_is(c, "text:span") && styled && sv_eq_cstr(sv_of(&styled->display), "math")) {
            ImSeg *m = im_segs_push(segs);
            m->kind = MEPML_IMPORT_MATH;
            math_all(c, &m->text);
        } else if (name_is(c, "text:span") && styled && sv_eq_cstr(sv_of(&styled->display), "source text")) {
            ImSeg *code = im_segs_push(segs);
            code->kind = MEPML_IMPORT_CODE;
            code->text = str_from(text_of(c));
        } else if (name_is(c, "text:span")) {
            ImFmt af;
            im_fmt_init(&af);
            im_fmt_copy(&af, f);
            odt_apply(r, &af, attr(c, "text:style-name"));
            odt_runs(r, c, &af, segs);
            im_fmt_free(&af);
        } else if (name_is(c, "text:bookmark") || name_is(c, "text:bookmark-start")) {
            strlist_push(&r->bookmarks, attr(c, "text:name"));
        } else if (name_is(c, "text:a") && starts(attr(c, "xlink:href"), "#ref_") &&
                   (sv_eq_cstr(attr(c, "office:title"), "\\cite") || sv_eq_cstr(attr(c, "office:title"), "\\citep"))) {
            ImSeg *cite = im_segs_push(segs);
            cite->kind = sv_eq_cstr(attr(c, "office:title"), "\\citep") ? MEPML_IMPORT_CITE_P : MEPML_IMPORT_CITE;
            cite->text = str_from(sv_tail(attr(c, "xlink:href"), 5));
        } else if (name_is(c, "text:a")) {
            ImFmt lf;
            im_fmt_init(&lf);
            im_fmt_copy(&lf, f);
            str_set(&lf.link, attr(c, "xlink:href"));
            odt_runs(r, c, &lf, segs);
            im_fmt_free(&lf);
        } else if (name_is(c, "text:s") || name_is(c, "text:tab")) {
            Str sp = STR_INIT;
            if (name_is(c, "text:tab")) {
                str_push(&sp, ' ');
            } else {
                int n = attr_int(c, "text:c", 1);
                if (n < 1) n = 1;
                for (int k = 0; k < n; k++) str_push(&sp, ' ');
            }
            ImSeg *sg = im_segs_push(segs);
            sg->text = sp;
            im_fmt_copy(&sg->f, f);
            sg->hard = true;
        } else if (name_is(c, "text:line-break")) {
            im_segs_push(segs)->kind = MEPML_IMPORT_BREAK;
        } else if (name_is(c, "text:note")) {
            ImSegs body = {NULL, 0, 0};
            const XmlNode *nb = child(c, "text:note-body");
            for (size_t j = 0; nb && j < nb->nchildren; j++) {
                ImSegs ps = {NULL, 0, 0};
                odt_runs(r, nb->children[j], &(ImFmt){0}, &ps);
                odf_spaces(&ps);
                if (body.len > 0 && ps.len > 0) push_space(&body);
                im_segs_append(&body, &ps);
                im_segs_free(&ps);
            }
            footnote_seg(&body, segs);
            im_segs_free(&body);
        } else if (name_is(c, "draw:frame") && child(c, "draw:object")) {
            // An embedded formula: its MathML, as TeX.
            Str obj = str_from(attr(child(c, "draw:object"), "xlink:href"));
            if (starts(sv_of(&obj), "./")) str_erase(&obj, 0, 2);
            if (obj.len > 0 && obj.ptr[obj.len - 1] != '/') str_push(&obj, '/');
            str_append_cstr(&obj, "content.xml");
            XmlDocument formula;
            xml_document_init(&formula);
            if (load_xml(&formula, r->bytes, str_cstr(&obj))) {
                const XmlNode *math = xml_node_child(formula.root, "math") ? xml_node_child(formula.root, "math") : xml_node_child(formula.root, "math:math");
                Str tex = office_mathml_to_tex(math);
                const StrView t = im_trim(sv_of(&tex));
                if (t.len > 0) {
                    ImSeg *m = im_segs_push(segs);
                    m->kind = sv_eq_cstr(attr(math, "display"), "block") ? MEPML_IMPORT_DISPLAY_MATH : MEPML_IMPORT_MATH;
                    m->text = str_from(t);
                }
                str_free(&tex);
            }
            xml_document_free(&formula);
            str_free(&obj);
        } else if (name_is(c, "draw:frame")) {
            const XmlNode *img = child(c, "draw:image");
            const StrView href = attr(img, "xlink:href");
            if (href.len > 0) {
                const size_t dot = sv_rfind_char(href, '.');
                Str data = STR_INIT, hz = str_from(href), path = STR_INIT;
                zip_entry(r->bytes, str_cstr(&hz), &data);
                // Not in the package: a linked picture, relative to the
                // package itself (so ../ is the document's directory).
                if (data.len > 0) {
                    Str ext = STR_INIT;
                    if (dot == NPOS) str_set(&ext, SV("png"));
                    else lower_of(sv_tail(href, dot + 1), &ext);
                    media_save(&r->media, sv_of(&data), sv_of(&ext), &path);
                    str_free(&ext);
                } else {
                    str_set(&path, starts(href, "../") ? sv_tail(href, 3) : href);
                }
                Str alt = str_from(text_of(child(c, "svg:desc")));
                if (alt.len == 0) str_set(&alt, text_of(child(c, "svg:title")));
                if (alt.len == 0 && sv_eq_cstr(attr(c, "loext:decorative"), "true")) str_set(&alt, SV(kDecorativeAlt));
                if (starts(attr(c, "draw:name"), "result")) str_insert(&alt, 0, SV(kResultAlt));
                PendingImage pi = {path, alt};
                array_push(&r->pending_images, pi);
                str_free(&data);
                str_free(&hz);
            }
        } else if (name_is(c, "text:soft-page-break") || name_is(c, "text:bookmark-end")) {
            continue;
        } else {
            odt_runs(r, c, f, segs);
        }
    }
}

static bool numbered_list(const OdtReader *r, StrView style) {
    for (size_t i = 0; i < r->numbered_lists.len; i++)
        if (sv_eq(sv_of(&r->numbered_lists.items[i]), style)) return true;
    return false;
}

static void odt_list(OdtReader *r, const XmlNode *list, int indent, bool ordered) {
    if (attr(list, "text:style-name").len > 0) ordered = numbered_list(r, attr(list, "text:style-name"));
    int n = 0;
    for (size_t i = 0; i < list->nchildren; i++) {
        const XmlNode *item = list->children[i];
        if (item->type != XML_NODE_ELEMENT || !name_is(item, "text:list-item")) continue;
        ++n;
        ImItem it;
        memset(&it, 0, sizeof it);
        it.indent = indent;
        it.ordered = ordered;
        it.number = n;
        it.checkbox = -1;
        ARRAY(const XmlNode *) nested = ARRAY_INIT;
        for (size_t j = 0; j < item->nchildren; j++) {
            const XmlNode *c = item->children[j];
            if (name_is(c, "text:list")) {
                array_push(&nested, c);
            } else if (name_is(c, "text:p") || name_is(c, "text:h")) {
                ImSegs p = {NULL, 0, 0};
                odt_runs(r, c, &(ImFmt){0}, &p);
                odf_spaces(&p);
                if (it.segs.len > 0 && p.len > 0) push_space(&it.segs);
                im_segs_append(&it.segs, &p);
                im_segs_free(&p);
            }
        }
        if (!plain_blank(&it.segs)) as_item(&r->as, &it);
        im_segs_free(&it.segs);
        for (size_t j = 0; j < nested.len; j++) odt_list(r, nested.items[j], indent + 2, ordered);
        array_free(&nested);
    }
}

typedef struct OdtTable {
    ImRows rows;
    ARRAY(MepmlImportAlignment) aligns;
    int header;
} OdtTable;

static void odt_rows_of(OdtReader *r, const XmlNode *n, bool head, OdtTable *t) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *row = n->children[i];
        if (name_is(row, "table:table-header-rows")) {
            odt_rows_of(r, row, true, t);
        } else if (name_is(row, "table:table-rows")) {
            odt_rows_of(r, row, head, t);
        } else if (name_is(row, "table:table-row")) {
            im_rows_push(&t->rows);
            size_t col = 0;
            for (size_t j = 0; j < row->nchildren; j++) {
                const XmlNode *cell = row->children[j];
                if (cell->type != XML_NODE_ELEMENT || !name_is(cell, "table:table-cell")) continue;
                ImSegs *segs = im_row_push(&t->rows.items[t->rows.len - 1]);
                for (size_t q = 0; q < cell->nchildren; q++) {
                    const XmlNode *p = cell->children[q];
                    ImSegs ps = {NULL, 0, 0};
                    ImFmt af;
                    im_fmt_init(&af);
                    odt_apply(r, &af, attr(p, "text:style-name"));
                    odt_runs(r, p, &af, &ps);
                    im_fmt_free(&af);
                    odf_spaces(&ps);
                    if (segs->len > 0 && ps.len > 0) push_space(segs);
                    im_segs_append(segs, &ps);
                    im_segs_free(&ps);
                    const TextStyle *st = odt_style(r, attr(p, "text:style-name"));
                    while (t->aligns.len <= col) array_push(&t->aligns, MEPML_IMPORT_ALIGN_DEFAULT);
                    if (st && st->center) t->aligns.items[col] = MEPML_IMPORT_ALIGN_CENTER;
                    if (st && st->right) t->aligns.items[col] = MEPML_IMPORT_ALIGN_RIGHT;
                    if (st && st->left) t->aligns.items[col] = MEPML_IMPORT_ALIGN_LEFT;
                }
                if (head)
                    for (size_t s = 0; s < segs->len; s++) segs->items[s].f.b = false;  // header rows are bold by their role
                ++col;
            }
            if (head) ++t->header;
        }
    }
}

static void odt_body(OdtReader *r, const XmlNode *body) {
    if (!body) return;
    for (size_t bi = 0; bi < body->nchildren; bi++) {
        const XmlNode *c = body->children[bi];
        if (name_is(c, "text:h") || name_is(c, "text:p")) {
            pending_clear(&r->pending_images);
            strlist_free(&r->bookmarks);
            const StrView style = attr(c, "text:style-name");
            Str rolestr = STR_INIT;
            odt_role(r, style, &rolestr);
            const StrView role = sv_of(&rolestr);
            const bool h = name_is(c, "text:h");
            int level = h ? attr_int(c, "text:outline-level", 1) : 0;
            MepmlOfficeParagraphKind kind = MEPML_OFFICE_BODY;
            if (sv_eq_cstr(role, "title")) kind = MEPML_OFFICE_TITLE;
            else if (sv_eq_cstr(role, "subtitle")) kind = MEPML_OFFICE_SUBTITLE;
            else if (sv_eq_cstr(role, "author")) kind = MEPML_OFFICE_AUTHOR;
            else if (sv_eq_cstr(role, "date")) kind = MEPML_OFFICE_DATE;
            else if (sv_eq_cstr(role, "contents heading")) kind = MEPML_OFFICE_TOC_HEADING;
            else if (sv_eq_cstr(role, "abstract title")) kind = MEPML_OFFICE_ABSTRACT_TITLE;
            else if (sv_eq_cstr(role, "abstract")) kind = MEPML_OFFICE_ABSTRACT;
            else if (starts(role, "contents")) kind = MEPML_OFFICE_TOC;
            else if (h || starts(role, "heading")) {
                kind = MEPML_OFFICE_HEADING;
                if (level == 0) {
                    const int lv = role.len >= 7 ? atoi(rolestr.ptr + 7) : 0;
                    level = lv > 1 ? lv : 1;
                }
            } else if (sv_find(role, SV("preformatted"), 0) != NPOS || sv_eq_cstr(role, "source text") || sv_eq_cstr(role, "code")) kind = MEPML_OFFICE_CODE;
            else if (sv_find(role, SV("quot"), 0) != NPOS) kind = MEPML_OFFICE_QUOTE;
            else if (sv_eq_cstr(role, "caption")) kind = MEPML_OFFICE_CAPTION;
            else if (sv_eq_cstr(role, "math display")) kind = MEPML_OFFICE_MATH_DISPLAY;
            else if (sv_eq_cstr(role, "bibliography")) kind = MEPML_OFFICE_BIBLIOGRAPHY;
            else if (sv_eq_cstr(role, "rule") || sv_eq_cstr(role, "horizontal line")) kind = MEPML_OFFICE_RULE;
            // A role's own look is the role's, not the text's.
            ImFmt base;
            im_fmt_init(&base);
            if (kind == MEPML_OFFICE_BODY) odt_apply(r, &base, style);
            ImSegs segs = {NULL, 0, 0};
            odt_runs(r, c, &base, &segs);
            im_fmt_free(&base);
            odf_spaces(&segs);
            if (!marks(&r->bookmarks, &r->props, &r->as)) {
                const bool gray = all_gray(&segs);
                if (kind == MEPML_OFFICE_CAPTION && name_is(next_element(c), "table:table")) as_hold_caption(&r->as, &segs);
                else as_para(&r->as, kind, level, &segs, gray);
                flush_images(&r->as, &r->pending_images);
            }
            im_segs_free(&segs);
            str_free(&rolestr);
        } else if (name_is(c, "text:list")) {
            mepml_office_flush_code(&r->as.assembly, &r->as.out);
            odt_list(r, c, 0, false);
        } else if (name_is(c, "table:table")) {
            OdtTable t;
            memset(&t, 0, sizeof t);
            odt_rows_of(r, c, false, &t);
            im_table(&r->as.out, &t.rows, t.header, t.aligns.items, t.aligns.len, &r->as.assembly, text_of(child(c, "table:desc")));
            im_rows_free(&t.rows);
            array_free(&t.aligns);
        } else if (name_is(c, "text:section") || name_is(c, "text:index-body")) {
            odt_body(r, c);
        } else if (name_is(c, "text:table-of-content")) {
            mepml_office_flush_code(&r->as.assembly, &r->as.out);
            mepml_office_flush_list(&r->as.assembly, &r->as.out);
            mepml_import_add_block(&r->as.out, SV("\\toc"), MEPML_IMPORT_BLOCK_OTHER);
        }
    }
}

static bool odt_read(OdtReader *r, Str *out, Str *error) {
    XmlDocument content, styles_doc, meta;
    xml_document_init(&content);
    xml_document_init(&styles_doc);
    xml_document_init(&meta);
    bool ok = true;
    if (!load_xml(&content, r->bytes, "content.xml")) {
        if (error) str_set(error, SV("not an .odt (no readable content.xml)"));
        ok = false;
        goto done;
    }
    if (load_xml(&styles_doc, r->bytes, "styles.xml")) odt_read_styles(r, child(xml_node_child(styles_doc.root, "office:document-styles"), "office:styles"));
    const XmlNode *root = xml_node_child(content.root, "office:document-content");
    odt_read_styles(r, child(root, "office:automatic-styles"));
    const bool have_meta = load_xml(&meta, r->bytes, "meta.xml");
    const XmlNode *m = child(xml_node_child(meta.root, "office:document-meta"), "office:meta");
    if (have_meta) {
        for (size_t i = 0; m && i < m->nchildren; i++) {
            const XmlNode *u = m->children[i];
            if (u->type != XML_NODE_ELEMENT || !name_is(u, "meta:user-defined")) continue;
            mepml_office_props_set(&r->props, attr(u, "meta:name"), text_of(u));
        }
    }
    odt_body(r, child(child(root, "office:body"), "office:text"));
    if (have_meta) {
        const StrView title = im_trim(text_of(child(m, "dc:title")));
        const bool has = mepml_import_has_metadata(&r->as.out, SV("//? Title:"), false);
        if (!has && title.len > 0) {
            Str line = str_from_cstr("//? Title: ");
            str_append(&line, title);
            mepml_import_add_metadata(&r->as.out, sv_of(&line), true);
            str_free(&line);
        }
    }
    mepml_office_props_apply(&r->props, &r->as.out, &r->as.assembly.citations);
    mepml_office_finish(&r->as.assembly, &r->as.out);
    mepml_import_assemble(&r->as.out, out);
done:
    xml_document_free(&content);
    xml_document_free(&styles_doc);
    xml_document_free(&meta);
    return ok;
}

static void odt_free(OdtReader *r) {
    for (size_t i = 0; i < r->styles.len; i++) text_style_free(&r->styles.items[i]);
    array_free(&r->styles);
    strlist_free(&r->numbered_lists);
    mepml_office_props_free(&r->props);
    strlist_free(&r->bookmarks);
    pending_clear(&r->pending_images);
    array_free(&r->pending_images);
    mepml_office_assembly_free(&r->as.assembly);
    mepml_import_output_free(&r->as.out);
}

bool mepml_read_office_package(StrView bytes, bool odt, StrView media_dir, StrView media_rel, Str *out, Str *error) {
    bool ok;
    if (odt) {
        OdtReader r;
        memset(&r, 0, sizeof r);
        r.bytes = bytes;
        r.media.dir = str_from(media_dir);
        r.media.rel = str_from(media_rel);
        r.default_pt = 12.0;
        mepml_office_props_init(&r.props);
        ok = odt_read(&r, out, error);
        odt_free(&r);
        str_free(&r.media.dir);
        str_free(&r.media.rel);
    } else {
        DocxReader r;
        memset(&r, 0, sizeof r);
        r.bytes = bytes;
        r.media.dir = str_from(media_dir);
        r.media.rel = str_from(media_rel);
        r.default_sz = 22;
        mepml_office_props_init(&r.props);
        ok = docx_read(&r, out, error);
        docx_free(&r);
        str_free(&r.media.dir);
        str_free(&r.media.rel);
    }
    return ok;
}

// ===========================================================================
// The office-document model (office_doc.h): the fallback
// ===========================================================================

static void office_segs_of(const OfficePara *p, ImSegs *segs) {
    const StrView text = sv_of(&p->text);
    int at = 0;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *sp = &p->spans.items[i];
        if (sp->start > at) im_segs_push_text(segs, sub(text, (size_t)at, (size_t)(sp->start - at)), NULL);
        if (sp->end <= sp->start) continue;
        ImSeg *s = im_segs_push(segs);
        s->text = str_from(sub(text, (size_t)sp->start, (size_t)(sp->end - sp->start)));
        const DocFormat *f = &sp->fmt;
        if (f->math) {
            s->kind = MEPML_IMPORT_MATH;
        } else {
            s->f.b = f->bold;
            s->f.i = f->italic;
            s->f.u = f->underline;
            s->f.s = f->strike;
            s->f.sup = f->superscript;
            s->f.sub = f->subscript;
            s->f.mono = f->font_family == DOC_FONT_MONO;
            s->f.mark = f->has_highlight;
            if (f->has_color && (f->color_r | f->color_g | f->color_b) != 0) {
                char buf[8];
                snprintf(buf, sizeof buf, "#%02x%02x%02x", f->color_r, f->color_g, f->color_b);
                str_set(&s->f.color, SV(buf));
            }
            if (f->font_size_pt > 0.0f && (f->font_size_pt < 10.5f || f->font_size_pt > 12.5f)) {
                char buf[16];
                snprintf(buf, sizeof buf, "%g", (double)f->font_size_pt);
                str_set(&s->f.size, SV(buf));
            }
        }
        at = sp->end;
    }
    if ((int)text.len > at) im_segs_push_text(segs, sub(text, (size_t)at, text.len - (size_t)at), NULL);
    for (size_t i = 0; i < segs->len; i++)
        for (size_t k = 0; k < segs->items[i].text.len; k++)
            if (segs->items[i].text.ptr[k] == '\t') segs->items[i].text.ptr[k] = ' ';
}

static void flush_model_list(MepmlImportOutput *out, ImItems *list) {
    if (list->len > 0) im_list(out, list);
    im_items_free(list);
    memset(list, 0, sizeof *list);
}

bool mepml_from_office(StrView bytes, bool odt, StrView media_dir, StrView media_rel, Str *out, Str *error) {
    OfficeDocument od;
    office_doc_init(&od);
    Str err = STR_INIT;
    const bool loaded = odt ? office_load_odt((const unsigned char *)bytes.ptr, bytes.len, &od, &err)
                            : office_load_docx((const unsigned char *)bytes.ptr, bytes.len, &od, &err);
    if (!loaded) {
        if (error) str_set(error, sv_of(&err));
        str_free(&err);
        office_doc_free(&od);
        return false;
    }
    str_free(&err);
    MepmlImportOutput o;
    memset(&o, 0, sizeof o);
    ImItems list = {NULL, 0, 0};
    int image_n = 0;
    for (size_t pi = 0; pi < od.paragraphs.len; pi++) {
        const OfficePara *p = &od.paragraphs.items[pi];
        ImSegs segs = {NULL, 0, 0};
        office_segs_of(p, &segs);
        const bool blank = im_trim(sv_of(&p->text)).len == 0;
        if (p->list_kind != DOC_LIST_NONE && !blank) {
            const size_t n = list.len;
            ImItem *it = im_items_push(&list);
            it->ordered = p->list_kind == DOC_LIST_NUMBERED;
            it->number = (int)n + 1;
            im_segs_append(&list.items[list.len - 1].segs, &segs);
        } else {
            flush_model_list(&o, &list);
            if (p->heading_level > 0) im_heading(&o, p->heading_level, &segs);
            else if (!blank) im_paragraph(&o, &segs);
        }
        if (p->table_ref >= 0 && p->table_ref < (int)od.tables.len) {
            flush_model_list(&o, &list);
            const OfficeTable *t = &od.tables.items[p->table_ref];
            ImRows rows = {NULL, 0, 0};
            for (int rr = 0; rr < t->rows; ++rr) {
                ImRow *row = im_rows_push(&rows);
                for (int cc = 0; cc < t->cols; ++cc) im_segs_push_text(im_row_push(row), sv_of(office_table_cell(t, rr, cc)), NULL);
            }
            im_table(&o, &rows, t->rows > 1 ? 1 : 0, NULL, 0, NULL, sv_make(NULL, 0));
            im_rows_free(&rows);
        }
        if (p->image_ref >= 0 && p->image_ref < (int)od.images.len) {
            flush_model_list(&o, &list);
            const OfficeImage *img = &od.images.items[p->image_ref];
            const char *ext = office_sniff_image_ext(sv_of(&img->bytes));
            if (!ext || !*ext) ext = "png";
            Str name = str_printf("image%d.%s", ++image_n, ext);
            Str dir = str_from(media_dir);
            fs_mkdir_p(str_cstr(&dir));
            Str file = str_from(media_dir);
            str_push(&file, '/');
            str_append(&file, sv_of(&name));
            FILE *fp = fopen(str_cstr(&file), "wb");
            if (fp) {
                if (img->bytes.len > 0) fwrite(img->bytes.ptr, 1, img->bytes.len, fp);
                fclose(fp);
            }
            Str rel = str_from(media_rel);
            str_push(&rel, '/');
            str_append(&rel, sv_of(&name));
            mepml_import_figure(&o, sv_of(&rel), SV(""), false, false);
            str_free(&rel);
            str_free(&file);
            str_free(&dir);
            str_free(&name);
        }
        im_segs_free(&segs);
    }
    flush_model_list(&o, &list);
    if (out) mepml_import_assemble(&o, out);
    mepml_import_output_free(&o);
    office_doc_free(&od);
    return true;
}
