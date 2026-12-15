// Window-system hooks for the headless editor test and benchmarks.
#include "pure_c/ui_state.h"

float GetCharWidthPx(void) { return 8; }
float GetFontSizePx(void) { return 16; }
void SetFontSizePx(float px) { (void)px; }
bool MathRenderFastPng(StrView tex, float size, StrView path) {
    (void)tex;
    (void)size;
    (void)path;
    return false;
}
void InvalidateOrgInlineImageTexture(StrView path) { (void)path; }
