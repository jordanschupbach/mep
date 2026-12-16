#ifndef MEP_GFX_TEXT_H
#define MEP_GFX_TEXT_H

// Facade over GfxTextBackend (see gfx/backend.h). `GfxFont` mirrors
// raylib's Font shape field-for-field (see gfx/types.h), so the UI's
// font-atlas setup (ApplyFontSize, StartIconFontBakeAsync) and the
// DrawLineFast fast-path glyph blit both port by calling the gfx_*
// equivalents and reading the exact same fields (baseSize, glyphPadding,
// glyphs[i].offsetX/offsetY, recs[i].x/y/width/height, texture).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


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


#endif  // MEP_GFX_TEXT_H
