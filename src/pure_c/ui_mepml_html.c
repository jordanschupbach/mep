// HTML fragments embedded in MEPML output and previews share the editor's
// fonts and row grid. They do not create browser panes or navigation state.
#include "ui_state.h"
#include <stdlib.h>

typedef struct {
    Str html, base_dir;
    HtmlDoc doc;
} ResultDoc;

// DOM nodes refer back to their document, so never move a cached document.
static ResultDoc *results[33];
static size_t result_count;

void ClearMepmlHtmlCache(void) {
    intmap_clear(&g_html_max_content);
    while (result_count) {
        ResultDoc *result = results[--result_count];
        html_doc_free(&result->doc);
        str_free(&result->html);
        str_free(&result->base_dir);
        free(result);
    }
}

const HtmlDoc *MepmlHtmlDoc(StrView html, StrView base_dir) {
    for (size_t i = 0; i < result_count; i++) {
        ResultDoc *result = results[i];
        if (sv_eq(str_view(&result->html), html) && sv_eq(str_view(&result->base_dir), base_dir)) return &result->doc;
    }
    if (result_count == sizeof results / sizeof *results) ClearMepmlHtmlCache();
    ResultDoc *result = calloc(1, sizeof *result);
    if (!result) abort();
    result->html = str_from(html);
    result->base_dir = str_from(base_dir);
    html_doc_init(&result->doc);
    html_parse(html, &result->doc, true, true);
    html_load_local_resources(&result->doc, base_dir);
    html_compute_styles(&result->doc);
    results[result_count++] = result;
    return &result->doc;
}

HtmlLayoutCtx MepmlHtmlCtx(StrView base_dir, int cols) {
    HtmlLayoutCtx ctx = HTML_LAYOUT_CTX_INIT;
    ctx.layout_width = fmaxf(50, (float)cols * g_char_width - 2 * kMepmlHtmlPad);
    ctx.base_font_size = g_font_size;
    ctx.default_color = ResolveHlGroup(SV_LIT("Normal"));
    ctx.base_dir = base_dir;
    return ctx;
}

static void free_run(HtmlRun *run) {
    str_free(&run->text);
    str_free(&run->link_href);
}

void HtmlLayoutFree(HtmlLayout *layout) {
    if (!layout) return;
    for (size_t i = 0; i < layout->runs.len; i++)
        free_run(&layout->runs.items[i]);
    for (size_t i = 0; i < layout->images.len; i++) {
        str_free(&layout->images.items[i].path);
        str_free(&layout->images.items[i].link_href);
    }
    for (size_t i = 0; i < layout->math_runs.len; i++)
        ui_math_layout_free(&layout->math_runs.items[i].layout);
    for (size_t i = 0; i < layout->fixed_layers.len; i++) {
        HtmlFixedLayer *layer = layout->fixed_layers.items[i];
        HtmlLayoutFree(layer->content);
        free(layer->content);
        free(layer);
    }
    array_free(&layout->runs);
    array_free(&layout->boxes);
    array_free(&layout->rules);
    array_free(&layout->images);
    array_free(&layout->math_runs);
    array_free(&layout->canvases);
    array_free(&layout->svgs);
    array_free(&layout->backgrounds);
    array_free(&layout->borders);
    array_free(&layout->fixed_layers);
    *layout = (HtmlLayout){0};
}

void HtmlPendingWordFree(HtmlPendingWord *word) {
    str_free(&word->text);
    str_free(&word->image_path);
    str_free(&word->link_href);
    ui_math_layout_free(&word->math);
    HtmlLayoutFree(word->box_layout);
    free(word->box_layout);
    *word = (HtmlPendingWord){0};
}

void HtmlAppendShifted(HtmlLayout *to, HtmlLayout *from, float dx, float dy) {
    for (size_t i = 0; i < from->boxes.len; i++) {
        HtmlHitBox b = from->boxes.items[i];
        DomNode *node = b.node;
        if (node && node->layout_x >= b.x - 0.5f && node->layout_x <= b.x + b.w + 0.5f &&
            node->layout_y >= b.y - 0.5f && node->layout_y <= b.y + b.h + 0.5f) {
            node->layout_x += dx;
            node->layout_y += dy;
        }
    }
#define MOVE_RUNS(field)                                                                                               \
    do {                                                                                                               \
        for (size_t i = 0; i < from->field.len; i++) {                                                                 \
            from->field.items[i].x += dx;                                                                              \
            from->field.items[i].y += dy;                                                                              \
            array_push(&to->field, from->field.items[i]);                                                              \
        }                                                                                                              \
        from->field.len = 0;                                                                                           \
    } while (0)
    MOVE_RUNS(runs);
    MOVE_RUNS(boxes);
    MOVE_RUNS(rules);
    MOVE_RUNS(images);
    MOVE_RUNS(math_runs);
    MOVE_RUNS(canvases);
    MOVE_RUNS(svgs);
    MOVE_RUNS(backgrounds);
    MOVE_RUNS(borders);
#undef MOVE_RUNS
    for (size_t i = 0; i < from->fixed_layers.len; i++)
        array_push(&to->fixed_layers, from->fixed_layers.items[i]);
    from->fixed_layers.len = 0;
}

float HtmlLineHeight(float size) {
    return size + 6;
}

float ResolveCssLength(const CssLength *length, float font_size, float width, float rem) {
    if (!length->set || length->auto_value) return 0;
    switch (length->unit) {
        case CSS_UNIT_PX: return length->value * (rem / 16);
        case CSS_UNIT_PERCENT: return width * length->value / 100;
        case CSS_UNIT_EM: return font_size * length->value;
        case CSS_UNIT_REM: return rem * length->value;
        case CSS_UNIT_VW: return g_css_viewport_w * length->value / 100;
        case CSS_UNIT_VH: return g_css_viewport_h * length->value / 100;
    }
    return 0;
}

GfxColor HtmlResolveColor(const ComputedStyle *style, const HtmlLayoutCtx *ctx) {
    if (!style->has_color) return ctx->default_color;
    return (GfxColor){style->color_r, style->color_g, style->color_b, 255};
}

const GfxFont *HtmlFontFor(const ComputedStyle *style) {
    if (style->font_family == HTML_FAMILY_MONO) return &g_font;
    if (style->font_family == HTML_FAMILY_SERIF) {
        if (style->bold) return style->italic ? &g_office_font_serif_bolditalic : &g_office_font_serif_bold;
        return style->italic ? &g_office_font_serif_italic : &g_office_font_serif_regular;
    }
    if (style->bold) return style->italic ? &g_office_font_bolditalic : &g_office_font_bold;
    return style->italic ? &g_office_font_italic : &g_office_font_regular;
}

static void drop_hidden_runs(HtmlLayout *layout) {
    size_t kept = 0;
    for (size_t i = 0; i < layout->runs.len; i++) {
        HtmlRun *run = &layout->runs.items[i];
        const DomNode *n = run->node;
        if (n && (n->style.visibility_hidden || n->style.faded))
            free_run(run);
        else
            layout->runs.items[kept++] = *run;
    }
    layout->runs.len = kept;
}

HtmlLayout LayoutHtmlDoc(const HtmlDoc *doc, const HtmlLayoutCtx *ctx) {
    HtmlLayout layout = {0};
    if (!doc->root) return layout;
    g_css_viewport_w = ctx->viewport_w;
    g_css_viewport_h = ctx->viewport_h;
    intmap_clear(&g_html_max_content);
    float y = 0;
    for (size_t i = 0; i < doc->root->children.len; i++) {
        DomNode *child = doc->root->children.items[i];
        if (child->type == DOM_ELEMENT && !child->style.display_none) HtmlLayoutBlock(child, 0, &y, ctx, &layout);
    }
    layout.total_height = y + layout.pending_margin_bottom;
    drop_hidden_runs(&layout);
    for (size_t i = 0; i < layout.fixed_layers.len; i++)
        drop_hidden_runs(layout.fixed_layers.items[i]->content);
    return layout;
}

int MeasureMepmlHtml(StrView html, StrView base_dir, int cols) {
    HtmlLayoutCtx ctx = MepmlHtmlCtx(base_dir, cols);
    HtmlLayout layout = LayoutHtmlDoc(MepmlHtmlDoc(html, base_dir), &ctx);
    float height = layout.total_height + kMepmlHtmlPad * 2;
    HtmlLayoutFree(&layout);
    int rows = (int)ceilf(height / (float)(LineHeight()));
    return rows > 0 ? rows : 1;
}

void DrawMepmlHtmlResult(const OrgLatexRender *render, float x, float y, float h) {
    StrView base_dir = str_view(&render->base_dir);
    HtmlLayoutCtx ctx = MepmlHtmlCtx(base_dir, render->html_cols);
    HtmlLayout layout = LayoutHtmlDoc(MepmlHtmlDoc(str_view(&render->html), base_dir), &ctx);
    PaintHtmlLayout(&layout, &ctx, x, kMepmlHtmlPad, y + kMepmlHtmlPad, y, h, false, -1, -1, false);
    HtmlLayoutFree(&layout);
}
