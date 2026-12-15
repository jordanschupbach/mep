#include "ui_state.h"

void ui_recompute_menu_label_layout(void) { RecomputeMenuLabelLayout(); }

bool IsCommandLineMode(EditorMode m) {
    return m == EDITOR_MODE_COMMAND || m == EDITOR_MODE_SEARCH_FORWARD || m == EDITOR_MODE_SEARCH_BACKWARD;
}

GfxColor ToRaylib(ThemeColor c) { return (GfxColor){c.r, c.g, c.b, c.a}; }

StrList SplitLines(StrView text) {
    StrList lines = {0};
    strlist_split(&lines, text.ptr ? text : SV_LIT(""), '\n');
    return lines;
}

Str Basename(StrView path) {
    size_t slash = sv_rfind_char(path, '/');
    return str_from(slash == SV_NPOS ? path : sv_sub(path, slash + 1, SV_NPOS));
}

static StrView span_group(uint32_t style, StrView hl) {
    if (hl.len) return hl;
    if (style & MEPML_STYLE_DIRECTIVE) return SV_LIT("Cyan");
    if (style & (MEPML_STYLE_CITE | MEPML_STYLE_LINK)) return SV_LIT("Blue");
    if (style & MEPML_STYLE_MATH) return SV_LIT("Purple");
    if (style & (MEPML_STYLE_VERBATIM | MEPML_STYLE_MONO)) return SV_LIT("Green");
    if (style & MEPML_STYLE_COMMENT) return SV_LIT("Comment");
    return SV_LIT("Normal");
}

static void draw_run(StrView text, int from, int to, uint32_t style, StrView hl, float x, float y, float scale) {
    if (to <= from) return;
    StrView piece = sv_sub(text, (size_t)from, (size_t)(to - from));
    float px = x + (float)ByteOffsetToColumn(text, from) * (g_char_width * scale);
    DrawStyledRun(piece, px, y, ByteOffsetToColumn(piece, (int)piece.len), scale, SV_LIT(""),
                  (style & MEPML_STYLE_BOLD) != 0, (style & MEPML_STYLE_ITALIC) != 0, 0.0f,
                  ResolveHlGroup(span_group(style, hl)));
}

void DrawRenderedLine(const MepmlRenderedLine *line, float x, float y, float scale) {
    StrView text = str_view(&line->text);
    int at = 0;
    for (size_t i = 0; i < line->spans.len; ++i) {
        const MepmlRenderedSpan *span = &line->spans.items[i];
        draw_run(text, at, span->col_start, 0, SV_LIT(""), x, y, scale);
        draw_run(text, span->col_start, span->col_end, span->style, str_view(&span->hl), x, y, scale);
        if (span->col_end > at) at = span->col_end;
    }
    draw_run(text, at, (int)text.len, 0, SV_LIT(""), x, y, scale);
}
