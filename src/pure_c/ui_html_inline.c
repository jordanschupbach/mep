#include "ui_html_internal.h"
#include "base/fs.h"
#include "base64.h"
#include "url_util.h"
#include <string.h>

static StrMap remote_images;
static bool remote_ready;

void ClearHtmlRemoteImages(void) {
    if (!remote_ready) return;
    for (size_t i = 0; i < strmap_len(&remote_images); i++)
        str_free(strmap_value_at(&remote_images, i));
    strmap_free(&remote_images);
    remote_ready = false;
}

// Keep fetched images in the existing data-URI texture cache. An editor
// without a URL fetcher still renders local and self-contained images.
Str CachedRemoteImagePath(StrView url) {
    if (!html_have_url_fetcher()) return (Str){0};
    if (!remote_ready) {
        strmap_init(&remote_images, sizeof(Str));
        remote_ready = true;
    }
    bool fresh;
    Str *path = strmap_put(&remote_images, url, &fresh);
    if (fresh) {
        *path = (Str){0};
        HtmlFetchResponse response;
        html_fetch_response_init(&response);
        if (html_fetch_url(url, &response) && response.status == 200 && response.body.len) {
            Str data = {0};
            base64_encode(&data, (const unsigned char *)response.body.ptr, response.body.len);
            str_append_cstr(path, "data:");
            StrView mime = str_view(&response.content_type);
            if (!sv_starts_with(mime, SV_LIT("image/"))) mime = SV_LIT("image/png");
            size_t semi = sv_find_char(mime, ';', 0);
            str_append(path, sv_sub(mime, 0, semi));
            str_append_cstr(path, ";base64,");
            str_append(path, str_view(&data));
            str_free(&data);
        }
        html_fetch_response_free(&response);
    }
    return str_from(str_view(path));
}

Str ResolveHtmlImagePath(StrView src, StrView base_dir) {
    if (!src.len || sv_starts_with(src, SV_LIT("data:"))) return str_from(src);
    if (url_is_http(src)) return CachedRemoteImagePath(src);
    if (url_is_http(base_dir)) {
        Str url = url_resolve(base_dir, src);
        Str result = CachedRemoteImagePath(str_view(&url));
        str_free(&url);
        return result;
    }
    if (src.ptr[0] == '/' || !base_dir.len) return str_from(src);
    Str result = str_from(base_dir);
    str_push(&result, '/');
    str_append(&result, src);
    return result;
}

static void scan_options(DomNode *parent, DomNode **first, DomNode **selected) {
    for (size_t i = 0; i < parent->children.len; i++) {
        DomNode *child = parent->children.items[i];
        if (child->type != DOM_ELEMENT) continue;
        if (!html_tag(child, "option")) {
            scan_options(child, first, selected);
            continue;
        }
        if (!*first) *first = child;
        const Str *live = dom_attr(child, "\x01selected");
        if (live ? sv_eq_cstr(str_view(live), "1") : dom_has_attr(child, "selected") && !*selected) *selected = child;
    }
}

static void generated_text(HtmlPendingWordList *out, StrView text, const ComputedStyle *style, const HtmlLayoutCtx *ctx,
                           bool styled) {
    if (!text.len) return;
    HtmlPendingWord word = {.text = SubstituteHtmlIconGlyphs(text),
                            .font_size = ctx->base_font_size * style->font_scale,
                            .color = HtmlResolveColor(style, ctx),
                            .bold = styled && style->bold,
                            .italic = styled && style->italic,
                            .font = HtmlFontFor(style)};
    array_push(out, word);
}

static bool replaced_node(const DomNode *c) {
    return html_tag(c, "img") || html_tag(c, "input") || html_tag(c, "button") || html_tag(c, "select") ||
           html_tag(c, "textarea") || html_tag(c, "svg") || html_tag(c, "canvas") || html_tag(c, "math") ||
           HtmlIsCell(c);
}

static void collect_child(DomNode *c, const ComputedStyle *parent_style, const HtmlLayoutCtx *ctx,
                          HtmlPendingWordList *out) {
    if (c->type == DOM_TEXT) {
        HtmlCollectTextWords(str_view(&c->text), parent_style, ctx, out);
        return;
    }
    if (c->style.display_none) return;
    HtmlPendingWord word = {.font_size = ctx->base_font_size * c->style.font_scale,
                            .color = HtmlResolveColor(&c->style, ctx)};
    if (c->style.inline_block && !replaced_node(c)) {
        const ComputedStyle *bs = &c->style;
        float room = fmaxf(1, ctx->layout_width - ctx->content_left);
        float fs = ctx->base_font_size * bs->font_scale;
        float scale = ctx->base_font_size / 16;
        float extras = ResolveCssLength(&bs->padding.left, fs, room, ctx->base_font_size) +
                       ResolveCssLength(&bs->padding.right, fs, room, ctx->base_font_size) +
                       edge_width(bs->border_left, scale) + edge_width(bs->border_right, scale);
        float margins = ResolveCssLength(&bs->margin.left, fs, room, ctx->base_font_size) +
                        ResolveCssLength(&bs->margin.right, fs, room, ctx->base_font_size);
        float w = bs->width.set && !bs->width.auto_value
                      ? ResolveCssLength(&bs->width, fs, room, ctx->base_font_size) + (bs->border_box ? 0 : extras)
                      : HtmlMaxContentWidth(c, ctx) - margins;
        if (bs->max_width.set && !bs->max_width.auto_value)
            w = fminf(w,
                      ResolveCssLength(&bs->max_width, fs, room, ctx->base_font_size) + (bs->border_box ? 0 : extras));
        word.box = c;
        word.box_w = fmaxf(0, fminf(w, room - margins)) + margins;
        word.font_size = ctx->base_font_size * parent_style->font_scale;
        word.color = HtmlResolveColor(parent_style, ctx);
        word.font = HtmlFontFor(parent_style);
        HtmlLayoutCtx probe = *ctx;
        probe.layout_width = word.box_w;
        probe.content_left = 0;
        probe.presized = c;
        word.box_layout = calloc(1, sizeof(HtmlLayout));
        if (!word.box_layout) abort();
        float y = 0;
        HtmlLayoutBlock(c, 0, &y, &probe, word.box_layout);
        word.box_h = y + word.box_layout->pending_margin_bottom;
        word.link_href = str_from(str_view(&parent_style->link_href));
        word.link_node = parent_style->link_node;
        if (out->len) {
            const HtmlPendingWord *prev = &out->items[out->len - 1];
            word.tight = !prev->trailing_space && !sv_eq_cstr(str_view(&prev->text), "\n");
        }
        if (c->parent)
            for (size_t i = 0; i + 1 < c->parent->children.len; i++) {
                if (c->parent->children.items[i] != c) continue;
                const DomNode *next = c->parent->children.items[i + 1];
                word.trailing_space =
                    next->type == DOM_TEXT && next->text.len && isspace((unsigned char)next->text.ptr[0]);
            }
    } else if (html_tag(c, "br")) {
        word.text = str_from_cstr("\n");
        word.font_size = ctx->base_font_size;
        word.color = ctx->default_color;
    } else if (html_tag(c, "img")) {
        StrView src = html_attr(c, "src");
        Str resolved = ResolveHtmlImagePath(src, ctx->base_dir);
        StrView path = str_view(&resolved);
        const GfxTexture2D *tex = !path.len                               ? NULL
                                  : sv_starts_with(path, SV_LIT("data:")) ? GetOrLoadDataUriImageTexture(path)
                                                                          : GetOrLoadOrgInlineImageTexture(path);
        if (tex) {
            const float img_scale = ctx->image_scale > 0.0f ? ctx->image_scale : ctx->zoom;
            float natural_w = (float)(tex->width) * img_scale;
            float natural_h = (float)(tex->height) * img_scale;
            const float attr_scale = ctx->base_font_size / 16.0f;
            float want_w = attr_px(c, "width") * attr_scale, want_h = attr_px(c, "height") * attr_scale;
            const float room = fmaxf(1.0f, ctx->layout_width - ctx->content_left);
            const ComputedStyle *ist = &c->style;
            const float ifs = ctx->base_font_size * ist->font_scale;
            if (ist->width.set && !ist->width.auto_value)
                want_w = ResolveCssLength(&ist->width, ifs, room, ctx->base_font_size);
            if (ist->height.set && !ist->height.auto_value && ist->height.unit != CSS_UNIT_PERCENT) {
                want_h = ResolveCssLength(&ist->height, ifs, room, ctx->base_font_size);
            } else if (ist->height.set && ist->height.auto_value) {
                want_h = 0; // height:auto keeps the aspect ratio of whatever width wins
            }
            float w, h;
            if (want_w > 0 && want_h > 0) {
                w = want_w;
                h = want_h;
            } else if (want_w > 0) {
                w = want_w;
                h = natural_h * (want_w / natural_w);
            } else if (want_h > 0) {
                h = want_h;
                w = natural_w * (want_h / natural_h);
            } else {
                w = natural_w;
                h = natural_h;
            }
            float max_w = room;
            if (ist->max_width.set && !ist->max_width.auto_value) {
                max_w = fminf(max_w, ResolveCssLength(&ist->max_width, ifs, room, ctx->base_font_size));
            }
            if (w > max_w && w > 0) {
                float scale = max_w / w;
                w *= scale;
                h *= scale;
            }
            if (ist->max_height.set && !ist->max_height.auto_value && ist->max_height.unit != CSS_UNIT_PERCENT) {
                const float max_h = ResolveCssLength(&ist->max_height, ifs, room, ctx->base_font_size);
                if (h > max_h && h > 0 && max_h > 0) {
                    w *= max_h / h;
                    h = max_h;
                }
            }

            word.is_image = true;
            word.image_path = resolved;
            word.image_w = w;
            word.image_h = h;
            word.link_href = str_from(str_view(&c->style.link_href));
            word.link_node = c->style.link_node;
        } else {
            str_free(&resolved);
            const Str *alt = dom_attr(c, "alt");
            if (alt && strspn(str_cstr(alt), " \t\r\n\xc2\xa0") == alt->len) return;
            word.text = str_from_cstr("[image: ");
            str_append(&word.text, alt ? str_view(alt) : dom_has_attr(c, "src") ? path_basename(src) : SV_LIT("?"));
            str_push(&word.text, ']');
            word.italic = true;
        }
    } else if (html_tag(c, "input") || html_tag(c, "textarea")) {
        StrView type = html_attr(c, "type");
        if (html_tag(c, "input") && (sv_eq_cstr(type, "checkbox") || sv_eq_cstr(type, "radio")))
            word.text = str_from_cstr(c->form_checked ? "[x]" : "[ ]");
        else
            str_appendf(&word.text, "[%s]", str_cstr(&c->form_value));
    } else if (html_tag(c, "button")) {
        Str raw = {0};
        HtmlCollectRawText(c, &raw);
        if (!sv_trim(str_view(&raw)).len) {
            str_free(&raw);
            str_append(&raw, str_view(&c->style.content_before));
            str_append(&raw, str_view(&c->style.content_after));
            generated_text(out, str_view(&raw), &c->style, ctx, false);
            str_free(&raw);
            return;
        }
        Str label = SubstituteHtmlIconGlyphs(str_view(&raw));
        str_appendf(&word.text, "[ %s ]", str_cstr(&label));
        word.bold = true;
        str_free(&label);
        str_free(&raw);
    } else if (html_tag(c, "select")) {
        DomNode *first = NULL, *chosen = NULL;
        scan_options(c, &first, &chosen);
        str_push(&word.text, '[');
        if (chosen || first) HtmlCollectRawText(chosen ? chosen : first, &word.text);
        str_append_cstr(&word.text, " v]");
    } else if (html_tag(c, "audio") || html_tag(c, "video")) {
        StrView src = html_attr(c, "src");
        str_appendf(&word.text, "[%s %s", c->media_paused ? "play" : "pause", str_cstr(&c->tag));
        if (src.len) {
            str_append_cstr(&word.text, ": ");
            str_append(&word.text, path_basename(src));
        }
        str_appendf(&word.text, " %fs]", c->media_current_time);
    } else if (html_tag(c, "math")) {
        Str latex = {0};
        HtmlCollectRawText(c, &latex);
        word.is_math = true;
        LayoutMathExpression(str_view(&latex), word.font_size, false, &word.math);
        str_free(&latex);
    } else {
        bool content = false;
        for (size_t i = 0; i < c->children.len; i++) {
            const DomNode *child = c->children.items[i];
            if (child->type == DOM_ELEMENT || sv_trim(str_view(&child->text)).len) {
                content = true;
                break;
            }
        }
        if (!content && c->style.width.set && !c->style.width.auto_value && !c->style.content_before.len &&
            !c->style.content_after.len) {
            word.fixed_advance =
                ResolveCssLength(&c->style.width, word.font_size, ctx->layout_width, ctx->base_font_size);
            if (word.fixed_advance > 0) array_push(out, word);
            return;
        }
        generated_text(out, str_view(&c->style.content_before), &c->style, ctx, true);
        for (size_t i = 0; i < c->children.len; i++)
            HtmlCollectInlineChild(c->children.items[i], &c->style, ctx, out);
        generated_text(out, str_view(&c->style.content_after), &c->style, ctx, true);
        return;
    }
    array_push(out, word);
}

void HtmlCollectInlineChild(DomNode *c, const ComputedStyle *parent_style, const HtmlLayoutCtx *ctx,
                            HtmlPendingWordList *out) {
    size_t first = out->len;
    collect_child(c, parent_style, ctx, out);
    DomNode *owner = c->type == DOM_TEXT ? c->parent : c;
    for (size_t i = first; i < out->len; i++)
        if (!out->items[i].node) out->items[i].node = owner;
}
