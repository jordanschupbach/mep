#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "image_doc.h"
#include "office_doc.h"

// RTF for the office editor: a .rtf opens as a laid-out page like a .docx
// or .odt (office_load_rtf -> OfficeDocument) and `:w` writes it back as
// RTF (office_save_rtf). RTF is a text format with no container, so unlike
// the DOCX/ODT savers nothing of the original file is copied through: the
// document is written fresh from the model, which is also why a save loses
// what the model has no field for (headers and footers, footnotes, page
// setup) -- the same v1 scope the DOCX/ODT paths document.
//
// Reading follows the RTF spec's reader model: a stack of group states, a
// current destination (plain text, a table definition, a picture ...),
// control words with an optional numeric parameter, `\'hh` as cp1252 and
// `\uN` as Unicode with `\uc` skip characters after it. mepml's own RTF
// importer (src/mepml_import.cpp) reads the same constructs into a mepml
// document; this one reads them into the editor's flat paragraph/span
// model, so it is deliberately a small reader of its own rather than a
// detour through mepml and back.

// --- Reading ---------------------------------------------------------------

static void push_utf8(Str *o, unsigned cp) {
    if (cp < 0x80) {
        str_push(o, (char)cp);
    } else if (cp < 0x800) {
        str_push(o, (char)(0xC0 | (cp >> 6)));
        str_push(o, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(o, (char)(0xE0 | (cp >> 12)));
        str_push(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(o, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(o, (char)(0xF0 | (cp >> 18)));
        str_push(o, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(o, (char)(0x80 | (cp & 0x3F)));
    }
}

static unsigned cp1252_of(unsigned char c) {
    static const unsigned kHigh[32] = {0x20AC, 0x81,   0x201A, 0x192,  0x201E, 0x2026, 0x2020, 0x2021, 0x2C6,  0x2030, 0x160,
                                       0x2039, 0x152,  0x8D,   0x17D,  0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                       0x2013, 0x2014, 0x2DC,  0x2122, 0x161,  0x203A, 0x153,  0x9D,   0x17E,  0x178};
    return c >= 0x80 && c < 0xA0 ? kHigh[c - 0x80] : c;
}

static StrView trim_sv(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && isspace((unsigned char)s.ptr[a])) ++a;
    while (b > a && isspace((unsigned char)s.ptr[b - 1])) --b;
    return sv_sub(s, a, b - a);
}

static bool contains(StrView s, const char *needle) { return sv_find(s, sv_from_cstr(needle), 0) != SV_NPOS; }
static int min_int(int a, int b) { return b < a ? b : a; }
static int max_int(int a, int b) { return a < b ? b : a; }

typedef struct RtfColor {
    bool is_auto;
    unsigned char r, g, b;
} RtfColor;

static const RtfColor kAutoColor = {true, 0, 0, 0};

typedef enum RtfDest { DEST_NORMAL, DEST_SKIP, DEST_FONTTBL, DEST_COLORTBL, DEST_STYLESHEET, DEST_LISTTEXT, DEST_PICT, DEST_FLDINST } RtfDest;

// What a group's state carries: the character format and the
// destination. Paragraph properties are not part of it -- RTF resets
// them with \pard, not at a group's end.
typedef struct RtfState {
    bool b, i, ul, strike, super, sub;
    int font, fs, cf, highlight;
    RtfDest dest;
} RtfState;

static RtfState default_state(void) {
    RtfState s;
    memset(&s, 0, sizeof s);
    s.fs = 24;
    s.dest = DEST_NORMAL;
    return s;
}

// An int -> string table (\fN -> font name, \sN -> style name); setting a
// key again replaces its value.
typedef struct IntName {
    int key;
    Str name;
} IntName;
typedef ARRAY(IntName) IntNameList;

static const Str *names_find(const IntNameList *l, int key) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i].key == key) return &l->items[i].name;
    return NULL;
}
static void names_set(IntNameList *l, int key, StrView name) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i].key == key) {
            str_set(&l->items[i].name, name);
            return;
        }
    IntName e = {key, str_from(name)};
    array_push(l, e);
}
static void names_free(IntNameList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].name);
    array_free(l);
}

typedef ARRAY(RtfState) StateStack;
typedef ARRAY(RtfColor) ColorList;
typedef ARRAY(StrList) RowList;

typedef struct RtfReader {
    StateStack stack;
    RtfState st;
    int deff;
    int default_fs;  // the Normal style's \fs, else RTF's own default
    IntNameList fonts;
    ColorList colors;
    IntNameList styles;  // \sN -> lower-case name
    int uc;

    OfficeDocument *out;

    // The paragraph being built.
    OfficePara cur;
    bool cur_has_text;  // any text, tab or break added since \pard/\par
    int style, outline;
    bool in_list, intbl;
    Str list_text;
    // A table being built: plain cell text, as OfficeTable holds it.
    RowList rows;
    StrList row;
    // Destination text.
    Str dest_text, pict_hex, pict_ext;
    int font_cur, style_cur;
    RtfColor color_cur;
    bool color_seen;
} RtfReader;

static void reader_init(RtfReader *r, OfficeDocument *out) {
    memset(r, 0, sizeof *r);
    r->st = default_state();
    r->default_fs = 24;
    r->uc = 1;
    r->out = out;
    office_para_init(&r->cur);
    r->outline = -1;
    r->color_cur = kAutoColor;
}

static void reader_free(RtfReader *r) {
    array_free(&r->stack);
    names_free(&r->fonts);
    array_free(&r->colors);
    names_free(&r->styles);
    office_para_free(&r->cur);
    str_free(&r->list_text);
    for (size_t i = 0; i < r->rows.len; i++) strlist_free(&r->rows.items[i]);
    array_free(&r->rows);
    strlist_free(&r->row);
    str_free(&r->dest_text);
    str_free(&r->pict_hex);
    str_free(&r->pict_ext);
}

static void current_format(const RtfReader *r, DocFormat *f) {
    const RtfState *st = &r->st;
    doc_format_init(f);
    f->bold = st->b;
    f->italic = st->i;
    f->underline = st->ul;
    f->strike = st->strike;
    f->superscript = st->super;
    f->subscript = st->sub;
    // The document's default font (\deff) is the model's default look,
    // whatever its name: a file set in Times throughout reads as body
    // text, and only a run in another face is marked.
    const Str *font = names_find(&r->fonts, st->font);
    if (font && st->font != r->deff) {
        Str lower = str_from(str_view(font));
        str_ascii_lower(&lower);
        const StrView fl = str_view(&lower);
        if (contains(fl, "courier") || contains(fl, "mono") || contains(fl, "consolas") || contains(fl, "menlo"))
            f->font_family = DOC_FONT_MONO;
        else if (contains(fl, "times") || contains(fl, "serif") || contains(fl, "georgia") || contains(fl, "garamond") ||
                 contains(fl, "cambria") || contains(fl, "book") || contains(fl, "palatino"))
            f->font_family = DOC_FONT_SERIF;
        str_free(&lower);
    }
    if (st->fs > 0 && st->fs != r->default_fs) f->font_size_pt = (float)st->fs / 2.0f;
    if (st->cf > 0 && st->cf < (int)r->colors.len && !r->colors.items[st->cf].is_auto) {
        const RtfColor *c = &r->colors.items[st->cf];
        f->has_color = true;
        f->color_r = c->r;
        f->color_g = c->g;
        f->color_b = c->b;
    }
    if (st->highlight > 0 && st->highlight < (int)r->colors.len && !r->colors.items[st->highlight].is_auto) {
        const RtfColor *c = &r->colors.items[st->highlight];
        f->has_highlight = true;
        f->highlight_r = c->r;
        f->highlight_g = c->g;
        f->highlight_b = c->b;
    }
}

static bool format_is_default(const DocFormat *f) {
    DocFormat d;
    doc_format_init(&d);
    return doc_format_eq(f, &d);
}

static void add_text(RtfReader *r, StrView t) {
    if (t.len == 0) return;
    switch (r->st.dest) {
        case DEST_NORMAL: {
            DocFormat f;
            current_format(r, &f);
            const int start = (int)r->cur.text.len;
            str_append(&r->cur.text, t);
            r->cur_has_text = true;
            const int end = (int)r->cur.text.len;
            if (format_is_default(&f)) return;
            DocSpanList *spans = &r->cur.spans;
            if (spans->len && array_last(spans).end == start && doc_format_eq(&array_last(spans).fmt, &f)) {
                array_last(spans).end = end;
            } else {
                DocSpan s;
                s.start = start;
                s.end = end;
                s.fmt = f;
                array_push(spans, s);
            }
            break;
        }
        case DEST_LISTTEXT: str_append(&r->list_text, t); break;
        case DEST_PICT: str_append(&r->pict_hex, t); break;
        case DEST_FONTTBL:
        case DEST_STYLESHEET: str_append(&r->dest_text, t); break;
        case DEST_COLORTBL:
        case DEST_FLDINST:
        case DEST_SKIP: break;
    }
}

static void add_text_cstr(RtfReader *r, const char *t) { add_text(r, sv_from_cstr(t)); }

// The paragraph's kind from its style and outline level, as the DOCX
// loader reads w:pStyle "HeadingN" and the ODT loader text:h.
static int heading_level(const RtfReader *r) {
    const Str *name = names_find(&r->styles, r->style);
    const StrView n = name ? str_view(name) : SV_LIT("");
    if (sv_starts_with(n, SV_LIT("heading "))) return max_int(1, min_int(6, atoi(n.ptr + 8)));
    if (sv_eq_cstr(n, "title")) return 1;
    if (r->outline >= 0 && r->outline < 6) return r->outline + 1;
    return 0;
}

static void push_anchor(OfficeDocument *out, int table_ref) {
    OfficePara anchor;
    office_para_init(&anchor);
    anchor.table_ref = table_ref;
    array_push(&out->paragraphs, anchor);
}

static void flush_table(RtfReader *r) {
    if (r->row.len) {
        array_push(&r->rows, r->row);
        r->row = (StrList)STRLIST_INIT;
    }
    if (r->rows.len == 0) return;
    OfficeTable t;
    t.rows = (int)r->rows.len;
    t.cols = 0;
    for (size_t i = 0; i < r->rows.len; i++) t.cols = max_int(t.cols, (int)r->rows.items[i].len);
    if (t.cols == 0) {
        for (size_t i = 0; i < r->rows.len; i++) strlist_free(&r->rows.items[i]);
        r->rows.len = 0;
        return;
    }
    t.cells = (StrList)STRLIST_INIT;
    for (size_t i = 0; i < (size_t)t.rows * (size_t)t.cols; i++) strlist_push(&t.cells, SV_LIT(""));
    for (int row = 0; row < t.rows; ++row) {
        const StrList *src = &r->rows.items[row];
        for (int c = 0; c < (int)src->len; ++c) str_set(office_table_cell(&t, row, c), str_view(&src->items[c]));
    }
    for (size_t i = 0; i < r->rows.len; i++) strlist_free(&r->rows.items[i]);
    r->rows.len = 0;
    array_push(&r->out->tables, t);
    // Anchored on a paragraph of its own, as the DOCX loader anchors
    // a w:tbl.
    push_anchor(r->out, (int)r->out->tables.len - 1);
}

static void end_para(RtfReader *r) {
    if (r->intbl) {
        // A cell's paragraphs are joined by \cell: its text is one line.
        if (r->cur.text.len && r->cur.text.ptr[r->cur.text.len - 1] != ' ') str_push(&r->cur.text, ' ');
        return;
    }
    flush_table(r);
    OfficePara p = r->cur;
    office_para_init(&r->cur);
    r->cur_has_text = false;
    const StrView lt = trim_sv(str_view(&r->list_text));
    const bool has_marker = lt.len > 0;
    const bool numbered = has_marker && isdigit((unsigned char)lt.ptr[0]);
    str_clear(&r->list_text);
    p.heading_level = heading_level(r);
    if (has_marker || r->in_list) p.list_kind = numbered ? DOC_LIST_NUMBERED : DOC_LIST_BULLET;
    if (p.heading_level > 0) {
        // A heading's bold and size are the heading's own, not the
        // text's: a look every run shares is the style's.
        bool all_bold = p.spans.len > 0, same_size = p.spans.len > 0;
        int covered = 0;
        for (size_t i = 0; i < p.spans.len; i++) {
            const DocSpan *s = &p.spans.items[i];
            all_bold = all_bold && s->fmt.bold;
            same_size = same_size && s->fmt.font_size_pt == p.spans.items[0].fmt.font_size_pt;
            covered += s->end - s->start;
        }
        if (covered == (int)p.text.len) {
            for (size_t i = 0; i < p.spans.len; i++) {
                DocSpan *s = &p.spans.items[i];
                if (all_bold) s->fmt.bold = false;
                if (same_size) s->fmt.font_size_pt = 0.0f;
            }
            size_t kept = 0;
            for (size_t i = 0; i < p.spans.len; i++)
                if (!format_is_default(&p.spans.items[i].fmt)) p.spans.items[kept++] = p.spans.items[i];
            p.spans.len = kept;
        }
    }
    array_push(&r->out->paragraphs, p);
}

static void end_pict(RtfReader *r) {
    Str bytes = STR_INIT;
    int hi = -1;
    for (size_t k = 0; k < r->pict_hex.len; k++) {
        const char ch = r->pict_hex.ptr[k];
        int v = -1;
        if (ch >= '0' && ch <= '9') v = ch - '0';
        else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
        if (v < 0) continue;
        if (hi < 0) {
            hi = v;
        } else {
            str_push(&bytes, (char)(hi * 16 + v));
            hi = -1;
        }
    }
    str_clear(&r->pict_hex);
    str_clear(&r->pict_ext);
    ImageData probe;
    image_data_init(&probe);
    // (A picture in a cell has nowhere to go: cells are text.)
    if (bytes.len == 0 || r->intbl || !image_data_load(&probe, (const unsigned char *)bytes.ptr, bytes.len)) {
        image_data_free(&probe);
        str_free(&bytes);
        return;
    }
    OfficeImage img;
    img.bytes = bytes;
    img.natural_w = probe.width;
    img.natural_h = probe.height;
    image_data_free(&probe);
    array_push(&r->out->images, img);
    const int ref = (int)r->out->images.len - 1;
    // On the paragraph it sits in; a paragraph with a picture already
    // ends there, and the next one carries this picture.
    if (r->cur.image_ref >= 0) end_para(r);
    r->cur.image_ref = ref;
}

static void reset_cur(RtfReader *r) {
    office_para_free(&r->cur);
    office_para_init(&r->cur);
    r->cur_has_text = false;
}

static bool w_is(const char *w, const char *s) { return strcmp(w, s) == 0; }

static void control_word(RtfReader *r, const char *w, bool has_param, int param) {
    RtfState *st = &r->st;
    const bool on = !has_param || param != 0;
    if (st->dest == DEST_PICT) {
        if (w_is(w, "pngblip")) str_set(&r->pict_ext, SV_LIT("png"));
        else if (w_is(w, "jpegblip")) str_set(&r->pict_ext, SV_LIT("jpg"));
        else if (w_is(w, "bin")) st->dest = DEST_SKIP;  // binary picture data: not read
        return;
    }
    if (w_is(w, "par")) {
        if (st->dest == DEST_NORMAL) end_para(r);
    } else if (w_is(w, "line")) {
        if (st->dest == DEST_NORMAL) {
            str_push(&r->cur.text, '\n');
            r->cur_has_text = true;
        }
    } else if (w_is(w, "tab")) {
        if (st->dest == DEST_NORMAL) {
            str_push(&r->cur.text, '\t');
            r->cur_has_text = true;
        }
    } else if (w_is(w, "page") || w_is(w, "sect")) {
        if (st->dest == DEST_NORMAL) end_para(r);
    } else if (w_is(w, "cell")) {
        if (st->dest != DEST_NORMAL) return;
        strlist_push(&r->row, str_view(&r->cur.text));
        reset_cur(r);
    } else if (w_is(w, "row")) {
        if (st->dest != DEST_NORMAL) return;
        array_push(&r->rows, r->row);
        r->row = (StrList)STRLIST_INIT;
        reset_cur(r);
    } else if (w_is(w, "intbl") || w_is(w, "trowd")) {
        r->intbl = true;
    } else if (w_is(w, "pard")) {
        if (st->dest == DEST_NORMAL) {
            r->intbl = false;
            r->outline = -1;
            r->style = 0;
            r->in_list = false;
            r->cur.align = DOC_ALIGN_LEFT;
        }
    } else if (w_is(w, "plain")) {
        const RtfDest d = st->dest;
        *st = default_state();
        st->dest = d;
        st->font = r->deff;
        st->fs = r->default_fs;
    } else if (w_is(w, "b")) st->b = on;
    else if (w_is(w, "i")) st->i = on;
    else if (w_is(w, "ul") || w_is(w, "uld") || w_is(w, "ulw") || w_is(w, "uldb") || w_is(w, "ulth")) st->ul = on;
    else if (w_is(w, "ulnone")) st->ul = false;
    else if (w_is(w, "strike") || w_is(w, "striked")) st->strike = on;
    else if (w_is(w, "super")) {
        st->super = on;
        st->sub = false;
    } else if (w_is(w, "sub")) {
        st->sub = on;
        st->super = false;
    } else if (w_is(w, "nosupersub")) st->super = st->sub = false;
    else if (w_is(w, "fs")) {
        if (st->dest == DEST_STYLESHEET) {
            if (r->style_cur == 0) r->default_fs = param;
        } else {
            st->fs = param;
        }
    } else if (w_is(w, "cf")) st->cf = param;
    else if (w_is(w, "highlight") || w_is(w, "cb")) st->highlight = param;
    else if (w_is(w, "f")) {
        if (st->dest == DEST_FONTTBL) r->font_cur = param;
        else st->font = param;
    } else if (w_is(w, "deff")) {
        r->deff = param;
        st->font = param;
    } else if (w_is(w, "s")) {
        if (st->dest == DEST_STYLESHEET) r->style_cur = param;
        else if (st->dest == DEST_NORMAL) r->style = param;
    } else if (w_is(w, "outlinelevel")) {
        if (st->dest == DEST_NORMAL) r->outline = param;
    } else if (w_is(w, "ls")) {
        if (st->dest == DEST_NORMAL) r->in_list = true;
    } else if (w_is(w, "ql")) r->cur.align = DOC_ALIGN_LEFT;
    else if (w_is(w, "qc")) r->cur.align = DOC_ALIGN_CENTER;
    else if (w_is(w, "qr")) r->cur.align = DOC_ALIGN_RIGHT;
    else if (w_is(w, "qj")) r->cur.align = DOC_ALIGN_JUSTIFY;
    else if (w_is(w, "uc")) r->uc = param;
    else if (w_is(w, "red") || w_is(w, "green") || w_is(w, "blue")) {
        if (st->dest == DEST_COLORTBL) {
            r->color_cur.is_auto = false;
            r->color_seen = true;
            unsigned char *ch = w_is(w, "red") ? &r->color_cur.r : w_is(w, "green") ? &r->color_cur.g : &r->color_cur.b;
            *ch = (unsigned char)(param & 255);
        }
    } else if (w_is(w, "fonttbl")) st->dest = DEST_FONTTBL;
    else if (w_is(w, "colortbl")) st->dest = DEST_COLORTBL;
    else if (w_is(w, "stylesheet")) st->dest = DEST_STYLESHEET;
    else if (w_is(w, "info") || w_is(w, "footnote") || w_is(w, "header") || w_is(w, "footer") || w_is(w, "headerl") ||
             w_is(w, "headerr") || w_is(w, "footerl") || w_is(w, "footerr") || w_is(w, "object") || w_is(w, "themedata") ||
             w_is(w, "colorschememapping") || w_is(w, "latentstyles") || w_is(w, "datastore") || w_is(w, "xmlnstbl") ||
             w_is(w, "listtable") || w_is(w, "listoverridetable") || w_is(w, "rsidtbl") || w_is(w, "generator") ||
             w_is(w, "pgdsctbl") || w_is(w, "nonshppict") || w_is(w, "pn") || w_is(w, "pnseclvl") || w_is(w, "userprops") ||
             w_is(w, "bkmkstart") || w_is(w, "bkmkend") || w_is(w, "picprop") || w_is(w, "xe") || w_is(w, "tc") ||
             w_is(w, "atnid") || w_is(w, "annotation")) {
        st->dest = DEST_SKIP;
    } else if (w_is(w, "fldinst")) st->dest = DEST_FLDINST;
    else if (w_is(w, "fldrslt")) st->dest = DEST_NORMAL;
    else if (w_is(w, "listtext") || w_is(w, "pntext")) {
        st->dest = DEST_LISTTEXT;
        str_clear(&r->list_text);
    } else if (w_is(w, "pict")) {
        st->dest = DEST_PICT;
        str_clear(&r->pict_hex);
    } else if (w_is(w, "emdash")) add_text_cstr(r, "\xe2\x80\x94");
    else if (w_is(w, "endash")) add_text_cstr(r, "\xe2\x80\x93");
    else if (w_is(w, "bullet")) add_text_cstr(r, "\xe2\x80\xa2");
    else if (w_is(w, "lquote")) add_text_cstr(r, "\xe2\x80\x98");
    else if (w_is(w, "rquote")) add_text_cstr(r, "\xe2\x80\x99");
    else if (w_is(w, "ldblquote")) add_text_cstr(r, "\xe2\x80\x9c");
    else if (w_is(w, "rdblquote")) add_text_cstr(r, "\xe2\x80\x9d");
    else if (w_is(w, "enspace") || w_is(w, "emspace") || w_is(w, "qmspace")) add_text_cstr(r, " ");
}

static void end_group(RtfReader *r, RtfDest ending, const RtfState *parent) {
    StrView name = trim_sv(str_view(&r->dest_text));
    switch (ending) {
        case DEST_FONTTBL:
            if (name.len) {
                if (name.ptr[name.len - 1] == ';') name.len--;
                Str font = str_from(trim_sv(name));
                names_set(&r->fonts, r->font_cur, str_view(&font));
                str_free(&font);
                str_clear(&r->dest_text);
            }
            break;
        case DEST_STYLESHEET:
            if (name.len && parent->dest == DEST_STYLESHEET) {
                if (name.ptr[name.len - 1] == ';') name.len--;
                Str lower = str_from(trim_sv(name));
                str_ascii_lower(&lower);
                names_set(&r->styles, r->style_cur, str_view(&lower));
                str_free(&lower);
                str_clear(&r->dest_text);
            }
            break;
        case DEST_PICT:
            if (parent->dest != DEST_PICT) end_pict(r);
            break;
        case DEST_COLORTBL:
            // A table that ends without its last `;`.
            if (parent->dest != DEST_COLORTBL && r->color_seen) {
                array_push(&r->colors, r->color_cur);
                r->color_cur = kAutoColor;
                r->color_seen = false;
            }
            break;
        default: break;
    }
}

static bool is_alpha(char c) { return isalpha((unsigned char)c) != 0; }
static bool is_digit(char c) { return isdigit((unsigned char)c) != 0; }

static void reader_read(RtfReader *r, const char *rtf, size_t n) {
    size_t i = 0;
    int skip_chars = 0;
    Str w = STR_INIT, utf = STR_INIT;
    while (i < n) {
        const char c = rtf[i];
        if (c == '{') {
            array_push(&r->stack, r->st);
            if (r->st.dest == DEST_STYLESHEET) r->style_cur = 0;  // a style with no \sN is Normal
            ++i;
            // {\* ...}: a destination the reader may not know; only
            // the known ones are read.
            if (i + 1 < n && rtf[i] == '\\' && rtf[i + 1] == '*') {
                size_t j = i + 2;
                while (j < n && isspace((unsigned char)rtf[j])) ++j;
                str_clear(&w);
                if (j < n && rtf[j] == '\\') {
                    size_t k = j + 1;
                    while (k < n && is_alpha(rtf[k])) str_push(&w, rtf[k++]);
                }
                if (!sv_eq_cstr(str_view(&w), "shppict")) r->st.dest = DEST_SKIP;
                i += 2;
            }
            continue;
        }
        if (c == '}') {
            const RtfDest ending = r->st.dest;
            const RtfState parent = r->stack.len ? array_last(&r->stack) : default_state();
            if (r->stack.len) r->stack.len--;
            end_group(r, ending, &parent);
            r->st = parent;
            ++i;
            continue;
        }
        if (c == '\\') {
            ++i;
            if (i >= n) break;
            const char d = rtf[i];
            if (d == '\\' || d == '{' || d == '}') {
                if (skip_chars > 0) --skip_chars;
                else add_text(r, sv_make(&rtf[i], 1));
                ++i;
                continue;
            }
            if (d == '\'') {
                // strtoul over (at most) the next two characters, as far as a NUL.
                char hex[3] = {0, 0, 0};
                for (size_t k = 0; k < 2 && i + 1 + k < n; k++) hex[k] = rtf[i + 1 + k];
                const unsigned v = (unsigned)strtoul(hex, NULL, 16);
                i += 3;
                if (skip_chars > 0) {
                    --skip_chars;
                    continue;
                }
                str_clear(&utf);
                push_utf8(&utf, cp1252_of((unsigned char)v));
                add_text(r, str_view(&utf));
                continue;
            }
            if (d == '~') {
                add_text_cstr(r, "\xc2\xa0");
                ++i;
                continue;
            }
            if (d == '_') {
                add_text_cstr(r, "\xe2\x80\x91");
                ++i;
                continue;
            }
            if (d == '-' || d == '*' || d == ':' || d == '|') {
                ++i;
                continue;
            }
            if (d == '\n' || d == '\r') {
                control_word(r, "par", false, 0);
                ++i;
                continue;
            }
            if (!is_alpha(d)) {
                ++i;
                continue;
            }
            str_clear(&w);
            while (i < n && is_alpha(rtf[i])) str_push(&w, rtf[i++]);
            bool has_param = false;
            int param = 0;
            bool neg = false;
            if (i < n && rtf[i] == '-') {
                neg = true;
                ++i;
            }
            char num[10];
            size_t num_len = 0;
            while (i < n && is_digit(rtf[i])) {
                if (num_len < 9) num[num_len++] = rtf[i];  // (the first nine digits count)
                ++i;
                has_param = true;
            }
            if (has_param) {
                num[num_len] = '\0';
                param = atoi(num) * (neg ? -1 : 1);
            }
            if (i < n && rtf[i] == ' ') ++i;  // the delimiter space
            if (sv_eq_cstr(str_view(&w), "u") && has_param) {
                str_clear(&utf);
                push_utf8(&utf, (unsigned)(param < 0 ? param + 65536 : param));
                add_text(r, str_view(&utf));
                skip_chars = r->uc;
                continue;
            }
            control_word(r, str_cstr(&w), has_param, param);
            continue;
        }
        if (c == '\n' || c == '\r') {
            ++i;
            continue;
        }
        if (r->st.dest == DEST_COLORTBL && c == ';') {
            array_push(&r->colors, r->color_cur);
            r->color_cur = kAutoColor;
            r->color_seen = false;
            ++i;
            continue;
        }
        if (skip_chars > 0) {
            --skip_chars;
            ++i;
            continue;
        }
        // A plain text run.
        size_t j = i;
        while (j < n && rtf[j] != '\\' && rtf[j] != '{' && rtf[j] != '}' && rtf[j] != '\n' && rtf[j] != '\r' &&
               !(r->st.dest == DEST_COLORTBL && rtf[j] == ';'))
            ++j;
        str_clear(&utf);
        for (size_t k = i; k < j; ++k) push_utf8(&utf, cp1252_of((unsigned char)rtf[k]));
        add_text(r, str_view(&utf));
        i = j;
    }
    str_free(&w);
    str_free(&utf);
    r->intbl = false;
    // Text after the last \par is a paragraph too; a document that ends
    // on \par has an empty one, as Word shows it.
    if (r->cur_has_text || r->cur.text.len || r->cur.image_ref >= 0 || r->rows.len || r->row.len || r->out->paragraphs.len == 0)
        end_para(r);
    flush_table(r);
}

// --- Writing ---------------------------------------------------------------

// Text with RTF's three specials escaped and non-ASCII as \uN? -- the
// same encoding mepml's RTF export uses, so every RTF mep writes reads the
// same way everywhere.
static void rtf_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len;) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c < 0x80) {
            if (c == '\\' || c == '{' || c == '}') str_push(o, '\\');
            if (c == '\n') str_append_cstr(o, "\\line ");
            else if (c == '\t') str_append_cstr(o, "\\tab ");
            else str_push(o, (char)c);
            ++i;
            continue;
        }
        const int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        uint32_t cp = c & (n == 4 ? 0x07u : n == 3 ? 0x0Fu : 0x1Fu);
        for (int k = 1; k < n && i + (size_t)k < s.len; ++k) cp = (cp << 6) | ((unsigned char)s.ptr[i + (size_t)k] & 0x3Fu);
        i += (size_t)n;
        if (cp > 0xFFFF) {
            // Outside the BMP: a surrogate pair, as Word writes one.
            cp -= 0x10000;
            const int hi = 0xD800 + (int)(cp >> 10), lo = 0xDC00 + (int)(cp & 0x3FF);
            str_appendf(o, "\\u%d?\\u%d?", hi - 0x10000, lo - 0x10000);
        } else {
            str_appendf(o, "\\u%d?", cp > 0x7FFF ? (int)cp - 0x10000 : (int)cp);
        }
    }
}

typedef ARRAY(uint32_t) U32List;

typedef struct RtfWriter {
    const OfficeDocument *doc;
    U32List colors;  // index + 1 = \cfN; 0 is auto
} RtfWriter;

static int color_index(RtfWriter *w, unsigned char r, unsigned char g, unsigned char b) {
    const uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    for (size_t i = 0; i < w->colors.len; ++i)
        if (w->colors.items[i] == rgb) return (int)i + 1;
    array_push(&w->colors, rgb);
    return (int)w->colors.len;
}

static void props(RtfWriter *w, const DocFormat *f, Str *o) {
    if (f->bold) str_append_cstr(o, "\\b");
    if (f->italic) str_append_cstr(o, "\\i");
    if (f->underline) str_append_cstr(o, "\\ul");
    if (f->strike) str_append_cstr(o, "\\strike");
    if (f->superscript) str_append_cstr(o, "\\super");
    if (f->subscript) str_append_cstr(o, "\\sub");
    if (f->font_family == DOC_FONT_SERIF) str_append_cstr(o, "\\f1");
    else if (f->font_family == DOC_FONT_MONO) str_append_cstr(o, "\\f2");
    if (f->font_size_pt > 0.0f) str_appendf(o, "\\fs%d", (int)(f->font_size_pt * 2.0f + 0.5f));
    if (f->has_color) str_appendf(o, "\\cf%d", color_index(w, f->color_r, f->color_g, f->color_b));
    if (f->has_highlight) str_appendf(o, "\\highlight%d", color_index(w, f->highlight_r, f->highlight_g, f->highlight_b));
}

// The paragraph's text, each span in a group of its own look; text
// outside every span is the paragraph's plain text.
static void runs(RtfWriter *w, const OfficePara *p, Str *o) {
    const StrView text = str_view(&p->text);
    int pos = 0;
    const int len = (int)p->text.len;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *s = &p->spans.items[i];
        const int a = max_int(pos, min_int(len, s->start)), b = max_int(a, min_int(len, s->end));
        if (a > pos) rtf_esc(o, sv_sub(text, (size_t)pos, (size_t)(a - pos)));
        if (b > a) {
            Str pr = STR_INIT;
            props(w, &s->fmt, &pr);
            if (pr.len) {
                str_push(o, '{');
                str_append(o, str_view(&pr));
                str_push(o, ' ');
            }
            rtf_esc(o, sv_sub(text, (size_t)a, (size_t)(b - a)));
            if (pr.len) str_push(o, '}');
            str_free(&pr);
        }
        pos = b;
    }
    if (pos < len) rtf_esc(o, sv_tail(text, (size_t)pos));
}

static void table(const OfficeTable *t, Str *o) {
    if (t->rows <= 0 || t->cols <= 0) return;
    const int cw = 8640 / t->cols;
    for (int r = 0; r < t->rows; ++r) {
        str_append_cstr(o, "\\trowd\\trgaph108");
        for (int c = 0; c < t->cols; ++c)
            str_appendf(o, "\\clbrdrt\\brdrs\\clbrdrl\\brdrs\\clbrdrb\\brdrs\\clbrdrr\\brdrs\\cellx%d", cw * (c + 1));
        str_push(o, '\n');
        for (int c = 0; c < t->cols; ++c) {
            str_append_cstr(o, "\\pard\\plain\\intbl\\fs22 ");
            rtf_esc(o, str_view(office_table_cell(t, r, c)));
            str_append_cstr(o, "\\cell\n");
        }
        str_append_cstr(o, "\\row\n");
    }
}

static void picture(const OfficeImage *img, Str *o) {
    const char *ext = office_sniff_image_ext(str_view(&img->bytes));
    // RTF carries PNG and JPEG as they are (\pngblip, \jpegblip); the
    // other encodings have no blip of their own and are left out.
    if (strcmp(ext, "png") != 0 && strcmp(ext, "jpeg") != 0 && strcmp(ext, "jpg") != 0) return;
    const int w = max_int(1, img->natural_w), h = max_int(1, img->natural_h);
    // At most 6 inches wide (8640 twips); 15 twips per pixel at 96 dpi.
    const double fit = 8640.0 / (w * 15.0);
    const double scale = fit < 1.0 ? fit : 1.0;
    str_appendf(o, "{\\pard\\plain\\qc {\\pict\\%s\\picw%d\\pich%d\\picwgoal%d\\pichgoal%d\n",
                strcmp(ext, "png") == 0 ? "pngblip" : "jpegblip", w, h, (int)(w * 15 * scale), (int)(h * 15 * scale));
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < img->bytes.len; ++i) {
        const unsigned char c = (unsigned char)img->bytes.ptr[i];
        str_push(o, digits[c >> 4]);
        str_push(o, digits[c & 15]);
        if (i % 64 == 63) str_push(o, '\n');
    }
    str_append_cstr(o, "}\\par}\n");
}

static void writer_write(RtfWriter *w, Str *out) {
    static const int kHeadSize[] = {36, 32, 28, 26, 24, 24};
    const OfficeDocument *doc = w->doc;
    Str body = STR_INIT;
    int numbered = 0;  // position within the current run of numbered paragraphs
    for (size_t i = 0; i < doc->paragraphs.len; i++) {
        const OfficePara *p = &doc->paragraphs.items[i];
        if (p->list_kind != DOC_LIST_NUMBERED) numbered = 0;
        Str pr = str_from_cstr("\\pard\\plain\\sa160\\fs22");
        const int lvl = min_int(6, max_int(0, p->heading_level));
        if (lvl > 0) str_appendf(&pr, "\\s%d\\sb240\\keepn\\b\\outlinelevel%d\\fs%d", lvl, lvl - 1, kHeadSize[lvl - 1]);
        switch (p->align) {
            case DOC_ALIGN_CENTER: str_append_cstr(&pr, "\\qc"); break;
            case DOC_ALIGN_RIGHT: str_append_cstr(&pr, "\\qr"); break;
            case DOC_ALIGN_JUSTIFY: str_append_cstr(&pr, "\\qj"); break;
            case DOC_ALIGN_LEFT: break;
        }
        Str marker = STR_INIT;
        if (p->list_kind == DOC_LIST_BULLET) {
            // \pn for readers that number for themselves, \pntext (the
            // marker as text) for those that do not -- and for mep.
            str_append_cstr(&pr, "\\fi-360\\li720");
            str_append_cstr(&marker, "{\\*\\pn\\pnlvlblt\\pnf0\\pnindent360{\\pntxtb\\bullet}}{\\pntext\\bullet\\tab}");
        } else if (p->list_kind == DOC_LIST_NUMBERED) {
            ++numbered;
            str_append_cstr(&pr, "\\fi-360\\li720");
            str_appendf(&marker, "{\\*\\pn\\pnlvlbody\\pndec\\pnstart1\\pnindent360{\\pntxta.}}{\\pntext %d.\\tab}", numbered);
        }
        const bool anchor_only = p->text.len == 0 && p->spans.len == 0 && (p->table_ref >= 0 || p->image_ref >= 0);
        if (!anchor_only) {
            str_push(&body, '{');
            str_append(&body, str_view(&pr));
            str_push(&body, ' ');
            str_append(&body, str_view(&marker));
            runs(w, p, &body);
            str_append_cstr(&body, "\\par}\n");
        }
        str_free(&pr);
        str_free(&marker);
        if (p->table_ref >= 0 && p->table_ref < (int)doc->tables.len) table(&doc->tables.items[p->table_ref], &body);
        if (p->image_ref >= 0 && p->image_ref < (int)doc->images.len) picture(&doc->images.items[p->image_ref], &body);
    }
    str_clear(out);
    str_append_cstr(out, "{\\rtf1\\ansi\\ansicpg1252\\deff0\\deflang1033\n");
    str_append_cstr(out,
                    "{\\fonttbl{\\f0\\fswiss\\fcharset0 Liberation Sans;}{\\f1\\froman\\fcharset0 Liberation Serif;}{\\f2\\fmodern\\fcharset0 Liberation Mono;}}\n");
    str_append_cstr(out, "{\\colortbl;");
    for (size_t i = 0; i < w->colors.len; i++) {
        const uint32_t c = w->colors.items[i];
        str_appendf(out, "\\red%u\\green%u\\blue%u;", (unsigned)((c >> 16) & 255), (unsigned)((c >> 8) & 255), (unsigned)(c & 255));
    }
    str_append_cstr(out, "}\n");
    str_append_cstr(out, "{\\stylesheet{\\s0\\fs22 Normal;}");
    for (int l = 1; l <= 6; ++l)
        str_appendf(out, "{\\s%d\\sb240\\keepn\\b\\outlinelevel%d\\fs%d heading %d;}", l, l - 1, kHeadSize[l - 1], l);
    str_append_cstr(out, "}\n");
    str_append(out, str_view(&body));
    str_append_cstr(out, "}\n");
    str_free(&body);
}

bool office_is_rtf_path(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return false;
    Str ext = str_from(sv_tail(path, dot + 1));
    str_ascii_lower(&ext);
    const bool r = sv_eq_cstr(str_view(&ext), "rtf");
    str_free(&ext);
    return r;
}

bool office_load_rtf(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error) {
    const char *text = (const char *)bytes;
    size_t start = 0;
    while (start < len && isspace((unsigned char)text[start])) ++start;
    if (len - start < 5 || memcmp(text + start, "{\\rtf", 5) != 0) {
        str_set(error, SV_LIT("not an RTF file (no {\\rtf header)"));
        return false;
    }
    office_doc_clear(out);
    str_set(&out->source_format, SV_LIT("rtf"));
    RtfReader r;
    reader_init(&r, out);
    reader_read(&r, text, len);
    reader_free(&r);
    if (out->paragraphs.len == 0) {  // never a zero-paragraph document
        OfficePara p;
        office_para_init(&p);
        array_push(&out->paragraphs, p);
    }
    return true;
}

bool office_save_rtf(const OfficeDocument *doc, Str *out, Str *error) {
    RtfWriter w = {doc, {NULL, 0, 0}};
    Str text = STR_INIT;
    writer_write(&w, &text);
    array_free(&w.colors);
    if (text.len == 0) {
        str_set(error, SV_LIT("nothing to write"));
        str_free(&text);
        return false;
    }
    str_free(out);
    *out = text;
    return true;
}
