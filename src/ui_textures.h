#ifndef MEP_UI_TEXTURES_H
#define MEP_UI_TEXTURES_H

// GPU texture caches for images, office/Org/notebook images, data URIs,
// themed HTML images, Org LaTeX and PDF pages.
//
// Every cache is filled lazily by its ui_textures_* getter and lives for
// the process (apart from the evictions below). Getters that return a
// pointer return one into a heap-allocated entry, so it stays valid while
// other entries are added; it is invalidated only by that entry's own
// eviction.

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "editor_image.h"
#include "editor_imgedit.h"
#include "editor_pdf.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Lazily uploads an ImageSession's decoded RGBA8 pixels as a GPU texture -- recolored
 * through the themed-PDF ramp first when sess->theme_colors is set, same as a themed PDF page or
 * HTML <img> -- caching the result per buffer id (and decode_generation/theme_colors/theme
 * epoch). `sess->doc` is decoded once by Editor::OpenImageInPlace for most buffers, so most never
 * re-upload once cached; the generation check is for the same-path-reopen exception.
 * @param buffer_id Id of the buffer the image session belongs to, used as the cache key.
 * @param sess The image session whose decoded pixels should be uploaded.
 * @return The cached or newly-uploaded GPU texture.
 */
MEP_BEGIN_C_STRUCT_RETURNS
GfxTexture2D ui_textures_image(int buffer_id, const ImageSession *sess);
MEP_END_C_STRUCT_RETURNS

/**
 * @brief Lazily uploads (and keeps up to date) an ImageEditorSession's flattened composite as a
 * GPU texture, cached per buffer id.
 * @param buffer_id Id of the buffer the image-editor session belongs to, used as the cache key.
 * @param sess The image-editor session to composite and upload.
 * @return The cached (or freshly re-uploaded) GPU texture.
 */
MEP_BEGIN_C_STRUCT_RETURNS
GfxTexture2D ui_textures_image_editor(int buffer_id, ImageEditorSession *sess);
MEP_END_C_STRUCT_RETURNS

/** @brief Unloads and drops the image-editor textures whose buffer no longer has a session. */
void ui_textures_prune_image_editor(void);

/**
 * @brief Lazily decodes and GPU-uploads an embedded office-document image, cached by
 * (buffer_id, image_ref). A failed decode is cached too.
 * @param buffer_id Id of the buffer the image belongs to.
 * @param image_ref Index of the image within that buffer's document.
 * @param bytes The embedded image's raw bytes, decoded on a cache miss.
 * @param len Size of `bytes`.
 * @return The cached texture, or NULL if the bytes failed to decode.
 */
GfxTexture2D *ui_textures_office_image(int buffer_id, int image_ref, const unsigned char *bytes, size_t len);

/**
 * @brief Lazily loads and GPU-uploads an inline image (an Org [[file:path]] link target, an
 * HTML <img>), mtime-cached so an on-disk change (a re-run org-babel :file block) reloads it. An
 * SVG is rasterized, its text in Liberation Sans. Native file I/O only.
 * @param path Filesystem path to the image file.
 * @return The cached texture, or NULL if the file can't be stat'd, read, or decoded.
 */
GfxTexture2D *ui_textures_org_inline_image(StrView path);

/**
 * @brief Drops and unloads any cached texture for `path`, so the next ui_textures_org_inline_image
 * call reloads unconditionally (mep.org_image_invalidate, after an org-babel :file block: a
 * failure cached while the block was still writing the file can carry the final file's mtime).
 */
void ui_textures_evict_org_inline_image(StrView path);

/**
 * @brief Lazily decodes and GPU-uploads a notebook output's base64 PNG, cached by its content key.
 * @param image_png The base64 payload (empty: no image).
 * @param image_key The payload's content hash, the cache key.
 * @return The cached texture, or NULL if the payload doesn't decode (remembered).
 */
const GfxTexture2D *ui_textures_notebook_image(StrView image_png, StrView image_key);

/**
 * @brief Lazily base64-decodes and GPU-uploads a "data:image/...;base64,..." <img> src, cached
 * for good by the full URI (inline data never changes).
 * @return The cached texture, or NULL if `uri` isn't a decodable base64 image.
 */
GfxTexture2D *ui_textures_data_uri_image(StrView uri);

/** @brief ui_textures_data_uri_image recolored through the theme ramp, re-uploaded when the theme changes. */
GfxTexture2D *ui_textures_themed_data_uri_image(StrView uri);

/**
 * @brief Lazily loads, theme-recolors and GPU-uploads a local <img> for an HTML pane in
 * theme-colors mode; reloaded when the file's mtime or the theme changes.
 * @return The cached texture, or NULL on the same conditions as ui_textures_org_inline_image.
 */
GfxTexture2D *ui_textures_themed_html_image(StrView path);

/**
 * @brief Loads an Org LaTeX preview PNG as a texture in the theme's foreground color (alpha from
 * the rendering's darkness), cached by path and re-tinted when the theme changes.
 * @return The cached texture, or NULL if the file can't be stat'd, read or decoded.
 */
GfxTexture2D *ui_textures_org_latex(StrView path);

/**
 * @brief The GPU texture of one rasterized PDF page of a pane, re-uploaded (in place when the
 * size is unchanged) when the raster's generation, the theme colors or the theme changes.
 */
MEP_BEGIN_C_STRUCT_RETURNS
GfxTexture2D ui_textures_pdf_page(int pane_id, int page_index, const PdfPageRaster *raster, bool theme_colors);
MEP_END_C_STRUCT_RETURNS

/** @brief Unloads the pane's page textures whose page is no longer in `sess`'s raster window. */
void ui_textures_prune_pdf_pages(int pane_id, const PdfSession *sess);

#ifdef __cplusplus
}
#endif

#endif
