#ifndef MEP_MEPML_SLIDES_H
#define MEP_MEPML_SLIDES_H

#include <stdbool.h>

#include "base/str.h"
#include "mepml_doc.h"

// PowerPoint (.pptx) and LibreOffice Impress (.odp) exports of a mepml
// document's slides (mepml_slides.c). Their C++ callers reach them as
// mepml::WritePptx / WriteOdp / SetMathPictureRenderer, declared in
// mepml_convert.h as wrappers over these.

#ifdef __cplusplus
extern "C" {
#endif

// A picture of a TeX equation: PNG bytes and the size it is set at, in
// points. A .pptx's display equations carry one for the readers that
// cannot show Office Math (LibreOffice Impress is one). The editor sets a
// renderer (its own typesetter); without one -- mep-mepml -- such a reader
// gets the equation as text instead.
typedef struct MepmlMathPicture {
    Str png;
    double width_pt, height_pt;
} MepmlMathPicture;

// Renders `tex` (a display equation when `display`) at `pt` points into
// *out (fresh: empty, sizes 0); false when it cannot.
typedef bool (*MepmlMathPictureFn)(void *ctx, StrView tex, bool display, double pt, MepmlMathPicture *out);

// NULL `fn`: no renderer.
void mepml_set_math_picture_renderer(MepmlMathPictureFn fn, void *ctx);

// The document's slides as PowerPoint and Impress decks: a title slide
// from the header, then one per \slide, each titled by its first heading.
// False with *error (replaced, when not NULL) when there is no slide or
// the file cannot be written.
bool mepml_write_pptx(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error);
bool mepml_write_odp(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error);

#ifdef __cplusplus
}
#endif

#endif  // MEP_MEPML_SLIDES_H
