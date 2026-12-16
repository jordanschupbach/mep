#include "ui_state.h"
#include "base/sort.h"

static int compare_runs(const void *a, const void *b, void *horizontal) {
    const HtmlRun *l = *(const HtmlRun *const *)a, *r = *(const HtmlRun *const *)b;
    float delta = horizontal ? l->x - r->x : l->y - r->y;
    return (delta > 0) - (delta < 0);
}
static void space_at(HtmlTextLine *line, float x) {
    if (line->text.len && line->text.ptr[line->text.len - 1] != ' ') {
        str_push(&line->text, ' ');
        array_push(&line->xs, x);
    }
}
HtmlTextLineList HtmlLayoutTextLines(const HtmlLayout *layout) {
    ARRAY(const HtmlRun *) runs = {0};
    for (size_t i = 0; i < layout->runs.len; i++) {
        const HtmlRun *r = &layout->runs.items[i];
        if (sv_trim(str_view(&r->text)).len) array_push(&runs, r);
    }
    sort_stable(runs.items, runs.len, sizeof *runs.items, compare_runs, NULL);
    HtmlTextLineList out = {0};
    Str prefix = {0};
    for (size_t i = 0, j; i < runs.len; i = j) {
        float mid = runs.items[i]->y + runs.items[i]->font_size * 0.6f;
        for (j = i + 1; j < runs.len && runs.items[j]->y <= mid; j++) {
        }
        sort_stable(runs.items + i, j - i, sizeof *runs.items, compare_runs, &runs);
        HtmlTextLine line = {0};
        float top = runs.items[i]->y, bottom = top, end = runs.items[i]->x;
        for (size_t k = i; k < j; k++) {
            const HtmlRun *r = runs.items[k];
            GfxFont font = r->font ? *r->font : g_font;
            if (k > i && r->x - end > r->font_size * 0.1f) space_at(&line, end);
            StrView text = str_view(&r->text);
            // Matches use byte indices. All bytes of a UTF-8 character share its leading edge.
            for (size_t b = 0; b < text.len;) {
                size_t len = 1;
                while (b + len < text.len && ((unsigned char)text.ptr[b + len] & 0xc0) == 0x80)
                    len++;
                str_set(&prefix, sv_sub(text, 0, b));
                float x =
                    r->x + (b ? gfx_measure_text_ex(font, str_cstr(&prefix), r->font_size, r->letter_spacing).x : 0);
                char c = text.ptr[b];
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
                    space_at(&line, x);
                else {
                    str_append(&line.text, sv_sub(text, b, len));
                    for (size_t s = 0; s < len; s++)
                        array_push(&line.xs, x);
                }
                b += len;
            }
            end = r->x + gfx_measure_text_ex(font, str_cstr(&r->text), r->font_size, r->letter_spacing).x;
            top = fminf(top, r->y);
            bottom = fmaxf(bottom, r->y + 1.25f * r->font_size);
        }
        if (line.text.len && line.text.ptr[line.text.len - 1] == ' ') {
            end = line.xs.items[--line.xs.len];
            str_truncate(&line.text, line.text.len - 1);
        }
        if (line.text.len) {
            array_push(&line.xs, end);
            line.x = line.xs.items[0];
            line.y = top;
            line.w = end - line.x;
            line.h = bottom - top;
            array_push(&out, line);
        } else
            html_text_line_free(&line);
    }
    str_free(&prefix);
    array_free(&runs);
    return out;
}
void DrawHtmlMatches(const HtmlMatchList *matches, int current, float ox, float oy, float top, float bottom) {
    GfxColor color = ResolveHlGroup(SV_LIT("IncSearch"));
    for (size_t i = 0; i < matches->len; i++) {
        const HtmlMatch *m = &matches->items[i];
        for (size_t j = 0; j < m->rects.len; j++) {
            HtmlMatchRect r = m->rects.items[j];
            if (oy + r.y + r.h < top || oy + r.y > bottom) continue;
            GfxRectangle box = {ox + r.x - 1, oy + r.y, r.w + 2, r.h};
            color.a = (int)i == current ? 120 : 60;
            gfx_draw_rectangle_rec(box, color);
            if ((int)i == current) {
                color.a = 255;
                gfx_draw_rectangle_lines_ex(box, 2, color);
            }
        }
    }
}
