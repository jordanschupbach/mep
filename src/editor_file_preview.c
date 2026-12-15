#include "editor_file_preview.h"

#include "base/fs.h"
#include "image_doc.h"
#include "pdf_doc.h"

#include <string.h>

const char *editor_file_preview_kind(const char *path, FilePreviewReadPrefix read_prefix) {
    FsKind kind = fs_kind(path, true);
    if (kind == FS_NONE) return "missing";
    if (kind == FS_DIR) return "dir";
    StrView filename = sv_from_cstr(path);
    if (pdf_is_pdf_path(filename)) return "pdf";
    if (image_is_viewer_path(filename)) return "image";
    char bytes[8192];
    size_t length = 0;
    if (!read_prefix(path, bytes, sizeof bytes, &length)) return "missing";
    return memchr(bytes, 0, length) ? "binary" : "text";
}

#if !defined(__EMSCRIPTEN__)
#include "editor_image.h"

#include <inttypes.h>
#include <math.h>

enum {
    PREVIEW_MAX_SIDE = 768,
    PREVIEW_MAX_IMAGE_BYTES = 64 << 20,
    PREVIEW_MAX_PDF_BYTES = 256 << 20,
};

static void human_size(Str *out, uint64_t bytes) {
    if (bytes < 1024) str_appendf(out, "%" PRIu64 " B", bytes);
    else if (bytes < (UINT64_C(1) << 20)) str_appendf(out, "%.1f KB", (double)bytes / 1024.0);
    else if (bytes < (UINT64_C(1) << 30)) str_appendf(out, "%.1f MB", (double)bytes / 1048576.0);
    else str_appendf(out, "%.1f GB", (double)bytes / 1073741824.0);
}

static int max_int(int a, int b) { return a > b ? a : b; }

static void set_pixels(FilePreviewImage *result, const unsigned char *pixels, int width, int height) {
    const int long_side = max_int(width, height);
    if (long_side <= PREVIEW_MAX_SIDE) {
        str_set(&result->rgba, sv_make((const char *)pixels, (size_t)width * (size_t)height * 4));
        result->width = width;
        result->height = height;
        return;
    }

    // Box-filter the image so each output pixel averages the source pixels it covers.
    const double scale = (double)PREVIEW_MAX_SIDE / (double)long_side;
    const int scaled_width = max_int(1, (int)lround((double)width * scale));
    const int scaled_height = max_int(1, (int)lround((double)height * scale));
    const size_t length = (size_t)scaled_width * (size_t)scaled_height * 4;
    str_reserve(&result->rgba, length);
    unsigned char *output = (unsigned char *)result->rgba.ptr;
    for (int y = 0; y < scaled_height; ++y) {
        int sy0 = (int)((int64_t)y * height / scaled_height);
        int sy1 = max_int(sy0 + 1, (int)((int64_t)(y + 1) * height / scaled_height));
        for (int x = 0; x < scaled_width; ++x) {
            int sx0 = (int)((int64_t)x * width / scaled_width);
            int sx1 = max_int(sx0 + 1, (int)((int64_t)(x + 1) * width / scaled_width));
            uint64_t sum[4] = {0};
            for (int sy = sy0; sy < sy1; ++sy) {
                const unsigned char *p = pixels + ((size_t)sy * (size_t)width + (size_t)sx0) * 4;
                for (int sx = sx0; sx < sx1; ++sx, p += 4)
                    for (int channel = 0; channel < 4; ++channel) sum[channel] += p[channel];
            }
            uint64_t area = (uint64_t)(sx1 - sx0) * (uint64_t)(sy1 - sy0);
            for (int channel = 0; channel < 4; ++channel) *output++ = (unsigned char)(sum[channel] / area);
        }
    }
    result->rgba.len = length;
    result->rgba.ptr[length] = '\0';
    result->width = scaled_width;
    result->height = scaled_height;
}

static void decode_pdf(StrView bytes, FilePreviewImage *result) {
    PdfFile *doc = pdf_file_new();
    if (!pdf_file_load_from_memory(doc, (const unsigned char *)bytes.ptr, bytes.len) || pdf_file_page_count(doc) <= 0) {
        str_append(&result->info, SV_LIT("PDF (cannot read: "));
        str_append(&result->info, pdf_file_error(doc));
        str_push(&result->info, ')');
    } else {
        double long_pt = fmax(pdf_file_page_width_pt(doc, 0), pdf_file_page_height_pt(doc, 0));
        float px_per_pt = long_pt > 0 ? (float)((double)PREVIEW_MAX_SIDE / long_pt) : 1.0f;
        PdfCanvas canvas = {0};
        if (pdf_file_render_page(doc, 0, px_per_pt, &canvas, NULL)) {
            set_pixels(result, canvas.rgba, canvas.width, canvas.height);
            int pages = pdf_file_page_count(doc);
            str_appendf(&result->info, "PDF, %d %s", pages, pages == 1 ? "page" : "pages");
        } else {
            str_append(&result->info, SV_LIT("PDF (cannot render the first page)"));
        }
        pdf_canvas_free(&canvas);
    }
    pdf_file_free(doc);
}

static void decode_picture(const struct EditorState *editor, StrView path, StrView bytes, FilePreviewImage *result) {
    ImageData image = {0};
    Str error = {0};
    if (editor_image_decode(editor, path, (const unsigned char *)bytes.ptr, bytes.len, &image, &error) && image.pixels) {
        set_pixels(result, image.pixels, image.width, image.height);
        if (image_is_svg_path(path)) str_append(&result->info, SV_LIT("SVG"));
        else str_appendf(&result->info, "%dx%d", image.width, image.height);
    } else {
        str_append(&result->info, SV_LIT("(cannot decode: "));
        str_append(&result->info, str_view(&error));
        str_push(&result->info, ')');
    }
    str_free(&error);
    image_data_free(&image);
}
#endif

void editor_file_preview_decode(const struct EditorState *editor, const char *path, FilePreviewImage *result) {
#if defined(__EMSCRIPTEN__)
    (void)editor;
    (void)path;
    str_append(&result->info, SV_LIT("(no picture preview in the web build)"));
#else
    StrView filename = sv_from_cstr(path);
    bool pdf = pdf_is_pdf_path(filename);
    uint64_t size = UINT64_MAX;
    size_t limit = pdf ? PREVIEW_MAX_PDF_BYTES : PREVIEW_MAX_IMAGE_BYTES;
    if (!fs_file_size(path, &size) || size > limit) {
        if (pdf) str_append(&result->info, SV_LIT("PDF, "));
        human_size(&result->info, size);
        str_append(&result->info, SV_LIT(" (too large to preview)"));
        return;
    }

    Str data = {0};
    if (!fs_read_file_limit(path, &data, limit)) str_append(&result->info, SV_LIT("(cannot open)"));
    else if (pdf) decode_pdf(str_view(&data), result);
    else decode_picture(editor, filename, str_view(&data), result);
    str_free(&data);
#endif
}

void editor_file_preview_image_free(FilePreviewImage *result) {
    str_free(&result->rgba);
    str_free(&result->info);
    result->width = result->height = 0;
}
