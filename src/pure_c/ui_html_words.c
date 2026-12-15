#include "ui_state.h"
#include <ctype.h>
#include <stdlib.h>

static float word_width(const HtmlPendingWord *w) {
    if (w->fixed_advance > 0.0f) return w->fixed_advance;
    if (w->box) return w->box_w;
    if (w->is_image) return w->image_w;
    if (w->is_math) return w->math.width;
    return gfx_measure_text_ex(w->font ? *w->font : g_font, str_cstr(&w->text), w->font_size, w->letter_spacing).x;
}
static float word_line_height(const HtmlPendingWord *w) {
    if (w->box) return w->box_h;
    if (w->is_image) return w->image_h + 6.0f;
    if (w->is_math) return w->math.height + 6.0f;
    return w->line_height > 0.0f ? w->line_height : HtmlLineHeight(w->font_size);
}
static float word_ascent(const HtmlPendingWord *w) {
    if (w->is_math) return w->math.baseline + 3.0f;
    return w->font_size * kMathBaselineRatio;
}

typedef struct {
    HtmlPendingWord *word;
    float x;
} PlacedWord;
typedef ARRAY(PlacedWord) WordLine;

static float flush_line(WordLine *line, float x, float indent_x, float cursor_y, const HtmlLayoutCtx *ctx,
                        HtmlLayout *out, bool is_last_line) {
    if (!line->len) return cursor_y;
    float lh = 0, line_ascent = 0, line_descent = 0;
    for (size_t i = 0; i < line->len; i++) {
        const HtmlPendingWord *w = line->items[i].word;
        float height = word_line_height(w);
        lh = fmaxf(lh, height);
        if (w->is_image || w->box) continue;
        float ascent = word_ascent(w);
        line_ascent = fmaxf(line_ascent, ascent);
        line_descent = fmaxf(line_descent, height - ascent);
    }
    lh = fmaxf(lh, line_ascent + line_descent);
    float baseline_y = line_ascent + (lh - line_ascent - line_descent) / 2;
    float remaining = fmaxf(0, ctx->layout_width - indent_x - (x - indent_x));
    float offset = ctx->text_align == HTML_ALIGN_CENTER  ? remaining / 2
                   : ctx->text_align == HTML_ALIGN_RIGHT ? remaining
                                                         : 0;
    float gap = ctx->text_align == HTML_ALIGN_JUSTIFY && !is_last_line && line->len > 1
                    ? remaining / ((float)(line->len - 1))
                    : 0;
    for (size_t i = 0; i < line->len; i++) {
        HtmlPendingWord *w = line->items[i].word;
        float placed_x = line->items[i].x + offset + (float)i * gap;
        float y = w->is_image ? cursor_y + (lh - word_line_height(w)) / 2 : cursor_y + baseline_y - word_ascent(w);
        // Move each owned payload into its drawing pass before freeing the word.
        if (w->box) {
            HtmlVAlign va = w->box->style.vertical_align;
            float box_y = va == HTML_VALIGN_TOP      ? cursor_y
                          : va == HTML_VALIGN_MIDDLE ? cursor_y + (lh - w->box_h) / 2
                                                     : cursor_y + lh - w->box_h;
            if (w->box_layout) HtmlAppendShifted(out, w->box_layout, placed_x, box_y);
        } else if (w->is_image) {
            array_push(&out->images, ((HtmlImageRun){placed_x, y, w->image_w, w->image_h, w->image_path, w->link_href,
                                                     w->link_node}));
            w->image_path = w->link_href = (Str){0};
        } else if (w->is_math) {
            array_push(&out->math_runs, ((HtmlMathRun){placed_x, y + 3, w->color, w->math}));
            w->math = (MathLayoutResult){0};
        } else {
            HtmlRun run = {placed_x,     y,         w->font_size, w->text,          w->color,
                           w->bold,      w->italic, w->underline, w->strikethrough, w->link_href,
                           w->link_node, w->node,   w->font,      w->letter_spacing};
            array_push(&out->runs, run);
            w->text = w->link_href = (Str){0};
        }
    }
    line->len = 0;
    return cursor_y + lh;
}

float HtmlFlushWords(HtmlPendingWordList *words, float indent_x, float cursor_y, const HtmlLayoutCtx *ctx,
                     HtmlLayout *out) {
    WordLine line = {0};
    float x = indent_x;
    for (size_t i = 0; i < words->len; i++) {
        HtmlPendingWord *w = &words->items[i];
        if (!w->is_image && !w->is_math && sv_eq_cstr(str_view(&w->text), "\n")) {
            cursor_y = flush_line(&line, x, indent_x, cursor_y, ctx, out, true);
            x = indent_x;
            continue;
        }
        float width = word_width(w);
        float space = line.len && !w->glue_prev && !w->tight
                          ? gfx_measure_text_ex(w->font ? *w->font : g_font, " ", w->font_size, w->letter_spacing).x
                          : 0;
        float cluster = width;
        if (!w->glue_prev)
            for (size_t k = i + 1; k < words->len && words->items[k].glue_prev; k++)
                cluster += word_width(&words->items[k]);
        if (line.len && !ctx->no_wrap && !w->no_wrap && !w->glue_prev && x + space + cluster > ctx->layout_width) {
            cursor_y = flush_line(&line, x, indent_x, cursor_y, ctx, out, false);
            x = indent_x;
        }
        if (line.len) x += space;
        array_push(&line, ((PlacedWord){w, x}));
        x += width;
    }
    cursor_y = flush_line(&line, x, indent_x, cursor_y, ctx, out, true);
    array_free(&line);
    for (size_t i = 0; i < words->len; i++)
        HtmlPendingWordFree(&words->items[i]);
    array_free(words);
    return cursor_y;
}

Str SubstituteHtmlIconGlyphs(StrView raw) {
    Str text = str_from(raw);
    if (sv_find_char(raw, (char)0xe2, 0) == SIZE_MAX) return text;
    static const struct {
        const char *from, *to;
    } icons[] = {
        {"\xE2\x96\xBE", "\xE2\x96\xBC"}, // ▾ -> ▼
        {"\xE2\x96\xB4", "\xE2\x96\xB2"}, // ▴ -> ▲
        {"\xE2\x96\xB8", "\xE2\x96\xBA"}, // ▸ -> ►
        {"\xE2\x96\xB6", "\xE2\x96\xBA"}, // ▶ -> ►
        {"\xE2\x98\xB0", "\xE2\x89\xA1"}, // ☰ -> ≡
        {"\xE2\x97\x89", "\xE2\x97\x8F"}, // ◉ (fisheye, the Learn icon) -> ●
        {"\xE2\x9C\x95", "\xC3\x97"},     // ✕ (close button) -> × multiplication sign

    };
    for (size_t i = 0; i < sizeof icons / sizeof *icons; i++)
        str_replace_all(&text, sv_from_cstr(icons[i].from), sv_from_cstr(icons[i].to));
    return text;
}
bool HtmlIsEmojiCodepoint(long cp) {
    return cp >= 0x1F000 || (cp >= 0x2600 && cp <= 0x27BF);
}

static void append_segment(HtmlPendingWordList *out, HtmlPendingWord *word, Str *segment, bool emoji,
                           const ComputedStyle *style) {
    if (!segment->len) return;
    HtmlPendingWord piece = *word;
    piece.text = *segment;
    *segment = (Str){0};
    piece.link_href = str_from(str_view(&style->link_href));
    if (emoji) piece.font = &g_emoji_font;
    array_push(out, piece);
    word->glue_prev = true;
}

void HtmlCollectTextWords(StrView raw, const ComputedStyle *style, const HtmlLayoutCtx *ctx, HtmlPendingWordList *out) {
    Str text = SubstituteHtmlIconGlyphs(raw);
    bool start_word = true;
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (style->text_transform == CSS_TT_UPPER ||
            (style->text_transform == CSS_TT_CAPITALIZE && start_word && isalpha(c)))
            text.ptr[i] = (char)toupper(c);
        else if (style->text_transform == CSS_TT_LOWER && c < 128)
            text.ptr[i] = (char)tolower(c);
        start_word = isspace(c) != 0;
    }
    float fs = ctx->base_font_size * style->font_scale;
    GfxColor color = HtmlResolveColor(style, ctx);
    for (size_t i = 0; i < text.len;) {
        while (i < text.len && isspace((unsigned char)text.ptr[i]))
            i++;
        size_t start = i;
        while (i < text.len && !isspace((unsigned char)text.ptr[i]))
            i++;
        if (start == i) break;
        HtmlPendingWord word = {0};
        if (start == 0 && out->len) {
            HtmlPendingWord *prev = &out->items[out->len - 1];
            word.glue_prev = !prev->trailing_space && !prev->is_image && !prev->is_math && !prev->box &&
                             !sv_eq_cstr(str_view(&prev->text), "\n");
            word.tight = prev->box && !prev->trailing_space;
        }
        word.font_size = fs;
        word.color = color;
        word.bold = style->bold;
        word.italic = style->italic;
        word.underline = style->underline;
        word.strikethrough = style->strikethrough;
        word.font = HtmlFontFor(style);
        word.letter_spacing = ResolveCssLength(&style->letter_spacing, fs, ctx->layout_width, ctx->base_font_size);
        word.line_height = style->line_height_multiplier > 0 ? style->line_height_multiplier * fs
                           : style->line_height_length.set
                               ? ResolveCssLength(&style->line_height_length, fs, fs, ctx->base_font_size)
                               : HtmlLineHeight(fs);
        word.no_wrap = style->white_space == HTML_WS_NOWRAP;
        word.link_node = style->link_node;
        Str segment = {0};
        bool emoji = false;
        for (size_t j = start; j < i;) {
            uint32_t cp = 0;
            size_t n = utf8_decode(text.ptr + j, i - j, &cp);
            if (!n) n = 1;
            if (cp != 0xfe0f) {
                bool next = HtmlIsEmojiCodepoint(cp);
                if (next != emoji) append_segment(out, &word, &segment, emoji, style);
                emoji = next;
                str_append_n(&segment, text.ptr + j, n);
            }
            j += n;
        }
        append_segment(out, &word, &segment, emoji, style);
    }
    if (out->len && text.len && isspace((unsigned char)text.ptr[text.len - 1]))
        out->items[out->len - 1].trailing_space = true;
    str_free(&text);
}

void HtmlCollectRawText(DomNode *node, Str *out) {
    const DomNodeList *children = node->shadow_root ? &node->shadow_root->children : &node->children;
    for (size_t i = 0; i < children->len; i++) {
        DomNode *child = children->items[i];
        if (child->type == DOM_TEXT)
            str_append(out, str_view(&child->text));
        else if (!child->style.display_none)
            HtmlCollectRawText(child, out);
    }
}
