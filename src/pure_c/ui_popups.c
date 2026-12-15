#include "ui_state.h"
#include "base/mem.h"

static int min_i(int a,int b) { return a < b ? a : b; }
static int max_i(int a,int b) { return a > b ? a : b; }
static int clamp_i(int a,int lo,int hi) { return min_i(hi,max_i(lo,a)); }

static Str glyph_text(uint32_t cp) {
    Str s = {0};
    str_push_codepoint(&s,cp);
    return s;
}

GfxColor NotifyLevelColor(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return ResolveHlGroup(SV_LIT("Error"));
        case EDITOR_NOTIFY_WARN: return ResolveHlGroup(SV_LIT("Warn"));
        case EDITOR_NOTIFY_INFO: return ResolveHlGroup(SV_LIT("Info"));
        case EDITOR_NOTIFY_DEBUG: return ResolveHlGroup(SV_LIT("Debug"));
    }
    return ResolveHlGroup(SV_LIT("Normal"));
}

Str NotifyLevelGlyph(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return glyph_text(0xf057);  // nf-fa-times_circle
        case EDITOR_NOTIFY_WARN: return glyph_text(0xf071);   // nf-fa-exclamation_triangle
        case EDITOR_NOTIFY_INFO: return glyph_text(0xf05a);   // nf-fa-info_circle
        case EDITOR_NOTIFY_DEBUG: return glyph_text(0xf188);  // nf-fa-bug
    }
    return (Str){0};
}

void DrawToastStack(void) {
    const EditorNotifyList *toasts = ed_toasts(&g_editor);
    for (size_t i = 0; i < intmap_len(&g_toast_preview_textures);) {
        uint64_t key = intmap_key_at(&g_toast_preview_textures,i);
        bool live = false;
        for(size_t j=0;j<toasts->len;++j) {
            const EditorNotifyEntry *t = &toasts->items[j];
            if ((uint64_t)t->id == key && t->preview) {live=true; break;}
        }
        if(live) ++i;
        else {
            GfxTexture2D tex;
            intmap_remove(&g_toast_preview_textures,key,&tex);
            if(tex.id) gfx_unload_texture(tex);
        }
    }
    if (!toasts->len) return;
    int screen_w = gfx_get_screen_width();
    float font_size = MenuFontSize();
    const float small = roundf(font_size * 0.85f);
    float y = 8.0f;
    for (size_t i=toasts->len;i>0;--i) {
const EditorNotifyEntry *it = &toasts->items[i-1];
        const bool rich = it->subtitle.len || it->preview;
        if (!rich) {
            Str text = NotifyLevelGlyph(it->level); str_append_cstr(&text,"  "); str_append(&text,str_view(&it->message));
            float text_w = MeasureUiText(str_view(&text), font_size);
            float box_w = text_w + 24;
            float box_h = font_size + 14;
            float x = (float)(screen_w) - box_w - 10;
            gfx_draw_rectangle((int)(x), (int)(y), (int)(box_w), (int)(box_h),
                          ResolveHlGroup(SV_LIT("FloatBg")));
            gfx_draw_rectangle_lines((int)(x), (int)(y), (int)(box_w),
                                (int)(box_h), NotifyLevelColor(it->level));
            DrawUiText(str_view(&text), (GfxVector2){x + 12, y + 7}, font_size, ResolveHlGroup(SV_LIT("Normal")), false);
            y += box_h + 6;
            str_free(&text); continue;
        }
        const float pad = 10.0f;
        const float text_h = font_size + 4.0f + small;
        const float box_h = roundf(text_h + 2.0f * pad);
        const float pic_h = box_h - 2.0f * pad;
        float pic_w = 0.0f;
        GfxTexture2D tex = {0};
        if (it->preview && it->preview->w > 0 && it->preview->h > 0 && it->preview->size != 0) {
            bool fresh;
            GfxTexture2D *slot = intmap_put(&g_toast_preview_textures,(uint64_t)it->id,&fresh);
            if(fresh) {
                GfxImage image = {(void *)it->preview->rgba,it->preview->w,it->preview->h,1,GFX_PIXEL_FORMAT_R8G8B8A8};
                *slot = gfx_load_texture_from_image(image);
            }
            tex = *slot;
            if (tex.id != 0) pic_w = roundf(pic_h * (float)(tex.width) / (float)(tex.height));
        }
        Str glyph = NotifyLevelGlyph(it->level); str_append_cstr(&glyph,"  ");
        const float glyph_w = MeasureUiText(str_view(&glyph), font_size);
        const float max_text_w = fmaxf(160.0f, fminf(420.0f, (float)(screen_w) * 0.35f));
        Str title = YoutubeFitText(str_view(&it->message), max_text_w - glyph_w, font_size);
        Str sub = YoutubeFitText(str_view(&it->subtitle), max_text_w - glyph_w, small);
        const float text_w = fmaxf(glyph_w + MeasureUiText(str_view(&title), font_size), glyph_w + MeasureUiText(str_view(&sub), small));
        const float box_w = pad + (pic_w > 0.0f ? pic_w + pad : 0.0f) + text_w + pad + 2.0f;
        const float x = (float)(screen_w) - box_w - 10;
        gfx_draw_rectangle((int)(x), (int)(y), (int)(box_w), (int)(box_h),
                      ResolveHlGroup(SV_LIT("FloatBg")));
        gfx_draw_rectangle_lines((int)(x), (int)(y), (int)(box_w),
                            (int)(box_h), NotifyLevelColor(it->level));
        float tx = x + pad;
        if (pic_w > 0.0f) {
            GfxRectangle src={0, 0, (float)(tex.width), (float)(tex.height)};
            GfxRectangle dst={tx, y + pad, pic_w, pic_h};
            gfx_draw_texture_pro(tex, src, dst, (GfxVector2){0, 0}, 0.0f, (GfxColor)GFX_WHITE_INIT);
            tx += pic_w + pad;
        }
        const float ty = y + pad;
        DrawUiText(str_view(&glyph), (GfxVector2){tx, ty}, font_size, NotifyLevelColor(it->level), false);
        DrawUiText(str_view(&title), (GfxVector2){tx + glyph_w, ty}, font_size, ResolveHlGroup(SV_LIT("Normal")), false);
        if (sub.len) DrawUiText(str_view(&sub), (GfxVector2){tx + glyph_w, ty + font_size + 4.0f}, small, ResolveHlGroup(SV_LIT("MutedFg")), false);
        str_free(&glyph); str_free(&title); str_free(&sub);
        y += box_h + 6;
    }
}

const char *CompletionKindBadge(StrView kind) {
    if (sv_eq_cstr(kind,"lsp")) return "lsp ";
    if (sv_eq_cstr(kind,"file")) return "file";
    if (sv_eq_cstr(kind,"snippet")) return "snip";
    if (sv_eq_cstr(kind,"buffer")) return "buf ";
    if (sv_eq_cstr(kind,"latex")) return "tex ";
    return "    ";
}

static void wrap_lines(StrList *out, StrView text, size_t cols) {
    StrList raw = SplitLines(text);
    for (size_t i=0;i<raw.len;++i) {
        StrView v = str_view(&raw.items[i]);
        size_t pos=0;
        do {
            size_t n = v.len-pos < cols ? v.len-pos : cols;
            strlist_push(out,sv_sub(v,pos,n));
            pos+=n;
        } while(pos<v.len);
    }
    strlist_free(&raw);
}

void DrawCompletionDetailPanel(int x,int y,int w,int h,const CompletionCandidate *item) {
    (void)h;
    if (!sv_eq_cstr(str_view(&item->kind),"lsp")) return;
    Str resolved = {0}, docs = {0};
    StrView detail = str_view(&item->detail), doc = str_view(&item->doc);
    if (!detail.len && !doc.len) {
        bool ok = ed_completion_resolve_info(&g_editor,str_view(&item->text),&resolved,&docs);
        detail=str_view(&resolved); doc=str_view(&docs);
        if(!ok || (!detail.len && !doc.len)) goto done;
    }
    int line_h=(int)g_font_size+4, width=min_i(gfx_get_screen_width()/2,640);
    int left=x+w+4;
    if(left+width>gfx_get_screen_width()) left=x-width-4;
    if(left<0) goto done;
    size_t cols=(size_t)max_i(20,(int)((float)(width-20)/g_char_width));
    StrList lines={0};
    size_t detail_rows=0;
    if(detail.len) {
        wrap_lines(&lines,detail,cols);
        detail_rows=lines.len;
        if(doc.len) strlist_push_cstr(&lines,"");
    }
    wrap_lines(&lines,doc,cols);
    int rows=min_i((int)lines.len,16), height=rows*line_h+12;
    int top=min_i(y,gfx_get_screen_height()-height);
    gfx_draw_rectangle(left,top,width,height,ResolveHlGroup(SV_LIT("Picker")));
    gfx_draw_rectangle_lines(left,top,width,height,ResolveHlGroup(SV_LIT("PickerBorder")));
    for(int i=0;i<rows;++i) {
        GfxColor color=ResolveHlGroup((size_t)i<detail_rows ? SV_LIT("PickerTitle") : SV_LIT("Normal"));
        gfx_draw_text_ex(g_font,str_cstr(&lines.items[i]),(GfxVector2){(float)(left+8),(float)(top+6+i*line_h)},g_font_size,0,color);
    }
    strlist_free(&lines);
done:
    str_free(&resolved); str_free(&docs);
}
void DrawCompletionPopup(float x, float y) {
    const CompletionCandidateList *items = ed_completion_items(&g_editor);
    if (!items->len) return;
    float font_size = g_font_size;
    int line_h = (int)(font_size) + 4;
    float badge_w = gfx_measure_text_ex(g_font, "snip ", font_size, 0).x;
    float max_w = 60;
    for(size_t j=0;j<items->len;++j) max_w = fmaxf(max_w, gfx_measure_text_ex(g_font, str_cstr(&items->items[j].text), font_size, 0).x);
    int box_w = (int)(badge_w + max_w) + 16;
    int max_rows = min_i((int)(items->len), 8);
    int box_h = max_rows * line_h + 6;
    if (x + (float)(box_w) > (float)(gfx_get_screen_width())) x = (float)(gfx_get_screen_width() - box_w);
    gfx_draw_rectangle((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("Picker")));
    gfx_draw_rectangle_lines((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("PickerBorder")));
    int selected = ed_completion_selected(&g_editor);
    int start = max_i(0, min_i(selected - max_rows + 1, (int)(items->len) - max_rows));
    for (int i = start; i < (int)(items->len) && i < start + max_rows; i++) {
        float ry = y + 3 + (float)((i - start) * line_h);
        if (i == selected) {
            gfx_draw_rectangle((int)(x) + 1, (int)(ry), box_w - 2, line_h,
                          ResolveHlGroup(SV_LIT("PickerSelected")));
        }
        gfx_draw_text_ex(g_font, CompletionKindBadge(str_view(&items->items[i].kind)), (GfxVector2){x + 6, ry}, font_size, 0, ResolveHlGroup(SV_LIT("Comment")));
        gfx_draw_text_ex(g_font, str_cstr(&items->items[i].text), (GfxVector2){x + 6 + badge_w, ry}, font_size, 0, ResolveHlGroup(SV_LIT("Normal")));
    }
    if (selected>=0 && (size_t)selected<items->len) DrawCompletionDetailPanel((int)(x), (int)(y), box_w, box_h, &items->items[selected]);
}
void DrawHoverLine(StrView text,int row,int offset,float x,float y) {
    const PickerHlSpanList *raw=ed_hover_line_spans(&g_editor,row);
    PickerHlSpanList spans={0};
    for(size_t i=0;i<raw->len;++i) {
        PickerHlSpan span=raw->items[i];
        span.col_start-=offset; span.col_end-=offset;
        array_push(&spans,span);
    }
    GfxColor *colors=xcalloc(text.len+1,sizeof *colors);
    PickerLineColors(text,&spans,ResolveHlGroup(SV_LIT("Normal")),colors);
    DrawPickerColoredRun(text,colors,0,text.len,x,y);
    free(colors);
    array_free(&spans);
}

size_t HoverByteAtColumn(StrView line,int column,size_t start) {
    size_t pos=start;
    while(pos<line.len && column-->0) {
        uint32_t cp;
        size_t bytes=utf8_decode(line.ptr+pos,line.len-pos,&cp);
        pos+=bytes ? bytes : 1;
    }
    return pos<line.len?pos:line.len;
}

static float text_width(StrView text,float size) {
    Str s=str_from(text);
    float width=gfx_measure_text_ex(g_font,str_cstr(&s),size,0).x;
    str_free(&s);
    return width;
}

static void draw_text(StrView text,GfxVector2 pos,float size,GfxColor color) {
    Str s=str_from(text);
    gfx_draw_text_ex(g_font,str_cstr(&s),pos,size,0,color);
    str_free(&s);
}

void DrawHoverPopupFocused(float x, float y, StrView title, StrView text) {
    float font_size = g_font_size;
    int line_h = (int)(font_size) + 4;
    int screen_max_w = max_i(20, gfx_get_screen_width() - 40);
    const bool fixed = ed_hover_width(&g_editor) > 0;
    const int fixed_cols = fixed ? python_doc_columns(ed_hover_width(&g_editor), gfx_get_screen_width(), g_char_width) : 0;
    int max_chars_per_line = fixed ? fixed_cols : max_i(20, (int)((float)(screen_max_w - 20) / g_char_width));
    int title_h = !title.len ? 0 : (int)(MenuFontSize()) + 6;
    float hint_size = fmaxf(10.0f, font_size - 4);
    int hint_h = (int)(hint_size) + 8;
    const int row_cap = min_i(kHoverFocusVisibleRows,
        max_i(1, (gfx_get_screen_height() - title_h - hint_h - 50) / max_i(1, line_h)));
    ed_set_hover_visible_rows(&g_editor, row_cap);
    StrList lines = SplitLines(text);
    int cursor_row = max_i(0, min_i(ed_hover_focus_row(&g_editor), (int)(lines.len) - 1));
    int cursor_col = ed_hover_focus_col(&g_editor);
    int scroll = max_i(0, min_i(ed_hover_focus_scroll(&g_editor), (int)(lines.len) - 1));
    int total = (int)(lines.len);
    int visible = max_i(1, min_i(total - scroll, row_cap));
    bool selecting = ed_hover_focus_selecting(&g_editor);
    bool sel_linewise = ed_hover_focus_select_linewise(&g_editor);
    int sel_r0 = ed_hover_focus_select_anchor_row(&g_editor), sel_c0 = ed_hover_focus_select_anchor_col(&g_editor);
    int sel_r1 = cursor_row, sel_c1 = cursor_col;
    if (selecting && (sel_r0 > sel_r1 || (sel_r0 == sel_r1 && sel_c0 > sel_c1))) {
        int tmp=sel_r0;sel_r0=sel_r1;sel_r1=tmp;
        tmp=sel_c0;sel_c0=sel_c1;sel_c1=tmp;
    }

    float max_w = title.len ? text_width(title,MenuFontSize()) : 0;
    for (int i=0;i<visible;++i) {
        StrView line=str_view(&lines.items[scroll+i]);
        max_w=fmaxf(max_w,text_width(sv_sub(line,0,HoverByteAtColumn(line,max_chars_per_line,0)),font_size));
    }
    const char *hint = "hjkl move  v/V select  y yank  Esc back, Esc Esc/q close";
    max_w = fmaxf(max_w, gfx_measure_text_ex(g_font, hint, hint_size, 0).x);
    int box_w = min_i(screen_max_w, fixed ? (int)(ceilf((float)(fixed_cols) * g_char_width)) + 20 : (int)(max_w) + 20);
    if (gfx_measure_text_ex(g_font, hint, hint_size, 0).x > (float)(box_w - 16))
        hint = "hjkl move  v select  y yank  q close";
    int box_h = title_h + visible * line_h + hint_h + 10;
    if (x + (float)(box_w) > (float)(gfx_get_screen_width())) x = (float)(gfx_get_screen_width() - box_w);
    if (x < 0) x = 0;
    if (y + (float)(box_h) > (float)(gfx_get_screen_height())) y = fmaxf(0.0f, y - (float)(box_h) - (float)(line_h));
    gfx_draw_rectangle((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("Picker")));
    gfx_draw_rectangle_lines((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("PickerBorder")));
    gfx_begin_scissor_mode((int)(x) + 1, (int)(y) + 1, box_w - 2, box_h - 2);
    float ty = y + 5;
    if (title.len) {
        draw_text(title, (GfxVector2){x + 8, ty}, MenuFontSize(), ResolveHlGroup(SV_LIT("PickerTitle")));
        ty += (float)(title_h);
    }
    for (int i = 0; i < visible; i++) {
        int r = scroll + i;
        StrView raw=str_view(&lines.items[r]);
        size_t start = 0;
        if (fixed && r == cursor_row) {
            int caret_column = 0;
            for (size_t b = 0; b < raw.len && b < (size_t)(cursor_col); caret_column++)
                b = HoverByteAtColumn(raw, 1, b);
            start = HoverByteAtColumn(raw, max_i(0, caret_column - max_chars_per_line + 1),0);
        }
        const size_t end = HoverByteAtColumn(raw, max_chars_per_line, start);
        StrView disp=sv_sub(raw,start,end-start);
        float ry = ty + (float)(i * line_h);
        if (selecting && r >= sel_r0 && r <= sel_r1) {
            int a = 0, b = (int)(disp.len);
            if (!sel_linewise) {
                if (r == sel_r0) a = clamp_i(sel_c0 - (int)(start), 0, b);
                if (r == sel_r1) b = clamp_i(sel_c1 + 1 - (int)(start), 0, (int)(disp.len));
            }
            if (b > a) {
                float hx = x + 8 + text_width(sv_sub(disp,0, (size_t)(a)),font_size);
                const float selected_w = text_width(sv_sub(disp,(size_t)(a), (size_t)(b - a)),font_size);
                gfx_draw_rectangle((int)(hx), (int)(ry), (int)(selected_w),
                              line_h, gfx_fade(ResolveHlGroup(SV_LIT("PickerSelected")), 0.6f));
            }
        }
        DrawHoverLine(disp, r, (int)(start), x + 8, ry);
        if (r == cursor_row) {
            const size_t caret = (size_t)(clamp_i(cursor_col - (int)(start), 0, (int)(disp.len)));
            float cx = x + 8 + text_width(sv_sub(disp,0, caret),font_size);
            GfxColor cursor_bg = ResolveHlGroup(SV_LIT("Normal"));
            gfx_draw_rectangle((int)(cx), (int)(ry), (int)(g_char_width), line_h,
                          (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 180});
            if (caret < disp.len) {
                StrView ch=sv_sub(disp,caret, HoverByteAtColumn(disp, 1, caret) - caret);
                draw_text(ch, (GfxVector2){cx, ry}, font_size, ResolveHlGroup(SV_LIT("NormalBg")));
            }
        }
    }
    gfx_draw_text_ex(g_font, hint, (GfxVector2){x + 8, ty + (float)(visible * line_h) + 4}, hint_size, 0, ResolveHlGroup(SV_LIT("Comment")));
    gfx_end_scissor_mode();
    strlist_free(&lines);
}

void DrawHoverPopup(float x, float y, float row_top, bool prefer_above) {
    if (!ed_is_hover_open(&g_editor)) return;
    if (ed_hover_width(&g_editor) > 0 && ed_hover_reflow_ref(&g_editor) != 0 && ed_lua(&g_editor)) {
        const int columns = python_doc_columns(ed_hover_width(&g_editor), gfx_get_screen_width(), g_char_width);
        if (columns != ed_hover_formatted_width(&g_editor))
            lua_env_call_ref_with_int(ed_lua(&g_editor), ed_hover_reflow_ref(&g_editor), columns);
    }
    StrView title = ed_hover_title(&g_editor);
    StrView text = ed_hover_text(&g_editor);
    if (ed_current_mode(&g_editor) == EDITOR_MODE_HOVER_FOCUS) {
        DrawHoverPopupFocused(x, y, title, text);
        return;
    }
    float font_size = g_font_size;
    int line_h = (int)(font_size) + 4;
    bool has_real_newlines = sv_find_char(text,'\n',0)!=SV_NPOS;
    int screen_max_w = max_i(20, gfx_get_screen_width() - 40);
    const bool fixed = ed_hover_width(&g_editor) > 0;
    const int fixed_cols = fixed ? python_doc_columns(ed_hover_width(&g_editor), gfx_get_screen_width(), g_char_width) : 0;
    int max_box_w = fixed ? min_i(screen_max_w, (int)(ceilf((float)(fixed_cols) * g_char_width)) + 20)
                          : has_real_newlines ? screen_max_w : min_i(screen_max_w, 640);
    int max_chars_per_line = max_i(20, (int)((float)(max_box_w - 20) / g_char_width));
    typedef struct Row { StrView text; int source,offset; } Row;
    ARRAY(Row) wrapped={0};
    StrList lines=SplitLines(text);
    for(size_t i=0;i<lines.len;++i) {
        StrView line=str_view(&lines.items[i]);
        size_t pos=0;
        do {
            size_t len=line.len-pos;
            if(!fixed && len>(size_t)max_chars_per_line) len=(size_t)max_chars_per_line;
            Row row={sv_sub(line,pos,len),(int)i,(int)pos};
            array_push(&wrapped,row);
            pos+=len;
        } while(pos<line.len);
    }
    int cap=min_i(40,max_i(4,(gfx_get_screen_height()-60)/max_i(1,line_h)-2));
    Str more={0};
    if ((int)wrapped.len>cap) {
        int hidden=(int)wrapped.len-cap+1;
        wrapped.len=(size_t)cap;
        more=fixed ? str_printf("... %d more (K K to scroll)",hidden) :
                     str_printf("... %d more line%s (press K twice more to scroll)",hidden,hidden==1?"":"s");
        wrapped.items[cap-1]=(Row){str_view(&more),-1,0};
    }
    int max_rows=(int)wrapped.len;
    float max_w=title.len ? text_width(title,MenuFontSize()) : 0;
    for (int i=0;i<max_rows;++i) max_w=fmaxf(max_w,text_width(wrapped.items[i].text,font_size));
    int box_w=fixed ? max_box_w : min_i(max_box_w,(int)max_w+20);
    int title_h = !title.len ? 0 : (int)(MenuFontSize()) + 6;
    int box_h = title_h + max_rows * line_h + 10;
    if (x + (float)(box_w) > (float)(gfx_get_screen_width())) x = (float)(gfx_get_screen_width() - box_w);
    if (x < 0) x = 0;
    if (prefer_above && row_top - (float)(box_h) >= 0.0f) {
        y = row_top - (float)(box_h);
    } else if (y + (float)(box_h) > (float)(gfx_get_screen_height())) {
        y = fmaxf(0.0f, y - (float)(box_h) - (float)(line_h));
    }
    gfx_draw_rectangle((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("Picker")));
    gfx_draw_rectangle_lines((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("PickerBorder")));
    gfx_begin_scissor_mode((int)(x) + 1, (int)(y) + 1, box_w - 2, box_h - 2);
    float ty = y + 5;
    if (title.len) {
        draw_text(title, (GfxVector2){x + 8, ty}, MenuFontSize(), ResolveHlGroup(SV_LIT("PickerTitle")));
        ty += (float)(title_h);
    }
    for (int i = 0; i < max_rows; i++) {
        Row row=wrapped.items[i];
        DrawHoverLine(row.text,row.source,row.offset,x+8,ty+(float)(i*line_h));
    }
    gfx_end_scissor_mode();
    str_free(&more); array_free(&wrapped); strlist_free(&lines);
}
void DrawCmdlineCompletionPopup(float x, float bottom_y) {
    const PickerItemRecordList *items = ed_cmdline_completion_items(&g_editor);
    if (!items->len) return;
    float font_size = g_font_size;
    int line_h = (int)(font_size) + 4;
    float max_w = 60;
    for(size_t j=0;j<items->len;++j) max_w = fmaxf(max_w, gfx_measure_text_ex(g_font, str_cstr(&items->items[j].display), font_size, 0).x);
    int box_w = (int)(max_w) + 16;
    int max_rows = min_i((int)(items->len), 8);
    int box_h = max_rows * line_h + 6;
    if (x + (float)(box_w) > (float)(gfx_get_screen_width())) x = (float)(gfx_get_screen_width() - box_w);
    float y = bottom_y - (float)(box_h);
    gfx_draw_rectangle((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("Picker")));
    gfx_draw_rectangle_lines((int)(x), (int)(y), box_w, box_h, ResolveHlGroup(SV_LIT("PickerBorder")));
    int selected = ed_cmdline_completion_selected(&g_editor);
    int start = max_i(0, min_i(selected - max_rows + 1, (int)(items->len) - max_rows));
    for (int i = start; i < (int)(items->len) && i < start + max_rows; i++) {
        float ry = y + 3 + (float)((i - start) * line_h);
        if (i == selected) {
            gfx_draw_rectangle((int)(x) + 1, (int)(ry), box_w - 2, line_h,
                          ResolveHlGroup(SV_LIT("PickerSelected")));
        }
        gfx_draw_text_ex(g_font, str_cstr(&items->items[i].display), (GfxVector2){x + 6, ry}, font_size, 0, ResolveHlGroup(SV_LIT("Normal")));
    }
}

