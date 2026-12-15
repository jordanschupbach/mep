#include "ui_state.h"
#include "base/mem.h"

static int maxi(int a, int b) { return a>b?a:b; }
static int mini(int a, int b) { return a<b?a:b; }
static GfxColor group(const char *name) {return ResolveHlGroup(sv_from_cstr(name));}

void DrawSidebarRow(const SidebarLine *line, GfxVector2 pos, float size, GfxColor tint, int line_h, float width) {
    if(!line->image.len) {
        DrawUiTextSpans(str_view(&line->text),pos,size,tint,&line->spans);
        return;
    }
    if(line->image_index) return;
    const GfxTexture2D *tex=GetOrLoadOrgInlineImageTexture(str_view(&line->image));
    if(!tex) {
        Str err=str_printf("[image not found: %s]",str_cstr(&line->image));
        DrawUiText(str_view(&err),pos,size,group("Warn"),false);
        str_free(&err);
        return;
    }
    float height=(float)(line_h*maxi(1,line->image_rows))-4;
    float scale=fminf(fmaxf(40,width-8)/(float)tex->width,height/(float)tex->height);
    gfx_draw_texture_ex(*tex,(GfxVector2){pos.x,pos.y+2},0,scale,(GfxColor)GFX_WHITE_INIT);
}

static GfxRectangle tab_rect(float x,float y,float size,const Str *label,bool active) {
    float width=gfx_measure_text_ex(g_font,str_cstr(label),size,0).x;
    GfxRectangle rect={x,y-2,width+16,size+4};
    if(active) gfx_draw_rectangle_rec(rect,group("TabActive"));
    gfx_draw_text_ex(g_font,str_cstr(label),(GfxVector2){x+8,y},size,0,group(active?"Normal":"Comment"));
    return rect;
}

float DrawSidebarTabStrip(const SidebarInstance *sb,float x,float y,float size) {
    for(size_t i=0;i<sb->tabs.len;++i) {
        GfxRectangle r=tab_rect(x,y,size,&sb->tabs.items[i],(int)i==sb->active_tab);
        SidebarTabRect tab={sb->id,(int)i,r};
        array_push(&g_sidebar_tab_rects,tab);
        x+=r.width+2;
    }
    return x;
}

Str SidebarFooterHint(const SidebarInstance *sb) {
    return sb->help_open?str_printf("Esc: back to %s",str_cstr(&sb->title)):str_from_cstr("?: help");
}

void DrawSidebarFooter(const SidebarInstance *sb,float x,float w,float bottom,int line_h) {
    float y=bottom-(float)line_h;
    gfx_draw_rectangle((int)x+2,(int)y-2,(int)w-4,1,group("Border"));
    Str hint=SidebarFooterHint(sb);
    DrawUiText(str_view(&hint),(GfxVector2){x+8,y+1},MenuFontSize(),group(sb->help_open?"Yellow":"Comment"),false);
    str_free(&hint);
}

static void trailing(void *ctx) {
    const SidebarRowRect *r=ctx;
    ed_activate_sidebar_line_trailing(&g_editor,r->sidebar_id,r->line_index);
}

static void pane_tab(void *ctx) {
    const SidebarPaneRowRect *r=ctx;
    ed_focus_pane_by_id(&g_editor,r->pane_id);
    ed_select_sidebar_tab(&g_editor,r->sidebar_id,r->line_index);
}

static void pane_focus(void *ctx) { ed_focus_pane_by_id(&g_editor,*(int *)ctx); }

static void pane_row(void *ctx) {
    const SidebarPaneRowRect *r=ctx;
    int id=r->sidebar_id, line=r->line_index;
    ed_focus_pane_by_id(&g_editor,r->pane_id);
    ed_focus_sidebar_pane_row(&g_editor,id,line);
    if(!ed_sidebar_activates_on_double_click(&g_editor,id)) {
        ed_activate_sidebar_line(&g_editor,id,line);
        return;
    }
    double now=gfx_get_time();
    if(g_last_sidebar_click_id==id && g_last_sidebar_click_row==line && now-g_last_sidebar_click_time<kDoubleClickThresholdSec) {
        ed_activate_sidebar_line(&g_editor,id,line);
        g_last_sidebar_click_time=-1;
        g_last_sidebar_click_id=g_last_sidebar_click_row=-1;
    } else {
        g_last_sidebar_click_time=now;
        g_last_sidebar_click_id=id;
        g_last_sidebar_click_row=line;
    }
}

typedef enum { DOCKED, POPOUT, PANE } SidebarView;

static void draw_rows(const SidebarInstance *sb, const SidebarLineList *lines, SidebarView view, int pane_id,
                      float x,float y,float width,float tx,float text_width,float size,int line_h,int visible,bool focused) {
    size_t first=(size_t)sb->scroll_offset;
    int cursor=view==PANE?ed_sidebar_pane_cursor(&g_editor):ed_sidebar_cursor(&g_editor);
    int inset=view==POPOUT?4:2;
    for(size_t i=first;i<lines->len && i<first+(size_t)visible;++i) {
        const SidebarLine *line=&lines->items[i];
        float ly=y+(float)(i-first)*(float)line_h;
        if(line->current) gfx_draw_rectangle((int)x+inset,(int)ly-1,(int)width-inset*2,line_h,group("AccentTint"));
        if(focused && (int)i==cursor) gfx_draw_rectangle((int)x+inset,(int)ly-1,(int)width-inset*2,line_h,group("PickerSelected"));
        GfxColor tint=line->hl.len?ResolveHlGroup(str_view(&line->hl)):group("Normal");
        DrawSidebarRow(line,(GfxVector2){tx,ly},size,tint,line_h,text_width);
        GfxRectangle row={x,ly-1,width,(float)line_h};
        if(view==PANE) {
            SidebarPaneRowRect r={sb->id,(int)i,pane_id,row};
            array_push(&g_sidebar_pane_row_rects,r);
            RegisterClickRegion(row,ui_action_with_data(pane_row,&r,sizeof r));
            continue;
        }
        SidebarRowRect r={sb->id,(int)i,row};
        if(view==DOCKED && line->kind==SIDEBAR_LINE_KIND_WIDGET) {
            const SidebarStoredSection *section=&sb->sections.items[line->section_index];
            const SidebarStoredWidget *widget=&section->widgets.items[line->widget_index];
            StrView icon=str_view(&widget->trailing_icon);
            if(icon.len) {
                float iw=MeasureUiText(icon,size);
                GfxRectangle icon_rect={x+width-iw,ly-1,iw,(float)line_h};
                bool hovered=PointInRect(gfx_get_mouse_position(),&icon_rect);
                DrawUiText(icon,(GfxVector2){icon_rect.x,ly},size,group(hovered?"Red":"Comment"),false);
                RegisterClickRegion(icon_rect,ui_action_with_data(trailing,&r,sizeof r));
                r.rect.width-=iw;
            }
        }
        array_push(&g_sidebar_row_rects,r);
    }
}

static void draw_one(const SidebarInstance *sb,int x,int y,int w,int h,const EdIntList *members,int focused) {
    int line_h=(int)g_font_size+4,header=line_h+6;
    ed_set_sidebar_wrap_cols(&g_editor,sb->id,(int)((float)w/fmaxf(1,g_char_width)));
    SidebarLineList lines=ed_flatten_sidebar(&g_editor,sb->id);
    gfx_draw_rectangle(x,y,w,h,group("Sidebar"));
    DrawPaneBorder((float)x,(float)y,(float)w,(float)h,sb->id==focused);
    gfx_begin_scissor_mode(x,y,w,h);
    float tx=(float)(x+8),ty=(float)(y+6);
    if(members && members->len>1) {
        for(size_t i=0;i<members->len;++i) {
            const SidebarInstance *member=ed_find_sidebar(&g_editor,members->items[i]);
            if(!member) continue;
            GfxRectangle rect=tab_rect(tx,ty,MenuFontSize(),&member->title,member->id==sb->id);
            SidebarGroupTabRect t={str_from(str_view(&sb->tab_group)),member->id,rect};
            array_push(&g_sidebar_group_tab_rects,t);
            tx+=rect.width+2;
        }
    } else gfx_draw_text_ex(g_font,str_cstr(&sb->title),(GfxVector2){tx,ty},MenuFontSize(),0,group("SidebarTitle"));
    if(sb->tabs.len) {
        DrawSidebarTabStrip(sb,(float)(x+8),(float)(y+header),MenuFontSize());
        header+=line_h;
    }
    int visible=maxi(1,(h-header-10-line_h)/line_h);
    if(!ed_sidebar_popout_active(&g_editor)||ed_sidebar_popout_id(&g_editor)!=sb->id)
        ed_update_scroll_for_sidebar(&g_editor,sb->id,visible);
    draw_rows(sb,&lines,DOCKED,-1,(float)x,(float)(y+header),(float)w,(float)(x+8),(float)w-16,g_font_size,line_h,visible,sb->id==focused);
    if(h>=header+2*line_h) DrawSidebarFooter(sb,(float)x,(float)w,(float)(y+h-4),line_h);
    gfx_end_scissor_mode();
    sidebar_line_list_free(&lines);
}

void DrawSidebars(void) {
    int screen=gfx_get_screen_width(),line_h=(int)g_font_size+4;
    int top=(ed_is_menu_bar_visible(&g_editor)?MenuBarHeight():0)+(ed_is_tab_bar_visible(&g_editor)?TabBarHeight():0);
    int bottom=gfx_get_screen_height()-(ed_is_status_bar_visible(&g_editor)?2:1)*LineHeight();
    int focused=ed_current_mode(&g_editor)==EDITOR_MODE_SIDEBAR?ed_focused_sidebar_id(&g_editor):0;
    for(int side=0;side<2;++side) {
        StrView edge=side?SV_LIT("right"):SV_LIT("left");
        EdIntList ids=ed_open_sidebar_ids_on(&g_editor,edge);
        if(!ids.len) {array_free(&ids);continue;}
        int w=ed_dock_size(&g_editor,edge)*(int)g_char_width;
        int x=side?screen-w:0,h=bottom-top;
        float gx=(float)(side?x:x+w)-kBorderGrabPx/2;
        SidebarBorderRect border={ids.items[0],true,side?-1:1,{gx,(float)top,kBorderGrabPx,(float)h}};
        array_push(&g_sidebar_border_rects,border);
        float sum=0;
        for(size_t i=0;i<ids.len;++i) sum+=fmaxf(0,ed_find_sidebar(&g_editor,ids.items[i])->stack_share);
        int *heights=xcalloc(ids.len,sizeof *heights);
        int used=0;
        for(size_t i=0;i<ids.len;++i) {
            float share=sum>0?fmaxf(0,ed_find_sidebar(&g_editor,ids.items[i])->stack_share)/sum:1.0f/(float)ids.len;
            heights[i]=i+1==ids.len?maxi(0,h-used):(int)lroundf((float)h*share);
            used+=heights[i];
        }
        int y=top;
        for(size_t i=0;i<ids.len;++i) {
            const SidebarInstance *sb=ed_find_sidebar(&g_editor,ids.items[i]);
            EdIntList members={0};
            if(sb->tab_group.len) members=ed_open_sidebar_ids_in_group(&g_editor,str_view(&sb->tab_group),edge);
            draw_one(sb,x,y,w,heights[i],&members,focused);
            array_free(&members);
            SidebarPanelRect panel={sb->id,{(float)x,(float)y,(float)w,(float)heights[i]}};
            array_push(&g_sidebar_panel_rects,panel);
            if(i+1<ids.len) {
                SidebarStackRect stack={ids.items[i],ids.items[i+1],{(float)x,(float)(y+heights[i])-kBorderGrabPx/2,(float)w,kBorderGrabPx},
                                        (float)y,(float)(heights[i]+heights[i+1])};
                array_push(&g_sidebar_stack_rects,stack);
            }
            y+=heights[i];
        }
        free(heights);
        array_free(&ids);
    }
    int upper=top,lower=bottom;
    const SidebarInstanceList *panels=ed_sidebars(&g_editor);
    for(size_t i=0;i<panels->len;++i) {
        const SidebarInstance *sb=&panels->items[i];
        bool up=sv_eq_cstr(str_view(&sb->position),"top");
        if(!sb->open || sb->popout_only || (!up&&!sv_eq_cstr(str_view(&sb->position),"bottom"))) continue;
        SidebarLineList lines=ed_flatten_sidebar(&g_editor,sb->id);
        int h=mini(((int)lines.len+1)*line_h+line_h+16,(bottom-top)/2);
        sidebar_line_list_free(&lines);
        int y=up?upper:lower-h;
        if(up) upper+=h;else lower-=h;
        SidebarBorderRect border={sb->id,false,up?1:-1,{0,(float)(up?y+h:y)-kBorderGrabPx/2,(float)screen,kBorderGrabPx}};
        array_push(&g_sidebar_border_rects,border);
        draw_one(sb,0,y,screen,h,NULL,focused);
    }
}

void DrawSidebarPaneContent(const Pane *pane,int id,float x,float y,float w,float h,bool active) {
    gfx_draw_rectangle((int)x,(int)y,(int)w,(int)h,group("Sidebar"));
    int line_h=LineHeight();
    float size=MenuFontSize(),cy=y,ch=h;
    const SidebarInstance *sb=ed_find_sidebar(&g_editor,id);
    if(!sb) return;
    if(sb->tabs.len) {
        float tx=x+8;
        gfx_begin_scissor_mode((int)x,(int)y,(int)w,(int)(size+4)+4);
        for(size_t i=0;i<sb->tabs.len;++i) {
            GfxRectangle rect=tab_rect(tx,y+4,size,&sb->tabs.items[i],(int)i==sb->active_tab);
            SidebarPaneRowRect item={id,(int)i,pane->id,rect};
            RegisterClickRegion(rect,ui_action_with_data(pane_tab,&item,sizeof item));
            tx+=rect.width+2;
        }
        gfx_end_scissor_mode();
        cy+=(float)line_h;ch-=(float)line_h;
    }
    ed_set_sidebar_wrap_cols(&g_editor,id,(int)((w-16)/fmaxf(1,MeasureUiText(SV_LIT("M"),size))));
    if(ch>=(float)(2*line_h)) {
        DrawSidebarFooter(sb,x,w,cy+ch-2,line_h);
        ch-=(float)line_h;
    }
    SidebarLineList lines=ed_flatten_sidebar(&g_editor,id);
    int visible=maxi(1,(int)ch/line_h);
    ed_update_scroll_for_pane(&g_editor,pane->id,visible,0);
    ed_update_scroll_for_sidebar(&g_editor,id,visible);
    gfx_begin_scissor_mode((int)x,(int)cy,(int)w,(int)ch);
    draw_rows(sb,&lines,PANE,pane->id,x,cy,w,x+8,w-16,size,line_h,visible,active);
    gfx_end_scissor_mode();
    sidebar_line_list_free(&lines);
    RegisterClickRegion((GfxRectangle){x,y,w,h},ui_action_with_data(pane_focus,&pane->id,sizeof pane->id));
}

// The parent column clips each entry to one row. The preview wraps long
// entries, keeping the highlight byte offsets relative to the source row.
static void draw_column(StrView text,const PickerHlSpanList *spans,int current,int scroll,
                        int rows,int cols,float x,float y,int line_h,int mark_x,int mark_width,bool wrap) {
    StrList lines=SplitLines(text);
    if(!wrap && current>=rows) scroll=mini(current-rows/2,(int)lines.len-rows);
    scroll=maxi(0,mini(scroll,(int)lines.len-1));
    int row=0;
    for(int i=scroll;i<(int)lines.len && row<rows;++i) {
        StrView raw=str_view(&lines.items[i]);
        if(i==current) gfx_draw_rectangle(mark_x,(int)(y+(float)(row*line_h))-1,mark_width,line_h,group("AccentTint"));
        if(!raw.len) {++row;continue;}
        bool colored=false;
        for(size_t j=0;j<spans->len;++j) {
            if(spans->items[j].row==i) {colored=true;break;}
        }
        GfxColor *colors=NULL;
        if(colored) {
            colors=xcalloc(raw.len,sizeof *colors);
            ui_picker_line_colors(raw,spans->items,spans->len,i,group("Normal"),colors);
        }
        size_t pos=0;
        do {
            size_t take=raw.len-pos<(size_t)cols?raw.len-pos:(size_t)cols;
            float ry=y+(float)(row*line_h);
            if(colored) DrawPickerColoredRun(raw,colors,pos,take,x,ry);
            else {
                Str part=str_from(sv_sub(raw,pos,take));
                gfx_draw_text_ex(g_font,str_cstr(&part),(GfxVector2){x,ry},g_font_size,0,group("Normal"));
                str_free(&part);
            }
            pos+=take;
            ++row;
        } while(wrap && pos<raw.len && row<rows);
        free(colors);
    }
    if(wrap && !text.len)
        gfx_draw_text_ex(g_font,"-- no preview --",(GfxVector2){x,y},g_font_size,0,group("Comment"));
    strlist_free(&lines);
}

void DrawSidebarPopout(void) {
    ed_refresh_sidebar_popout_preview(&g_editor);
    if(!ed_sidebar_popout_active(&g_editor)) return;
    const SidebarInstance *sb=ed_find_sidebar(&g_editor,ed_sidebar_popout_id(&g_editor));
    if(!sb) return;
    g_sidebar_row_rects.len=g_sidebar_panel_rects.len=g_sidebar_tab_rects.len=0;
    for(size_t i=0;i<g_sidebar_group_tab_rects.len;++i) str_free(&g_sidebar_group_tab_rects.items[i].group);
    g_sidebar_group_tab_rects.len=g_sidebar_border_rects.len=g_sidebar_stack_rects.len=0;
    g_pane_border_rects.len=g_pane_tab_chip_rects.len=0;
    ui_click_clear();
    int box_w=maxi(400,(int)((float)gfx_get_screen_width()*0.8f));
    int box_h=maxi(300,(int)((float)gfx_get_screen_height()*0.8f));
    FloatFrame f=DrawFloatFrame(box_w,box_h,str_view(&sb->title),-1,true);
    g_sidebar_popout_rect=(GfxRectangle){(float)f.box_x,(float)f.box_y,(float)f.box_w,(float)f.box_h};
    if(sb->tabs.len) {
        float title_w=gfx_measure_text_ex(g_font,str_cstr(&sb->title),MenuFontSize(),0).x;
        DrawSidebarTabStrip(sb,f.content_x+title_w+24,(float)(f.box_y+10),MenuFontSize());
    }
    int line_h=(int)g_font_size+4;
    float hint_size=MenuFontSize();
    bool preview=sb->on_preview_ref!=0 && !sb->help_open,parent=sb->parent_column && !sb->help_open;
    int right=f.box_x+f.box_w;
    int parent_w=parent?(int)(((float)right-f.content_x)*0.2f):0;
    int x=f.box_x+parent_w;
    float tx=f.content_x+(float)parent_w, y=f.content_y+4;
    int w=preview?(int)(((float)right-tx)*(parent?0.4f:0.38f)):right-(int)tx-4;
    int bottom=f.box_y+f.box_h-(int)hint_size-16;
    float text_y=y+(float)line_h+4;
    int rows=maxi(1,(bottom-(int)text_y)/line_h);
    if(parent) {
        gfx_draw_line(x,(int)y-4,x,bottom,group("PickerBorder"));
        gfx_begin_scissor_mode(f.box_x,(int)y-2,parent_w-2,bottom-(int)y+2);
        gfx_draw_text_ex(g_font,str_cstr(&sb->parent_title),(GfxVector2){f.content_x,y},g_font_size,0,group("Comment"));
        draw_column(str_view(&sb->parent_text),&sb->parent_spans,sb->parent_current_row,0,rows,
                    maxi(4,(int)((float)(parent_w-8)/g_char_width)),f.content_x,text_y,line_h,f.box_x+4,parent_w-10,false);
        gfx_end_scissor_mode();
    }
    SidebarLineList lines=ed_flatten_sidebar(&g_editor,sb->id);
    int visible=maxi(1,(bottom-(int)y)/line_h);
    ed_update_scroll_for_sidebar(&g_editor,sb->id,visible);
    gfx_begin_scissor_mode(x,(int)y-2,w,bottom-(int)y+2);
    draw_rows(sb,&lines,POPOUT,-1,(float)x,y,(float)w,tx,(float)right-tx-8,g_font_size,line_h,visible,true);
    if(!lines.len) gfx_draw_text_ex(g_font,"-- empty --",(GfxVector2){tx,y},g_font_size,0,group("Comment"));
    gfx_end_scissor_mode();
    sidebar_line_list_free(&lines);
    if(preview) {
        int div=x+w+6, width=right-div-20;
        gfx_draw_line(div,(int)y-4,div,bottom,group("PickerBorder"));
        float px=(float)(div+10);
        Str caption=str_from(ed_sidebar_popout_preview_title(&g_editor));
        gfx_begin_scissor_mode(div+1,(int)y-2,width+19,bottom-(int)y+2);
        gfx_draw_text_ex(g_font,caption.len?str_cstr(&caption):"Preview",(GfxVector2){px,y},g_font_size,0,group("Comment"));
        str_free(&caption);
        draw_column(ed_sidebar_popout_preview(&g_editor),ed_sidebar_popout_preview_spans(&g_editor),
                    ed_sidebar_popout_preview_current_row(&g_editor),ed_sidebar_popout_preview_scroll(&g_editor),
                    rows,maxi(10,(int)((float)width/g_char_width)),px,text_y,line_h,div+4,width+12,true);
        gfx_end_scissor_mode();
    }
    Str hint=sb->help_open?SidebarFooterHint(sb):str_printf("?: help   %sEsc/q/mod1+m: %s%s",
               sb->tabs.len?"Tab/S-Tab: switch view   ":"",sb->popout_only?"close":"dock",
               preview?"   mod1+j/k: scroll preview":"");
    float hint_w=gfx_measure_text_ex(g_font,str_cstr(&hint),hint_size,0).x;
    gfx_draw_text_ex(g_font,str_cstr(&hint),(GfxVector2){(float)right-hint_w-14,(float)(f.box_y+f.box_h)-hint_size-10},
                     hint_size,0,group("Comment"));
    str_free(&hint);
}
