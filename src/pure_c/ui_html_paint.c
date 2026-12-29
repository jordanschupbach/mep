#include "ui_state.h"
#include "embedded_fonts.h"
#include "svg_raster.h"
#include <stdlib.h>

void DrawHtmlRun(float x, float y, const HtmlRun *run) {
    const GfxFont font = run->font ? *run->font : g_font;
    bool sheared = run->italic && !run->font;
    if (sheared) {
        gfx_push_matrix();
        float baseline_y = y + run->font_size;
        gfx_translate_matrix(x, baseline_y, 0);
        const float shear[16] = {
            1.0f, 0.0f, 0.0f, 0.0f, -0.22f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,
        };
        gfx_mult_matrix(shear);
        gfx_translate_matrix(-x, -baseline_y, 0);
    }
    gfx_draw_text_ex(font, str_cstr(&run->text), (GfxVector2){x, y}, run->font_size, run->letter_spacing, run->color);
    if (run->bold && !run->font)
        gfx_draw_text_ex(font, str_cstr(&run->text), (GfxVector2){x + 1, y}, run->font_size, run->letter_spacing,
                         run->color);
    if (sheared) gfx_pop_matrix();
    if (run->underline || run->strikethrough) {
        int text_w =
            (int)fmaxf(1.0f, gfx_measure_text_ex(font, str_cstr(&run->text), run->font_size, run->letter_spacing).x);
        if (run->underline) {
            gfx_draw_rectangle((int)(x), (int)(y + run->font_size + 2), text_w, 1, run->color);
        }
        if (run->strikethrough) {
            gfx_draw_rectangle((int)(x), (int)(y + run->font_size / 2), text_w, 1, run->color);
        }
    }
}
float HtmlRoundness(float radius_px, float w, float h) {
    float half = fminf(w, h) * 0.5f;
    return half <= 0.0f ? 0.0f : fminf(1, fmaxf(0, radius_px / half));
}
void DrawHtmlShadow(float x, float y, float w, float h, float radius_px, float blur_px, GfxColor color) {
    if (blur_px <= 0.0f || color.a == 0 || w <= 0.0f || h <= 0.0f) return;
    const int kSteps = 3;
    GfxColor step_color = color;
    step_color.a = (unsigned char)(fmaxf(1, (float)(color.a / (kSteps + 1))));
    for (int i = kSteps; i >= 1; --i) {
        float grow = blur_px * (float)(i) / (float)(kSteps);
        GfxRectangle rec = {x - grow, y - grow, w + 2.0f * grow, h + 2.0f * grow};
        gfx_draw_rectangle_rounded(rec, HtmlRoundness(radius_px + grow, rec.width, rec.height), 8, step_color);
    }
}

static StrMap labels;
static bool labels_ready;

void ClearHtmlSvgLabels(void) {
    if (!labels_ready) return;
    for (size_t i = 0; i < strmap_len(&labels); i++) {
        HtmlSvgTextTexture *t = strmap_value_at(&labels, i);
        if (t->tex.id) gfx_unload_texture(t->tex);
    }
    strmap_free(&labels);
    labels_ready = false;
}

const HtmlSvgTextTexture *HtmlRotatedSvgText(const SvgShape *shape) {
    if (!labels_ready) {
        strmap_init(&labels, sizeof(HtmlSvgTextTexture));
        labels_ready = true;
    }
    Str key = {0};
    str_appendf(&key, "%.2f|%.4f|%u,%u,%u,%u|%s|", (double)shape->font_size, (double)shape->rotation, shape->fill.r,
                shape->fill.g, shape->fill.b, shape->fill.a, str_cstr(&shape->text_anchor));
    str_append(&key, str_view(&shape->text));
    bool fresh;
    HtmlSvgTextTexture *slot = strmap_put(&labels, str_view(&key), &fresh);
    str_free(&key);
    if (!fresh) return slot->tex.id ? slot : NULL;
    *slot = (HtmlSvgTextTexture){0};
    if (strmap_len(&labels) > 512) {
        ClearHtmlSvgLabels();
        return NULL;
    }
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    if (!svg_raster_text(shape, kLiberationSansRegularBytes.data, kLiberationSansRegularBytes.size, &rgba, &w, &h,
                         &slot->left, &slot->top)) {
        free(rgba);
        return NULL;
    }
    GfxImage image = {rgba, w, h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    slot->tex = gfx_load_texture_from_image(image);
    free(rgba);
    return slot->tex.id ? slot : NULL;
}

static bool same(GfxColor a, GfxColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}
static GfxColor to_color(SvgPaint paint) {
    return (GfxColor){paint.r, paint.g, paint.b, paint.a};
}
static GfxColor color_at(const CanvasCommand *command, float x, float y) {
    GfxColor c = {command->r, command->g, command->b, command->a};
    if (command->gradient.present) canvas_gradient_color_at(&command->gradient, x, y, &c.r, &c.g, &c.b, &c.a);
    return c;
}
static void clipped(GfxRectangle bounds, float px, float py, float pw, float ph, GfxColor color) {
    float cx = bounds.x, ry = bounds.y;
    float left = fmaxf(cx, px), top_edge = fmaxf(ry, py);
    float right = fminf(cx + bounds.width, px + pw), bottom = fminf(ry + bounds.height, py + ph);
    if (right > left && bottom > top_edge)
        gfx_draw_rectangle((int)(left), (int)(top_edge), (int)(right - left), (int)(bottom - top_edge), color);
}
static GfxVector2 at(const HtmlFloatList *points, unsigned i, float x, float y, float sx, float sy) {
    return (GfxVector2){x + points->items[i * 2] * sx, y + points->items[i * 2 + 1] * sy};
}
static void paint_canvas(const HtmlLayoutCtx *ctx, HtmlCanvasRun canvas, float cx, float ry) {
    GfxRectangle bounds = {cx, ry, canvas.w, canvas.h};
    float sx = canvas.w / (float)(fmaxf(1, (float)canvas.node->canvas_width));
    float sy = canvas.h / (float)(fmaxf(1, (float)canvas.node->canvas_height));
    for (size_t command_i = 0; command_i < canvas.node->canvas_commands.len; command_i++) {
        const CanvasCommand command = canvas.node->canvas_commands.items[command_i];
        float px = cx + command.x * sx, py = ry + command.y * sy;
        float pw = command.w * sx, ph = command.h * sy;
        GfxColor color = color_at(&command, command.x + command.w / 2.0f, command.y + command.h / 2.0f);
        if (command.kind == CANVAS_FILL_RECT) {
            if (command.gradient.present) {
                float left = fmaxf(cx, px), top_edge = fmaxf(ry, py);
                float right = fminf(cx + canvas.w, px + pw), bottom = fminf(ry + canvas.h, py + ph);
                if (right > left && bottom > top_edge) {

                    float x0 = (left - cx) / sx, y0 = (top_edge - ry) / sy, x1 = (right - cx) / sx,
                          y1 = (bottom - ry) / sy;
                    gfx_draw_rectangle_gradient_ex((GfxRectangle){left, top_edge, right - left, bottom - top_edge},
                                                   color_at(&command, x0, y0), color_at(&command, x0, y1),
                                                   color_at(&command, x1, y1), color_at(&command, x1, y0));
                }
            } else
                clipped(bounds, px, py, pw, ph, color);
        } else if (command.kind == CANVAS_STROKE_RECT) {
            float lw = fmaxf(1.0f, command.line_width * (sx + sy) / 2.0f);
            clipped(bounds, px, py, pw, lw, color_at(&command, command.x + command.w / 2.0f, command.y));
            clipped(bounds, px, py + ph - lw, pw, lw,
                    color_at(&command, command.x + command.w / 2.0f, command.y + command.h));
            clipped(bounds, px, py, lw, ph, color_at(&command, command.x, command.y + command.h / 2.0f));
            clipped(bounds, px + pw - lw, py, lw, ph,
                    color_at(&command, command.x + command.w, command.y + command.h / 2.0f));
        } else if (command.kind == CANVAS_STROKE_PATH) {
            float lw = fmaxf(1.0f, command.line_width * (sx + sy) / 2.0f);
            unsigned count = (unsigned)(command.points.len / 2);
            for (unsigned i = 1; i < count; ++i) {
                GfxColor c = color;
                if (command.gradient.present) {
                    float ax, ay, bx, by;
                    ax = command.points.items[2 * (i - 1)];
                    ay = command.points.items[2 * (i - 1) + 1];
                    bx = command.points.items[2 * (i)];
                    by = command.points.items[2 * (i) + 1];
                    c = color_at(&command, (ax + bx) / 2.0f, (ay + by) / 2.0f);
                }
                gfx_draw_line_ex(at(&command.points, i - 1, cx, ry, sx, sy), at(&command.points, i, cx, ry, sx, sy), lw,
                                 c);
            }
        } else if (command.kind == CANVAS_FILL_PATH) {
            for (size_t i = 0; i + 2 < command.triangles.len; i += 3) {
                GfxColor c = color;
                if (command.gradient.present) {
                    float ax, ay, bx, by, qx, qy;
                    ax = command.points.items[2 * (command.triangles.items[i])];
                    ay = command.points.items[2 * (command.triangles.items[i]) + 1];
                    bx = command.points.items[2 * (command.triangles.items[i + 1])];
                    by = command.points.items[2 * (command.triangles.items[i + 1]) + 1];
                    qx = command.points.items[2 * (command.triangles.items[i + 2])];
                    qy = command.points.items[2 * (command.triangles.items[i + 2]) + 1];
                    c = color_at(&command, (ax + bx + qx) / 3.0f, (ay + by + qy) / 3.0f);
                }
                gfx_draw_triangle(at(&command.points, command.triangles.items[i], cx, ry, sx, sy),
                                  at(&command.points, command.triangles.items[i + 1], cx, ry, sx, sy),
                                  at(&command.points, command.triangles.items[i + 2], cx, ry, sx, sy), c);
            }
        } else if (command.kind == CANVAS_FILL_TEXT) {
            float font_px = (command.font_size > 0.0f ? command.font_size : ctx->base_font_size) * sy;
            gfx_draw_text_ex(g_font, str_cstr(&command.text), (GfxVector2){px, py - font_px}, font_px, 0,
                             color_at(&command, command.x, command.y));
        } else if (command.kind == CANVAS_IMAGE_DATA) {
            int image_w = (int)fmaxf(0.0f, command.w), image_h = (int)fmaxf(0.0f, command.h);
            for (int iy = 0; iy < image_h; ++iy)
                for (int ix = 0; ix < image_w; ++ix) {
                    size_t index = ((size_t)(iy) * (size_t)(image_w) + (size_t)(ix)) * 4U;
                    if (index + 3 >= command.pixels.len) continue;
                    clipped(bounds, px + (float)(ix)*sx, py + (float)(iy)*sy, sx, sy,
                            (GfxColor){command.pixels.items[index], command.pixels.items[index + 1],
                                       command.pixels.items[index + 2], command.pixels.items[index + 3]});
                }
        } else {
            clipped(bounds, px, py, pw, ph, ResolveHlGroup(SV_LIT("NormalBg")));
        }
    }
}

static void paint_svg(const HtmlLayoutCtx *ctx, HtmlSvgRun svg, float sx, float sy, bool theme) {
    GfxColor page_fg = theme ? ResolveHlGroup(SV_LIT("Normal")) : HtmlResolveColor(&svg.node->style, ctx);
    SvgDisplayList list;
    svg_display_list_init(&list);
    SvgPaint fg = {true, page_fg.r, page_fg.g, page_fg.b, 255};
    svg_build_display_list(svg.node, svg.w, svg.h, &fg, &list);
    for (size_t shape_i = 0; shape_i < list.shapes.len; shape_i++) {
        const SvgShape shape = list.shapes.items[shape_i];
        if (shape.kind == SVG_SHAPE_TEXT) {
            if (shape.points.len < 2) continue;
            if (shape.rotation != 0.0f) {

                const HtmlSvgTextTexture *t = HtmlRotatedSvgText(&shape);
                if (t)
                    gfx_draw_texture_ex(t->tex,
                                        (GfxVector2){roundf(sx + shape.points.items[0]) + (float)(t->left),
                                                     roundf(sy + shape.points.items[1]) + (float)(t->top)},
                                        0.0f, 1.0f, (GfxColor){255, 255, 255, 255});
                continue;
            }
            GfxVector2 size = gfx_measure_text_ex(g_font, str_cstr(&shape.text), shape.font_size, 0);
            float anchor_dx = sv_eq_cstr(str_view(&shape.text_anchor), "middle")
                                  ? -size.x / 2.0f
                                  : (sv_eq_cstr(str_view(&shape.text_anchor), "end") ? -size.x : 0.0f);
            gfx_draw_text_ex(
                g_font, str_cstr(&shape.text),
                (GfxVector2){sx + shape.points.items[0] + anchor_dx, sy + shape.points.items[1] - shape.font_size},
                shape.font_size, 0, to_color(shape.fill));
            continue;
        }
        if (shape.kind == SVG_SHAPE_POLYGON && shape.fill.present) {
            GfxColor fill = to_color(shape.fill);
            for (size_t i = 0; i + 2 < shape.triangles.len; i += 3)
                gfx_draw_triangle(at(&shape.points, shape.triangles.items[i], sx, sy, 1, 1),
                                  at(&shape.points, shape.triangles.items[i + 1], sx, sy, 1, 1),
                                  at(&shape.points, shape.triangles.items[i + 2], sx, sy, 1, 1), fill);
        }
        if (shape.stroke.present) {
            GfxColor stroke = to_color(shape.stroke);
            float width = fmaxf(1.0f, shape.stroke_width);
            unsigned count = (unsigned)(shape.points.len / 2);
            for (unsigned i = 1; i < count; ++i)
                gfx_draw_line_ex(at(&shape.points, i - 1, sx, sy, 1, 1), at(&shape.points, i, sx, sy, 1, 1), width,
                                 stroke);
            if ((shape.closed || shape.kind == SVG_SHAPE_POLYGON) && count > 2)
                gfx_draw_line_ex(at(&shape.points, count - 1, sx, sy, 1, 1), at(&shape.points, 0, sx, sy, 1, 1), width,
                                 stroke);
        }
    }

    svg_display_list_free(&list);
}
// Keep a single hint per anchor, including links split across runs or images.
static void add_link(IntMap *groups, const DomNode *node, StrView href, GfxRectangle rect, int pane, int id) {
    if (!node || !href.len) return;
    bool added;
    size_t *index = intmap_put(groups, (uintptr_t)node, &added);
    if (added) {
        *index = g_link_hint_rects.len;
        array_push(&g_link_hint_rects, ((LinkHintRect){pane, id, rect, false, -1, str_from(href)}));
        return;
    }
    GfxRectangle *r = &g_link_hint_rects.items[*index].rect;
    float right = fmaxf(r->x + r->width, rect.x + rect.width), bottom = fmaxf(r->y + r->height, rect.y + rect.height);
    r->x = fminf(r->x, rect.x);
    r->y = fminf(r->y, rect.y);
    r->width = right - r->x;
    r->height = bottom - r->y;
}
void PaintHtmlLayout(const HtmlLayout *layout, const HtmlLayoutCtx *ctx, float x, float pad, float top, float content_y,
                     float content_h, bool theme, int pane_id, int buffer_id, bool interactive) {

    IntMap links = UI_INTMAP_INIT(size_t);
    const DomNode *focused = interactive ? ed_html_focused_field(&g_editor, buffer_id) : NULL;
    for (size_t bg_i = 0; bg_i < layout->backgrounds.len; bg_i++) {
        const HtmlBgRect bg = layout->backgrounds.items[bg_i];
        float ry = top + bg.y;
        if (ry + bg.h < content_y || ry > content_y + content_h) continue;
        float rx = x + pad + bg.x;
        if (bg.shadow_blur > 0.0f) DrawHtmlShadow(rx, ry, bg.w, bg.h, bg.radius, bg.shadow_blur, bg.shadow);
        if ((theme && bg.color.a == 255) || bg.color.a == 0) continue;
        if (bg.radius > 0.0f)
            gfx_draw_rectangle_rounded((GfxRectangle){rx, ry, bg.w, bg.h}, HtmlRoundness(bg.radius, bg.w, bg.h), 8,
                                       bg.color);
        else
            gfx_draw_rectangle((int)(rx), (int)(ry), (int)(bg.w), (int)(bg.h), bg.color);
    }
    GfxColor theme_border = ResolveHlGroup(SV_LIT("Border"));
    for (size_t br_i = 0; br_i < layout->borders.len; br_i++) {
        const HtmlBorderRect br = layout->borders.items[br_i];
        float ry = top + br.y;
        if (ry + br.h < content_y || ry > content_y + content_h) continue;
        float bx = x + pad + br.x;
        if (br.radius > 0.0f && br.top_w > 0.0f && br.top_w == br.bottom_w && br.top_w == br.left_w &&
            br.top_w == br.right_w) {
            if (theme || (same(br.top_c, br.bottom_c) && same(br.top_c, br.left_c) && same(br.top_c, br.right_c))) {
                gfx_draw_rectangle_rounded_lines_ex((GfxRectangle){bx, ry, br.w, br.h},
                                                    HtmlRoundness(br.radius, br.w, br.h), 8, br.top_w,
                                                    theme ? theme_border : br.top_c);
                continue;
            }
        }
        if (br.top_w > 0.0f)
            gfx_draw_rectangle((int)(bx), (int)(ry), (int)(br.w), (int)(br.top_w), theme ? theme_border : br.top_c);
        if (br.bottom_w > 0.0f)
            gfx_draw_rectangle((int)(bx), (int)(ry + br.h - br.bottom_w), (int)(br.w), (int)(br.bottom_w),
                               theme ? theme_border : br.bottom_c);
        if (br.left_w > 0.0f)
            gfx_draw_rectangle((int)(bx), (int)(ry), (int)(br.left_w), (int)(br.h), theme ? theme_border : br.left_c);
        if (br.right_w > 0.0f)
            gfx_draw_rectangle((int)(bx + br.w - br.right_w), (int)(ry), (int)(br.right_w), (int)(br.h),
                               theme ? theme_border : br.right_c);
    }
    for (size_t canvas_i = 0; canvas_i < layout->canvases.len; canvas_i++) {
        const HtmlCanvasRun canvas = layout->canvases.items[canvas_i];
        if (!canvas.node) continue;
        float ry = top + canvas.y;
        if (ry + canvas.h < content_y || ry > content_y + content_h) continue;
        float cx = x + pad + canvas.x;

        paint_canvas(ctx, canvas, cx, ry);
    }
    for (size_t svg_i = 0; svg_i < layout->svgs.len; svg_i++) {
        const HtmlSvgRun svg = layout->svgs.items[svg_i];
        if (!svg.node) continue;
        float sy = top + svg.y;
        if (sy + svg.h < content_y || sy > content_y + content_h) continue;
        float sx = x + pad + svg.x;

        paint_svg(ctx, svg, sx, sy, theme);
    }
    for (size_t r_i = 0; r_i < layout->rules.len; r_i++) {
        const HtmlRule r = layout->rules.items[r_i];
        float ry = top + r.y;
        if (ry < content_y - 4 || ry > content_y + content_h + 4) continue;
        gfx_draw_line((int)(x + pad + r.x), (int)(ry), (int)(x + pad + r.x + r.w), (int)(ry),
                      ResolveHlGroup(SV_LIT("Border")));
    }
    GfxColor theme_fg = ResolveHlGroup(SV_LIT("Normal"));
    for (size_t run_i = 0; run_i < layout->runs.len; run_i++) {
        const HtmlRun run = layout->runs.items[run_i];
        float ry = top + run.y;
        if (ry + run.font_size < content_y || ry > content_y + content_h) continue; // cheap vertical culling
        if (!theme) {
            DrawHtmlRun(x + pad + run.x, ry, &run);
        } else {
            HtmlRun themed_run = run;
            themed_run.color = theme_fg;
            DrawHtmlRun(x + pad + run.x, ry, &themed_run);
        }
        if (interactive && (run.node || run.link_href.len)) {
            GfxFont font = run.font ? *run.font : g_font;
            float rw = gfx_measure_text_ex(font, str_cstr(&run.text), run.font_size, run.letter_spacing).x;
            GfxRectangle rect = {x + pad + run.x, ry, rw, run.font_size};
            add_link(&links, run.link_node, str_view(&run.link_href), rect, pane_id, buffer_id);
            if (run.node) {
                rect.height *= 1.2f;
                array_push(&g_html_click_rects,
                           ((HtmlClickRect){pane_id, buffer_id, rect, run.node, str_from(str_view(&run.link_href))}));
                if (run.node == focused && fmod(gfx_get_time(), 1) < 0.6) {
                    float caret = rect.x + rw - gfx_measure_text_ex(font, "]", run.font_size, 0).x;
                    gfx_draw_rectangle((int)caret, (int)ry, 2, (int)run.font_size, ResolveHlGroup(SV_LIT("Cursor")));
                }
            }
        }
    }
    for (size_t img_i = 0; img_i < layout->images.len; img_i++) {
        const HtmlImageRun img = layout->images.items[img_i];
        float ry = top + img.y;
        if (ry + img.h < content_y || ry > content_y + content_h) continue;

        StrView path = str_view(&img.path);
        bool is_data_uri = sv_starts_with(path, SV_LIT("data:"));
        const GfxTexture2D *tex =
            is_data_uri ? (theme ? GetOrLoadThemedDataUriImageTexture(path) : GetOrLoadDataUriImageTexture(path))
            : theme     ? GetOrLoadThemedHtmlImageTexture(path)
                        : GetOrLoadOrgInlineImageTexture(path);
        if (!tex) continue; // e.g. the file was removed/moved since layout ran this same frame
        GfxRectangle src = {0, 0, (float)(tex->width), (float)(tex->height)};
        GfxRectangle dst = {x + pad + img.x, ry, img.w, img.h};
        gfx_draw_texture_pro(*tex, src, dst, (GfxVector2){0, 0}, 0.0f, (GfxColor)GFX_WHITE_INIT);
        if (interactive) add_link(&links, img.link_node, str_view(&img.link_href), dst, pane_id, buffer_id);
    }
    intmap_free(&links);
    for (size_t m_i = 0; m_i < layout->math_runs.len; m_i++) {
        const HtmlMathRun m = layout->math_runs.items[m_i];
        float ry = top + m.y;
        if (ry + m.layout.height < content_y || ry > content_y + content_h) continue;
        DrawMathLayout(x + pad + m.x, ry, &m.layout, theme ? theme_fg : m.color);
    }
}
