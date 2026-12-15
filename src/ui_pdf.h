#ifndef MEP_UI_PDF_H
#define MEP_UI_PDF_H

// The PDF picker preview: the `/` picker of a PDF pane shows the page of
// the highlighted match, rendered on a worker job, recolored the way the
// pane shows it, and scrolled so the match is in the middle.

#include <stdbool.h>

#include "editor_pdf.h"
#include "gfx/types.h"
#include "theme_recolor.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UiPdfPickerPreview {
    PdfDocCore *doc;  // what `tex` shows a page of (a reference of its own)
    int page;
    float scale;
    PdfByteList rgba;
    int w, h;
    GfxTexture2D tex;
    bool has_tex, tex_stale, tex_theme;
    int tex_epoch;
    EditorPdfRender *job;  // the page render in flight (it holds the document it reads)
    int job_page;
    float job_scale;
    // The matches' rects on `page`, kept while the query is the same.
    PdfTextHighlightList rects;
    Str rects_query;
    int rects_page;
    float rects_scale;
} UiPdfPickerPreview;
extern UiPdfPickerPreview g_pdf_picker_preview;

/** @brief The luminance ramp a themed PDF page (and anything drawn like one) is recolored through. */
ThemeRamp ui_make_themed_pdf_ramp(GfxColor fg, GfxColor bg);

/**
 * @brief Frees the preview's page once no picker is showing one.
 *
 * A render still running is left to finish first (the next call frees it).
 */
void ui_pdf_release_picker_preview(void);

/**
 * @brief Draws the page of a PDF buffer's find match `index` into the picker's preview column.
 * @param buffer_id The PDF buffer whose find_matches the picker lists.
 * @param pane_id The PDF pane whose colors the page is drawn in.
 * @param index The highlighted match.
 */
void ui_pdf_draw_picker_preview(int buffer_id, int pane_id, int index, float px, float py, float pw, float ph);

#ifdef __cplusplus
}
#endif

#endif
