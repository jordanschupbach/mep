// GPU texture caches for images, office/Org/notebook images, data URIs,
// themed HTML images, Org LaTeX and PDF pages. See ui_textures.h.

#include "ui_textures.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_state.h"
#include "gfx/renderer2d.h"
#include "image_doc.h"
#include "svg_raster.h"
#include "theme_recolor.h"
#include "ui_globals.h"
#include "ui_pdf.h"
#include "ui_text.h"

#include "embedded_fonts.h"

// --- The caches --------------------------------------------------------------------
//
// Values the getters return by value sit in their map directly; the ones
// they return a pointer into are boxed (the map holds a malloc'd entry),
// which keeps a returned pointer valid while later lookups add entries,
// as std::unordered_map's nodes did.

typedef struct ImageTextureEntry {
    GfxTexture2D tex;
    int generation;
    // theme_colors and theme_epoch mirror PdfTextureEntry's own pair (see
    // there for why theme_epoch matters beyond theme_colors alone).
    bool theme_colors;
    int theme_epoch;
} ImageTextureEntry;

typedef struct PdfTextureEntry {
    GfxTexture2D tex;
    int generation;
    bool theme_colors;
    int theme_epoch;
    int w, h;
} PdfTextureEntry;

typedef struct OfficeImageEntry {
    GfxTexture2D tex;
    bool ok;  // false = the stored bytes didn't decode
} OfficeImageEntry;

typedef struct FileImageEntry {
    GfxTexture2D tex;
    bool ok;  // false = load failed (missing file/bad decode)
    time_t mtime;
    int theme_epoch;  // the themed caches only
} FileImageEntry;

typedef struct ThemedImageEntry {
    GfxTexture2D tex;
    bool ok;
    int theme_epoch;
    int w, h;  // the LaTeX cache only
} ThemedImageEntry;

static bool g_tex_maps_ready;
static IntMap g_image_textures;               // buffer id -> ImageTextureEntry
static IntMap g_image_editor_textures;        // buffer id -> GfxTexture2D
static IntMap g_office_image_textures;        // (buffer id << 32 | image ref) -> OfficeImageEntry *
static StrMap g_org_inline_image_textures;    // path -> FileImageEntry *
static StrMap g_notebook_image_textures;      // image key -> GfxTexture2D *
static StrMap g_notebook_image_failed;        // image keys whose payload didn't decode
static StrMap g_data_uri_image_textures;      // uri -> GfxTexture2D *
static StrMap g_themed_data_uri_image_textures;  // uri -> ThemedImageEntry *
static StrMap g_themed_html_image_textures;   // path -> FileImageEntry *
static StrMap g_org_latex_textures;           // path -> ThemedImageEntry *
static IntMap g_pdf_page_textures;            // (pane id << 32 | page) -> PdfTextureEntry

static void tex_maps_init(void) {
    if (g_tex_maps_ready) return;
    g_tex_maps_ready = true;
    intmap_init(&g_image_textures, sizeof(ImageTextureEntry));
    intmap_init(&g_image_editor_textures, sizeof(GfxTexture2D));
    intmap_init(&g_office_image_textures, sizeof(OfficeImageEntry *));
    strmap_init(&g_org_inline_image_textures, sizeof(FileImageEntry *));
    strmap_init(&g_notebook_image_textures, sizeof(GfxTexture2D *));
    strmap_init(&g_notebook_image_failed, sizeof(char));
    strmap_init(&g_data_uri_image_textures, sizeof(GfxTexture2D *));
    strmap_init(&g_themed_data_uri_image_textures, sizeof(ThemedImageEntry *));
    strmap_init(&g_themed_html_image_textures, sizeof(FileImageEntry *));
    strmap_init(&g_org_latex_textures, sizeof(ThemedImageEntry *));
    intmap_init(&g_pdf_page_textures, sizeof(PdfTextureEntry));
}

// The boxed entry for `key`, made (zeroed, then `init` copied in) if it
// is not there yet -- std::unordered_map::operator[].
static void *box_at(StrMap *m, StrView key, const void *init, size_t size) {
    bool added = false;
    void **slot = (void **)strmap_put(m, key, &added);
    if (added) {
        *slot = xmalloc(size);
        memcpy(*slot, init, size);
    }
    return *slot;
}

static void *box_find(const StrMap *m, StrView key) {
    void **slot = (void **)strmap_get(m, key);
    return slot ? *slot : NULL;
}

static uint64_t pair_key(int a, int b) { return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b; }

static GfxColor tex_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

static GfxImage rgba_image(const unsigned char *pixels, int w, int h) {
    GfxImage img;
    memset(&img, 0, sizeof img);
    img.data = (void *)(uintptr_t)pixels;
    img.width = w;
    img.height = h;
    img.mipmaps = 1;
    img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
    return img;
}

// `count` RGBA pixels through the theme's Normal/NormalBg ramp (alpha untouched), into a new buffer.
static unsigned char *themed_rgba(const unsigned char *src, size_t count) {
    const ThemeRamp ramp = ui_make_themed_pdf_ramp(tex_hl("Normal"), tex_hl("NormalBg"));
    unsigned char *themed = (unsigned char *)xmalloc(count > 0 ? count * 4 : 1);
    theme_ramp_apply_rgba(&ramp, src, themed, count);
    return themed;
}

// stat()'s mtime for a path given as a view (a NUL-terminated copy for the call).
static bool path_mtime(StrView path, time_t *mtime) {
    Str p = STR_INIT;
    str_set(&p, path);
    struct stat st;
    memset(&st, 0, sizeof st);
    const bool ok = stat(str_cstr(&p), &st) == 0;
    str_free(&p);
    if (ok) *mtime = st.st_mtime;
    return ok;
}

// The whole file, or empty if it can't be opened (std::ifstream's behaviour).
static void read_bytes(StrView path, Str *out) {
    Str p = STR_INIT;
    str_set(&p, path);
    if (!fs_read_file(str_cstr(&p), out)) out->len = 0;
    str_free(&p);
}

static int theme_epoch_now(void) { return g_ui_editor->theme_epoch_; }

// --- Image buffers ---------------------------------------------------------------------

GfxTexture2D ui_textures_image(int buffer_id, const ImageSession *sess) {
    tex_maps_init();
    const int theme_epoch = theme_epoch_now();
    ImageTextureEntry *it = (ImageTextureEntry *)intmap_get(&g_image_textures, (uint64_t)(int64_t)buffer_id);
    if (it && it->generation == sess->decode_generation && it->theme_colors == sess->theme_colors &&
        (!sess->theme_colors || it->theme_epoch == theme_epoch)) {
        return it->tex;
    }
    const unsigned char *pixels = sess->doc->pixels;
    unsigned char *themed = NULL;
    if (sess->theme_colors) {
        themed = themed_rgba(pixels, (size_t)sess->doc->width * (size_t)sess->doc->height);
        pixels = themed;
    }
    // Copies pixel data to the GPU; the pixels stay ImageData's/`themed`'s.
    const GfxTexture2D tex = gfx_load_texture_from_image(rgba_image(pixels, sess->doc->width, sess->doc->height));
    free(themed);
    if (it) gfx_unload_texture(it->tex);  // replace a stale GPU handle rather than leak it
    ImageTextureEntry *slot = (ImageTextureEntry *)intmap_put(&g_image_textures, (uint64_t)(int64_t)buffer_id, NULL);
    const ImageTextureEntry entry = {tex, sess->decode_generation, sess->theme_colors, theme_epoch};
    *slot = entry;
    return tex;
}

GfxTexture2D ui_textures_image_editor(int buffer_id, ImageEditorSession *sess) {
    tex_maps_init();
    const bool was_dirty = sess->dirty;
    editor_imgedit_composite(sess);
    GfxTexture2D *it = (GfxTexture2D *)intmap_get(&g_image_editor_textures, (uint64_t)(int64_t)buffer_id);
    if (it) {
        if (was_dirty) gfx_update_texture(*it, sess->composite.items);
        return *it;
    }
    const GfxTexture2D tex = gfx_load_texture_from_image(rgba_image(sess->composite.items, sess->width, sess->height));
    *(GfxTexture2D *)intmap_put(&g_image_editor_textures, (uint64_t)(int64_t)buffer_id, NULL) = tex;
    return tex;
}

void ui_textures_prune_image_editor(void) {
    tex_maps_init();
    for (size_t i = 0; i < intmap_len(&g_image_editor_textures);) {
        const int buffer_id = (int)(int64_t)intmap_key_at(&g_image_editor_textures, i);
        if (editor_imgedit_find(g_ui_editor, buffer_id)) {
            i++;
            continue;
        }
        const GfxTexture2D *tex = (const GfxTexture2D *)intmap_value_at(&g_image_editor_textures, i);
        if (tex->id != 0) gfx_unload_texture(*tex);
        intmap_remove(&g_image_editor_textures, (uint64_t)(int64_t)buffer_id, NULL);  // moves the last entry to i
    }
}

// --- Office, Org, notebook and HTML images ---------------------------------------------

GfxTexture2D *ui_textures_office_image(int buffer_id, int image_ref, const unsigned char *bytes, size_t len) {
    tex_maps_init();
    const uint64_t key = pair_key(buffer_id, image_ref);
    OfficeImageEntry **found = (OfficeImageEntry **)intmap_get(&g_office_image_textures, key);
    if (found) return (*found)->ok ? &(*found)->tex : NULL;
    OfficeImageEntry *entry = (OfficeImageEntry *)xmalloc(sizeof *entry);
    memset(entry, 0, sizeof *entry);
    ImageData doc;
    image_data_init(&doc);
    entry->ok = image_data_load(&doc, bytes, len);
    if (entry->ok) entry->tex = gfx_load_texture_from_image(rgba_image(doc.pixels, doc.width, doc.height));
    image_data_free(&doc);
    *(OfficeImageEntry **)intmap_put(&g_office_image_textures, key, NULL) = entry;
    return entry->ok ? &entry->tex : NULL;
}

GfxTexture2D *ui_textures_org_inline_image(StrView path) {
    tex_maps_init();
    time_t mtime = 0;
    if (!path_mtime(path, &mtime)) return NULL;
    const FileImageEntry init = {.ok = false, .mtime = 0, .theme_epoch = -1};
    FileImageEntry *entry = (FileImageEntry *)box_at(&g_org_inline_image_textures, path, &init, sizeof init);
    if (entry->mtime == mtime) return entry->ok ? &entry->tex : NULL;

    Str bytes = STR_INIT;
    read_bytes(path, &bytes);
    const unsigned char *data = (const unsigned char *)bytes.ptr;
    ImageData doc;
    image_data_init(&doc);
    if (entry->ok) gfx_unload_texture(entry->tex);  // replace a stale GPU handle rather than leak it
    entry->ok = bytes.len > 0 && image_data_load(&doc, data, bytes.len);
    entry->mtime = mtime;
    // Not a PNG/JPEG/GIF/BMP: an SVG is drawn into pixels here (its text
    // in the office pane's Liberation Sans, the usual stand-in for the
    // Helvetica/Arial an SVG plot asks for).
    unsigned char *svg_pixels = NULL;
    int svg_w = 0, svg_h = 0;
    if (!entry->ok && svg_raster_looks_like_svg(data, bytes.len)) {
        Str err = STR_INIT;
        entry->ok = svg_raster_rasterize(data, bytes.len, &svg_pixels, &svg_w, &svg_h, &err, kLiberationSansRegularBytes.data,
                                         kLiberationSansRegularBytes.size, 4096, 0);
        str_free(&err);
        if (!entry->ok) {
            free(svg_pixels);
            svg_pixels = NULL;
        }
    }
    str_free(&bytes);
    if (!entry->ok) {
        image_data_free(&doc);
        return NULL;
    }
    // std::vector's empty(): a 0x0 rasterization counts as no SVG pixels.
    const bool use_svg = svg_pixels && (size_t)svg_w * (size_t)svg_h > 0;
    const GfxImage img = use_svg ? rgba_image(svg_pixels, svg_w, svg_h) : rgba_image(doc.pixels, doc.width, doc.height);
    entry->tex = gfx_load_texture_from_image(img);  // copies pixel data to the GPU
    free(svg_pixels);
    image_data_free(&doc);
    return &entry->tex;
}

void ui_textures_evict_org_inline_image(StrView path) {
    tex_maps_init();
    FileImageEntry *entry = (FileImageEntry *)box_find(&g_org_inline_image_textures, path);
    if (!entry) return;
    if (entry->ok) gfx_unload_texture(entry->tex);
    free(entry);
    strmap_remove(&g_org_inline_image_textures, path, NULL);
}

const GfxTexture2D *ui_textures_notebook_image(StrView image_png, StrView image_key) {
    tex_maps_init();
    if (image_png.len == 0) return NULL;
    GfxTexture2D *cached = (GfxTexture2D *)box_find(&g_notebook_image_textures, image_key);
    if (cached) return cached;
    if (strmap_has(&g_notebook_image_failed, image_key)) return NULL;
    Str bytes = STR_INIT;
    image_base64_decode(image_png, &bytes);
    ImageData doc;
    image_data_init(&doc);
    if (bytes.len == 0 || !image_data_load(&doc, (const unsigned char *)bytes.ptr, bytes.len)) {
        str_free(&bytes);
        image_data_free(&doc);
        *(char *)strmap_put(&g_notebook_image_failed, image_key, NULL) = 1;
        return NULL;
    }
    str_free(&bytes);
    const GfxTexture2D init = gfx_load_texture_from_image(rgba_image(doc.pixels, doc.width, doc.height));
    image_data_free(&doc);
    return (const GfxTexture2D *)box_at(&g_notebook_image_textures, image_key, &init, sizeof init);
}

// Getting from a "data:...;base64,..." URI to decoded pixels, shared by
// the plain and the themed data-URI caches.
static bool decode_data_uri_image(StrView uri, ImageData *doc) {
    const size_t comma = sv_find_char(uri, ',', 0);
    if (comma == SV_NPOS || sv_find(uri, SV_LIT(";base64,"), 0) == SV_NPOS) return false;
    const size_t start = comma + 1;
    Str bytes = STR_INIT;
    image_base64_decode(sv_sub(uri, start, uri.len - start), &bytes);
    const bool ok = bytes.len > 0 && image_data_load(doc, (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&bytes);
    return ok;
}

GfxTexture2D *ui_textures_data_uri_image(StrView uri) {
    tex_maps_init();
    GfxTexture2D *cached = (GfxTexture2D *)box_find(&g_data_uri_image_textures, uri);
    if (cached) return cached;
    ImageData doc;
    image_data_init(&doc);
    if (!decode_data_uri_image(uri, &doc)) {
        image_data_free(&doc);
        return NULL;
    }
    const GfxTexture2D init = gfx_load_texture_from_image(rgba_image(doc.pixels, doc.width, doc.height));
    image_data_free(&doc);
    return (GfxTexture2D *)box_at(&g_data_uri_image_textures, uri, &init, sizeof init);
}

GfxTexture2D *ui_textures_themed_data_uri_image(StrView uri) {
    tex_maps_init();
    const int theme_epoch = theme_epoch_now();
    const ThemedImageEntry init = {.ok = false, .theme_epoch = -1, .w = 0, .h = 0};
    ThemedImageEntry *entry = (ThemedImageEntry *)box_at(&g_themed_data_uri_image_textures, uri, &init, sizeof init);
    if (entry->theme_epoch == theme_epoch) return entry->ok ? &entry->tex : NULL;

    ImageData doc;
    image_data_init(&doc);
    if (entry->ok) gfx_unload_texture(entry->tex);  // replace a stale GPU handle rather than leak it
    entry->ok = decode_data_uri_image(uri, &doc);
    entry->theme_epoch = theme_epoch;
    if (!entry->ok) {
        image_data_free(&doc);
        return NULL;
    }
    // Alpha untouched -- only color channels ride the theme gradient.
    unsigned char *themed = themed_rgba(doc.pixels, (size_t)doc.width * (size_t)doc.height);
    entry->tex = gfx_load_texture_from_image(rgba_image(themed, doc.width, doc.height));
    free(themed);
    image_data_free(&doc);
    return &entry->tex;
}

GfxTexture2D *ui_textures_themed_html_image(StrView path) {
    tex_maps_init();
    time_t mtime = 0;
    if (!path_mtime(path, &mtime)) return NULL;
    const int theme_epoch = theme_epoch_now();
    const FileImageEntry init = {.ok = false, .mtime = 0, .theme_epoch = -1};
    FileImageEntry *entry = (FileImageEntry *)box_at(&g_themed_html_image_textures, path, &init, sizeof init);
    if (entry->mtime == mtime && entry->theme_epoch == theme_epoch) return entry->ok ? &entry->tex : NULL;

    Str bytes = STR_INIT;
    read_bytes(path, &bytes);
    ImageData doc;
    image_data_init(&doc);
    if (entry->ok) gfx_unload_texture(entry->tex);  // replace a stale GPU handle rather than leak it
    entry->ok = bytes.len > 0 && image_data_load(&doc, (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&bytes);
    entry->mtime = mtime;
    entry->theme_epoch = theme_epoch;
    if (!entry->ok) {
        image_data_free(&doc);
        return NULL;
    }
    unsigned char *themed = themed_rgba(doc.pixels, (size_t)doc.width * (size_t)doc.height);
    entry->tex = gfx_load_texture_from_image(rgba_image(themed, doc.width, doc.height));
    free(themed);
    image_data_free(&doc);
    return &entry->tex;
}

GfxTexture2D *ui_textures_org_latex(StrView path) {
    tex_maps_init();
    time_t mtime = 0;
    if (!path_mtime(path, &mtime)) return NULL;
    const int theme_epoch = theme_epoch_now();
    const ThemedImageEntry init = {.ok = false, .theme_epoch = -1, .w = 0, .h = 0};
    ThemedImageEntry *entry = (ThemedImageEntry *)box_at(&g_org_latex_textures, path, &init, sizeof init);
    if (entry->ok && entry->theme_epoch == theme_epoch) return &entry->tex;

    Str bytes = STR_INIT;
    read_bytes(path, &bytes);
    ImageData doc;
    image_data_init(&doc);
    const bool decoded = bytes.len > 0 && image_data_load(&doc, (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&bytes);
    if (!decoded) {
        image_data_free(&doc);
        if (entry->ok) gfx_unload_texture(entry->tex);
        *entry = init;
        return NULL;
    }

    const int w = doc.width, h = doc.height;
    const GfxColor fg = tex_hl("Normal");
    const size_t n = (size_t)w * (size_t)h;
    unsigned char *themed = (unsigned char *)xmalloc(n > 0 ? n * 4 : 1);
    for (size_t i = 0; i < n; i++) {
        const unsigned char *src = &doc.pixels[i * 4];
        const float luminance = (0.299f * (float)src[0] + 0.587f * (float)src[1] + 0.114f * (float)src[2]) / 255.0f;
        unsigned char *dst = &themed[i * 4];
        dst[0] = fg.r;
        dst[1] = fg.g;
        dst[2] = fg.b;
        dst[3] = (unsigned char)((1.0f - luminance) * (float)src[3]);
    }
    const GfxImage img = rgba_image(themed, w, h);
    if (entry->ok && entry->w == w && entry->h == h) {
        gfx_update_texture(entry->tex, img.data);
    } else {
        if (entry->ok) gfx_unload_texture(entry->tex);
        entry->tex = gfx_load_texture_from_image(img);
    }
    free(themed);
    image_data_free(&doc);
    entry->ok = true;
    entry->theme_epoch = theme_epoch;
    entry->w = w;
    entry->h = h;
    return &entry->tex;
}

// --- PDF pages -------------------------------------------------------------------------

GfxTexture2D ui_textures_pdf_page(int pane_id, int page_index, const PdfPageRaster *raster, bool theme_colors) {
    tex_maps_init();
    const int theme_epoch = theme_epoch_now();
    const uint64_t key = pair_key(pane_id, page_index);
    PdfTextureEntry *it = (PdfTextureEntry *)intmap_get(&g_pdf_page_textures, key);
    if (it && it->generation == raster->generation && it->theme_colors == theme_colors &&
        it->theme_epoch == theme_epoch) {
        return it->tex;
    }

    const unsigned char *pixels = raster->rgba.items;
    unsigned char *themed = NULL;
    if (theme_colors) {
        const ThemeRamp ramp = ui_make_themed_pdf_ramp(tex_hl("Normal"), tex_hl("NormalBg"));
        themed = (unsigned char *)xmalloc(raster->rgba.len ? raster->rgba.len : 1);
        const size_t n = (size_t)raster->w * (size_t)raster->h;
        for (size_t i = 0; i < n; i++) {
            unsigned char *dst = &themed[i * 4];
            theme_ramp_apply(&ramp, &raster->rgba.items[i * 4], dst);
            dst[3] = 255;
        }
        pixels = themed;
    }
    const GfxImage img = rgba_image(pixels, raster->w, raster->h);

    if (it && it->w == raster->w && it->h == raster->h) {
        gfx_update_texture(it->tex, img.data);
        free(themed);
        it->generation = raster->generation;
        it->theme_colors = theme_colors;
        it->theme_epoch = theme_epoch;
        return it->tex;
    }
    if (it) gfx_unload_texture(it->tex);
    const PdfTextureEntry entry = {gfx_load_texture_from_image(img), raster->generation, theme_colors, theme_epoch,
                                   raster->w, raster->h};
    free(themed);
    *(PdfTextureEntry *)intmap_put(&g_pdf_page_textures, key, NULL) = entry;
    return entry.tex;
}

static bool session_has_raster(const PdfSession *sess, int page) {
    for (size_t i = 0; i < sess->rasters.len; i++) {
        if (sess->rasters.items[i].page == page) return true;
    }
    return false;
}

void ui_textures_prune_pdf_pages(int pane_id, const PdfSession *sess) {
    tex_maps_init();
    for (size_t i = 0; i < intmap_len(&g_pdf_page_textures);) {
        const uint64_t key = intmap_key_at(&g_pdf_page_textures, i);
        const int key_pane = (int)(uint32_t)(key >> 32), key_page = (int)(uint32_t)key;
        if (key_pane == pane_id && !session_has_raster(sess, key_page)) {
            gfx_unload_texture(((const PdfTextureEntry *)intmap_value_at(&g_pdf_page_textures, i))->tex);
            intmap_remove(&g_pdf_page_textures, key, NULL);  // moves the last entry to i
        } else {
            i++;
        }
    }
}
