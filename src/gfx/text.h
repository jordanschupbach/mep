#ifndef MEP_GFX_TEXT_H
#define MEP_GFX_TEXT_H

// Facade over GfxTextBackend (see gfx/backend.h). `gfx::Font` mirrors
// raylib's Font shape field-for-field (see gfx/types.h), so main.cpp's
// font-atlas setup (ApplyFontSize, StartIconFontBakeAsync) and the
// DrawLineFast fast-path glyph blit both port by prefixing calls with
// `gfx::` and reading the exact same fields (baseSize, glyphPadding,
// glyphs[i].offsetX/offsetY, recs[i].x/y/width/height, texture).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "gfx/backend.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

GfxFont gfx_load_font_from_memory(const char *file_type, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count);
void gfx_unload_font(GfxFont font);
void gfx_set_texture_filter(GfxTexture2D texture, GfxTextureFilter filter);
GfxGlyphInfo *gfx_load_font_data(const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count);
GfxImage gfx_gen_image_font_atlas(const GfxGlyphInfo *glyphs, GfxRectangle * *glyph_recs, int glyph_count, int font_size, int padding);
void gfx_unload_font_data(GfxGlyphInfo *glyphs, int glyph_count);
void gfx_free_glyph_rects(GfxRectangle *recs);
int gfx_get_glyph_index(GfxFont font, int codepoint);
GfxVector2 gfx_measure_text_ex(GfxFont font, const char *text, float font_size, float spacing);
void gfx_draw_text_ex(GfxFont font, const char *text, GfxVector2 position, float font_size, float spacing, GfxColor tint);
void gfx_draw_text_codepoint(GfxFont font, int codepoint, GfxVector2 position, float font_size, GfxColor tint);
int gfx_get_codepoint_next(const char *text, int *codepoint_size);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---

namespace gfx {
inline Font LoadFontFromMemory(const char *file_type, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    return gfx_load_font_from_memory(file_type, file_data, data_size, font_size, codepoints, codepoint_count);
}
inline void UnloadFont(Font font) {
    gfx_unload_font(font);
}
inline void SetTextureFilter(Texture2D texture, TextureFilter filter) {
    gfx_set_texture_filter(texture, static_cast<GfxTextureFilter>(filter));
}
inline GlyphInfo * LoadFontData(const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count) {
    return gfx_load_font_data(file_data, data_size, font_size, codepoints, codepoint_count);
}
inline Image GenImageFontAtlas(const GlyphInfo *glyphs, Rectangle * *glyph_recs, int glyph_count, int font_size, int padding) {
    return gfx_gen_image_font_atlas(glyphs, glyph_recs, glyph_count, font_size, padding);
}
inline void UnloadFontData(GlyphInfo *glyphs, int glyph_count) {
    gfx_unload_font_data(glyphs, glyph_count);
}
inline void FreeGlyphRects(Rectangle *recs) {
    gfx_free_glyph_rects(recs);
}
inline int GetGlyphIndex(Font font, int codepoint) {
    return gfx_get_glyph_index(font, codepoint);
}
inline Vector2 MeasureTextEx(Font font, const char *text, float font_size, float spacing) {
    return gfx_measure_text_ex(font, text, font_size, spacing);
}
inline void DrawTextEx(Font font, const char *text, Vector2 position, float font_size, float spacing, Color tint) {
    gfx_draw_text_ex(font, text, position, font_size, spacing, tint);
}
inline void DrawTextCodepoint(Font font, int codepoint, Vector2 position, float font_size, Color tint) {
    gfx_draw_text_codepoint(font, codepoint, position, font_size, tint);
}
inline int GetCodepointNext(const char *text, int *codepoint_size) {
    return gfx_get_codepoint_next(text, codepoint_size);
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_TEXT_H
