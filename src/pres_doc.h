#ifndef MEP_PRES_DOC_H
#define MEP_PRES_DOC_H

// A presentation (slide deck) as mep's presentation editor holds it, and
// its two file formats: PowerPoint (.pptx) and OpenDocument / LibreOffice
// Impress (.odp) -- read and written by src/pres_pptx.c and
// src/pres_odp.c. Pure data and file I/O; no window (the editor's
// PresSession and DrawPresPane draw and edit it).
//
// The model is what a slide is made of once a program's own machinery --
// masters, layouts, placeholders, inherited styles -- has been applied:
// every shape has its own position, size, fill and text styling. Reading
// resolves what the file inherits; writing spells everything out on the
// slide. So a deck opened and saved again looks the same but is flatter
// than it was (its placeholders become plain text boxes), and what the
// model has no field for (animations, transitions, charts, SmartArt,
// speaker notes' formatting) does not survive.
//
// Lengths are EMU (English Metric Units: 914400 to the inch, 12700 to the
// point), PowerPoint's own unit; .odp's centimetres convert on the way.
//
// The model is C (Pres* structs); the C++ shim at the bottom keeps the old
// pres:: value types for the C++ callers and converts at each call.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PRES_EMU_PER_INCH 914400L
#define PRES_EMU_PER_PT 12700L

// U+FFFC OBJECT REPLACEMENT CHARACTER: a maths run's text.
#define PRES_MATH_CHAR "\xEF\xBF\xBC"

typedef enum PresAlign { PRES_ALIGN_LEFT, PRES_ALIGN_CENTER, PRES_ALIGN_RIGHT, PRES_ALIGN_JUSTIFY } PresAlign;
typedef enum PresShapeKind {
    PRES_SHAPE_TEXT,
    PRES_SHAPE_RECT,
    PRES_SHAPE_ROUND_RECT,
    PRES_SHAPE_ELLIPSE,
    PRES_SHAPE_LINE,
    PRES_SHAPE_IMAGE,
} PresShapeKind;
typedef enum PresVAlign { PRES_VALIGN_TOP, PRES_VALIGN_MIDDLE, PRES_VALIGN_BOTTOM } PresVAlign;

typedef struct PresRun {
    Str text;
    bool bold, italic, underline, strike;
    double size_pt;  // 0: the shape's default (PresShape::font_pt)
    Str color;       // RRGGBB, "" for the shape's default text colour
    Str font;        // "" for the deck's default face
    Str link;        // a hyperlink's target, "" for none
    int baseline;    // +1 superscript, -1 subscript
    // Maths: its TeX, typeset in place of `text` -- which is then the one
    // object character PRES_MATH_CHAR, so the caret and Backspace treat an
    // equation as one character. `display` sets it as an equation of its
    // own (big fractions, limits over sums) rather than inline.
    Str tex;
    bool display;
} PresRun;

typedef struct PresRunList {
    PresRun *items;
    size_t len, cap;
} PresRunList;

typedef struct PresPara {
    PresRunList runs;
    PresAlign align;
    int level;    // list depth (0 = top)
    bool bullet;  // a bulleted list item
    bool numbered;
} PresPara;

typedef struct PresParaList {
    PresPara *items;
    size_t len, cap;
} PresParaList;

// An image's encoded bytes, shared (reference-counted) between the copies
// of a shape, as undo keeps them.
typedef struct PresBlob {
    size_t refs;
    Str bytes;
} PresBlob;

typedef struct PresShape {
    PresShapeKind kind;
    long x, y, w, h;
    Str name;
    Str fill;        // RRGGBB, "" for none
    Str line;        // RRGGBB, "" for none
    double line_pt;  // outline width
    // Text: in any kind but Image and Line.
    PresParaList paras;
    double font_pt;   // the default size of its runs
    Str text_color;   // RRGGBB, "" for black
    PresVAlign valign;
    bool is_title;    // the slide's title (a title placeholder when written)
    bool autofit;     // shrink text to fit (normAutofit / shrink-to-fit)
    // Image: the encoded picture (PNG, JPEG, ...), NULL for none.
    PresBlob *image;
    Str image_ext;    // "png", "jpeg", "gif", ...
    Str alt;          // an image's description
} PresShape;

typedef struct PresShapeList {
    PresShape *items;
    size_t len, cap;
} PresShapeList;

typedef struct PresSlide {
    PresShapeList shapes;  // back to front
    Str background;        // RRGGBB, "" for white
    Str notes;             // speaker notes, plain text
} PresSlide;

typedef struct PresSlideList {
    PresSlide *items;
    size_t len, cap;
} PresSlideList;

typedef struct PresDeck {
    long width, height;  // 16:9 by default: 12192000 x 6858000, 13.333 x 7.5 in
    PresSlideList slides;
    Str title, author;
} PresDeck;

// -- Lifetimes (every init gives the C++ model's defaults) --
void pres_run_init(PresRun *r);
void pres_run_free(PresRun *r);
void pres_run_copy(PresRun *dst, const PresRun *src);
void pres_para_init(PresPara *p);
void pres_para_free(PresPara *p);
void pres_para_copy(PresPara *dst, const PresPara *src);
/** @brief A new blob holding a copy of `bytes`, with one reference. */
PresBlob *pres_blob_new(StrView bytes);
PresBlob *pres_blob_ref(PresBlob *b);
void pres_blob_unref(PresBlob *b);
void pres_shape_init(PresShape *s);
void pres_shape_free(PresShape *s);
/** @brief A copy of `src` (its image shared, not copied). */
void pres_shape_copy(PresShape *dst, const PresShape *src);
void pres_slide_init(PresSlide *s);
void pres_slide_free(PresSlide *s);
void pres_slide_copy(PresSlide *dst, const PresSlide *src);
void pres_deck_init(PresDeck *d);
void pres_deck_free(PresDeck *d);

bool pres_run_is_math(const PresRun *r);
/** @brief The paragraph's runs' text run together (appended to `out`). */
void pres_para_plain_text(const PresPara *p, Str *out);
bool pres_shape_has_text(const PresShape *s);
/** @brief The shape's paragraphs joined by '\n' (appended to `out`). */
void pres_shape_plain_text(const PresShape *s, Str *out);

/** @brief A maths run of `tex` (initialised here). */
void pres_math_run(PresRun *out, StrView tex, bool display);
// A shape that is one displayed equation (and nothing else).
bool pres_is_equation_shape(const PresShape *s);

// A new deck: one title slide with a title and a subtitle box (`out` is
// initialised here).
void pres_new_presentation(PresDeck *out);
// A blank slide shaped for `p` with a title and a body box (the layout
// "title and content"), or with nothing on it.
void pres_new_slide(const PresDeck *p, bool with_boxes, PresSlide *out);
// A text box / shape placed in the middle of the slide.
void pres_new_text_box(const PresDeck *p, StrView text, PresShape *out);
void pres_new_shape(const PresDeck *p, PresShapeKind kind, PresShape *out);
// A displayed equation, as large as it is at `pt`, in the middle of the slide.
void pres_new_equation(const PresDeck *p, StrView tex, double pt, PresShape *out);
// Inline maths at the caret (text editing, below).
void pres_insert_math(PresShape *s, int *para, int *off, StrView tex);

// Text editing, as the editor types: a caret is a paragraph and a byte
// offset into its plain text (pres_para_plain_text). Inserted text takes
// the style of the run it lands in (the earlier one at a boundary); an
// empty paragraph takes the look of the text before it.
void pres_insert_text(PresShape *s, int *para, int *off, StrView text);
// Deletes the character before (or after) the caret, joining paragraphs at
// either end of one. False when there was nothing to delete.
bool pres_delete_char(PresShape *s, int *para, int *off, bool forward);
// Enter: the paragraph splits at the caret; the new one keeps its list
// and alignment.
void pres_split_paragraph(PresShape *s, int *para, int *off);

// A picture of an equation for a .pptx's fallback (what a reader without
// Office equations shows -- LibreOffice Impress is one): PNG bytes and the
// size it is set at, in points. The editor sets one (its typesetter);
// without one (NULL) the fallback is the equation as text.
typedef bool (*PresMathPictureFn)(void *ctx, StrView tex, double pt, Str *png, double *w_pt, double *h_pt);
void pres_set_math_picture_renderer(PresMathPictureFn fn, void *ctx);

// By extension (.pptx or .odp). False with *error (when `error` is not
// NULL) on failure; `out` is replaced only on success.
bool pres_load(StrView path, PresDeck *out, Str *error);
bool pres_save(const PresDeck *p, StrView path, Str *error);
bool pres_is_presentation_path(StrView path);

bool pres_load_pptx(StrView bytes, PresDeck *out, Str *error);
/** @brief The deck as a .pptx (replacing `out`). */
void pres_save_pptx(const PresDeck *p, Str *out);
bool pres_load_odp(StrView bytes, PresDeck *out, Str *error);
/** @brief The deck as an .odp (replacing `out`). */
void pres_save_odp(const PresDeck *p, Str *out);

// Helpers the readers and writers share.
// "#1f2328" / "1F2328" -> "1F2328"; "" when it is not a colour.
Str pres_normalize_color(StrView c);
// An ODF length ("2.54cm", "1in", "72pt", "25.4mm") in EMU.
long pres_odf_length_to_emu(const char *len);
Str pres_emu_to_cm(long emu);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (editor_pres.cpp, main.cpp, lua_env.cpp and
// pres_doc_test.cpp hold and edit them); every function converts to the
// C types above, calls the C function and converts back.
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

namespace pres {

constexpr long kEmuPerInch = PRES_EMU_PER_INCH;
constexpr long kEmuPerPt = PRES_EMU_PER_PT;

struct TextRun {
    std::string text;
    bool bold = false, italic = false, underline = false, strike = false;
    double size_pt = 0;  // 0: the shape's default (Shape::font_pt)
    std::string color;   // RRGGBB, "" for the shape's default text colour
    std::string font;    // "" for the deck's default face
    std::string link;    // a hyperlink's target, "" for none
    int baseline = 0;    // +1 superscript, -1 subscript
    std::string tex;
    bool display = false;
    bool IsMath() const { return !tex.empty(); }
};

// U+FFFC OBJECT REPLACEMENT CHARACTER: a maths run's text.
inline constexpr const char *kMathChar = PRES_MATH_CHAR;

enum class Align { Left, Center, Right, Justify };

struct Paragraph {
    std::vector<TextRun> runs;
    Align align = Align::Left;
    int level = 0;        // list depth (0 = top)
    bool bullet = false;  // a bulleted list item
    bool numbered = false;
    std::string PlainText() const;
};

enum class ShapeKind { Text, Rect, RoundRect, Ellipse, Line, Image };
enum class VAlign { Top, Middle, Bottom };

struct Shape {
    ShapeKind kind = ShapeKind::Text;
    long x = 0, y = 0, w = 0, h = 0;
    std::string name;
    std::string fill;        // RRGGBB, "" for none
    std::string line;        // RRGGBB, "" for none
    double line_pt = 0;      // outline width
    std::vector<Paragraph> paras;
    double font_pt = 18;          // the default size of its runs
    std::string text_color;       // RRGGBB, "" for black
    VAlign valign = VAlign::Top;
    bool is_title = false;        // the slide's title (a title placeholder when written)
    bool autofit = false;         // shrink text to fit (normAutofit / shrink-to-fit)
    // Image: the encoded picture (PNG, JPEG, ...), shared between the
    // copies undo keeps.
    std::shared_ptr<const std::string> image;
    std::string image_ext;        // "png", "jpeg", "gif", ...
    std::string alt;              // an image's description
    bool HasText() const;
    std::string PlainText() const;  // paragraphs joined by '\n'
};

struct Slide {
    std::vector<Shape> shapes;  // back to front
    std::string background;     // RRGGBB, "" for white
    std::string notes;          // speaker notes, plain text
};

struct Presentation {
    long width = 12192000, height = 6858000;  // 16:9, 13.333 x 7.5 in
    std::vector<Slide> slides;
    std::string title, author;
};

namespace shim {

template <class L, class T> inline T *Push(L *l) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = static_cast<T *>(xrealloc(l->items, l->cap * sizeof(T)));
    }
    return &l->items[l->len++];
}

inline void RunToC(const TextRun &r, PresRun *c) {
    pres_run_init(c);
    str_set(&c->text, mepc::sv(r.text));
    c->bold = r.bold;
    c->italic = r.italic;
    c->underline = r.underline;
    c->strike = r.strike;
    c->size_pt = r.size_pt;
    str_set(&c->color, mepc::sv(r.color));
    str_set(&c->font, mepc::sv(r.font));
    str_set(&c->link, mepc::sv(r.link));
    c->baseline = r.baseline;
    str_set(&c->tex, mepc::sv(r.tex));
    c->display = r.display;
}
inline TextRun RunFromC(const PresRun &c) {
    TextRun r;
    r.text = mepc::to_std(c.text);
    r.bold = c.bold;
    r.italic = c.italic;
    r.underline = c.underline;
    r.strike = c.strike;
    r.size_pt = c.size_pt;
    r.color = mepc::to_std(c.color);
    r.font = mepc::to_std(c.font);
    r.link = mepc::to_std(c.link);
    r.baseline = c.baseline;
    r.tex = mepc::to_std(c.tex);
    r.display = c.display;
    return r;
}
inline void ParaToC(const Paragraph &p, PresPara *c) {
    pres_para_init(c);
    for (const TextRun &r : p.runs) RunToC(r, Push<PresRunList, PresRun>(&c->runs));
    c->align = static_cast<PresAlign>(p.align);
    c->level = p.level;
    c->bullet = p.bullet;
    c->numbered = p.numbered;
}
inline Paragraph ParaFromC(const PresPara &c) {
    Paragraph p;
    for (size_t i = 0; i < c.runs.len; i++) p.runs.push_back(RunFromC(c.runs.items[i]));
    p.align = static_cast<Align>(c.align);
    p.level = c.level;
    p.bullet = c.bullet;
    p.numbered = c.numbered;
    return p;
}
inline void ParasToC(const std::vector<Paragraph> &v, PresParaList *l) {
    for (const Paragraph &p : v) ParaToC(p, Push<PresParaList, PresPara>(l));
}
inline std::vector<Paragraph> ParasFromC(const PresParaList &l) {
    std::vector<Paragraph> v;
    for (size_t i = 0; i < l.len; i++) v.push_back(ParaFromC(l.items[i]));
    return v;
}
// `with_image` false leaves the image out (the editing functions never
// look at it, and write back only the paragraphs).
inline void ShapeToC(const Shape &s, PresShape *c, bool with_image) {
    pres_shape_init(c);
    c->kind = static_cast<PresShapeKind>(s.kind);
    c->x = s.x;
    c->y = s.y;
    c->w = s.w;
    c->h = s.h;
    str_set(&c->name, mepc::sv(s.name));
    str_set(&c->fill, mepc::sv(s.fill));
    str_set(&c->line, mepc::sv(s.line));
    c->line_pt = s.line_pt;
    ParasToC(s.paras, &c->paras);
    c->font_pt = s.font_pt;
    str_set(&c->text_color, mepc::sv(s.text_color));
    c->valign = static_cast<PresVAlign>(s.valign);
    c->is_title = s.is_title;
    c->autofit = s.autofit;
    if (with_image && s.image) c->image = pres_blob_new(mepc::sv(*s.image));
    str_set(&c->image_ext, mepc::sv(s.image_ext));
    str_set(&c->alt, mepc::sv(s.alt));
}
using BlobMap = std::map<const PresBlob *, std::shared_ptr<const std::string>>;
inline Shape ShapeFromC(const PresShape &c, BlobMap *blobs) {
    Shape s;
    s.kind = static_cast<ShapeKind>(c.kind);
    s.x = c.x;
    s.y = c.y;
    s.w = c.w;
    s.h = c.h;
    s.name = mepc::to_std(c.name);
    s.fill = mepc::to_std(c.fill);
    s.line = mepc::to_std(c.line);
    s.line_pt = c.line_pt;
    s.paras = ParasFromC(c.paras);
    s.font_pt = c.font_pt;
    s.text_color = mepc::to_std(c.text_color);
    s.valign = static_cast<VAlign>(c.valign);
    s.is_title = c.is_title;
    s.autofit = c.autofit;
    if (c.image) {
        std::shared_ptr<const std::string> &img = (*blobs)[c.image];
        if (!img) img = std::make_shared<const std::string>(mepc::to_std(c.image->bytes));
        s.image = img;
    }
    s.image_ext = mepc::to_std(c.image_ext);
    s.alt = mepc::to_std(c.alt);
    return s;
}
inline void SlideToC(const Slide &s, PresSlide *c) {
    pres_slide_init(c);
    for (const Shape &sh : s.shapes) ShapeToC(sh, Push<PresShapeList, PresShape>(&c->shapes), true);
    str_set(&c->background, mepc::sv(s.background));
    str_set(&c->notes, mepc::sv(s.notes));
}
inline Slide SlideFromC(const PresSlide &c, BlobMap *blobs) {
    Slide s;
    for (size_t i = 0; i < c.shapes.len; i++) s.shapes.push_back(ShapeFromC(c.shapes.items[i], blobs));
    s.background = mepc::to_std(c.background);
    s.notes = mepc::to_std(c.notes);
    return s;
}
inline void DeckToC(const Presentation &p, PresDeck *c) {
    pres_deck_init(c);
    c->width = p.width;
    c->height = p.height;
    for (const Slide &s : p.slides) SlideToC(s, Push<PresSlideList, PresSlide>(&c->slides));
    str_set(&c->title, mepc::sv(p.title));
    str_set(&c->author, mepc::sv(p.author));
}
inline Presentation DeckFromC(const PresDeck &c) {
    Presentation p;
    BlobMap blobs;
    p.width = c.width;
    p.height = c.height;
    for (size_t i = 0; i < c.slides.len; i++) p.slides.push_back(SlideFromC(c.slides.items[i], &blobs));
    p.title = mepc::to_std(c.title);
    p.author = mepc::to_std(c.author);
    return p;
}
/** @brief A C deck that only carries `p`'s size (what the shape constructors read). */
inline void SizeToC(const Presentation &p, PresDeck *c) {
    pres_deck_init(c);
    c->width = p.width;
    c->height = p.height;
}
inline Shape TakeShape(PresShape *c) {
    BlobMap blobs;
    Shape s = ShapeFromC(*c, &blobs);
    pres_shape_free(c);
    return s;
}
/** @brief Runs a C text-editing function on `s`'s paragraphs. */
template <class Fn> inline auto EditShape(Shape &s, Fn fn) {
    PresShape c;
    ShapeToC(s, &c, false);
    auto result = fn(&c);
    s.paras = ParasFromC(c.paras);
    pres_shape_free(&c);
    return result;
}
template <class Load> inline bool LoadInto(Presentation *out, std::string *error, Load load) {
    PresDeck d;
    pres_deck_init(&d);
    Str err = STR_INIT;
    if (error) str_set(&err, mepc::sv(*error));
    const bool ok = load(&d, error ? &err : nullptr);
    if (ok) *out = DeckFromC(d);
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    pres_deck_free(&d);
    return ok;
}
inline std::function<bool(const std::string &, double, std::string *, double *, double *)> &MathPicture() {
    static std::function<bool(const std::string &, double, std::string *, double *, double *)> fn;
    return fn;
}
inline bool MathPictureTrampoline(void *, StrView tex, double pt, Str *png, double *w_pt, double *h_pt) {
    std::string out = mepc::to_std(*png);
    const bool ok = MathPicture()(mepc::to_std(tex), pt, &out, w_pt, h_pt);
    str_set(png, mepc::sv(out));
    return ok;
}

}  // namespace shim

inline std::string Paragraph::PlainText() const {
    PresPara c;
    shim::ParaToC(*this, &c);
    Str s = STR_INIT;
    pres_para_plain_text(&c, &s);
    pres_para_free(&c);
    return mepc::take_std(s);
}
inline bool Shape::HasText() const {
    PresShape c;
    pres_shape_init(&c);
    c.kind = static_cast<PresShapeKind>(kind);
    const bool r = pres_shape_has_text(&c);
    pres_shape_free(&c);
    return r;
}
inline std::string Shape::PlainText() const {
    PresShape c;
    shim::ShapeToC(*this, &c, false);
    Str s = STR_INIT;
    pres_shape_plain_text(&c, &s);
    pres_shape_free(&c);
    return mepc::take_std(s);
}

inline TextRun MathRun(const std::string &tex, bool display) {
    PresRun c;
    pres_math_run(&c, mepc::sv(tex), display);
    TextRun r = shim::RunFromC(c);
    pres_run_free(&c);
    return r;
}
// A shape that is one displayed equation (and nothing else).
inline bool IsEquationShape(const Shape &s) {
    PresShape c;
    shim::ShapeToC(s, &c, false);
    const bool r = pres_is_equation_shape(&c);
    pres_shape_free(&c);
    return r;
}

inline Presentation NewPresentation() {
    PresDeck d;
    pres_new_presentation(&d);
    Presentation p = shim::DeckFromC(d);
    pres_deck_free(&d);
    return p;
}
inline Slide NewSlide(const Presentation &p, bool with_boxes = true) {
    PresDeck d;
    shim::SizeToC(p, &d);
    PresSlide c;
    pres_new_slide(&d, with_boxes, &c);
    shim::BlobMap blobs;
    Slide s = shim::SlideFromC(c, &blobs);
    pres_slide_free(&c);
    pres_deck_free(&d);
    return s;
}
inline Shape NewTextBox(const Presentation &p, const std::string &text) {
    PresDeck d;
    shim::SizeToC(p, &d);
    PresShape c;
    pres_new_text_box(&d, mepc::sv(text), &c);
    pres_deck_free(&d);
    return shim::TakeShape(&c);
}
inline Shape NewShape(const Presentation &p, ShapeKind kind) {
    PresDeck d;
    shim::SizeToC(p, &d);
    PresShape c;
    pres_new_shape(&d, static_cast<PresShapeKind>(kind), &c);
    pres_deck_free(&d);
    return shim::TakeShape(&c);
}
inline Shape NewEquation(const Presentation &p, const std::string &tex, double pt = 32) {
    PresDeck d;
    shim::SizeToC(p, &d);
    PresShape c;
    pres_new_equation(&d, mepc::sv(tex), pt, &c);
    pres_deck_free(&d);
    return shim::TakeShape(&c);
}
inline void InsertMath(Shape &s, int *para, int *off, const std::string &tex) {
    shim::EditShape(s, [&](PresShape *c) {
        pres_insert_math(c, para, off, mepc::sv(tex));
        return 0;
    });
}
inline void InsertText(Shape &s, int *para, int *off, const std::string &text) {
    shim::EditShape(s, [&](PresShape *c) {
        pres_insert_text(c, para, off, mepc::sv(text));
        return 0;
    });
}
inline bool DeleteChar(Shape &s, int *para, int *off, bool forward) {
    return shim::EditShape(s, [&](PresShape *c) { return pres_delete_char(c, para, off, forward); });
}
inline void SplitParagraph(Shape &s, int *para, int *off) {
    shim::EditShape(s, [&](PresShape *c) {
        pres_split_paragraph(c, para, off);
        return 0;
    });
}

using MathPictureFn = std::function<bool(const std::string &tex, double pt, std::string *png, double *w_pt, double *h_pt)>;
inline void SetMathPictureRenderer(MathPictureFn fn) {
    shim::MathPicture() = std::move(fn);
    pres_set_math_picture_renderer(shim::MathPicture() ? shim::MathPictureTrampoline : nullptr, nullptr);
}

inline bool Load(const std::string &path, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load(mepc::sv(path), d, err); });
}
inline bool Save(const Presentation &p, const std::string &path, std::string *error) {
    PresDeck d;
    shim::DeckToC(p, &d);
    Str err = STR_INIT;
    if (error) str_set(&err, mepc::sv(*error));
    const bool ok = pres_save(&d, mepc::sv(path), error ? &err : nullptr);
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    pres_deck_free(&d);
    return ok;
}
inline bool IsPresentationPath(const std::string &path) { return pres_is_presentation_path(mepc::sv(path)); }

inline bool LoadPptx(const std::string &bytes, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load_pptx(mepc::sv(bytes), d, err); });
}
inline std::string SavePptx(const Presentation &p) {
    PresDeck d;
    shim::DeckToC(p, &d);
    Str out = STR_INIT;
    pres_save_pptx(&d, &out);
    pres_deck_free(&d);
    return mepc::take_std(out);
}
inline bool LoadOdp(const std::string &bytes, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load_odp(mepc::sv(bytes), d, err); });
}
inline std::string SaveOdp(const Presentation &p) {
    PresDeck d;
    shim::DeckToC(p, &d);
    Str out = STR_INIT;
    pres_save_odp(&d, &out);
    pres_deck_free(&d);
    return mepc::take_std(out);
}

inline std::string NormalizeColor(const std::string &c) {
    Str s = pres_normalize_color(mepc::sv(c));
    return mepc::take_std(s);
}
inline long OdfLengthToEmu(const std::string &len) { return pres_odf_length_to_emu(len.c_str()); }
inline std::string EmuToCm(long emu) {
    Str s = pres_emu_to_cm(emu);
    return mepc::take_std(s);
}

}  // namespace pres
#endif

#endif  // MEP_PRES_DOC_H
