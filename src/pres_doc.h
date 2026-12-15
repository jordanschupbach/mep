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
// The model is C (Pres* structs), and C++ callers use these very structs
// (C_MIGRATION_PLAN.md, pattern 2): only a field's type is spelled
// differently per language. C sees Str, a {items,len,cap} list, a C enum
// and a PresBlob *; C++ sees mep_cxx::StrField / ListField, the old
// pres:: enum classes and pres::ImageField (shared_ptr-shaped), so
// `shape.paras[0].runs[1].text` reads as it did. Every struct gets C++
// special members that call its C init/copy/free, so the C side owns
// every allocation; pres::TextRun, Paragraph, Shape, Slide and
// Presentation are aliases of the C structs.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"

struct PresBlob;
namespace pres {
enum class Align : int { Left, Center, Right, Justify };
enum class ShapeKind : int { Text, Rect, RoundRect, Ellipse, Line, Image };
enum class VAlign : int { Top, Middle, Bottom };
// A shape's picture: a counted reference to a PresBlob, used like the
// std::shared_ptr<const std::string> it was (bool, ->size(), ->data(),
// get() for identity). Assignment shares (or, from a shared_ptr, copies
// the bytes into a new blob).
struct ImageField;
}  // namespace pres
#define MEP_PRES_FIELD(cxx, c) cxx
// C++ special members over the C init/copy/free of a value type.
#define MEP_PRES_VALUE_MEMBERS(T) \
    T();                          \
    T(const T &o);                \
    T(T &&o) noexcept;            \
    T &operator=(const T &o);     \
    T &operator=(T &&o) noexcept; \
    ~T();
#else
#define MEP_PRES_FIELD(cxx, c) c
#endif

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
    MEP_PRES_FIELD(mep_cxx::StrField, Str) text;
    bool bold, italic, underline, strike;
    double size_pt;  // 0: the shape's default (PresShape::font_pt)
    MEP_PRES_FIELD(mep_cxx::StrField, Str) color;  // RRGGBB, "" for the shape's default text colour
    MEP_PRES_FIELD(mep_cxx::StrField, Str) font;   // "" for the deck's default face
    MEP_PRES_FIELD(mep_cxx::StrField, Str) link;   // a hyperlink's target, "" for none
    int baseline;    // +1 superscript, -1 subscript
    // Maths: its TeX, typeset in place of `text` -- which is then the one
    // object character PRES_MATH_CHAR, so the caret and Backspace treat an
    // equation as one character. `display` sets it as an equation of its
    // own (big fractions, limits over sums) rather than inline.
    MEP_PRES_FIELD(mep_cxx::StrField, Str) tex;
    bool display;
#ifdef __cplusplus
    MEP_PRES_VALUE_MEMBERS(PresRun)
    bool IsMath() const { return !tex.empty(); }
#endif
} PresRun;

typedef struct PresRunList {
    PresRun *items;
    size_t len, cap;
} PresRunList;

typedef struct PresPara {
    MEP_PRES_FIELD(mep_cxx::ListField<PresRun>, PresRunList) runs;
    MEP_PRES_FIELD(pres::Align, PresAlign) align;
    int level;    // list depth (0 = top)
    bool bullet;  // a bulleted list item
    bool numbered;
#ifdef __cplusplus
    MEP_PRES_VALUE_MEMBERS(PresPara)
    std::string PlainText() const;
#endif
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
#ifdef __cplusplus
    size_t size() const { return bytes.len; }
    const char *data() const { return bytes.ptr ? bytes.ptr : ""; }
#endif
} PresBlob;

#ifdef __cplusplus
namespace pres {
struct ImageField {
    PresBlob *p;
    ImageField() = default;
    ImageField(const ImageField &) = delete;
    ImageField &operator=(const ImageField &o);
    ImageField &operator=(const std::shared_ptr<const std::string> &bytes);
    ImageField &operator=(std::nullptr_t);
    explicit operator bool() const { return p != nullptr; }
    const PresBlob *get() const { return p; }
    const PresBlob *operator->() const { return p; }
    const PresBlob &operator*() const { return *p; }
};
}  // namespace pres
#endif

typedef struct PresShape {
    MEP_PRES_FIELD(pres::ShapeKind, PresShapeKind) kind;
    long x, y, w, h;
    MEP_PRES_FIELD(mep_cxx::StrField, Str) name;
    MEP_PRES_FIELD(mep_cxx::StrField, Str) fill;  // RRGGBB, "" for none
    MEP_PRES_FIELD(mep_cxx::StrField, Str) line;  // RRGGBB, "" for none
    double line_pt;  // outline width
    // Text: in any kind but Image and Line.
    MEP_PRES_FIELD(mep_cxx::ListField<PresPara>, PresParaList) paras;
    double font_pt;   // the default size of its runs
    MEP_PRES_FIELD(mep_cxx::StrField, Str) text_color;  // RRGGBB, "" for black
    MEP_PRES_FIELD(pres::VAlign, PresVAlign) valign;
    bool is_title;    // the slide's title (a title placeholder when written)
    bool autofit;     // shrink text to fit (normAutofit / shrink-to-fit)
    // Image: the encoded picture (PNG, JPEG, ...), NULL for none.
    MEP_PRES_FIELD(pres::ImageField, PresBlob *) image;
    MEP_PRES_FIELD(mep_cxx::StrField, Str) image_ext;  // "png", "jpeg", "gif", ...
    MEP_PRES_FIELD(mep_cxx::StrField, Str) alt;        // an image's description
#ifdef __cplusplus
    MEP_PRES_VALUE_MEMBERS(PresShape)
    bool HasText() const;
    std::string PlainText() const;  // paragraphs joined by '\n'
#endif
} PresShape;

typedef struct PresShapeList {
    PresShape *items;
    size_t len, cap;
} PresShapeList;

typedef struct PresSlide {
    MEP_PRES_FIELD(mep_cxx::ListField<PresShape>, PresShapeList) shapes;  // back to front
    MEP_PRES_FIELD(mep_cxx::StrField, Str) background;  // RRGGBB, "" for white
    MEP_PRES_FIELD(mep_cxx::StrField, Str) notes;       // speaker notes, plain text
#ifdef __cplusplus
    MEP_PRES_VALUE_MEMBERS(PresSlide)
#endif
} PresSlide;

typedef struct PresSlideList {
    PresSlide *items;
    size_t len, cap;
} PresSlideList;

typedef struct PresDeck {
    long width, height;  // 16:9 by default: 12192000 x 6858000, 13.333 x 7.5 in
    MEP_PRES_FIELD(mep_cxx::ListField<PresSlide>, PresSlideList) slides;
    MEP_PRES_FIELD(mep_cxx::StrField, Str) title, author;
#ifdef __cplusplus
    MEP_PRES_VALUE_MEMBERS(PresDeck)
#endif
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The structs above are the model for both languages; what is left here is
// the C++ special members, the old pres:: names as aliases, and the old
// free functions as wrappers taking std::string.
#include <cstring>
#include <functional>
#include <string>
#include <utility>

#include "base/cxx_shim.h"

static_assert(sizeof(pres::Align) == sizeof(PresAlign), "Align must match PresAlign");
static_assert(sizeof(pres::ShapeKind) == sizeof(PresShapeKind), "ShapeKind must match PresShapeKind");
static_assert(sizeof(pres::VAlign) == sizeof(PresVAlign), "VAlign must match PresVAlign");
static_assert(static_cast<int>(pres::ShapeKind::Image) == PRES_SHAPE_IMAGE, "ShapeKind must match PresShapeKind");
static_assert(static_cast<int>(pres::Align::Justify) == PRES_ALIGN_JUSTIFY, "Align must match PresAlign");
static_assert(static_cast<int>(pres::VAlign::Bottom) == PRES_VALIGN_BOTTOM, "VAlign must match PresVAlign");
static_assert(sizeof(pres::ImageField) == sizeof(PresBlob *), "ImageField must match PresBlob *");
static_assert(sizeof(mep_cxx::ListField<PresRun>) == sizeof(PresRunList), "ListField must match PresRunList");
static_assert(sizeof(mep_cxx::ListField<PresPara>) == sizeof(PresParaList), "ListField must match PresParaList");
static_assert(sizeof(mep_cxx::ListField<PresShape>) == sizeof(PresShapeList), "ListField must match PresShapeList");
static_assert(sizeof(mep_cxx::ListField<PresSlide>) == sizeof(PresSlideList), "ListField must match PresSlideList");

// Copying assigns through a temporary, so `o` may live inside *this.
#define MEP_PRES_VALUE_DEFINE(T, init, copy, free_)                                                   \
    inline T::T() { init(this); }                                                                     \
    inline T::T(const T &o) { copy(this, &o); }                                                       \
    inline T::T(T &&o) noexcept {                                                                     \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T));             \
        init(&o);                                                                                     \
    }                                                                                                 \
    inline T &T::operator=(const T &o) {                                                              \
        if (this != &o) {                                                                             \
            T tmp(o);                                                                                 \
            *this = std::move(tmp);                                                                   \
        }                                                                                             \
        return *this;                                                                                 \
    }                                                                                                 \
    inline T &T::operator=(T &&o) noexcept {                                                          \
        if (this != &o) {                                                                             \
            free_(this);                                                                              \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T));         \
            init(&o);                                                                                 \
        }                                                                                             \
        return *this;                                                                                 \
    }                                                                                                 \
    inline T::~T() { free_(this); }

MEP_PRES_VALUE_DEFINE(PresRun, pres_run_init, pres_run_copy, pres_run_free)
MEP_PRES_VALUE_DEFINE(PresPara, pres_para_init, pres_para_copy, pres_para_free)
MEP_PRES_VALUE_DEFINE(PresShape, pres_shape_init, pres_shape_copy, pres_shape_free)
MEP_PRES_VALUE_DEFINE(PresSlide, pres_slide_init, pres_slide_copy, pres_slide_free)
MEP_PRES_VALUE_DEFINE(PresDeck, pres_deck_init, pres_deck_copy, pres_deck_free)
#undef MEP_PRES_VALUE_DEFINE
#undef MEP_PRES_VALUE_MEMBERS

inline pres::ImageField &pres::ImageField::operator=(const ImageField &o) {
    PresBlob *keep = pres_blob_ref(o.p);
    pres_blob_unref(p);
    p = keep;
    return *this;
}
inline pres::ImageField &pres::ImageField::operator=(const std::shared_ptr<const std::string> &bytes) {
    PresBlob *b = bytes ? pres_blob_new(mepc::sv(*bytes)) : nullptr;
    pres_blob_unref(p);
    p = b;
    return *this;
}
inline pres::ImageField &pres::ImageField::operator=(std::nullptr_t) {
    pres_blob_unref(p);
    p = nullptr;
    return *this;
}

inline std::string PresPara::PlainText() const {
    Str s = STR_INIT;
    pres_para_plain_text(this, &s);
    return mepc::take_std(s);
}
inline bool PresShape::HasText() const { return pres_shape_has_text(this); }
inline std::string PresShape::PlainText() const {
    Str s = STR_INIT;
    pres_shape_plain_text(this, &s);
    return mepc::take_std(s);
}

namespace pres {

constexpr long kEmuPerInch = PRES_EMU_PER_INCH;
constexpr long kEmuPerPt = PRES_EMU_PER_PT;

// U+FFFC OBJECT REPLACEMENT CHARACTER: a maths run's text.
inline constexpr const char *kMathChar = PRES_MATH_CHAR;

using TextRun = ::PresRun;
using Paragraph = ::PresPara;
using Shape = ::PresShape;
using Slide = ::PresSlide;
using Presentation = ::PresDeck;

inline TextRun MathRun(const std::string &tex, bool display) {
    TextRun r;
    pres_run_free(&r);
    pres_math_run(&r, mepc::sv(tex), display);
    return r;
}
// A shape that is one displayed equation (and nothing else).
inline bool IsEquationShape(const Shape &s) { return pres_is_equation_shape(&s); }

inline Presentation NewPresentation() {
    Presentation p;
    pres_deck_free(&p);
    pres_new_presentation(&p);
    return p;
}
inline Slide NewSlide(const Presentation &p, bool with_boxes = true) {
    Slide s;
    pres_slide_free(&s);
    pres_new_slide(&p, with_boxes, &s);
    return s;
}
inline Shape NewTextBox(const Presentation &p, const std::string &text) {
    Shape s;
    pres_shape_free(&s);
    pres_new_text_box(&p, mepc::sv(text), &s);
    return s;
}
inline Shape NewShape(const Presentation &p, ShapeKind kind) {
    Shape s;
    pres_shape_free(&s);
    pres_new_shape(&p, static_cast<PresShapeKind>(kind), &s);
    return s;
}
inline Shape NewEquation(const Presentation &p, const std::string &tex, double pt = 32) {
    Shape s;
    pres_shape_free(&s);
    pres_new_equation(&p, mepc::sv(tex), pt, &s);
    return s;
}
inline void InsertMath(Shape &s, int *para, int *off, const std::string &tex) { pres_insert_math(&s, para, off, mepc::sv(tex)); }
inline void InsertText(Shape &s, int *para, int *off, const std::string &text) { pres_insert_text(&s, para, off, mepc::sv(text)); }
inline bool DeleteChar(Shape &s, int *para, int *off, bool forward) { return pres_delete_char(&s, para, off, forward); }
inline void SplitParagraph(Shape &s, int *para, int *off) { pres_split_paragraph(&s, para, off); }

namespace shim {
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
template <class Load> inline bool LoadInto(Presentation *out, std::string *error, Load load) {
    Presentation d;
    Str err = STR_INIT;
    if (error) str_set(&err, mepc::sv(*error));
    const bool ok = load(&d, error ? &err : nullptr);
    if (ok) *out = std::move(d);
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
}  // namespace shim

using MathPictureFn = std::function<bool(const std::string &tex, double pt, std::string *png, double *w_pt, double *h_pt)>;
inline void SetMathPictureRenderer(MathPictureFn fn) {
    shim::MathPicture() = std::move(fn);
    pres_set_math_picture_renderer(shim::MathPicture() ? shim::MathPictureTrampoline : nullptr, nullptr);
}

inline bool Load(const std::string &path, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load(mepc::sv(path), d, err); });
}
inline bool Save(const Presentation &p, const std::string &path, std::string *error) {
    Str err = STR_INIT;
    if (error) str_set(&err, mepc::sv(*error));
    const bool ok = pres_save(&p, mepc::sv(path), error ? &err : nullptr);
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
inline bool IsPresentationPath(const std::string &path) { return pres_is_presentation_path(mepc::sv(path)); }

inline bool LoadPptx(const std::string &bytes, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load_pptx(mepc::sv(bytes), d, err); });
}
inline std::string SavePptx(const Presentation &p) {
    Str out = STR_INIT;
    pres_save_pptx(&p, &out);
    return mepc::take_std(out);
}
inline bool LoadOdp(const std::string &bytes, Presentation *out, std::string *error) {
    return shim::LoadInto(out, error, [&](PresDeck *d, Str *err) { return pres_load_odp(mepc::sv(bytes), d, err); });
}
inline std::string SaveOdp(const Presentation &p) {
    Str out = STR_INIT;
    pres_save_odp(&p, &out);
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
