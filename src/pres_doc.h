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
// The model is C (Pres* structs): fields are Str, {items,len,cap} lists,
// C enums or a PresBlob *.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"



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
    Str color;  // RRGGBB, "" for the shape's default text colour
    Str font;   // "" for the deck's default face
    Str link;   // a hyperlink's target, "" for none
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
    Str fill;  // RRGGBB, "" for none
    Str line;  // RRGGBB, "" for none
    double line_pt;  // outline width
    // Text: in any kind but Image and Line.
    PresParaList paras;
    double font_pt;   // the default size of its runs
    Str text_color;  // RRGGBB, "" for black
    PresVAlign valign;
    bool is_title;    // the slide's title (a title placeholder when written)
    bool autofit;     // shrink text to fit (normAutofit / shrink-to-fit)
    // Image: the encoded picture (PNG, JPEG, ...), NULL for none.
    PresBlob * image;
    Str image_ext;  // "png", "jpeg", "gif", ...
    Str alt;        // an image's description
} PresShape;

typedef struct PresShapeList {
    PresShape *items;
    size_t len, cap;
} PresShapeList;

typedef struct PresSlide {
    PresShapeList shapes;  // back to front
    Str background;  // RRGGBB, "" for white
    Str notes;       // speaker notes, plain text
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

// -- Lifetimes (every init gives the old C++ model's defaults) --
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
/** @brief A deep copy of `src` (images shared); `dst` is initialised here. */
void pres_deck_copy(PresDeck *dst, const PresDeck *src);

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

#endif  // MEP_PRES_DOC_H
