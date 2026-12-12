#include "pdf_raster.h"

#include <math.h>

#include "base/fs.h"
#include "pdf_content.h"
#include "pdf_document.h"
#include "png_codec.h"

static bool fail(Str *err, Str why) {
    if (err) {
        str_free(err);
        *err = why;
    } else {
        str_free(&why);
    }
    return false;
}

static double min_d(double a, double b) { return b < a ? b : a; }
static int min_i(int a, int b) { return b < a ? b : a; }
static int max_i(int a, int b) { return a < b ? b : a; }

// Built on the low-level PDF modules rather than the pdf_doc.h facade (the
// same choice mep-pdf-probe makes), so the mep-tex helper that links this
// pulls in no annotation/outline/a11y machinery. The composition mirrors
// PdfDoc::RenderPage -- effective box, PageToDeviceMatrix, and the 8192px
// ceiling enforced by lowering the scale -- so these pixels are the PDF
// pane's own.
bool pdf_rasterize_to_png(const char *pdf_path, const char *png_path, double dpi, int page, Str *err) {
    if (dpi <= 0) return fail(err, str_from_cstr("bad resolution"));
    Str data = STR_INIT;
    if (!fs_read_file(pdf_path, &data)) {
        // A directory opens (and reads as nothing) where a missing file does not.
        if (!fs_is_dir(pdf_path)) {
            str_free(&data);
            return fail(err, str_printf("cannot open %s", pdf_path));
        }
        str_clear(&data);
    }
    const unsigned char *bytes = (const unsigned char *)data.ptr;
    PdfDocument doc;
    pdf_document_init(&doc);
    pdf_document_load(&doc, bytes, data.len);
    bool ok = false;
    Str content = STR_INIT, png = STR_INIT;
    PdfCanvas canvas = {0, 0, NULL};
    if (pdf_document_page_count(&doc) == 0) {
        fail(err, str_printf("not a readable PDF: %s", pdf_path));
        goto done;
    }
    const PdfPage *p = pdf_document_page(&doc, page);
    if (!p) {
        fail(err, str_printf("no page %d in %s", page + 1, pdf_path));
        goto done;
    }

    const int kMaxRasterPx = 8192;
    const double w_pt = pdf_document_page_width_pt(&doc, page), h_pt = pdf_document_page_height_pt(&doc, page);
    double scale = dpi / 72.0;
    if (w_pt > 0 && h_pt > 0) scale = min_d(scale, min_d(kMaxRasterPx / w_pt, kMaxRasterPx / h_pt));
    const int w = max_i(1, min_i(kMaxRasterPx, (int)lround(w_pt * scale)));
    const int h = max_i(1, min_i(kMaxRasterPx, (int)lround(h_pt * scale)));

    pdf_canvas_init_white(&canvas, w, h);
    const PdfMat ctm = pdf_page_to_device_matrix(p->effective_box[0], p->effective_box[1], p->effective_box[2],
                                                 p->effective_box[3], p->rotate, scale);
    PdfPageContentStatus status;
    pdf_page_content(bytes, data.len, &doc.xref, p, &content, &status);
    pdf_render_content_stream(str_view(&content), &canvas, &ctm, &p->resources, bytes, data.len, &doc.xref, NULL);
    if (status.streams_total > 0 && status.streams_failed >= status.streams_total) {
        fail(err, str_printf("page %d has no decodable content", page + 1));
        goto done;
    }

    png_encode(w, h, 4, canvas.rgba, w * 4, &png);
    if (png.len == 0) {
        fail(err, str_from_cstr("PNG encode failed"));
        goto done;
    }
    if (!fs_write_file(png_path, str_view(&png))) {
        fail(err, str_printf("cannot write %s", png_path));
        goto done;
    }
    ok = true;
done:
    pdf_canvas_free(&canvas);
    str_free(&content);
    str_free(&png);
    pdf_document_free(&doc);
    str_free(&data);
    return ok;
}
