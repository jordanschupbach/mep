#include "ui_state.h"

    typedef struct SidebarButton {
        const char *title;    // SidebarInstance::title the panel registers under
        const char *command;  // :command that builds + opens the panel
        int icon;             // Nerd Font codepoint, 0 = DrawRobotIcon
        int icon_open;        // codepoint while open, 0 = same as `icon`
        const char *tooltip;
        const char *binding;  // equivalent shortcut, if one exists
        const char *color;    // highlight group for the icon at rest (hover/open still override to WorkspaceActive)
    } SidebarButton;
    static const SidebarButton kSidebarButtons[] = {
        {"Files", "MepFileTree", 0xf07b, 0xf07c, "Files", "<Space>ff", "Yellow"},                       // nf-fa-folder / folder_open
        {"Buffers", "MepBuffers", 0xf0c5, 0, "Buffers", "<Space>bB", "Blue"},                            // nf-fa-files_o
        {"Git", "MepGitStatus", 0xe725, 0, "Git: status, log, branches, stash", "<Space>gg", "Orange"},  // nf-dev-git_branch
        {"Symbols", "MepSymbols", 0xf121, 0, "Symbols", NULL, "Purple"},                                // nf-fa-code
        {"Structure", "MepStructure", 0xf0e8, 0, "Structure", "<Space>ss", "Cyan"},                       // nf-fa-sitemap
        {"Todo", "MepActivityTodoPanel", 0xf046, 0, "Todo", "<Space>tt", "Green"},                         // nf-fa-check_square_o
        {"Tests", "MepActivityTestPanel", 0xf0c3, 0, "Tests", "<Space>tT", "Blue"},                        // nf-fa-flask
        {"Notifications", "MepNotifyPanel", 0xf0f3, 0, "Notifications", "<Space>nn", "Red"},              // nf-fa-bell
        {"AI Agent", "MepAiAgent", 0, 0, "AI agent", NULL, "Cyan"},
        {"AI Agents", "MepAiAgents", 0xf0c0, 0, "AI agents (connected Claude Code sessions)", "<Space>al / <Space>aa", "Purple"},  // nf-fa-users
    };
    typedef struct SearchButton {
        const char *command;  // :command that opens the picker
        int icon;             // Nerd Font codepoint
        const char *tooltip;
        const char *binding;  // equivalent shortcut
        const char *color;    // highlight group for the icon at rest
    } SearchButton;
    static const SearchButton kSearchButtons[] = {
        {"lua mep.buffer_search()", 0xf002, "Search in buffer", "/ or <Space>/", "Yellow"},           // nf-fa-search
        {"lua mep.live_grep()", 0xf1e5, "Search project (live grep)", "<Space>pr", "Green"},          // nf-fa-binoculars
        {"lua mep.buffers()", 0xf0c5, "Switch buffer", "<Space>bb", "Cyan"},                            // nf-fa-files_o
    };

typedef struct TabBar {
    float top, height, size, cy, right;
    GfxVector2 mouse;
    Str tooltip;
    float anchor;
} TabBar;

static void tooltip(TabBar *bar, GfxRectangle rect, const char *label) {
    if (*label && gfx_check_collision_point_rec(bar->mouse,rect)) {
        str_set(&bar->tooltip, sv_from_cstr(label));
        bar->anchor = rect.x + rect.width/2;
    }
}

static const SidebarInstance *find_panel(const char *title, bool open_only) {
    const SidebarInstanceList *panels = ed_sidebars(&g_editor);
    for (size_t i=0;i<panels->len;++i) {
        const SidebarInstance *s = &panels->items[i];
        if ((!open_only || s->open) && sv_eq_cstr(str_view(&s->title),title)) return s;
    }
    return NULL;
}

static void toggle_panel(void *ctx) {
    const SidebarButton *button = &kSidebarButtons[*(size_t *)ctx];
    const SidebarInstance *panel = find_panel(button->title,true);
    if (panel) ed_close_sidebar(&g_editor,panel->id);
    else ed_run_command(&g_editor,sv_from_cstr(button->command));
}
static void tab_command(void *ctx) { ed_run_command(&g_editor,sv_from_cstr(ctx)); }
static void tab_peer(void *ctx) { ed_jump_to_participant(&g_editor,sv_from_cstr(ctx)); }
static void switch_workspace(void *ctx) { ed_workspace_switch(&g_editor,*(int *)ctx); }
static void switch_tab(void *ctx) { ed_go_to_tab(&g_editor,*(int *)ctx); }
static void new_tab(void *ctx) { (void)ctx; ed_tab_new(&g_editor,SV_LIT("")); }
static void close_tab(void *ctx) { (void)ctx; ed_tab_delete(&g_editor); }

static GfxRectangle icon_button(TabBar *bar, int icon, bool open, const char *group) {
    float size = bar->height-4;
    bar->right -= size+2;
    GfxRectangle r = {bar->right,bar->top+2,size,size};
    bool hover = gfx_check_collision_point_rec(bar->mouse,r);
    if (open || hover)
        gfx_draw_rectangle_rounded(r,0.3f,4,ResolveHlGroup(open ? SV_LIT("WorkspaceActiveBg") : SV_LIT("MenuHighlight")));
    GfxColor color = ResolveHlGroup(hover ? SV_LIT("WorkspaceActive") : sv_from_cstr(group));
    if (!icon) {
        float pad = size*0.15f;
        DrawRobotIcon((GfxVector2){r.x+pad,r.y+pad},size-pad*2,color);
    } else {
        Str glyph = {0};
        str_push_codepoint(&glyph,(uint32_t)icon);
        float width = MeasureUiText(str_view(&glyph),bar->size);
        DrawUiText(str_view(&glyph),(GfxVector2){r.x+(size-width)/2,bar->cy},bar->size,color,false);
        str_free(&glyph);
    }
    return r;
}

static void divider(TabBar *bar) {
    bar->right -= 6;
    gfx_draw_rectangle((int)bar->right,(int)bar->top+4,1,(int)bar->height-8,ResolveHlGroup(SV_LIT("WorkspaceInactive")));
    bar->right -= 2;
}

static void panel_buttons(TabBar *bar) {
    for (size_t i=sizeof kSidebarButtons/sizeof *kSidebarButtons;i-->0;) {
        const SidebarButton *b=&kSidebarButtons[i];
        const SidebarInstance *panel=find_panel(b->title,false);
        bool open=panel && panel->open;
        GfxRectangle r=icon_button(bar,open && b->icon_open ? b->icon_open : b->icon,open,b->color);
        Str tip=str_from_cstr(b->tooltip);
        if (b->binding) str_appendf(&tip," (%s)",b->binding);
        if (!strcmp(b->title,"Notifications")) {
            int unread=ed_unread_notify_count(&g_editor);
            if (unread>0) {
                EditorNotifyLevel top=ed_unread_notify_max_level(&g_editor);
                float radius=fmaxf(2.5f,r.width*0.16f);
                GfxVector2 c={r.x+r.width-radius-1,r.y+radius+1};
                gfx_draw_circle_v(c,radius+1.5f,ResolveHlGroup(SV_LIT("TabBar")));
                gfx_draw_circle_v(c,radius,ResolveHlGroup(top==EDITOR_NOTIFY_ERROR ? SV_LIT("Red") :
                                top==EDITOR_NOTIFY_WARN ? SV_LIT("Yellow") : SV_LIT("Blue")));
                str_appendf(&tip," -- %d unread",unread);
            }
        }
        if (open) str_append_cstr(&tip," (click to close)");
        tooltip(bar,r,str_cstr(&tip));
        str_free(&tip);
        RegisterClickRegion(r,ui_action_with_data(toggle_panel,&i,sizeof i));
    }
    int id=ed_youtube_buffer_id(&g_editor);
    bool open=id>=0 && ed_is_buffer_on_screen(&g_editor,id);
    const YoutubeSession *yt=id>=0 ? ed_get_youtube_mutable(&g_editor,id) : NULL;
    bool hidden=!open && yt && yt->playback.playing && !yt->playback.ended;
    GfxRectangle rect=icon_button(bar,0xf167,open,"Red");
    tooltip(bar,rect,open ? "YouTube player (<leader>yt) (click to hide, keeps playing)" :
            hidden ? "YouTube player (<leader>yt) (playing in background, click to show)" : "YouTube player (<leader>yt)");
    RegisterClickRegion(rect,(UiAction){.fn=tab_command,.ctx="MepYoutube"});
    divider(bar);
    for (size_t i=sizeof kSearchButtons/sizeof *kSearchButtons;i-->0;) {
        const SearchButton *b=&kSearchButtons[i];
        GfxRectangle r=icon_button(bar,b->icon,false,b->color);
        Str tip=str_printf("%s (%s)",b->tooltip,b->binding);
        tooltip(bar,r,str_cstr(&tip));
        str_free(&tip);
        RegisterClickRegion(r,ui_action_with_data(tab_command,b->command,strlen(b->command)+1));
    }
    divider(bar);
}

static void participants(TabBar *bar) {
    ParticipantInfoList list=ed_participants(&g_editor);
    for (size_t i=0;i<list.len;++i) {
        const ParticipantInfo *p=&list.items[i];
        bool agent=p->kind==PARTICIPANT_KIND_AGENT;
        float size=bar->height-6;
        bar->right-=size+4;
        GfxRectangle r={bar->right,bar->top+3,size,size};
        gfx_draw_rectangle_rounded(r,0.3f,4,ToRaylib(ParticipantColor(str_view(&p->id))));
        if (agent) {
            float pad=size*0.15f, radius=size*0.24f;
            DrawRobotIcon((GfxVector2){r.x+pad,r.y+pad},size-pad*2,(GfxColor)GFX_WHITE_INIT);
            DrawAgentStatusBadge((GfxVector2){r.x+size-radius*0.75f,r.y+size-radius*0.75f},radius,str_view(&p->status));
        } else {
            char initial[2]={p->name.len ? p->name.ptr[0] : '?',0};
            float w=gfx_measure_text_ex(g_font,initial,bar->size,0).x;
            gfx_draw_text_ex(g_font,initial,(GfxVector2){r.x+(size-w)/2,r.y+(size-bar->size)/2},bar->size,0,(GfxColor)GFX_WHITE_INIT);
        }
        Str tip=str_from(str_view(p->name.len ? &p->name : &p->id));
        if (agent && p->status.len && !sv_eq_cstr(str_view(&p->status),"idle")) {
            str_append_cstr(&tip," — ");
            for(size_t j=0;j<p->status.len;++j) str_push(&tip,p->status.ptr[j]=='_'?' ':p->status.ptr[j]);
        }
        tooltip(bar,r,str_cstr(&tip));
        str_free(&tip);
        RegisterClickRegion(r,ui_action_with_data(tab_peer,str_cstr(&p->id),p->id.len+1));
    }
    participant_info_list_free(&list);
    if (ed_is_stt_recording(&g_editor)) {
        bar->right-=bar->size+6;
        GfxColor color=ResolveHlGroup(SV_LIT("Red"));
        color.a=(unsigned char)(255*(0.6f+0.4f*sinf((float)gfx_get_time()*4)));
        DrawMicIcon((GfxVector2){bar->right,bar->cy},bar->size,color);
    }
}

typedef struct WorkspaceChip {
    int id;
    bool active,creating;
    Str name,full,shortened,tip;
} WorkspaceChip;

static float workspace_chips(TabBar *bar, const Project *project, float x, float available) {
    ARRAY(WorkspaceChip) labels={0};
    float full_width=0,short_width=0;
    for(int i=0;i<ed_workspace_count(&g_editor);++i) {
        const Workspace *ws=&project->workspaces.items[i];
        WorkspaceChip l={.id=ws->id,.active=i==ed_active_workspace_index(&g_editor),.creating=ws->creating};
        l.name=str_from(str_view(&ws->name));
        const char *modified=!ws->creating && ed_workspace_has_modified_buffers(&g_editor,ws->id) ? "*" : "";
        const char *suffix=ws->creating ? "..." : ws->git_dirty ? "+" : "";
        l.full=str_printf(" [%s%s%s] ",str_cstr(&ws->name),modified,suffix);
        l.shortened=str_printf(" [%.3s%s%s] ",str_cstr(&ws->name),modified,suffix);
        l.tip=str_from(str_view(&ws->root));
        if(ws->branch.len) str_appendf(&l.tip,"  @ %s",str_cstr(&ws->branch));
        if(ws->creating) str_append_cstr(&l.tip,"  (creating worktree...)");
        full_width+=MeasureUiText(str_view(&l.full),bar->size);
        short_width+=MeasureUiText(str_view(l.active?&l.full:&l.shortened),bar->size);
        array_push(&labels,l);
    }
    int hidden=0;
    for(size_t i=0;i<labels.len;++i) {
        WorkspaceChip *l=&labels.items[i];
        if(full_width>available && short_width>available && !l->active) ++hidden;
        else {
            StrView text=str_view(full_width<=available || l->active ? &l->full : &l->shortened);
            float w=MeasureUiText(text,bar->size);
            GfxRectangle r={x,bar->top,w,bar->height};
            GfxColor color=ResolveHlGroup(l->active?SV_LIT("WorkspaceActive"):SV_LIT("WorkspaceInactive"));
            if(l->active) gfx_draw_rectangle_rounded((GfxRectangle){x,bar->top+2,w,bar->height-4},0.3f,4,ResolveHlGroup(SV_LIT("WorkspaceActiveBg")));
            if(l->creating) color.a=(unsigned char)(color.a/2);
            DrawUiText(text,(GfxVector2){x,bar->cy},bar->size,color,false);
            tooltip(bar,r,str_cstr(&l->tip));
            if(!l->creating) {
                RegisterClickRegion(r,ui_action_with_data(switch_workspace,&l->id,sizeof l->id));
                if(gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE) && gfx_check_collision_point_rec(bar->mouse,r)) {
                    Str cmd=str_printf("wsdelete %s",str_cstr(&l->name));
                    ed_run_command(&g_editor,str_view(&cmd));
                    str_free(&cmd);
                }
            }
            x+=w;
        }
        str_free(&l->name); str_free(&l->full); str_free(&l->shortened); str_free(&l->tip);
    }
    array_free(&labels);
    if(hidden) {
        Str more=str_printf(" +%d ",hidden);
        float w=DrawUiText(str_view(&more),(GfxVector2){x,bar->cy},bar->size,ResolveHlGroup(SV_LIT("WorkspaceInactive")),false);
        RegisterClickRegion((GfxRectangle){x,bar->top,w,bar->height},(UiAction){.fn=tab_command,.ctx="wslist"});
        x+=w;
        str_free(&more);
    }
    return x;
}

static void tab_item(TabBar *bar,float *x,StrView text,float size,const char *color,const char *tip,UiAction action,bool highlight) {
    float width=MeasureUiText(text,size);
    GfxRectangle r={*x,bar->top,width,bar->height};
    if(highlight && gfx_check_collision_point_rec(bar->mouse,r)) color="WorkspaceActive";
    DrawUiText(text,(GfxVector2){*x,bar->top+(bar->height-size)/2},size,ResolveHlGroup(sv_from_cstr(color)),false);
    tooltip(bar,r,tip);
    RegisterClickRegion(r,action);
    *x+=width;
}

void DrawTabBar(int y) {
    int screen=gfx_get_screen_width(),height=TabBarHeight();
    TabBar bar={.top=(float)y,.height=(float)height,.size=MenuFontSize(),.right=(float)screen-4,.mouse=gfx_get_mouse_position()};
    bar.cy=bar.top+(bar.height-bar.size)/2;
    gfx_draw_rectangle(0,y,screen,height,ResolveHlGroup(SV_LIT("TabBar")));
    panel_buttons(&bar);
    participants(&bar);
    const Project *project=ed_active_project(&g_editor);
    Str label=project->name.len<=24?str_printf(" [%s] ",str_cstr(&project->name)):
                                    str_printf(" [%.23s…] ",str_cstr(&project->name));
    Str tip=str_from(str_view(&project->root));
    if(ed_project_count(&g_editor)>1) str_appendf(&tip,"  (%d projects loaded)",ed_project_count(&g_editor));
    str_append_cstr(&tip,"  (<Space>pp)");
    float x=4;
    tab_item(&bar,&x,str_view(&label),bar.size,"ProjectLabel",str_cstr(&tip),(UiAction){.fn=tab_command,.ctx="lua mep.projects_open()"},false);
    x+=2;
    str_free(&label); str_free(&tip);
    StrView on=SV_LIT(" \uf111 "),off=SV_LIT(" \uf10c "),add=SV_LIT(" \uf067 "),close=SV_LIT(" \uf00d ");
    StrView ws_add=SV_LIT(" [+]"),ws_close=SV_LIT(" [-] ");
    float icon_size=bar.size*0.75f, small=bar.size*0.55f;
    float circle=fmaxf(MeasureUiText(on,icon_size),MeasureUiText(off,icon_size));
    float reserved=circle*(float)ed_tab_count(&g_editor)+MeasureUiText(add,small)+MeasureUiText(close,small)+MeasureUiText(ws_add,bar.size)+MeasureUiText(ws_close,bar.size);
    x=workspace_chips(&bar,project,x,bar.right-4-x-reserved);
    tab_item(&bar,&x,ws_add,bar.size,"Green","New workspace (<Space>wn or Ctrl-Shift-T)",(UiAction){.fn=tab_command,.ctx="lua mep.workspace_new_prompt()"},true);
    tab_item(&bar,&x,ws_close,bar.size,"Red","Close active workspace (<Space>wd)",(UiAction){.fn=tab_command,.ctx="wsdelete"},true);
    for(int i=0;i<ed_tab_count(&g_editor);++i) {
        bool active=i==ed_active_tab_index(&g_editor);
        char hint[80]="";
        if(!active && ed_tab_count(&g_editor)>1) snprintf(hint,sizeof hint,"Switch to tab %d (Ctrl-Tab / Ctrl-Shift-Tab)",i+1);
        tab_item(&bar,&x,active?on:off,icon_size,active?"TabActive":"TabInactive",hint,ui_action_with_data(switch_tab,&i,sizeof i),false);
    }
    tab_item(&bar,&x,add,small,"StatusLineFg","New tab (Ctrl-T)",(UiAction){.fn=new_tab},false);
    tab_item(&bar,&x,close,small,"StatusLineFg","Close tab",(UiAction){.fn=close_tab},false);
    DrawSimpleTooltip(str_view(&bar.tooltip),bar.anchor,bar.top+bar.height,bar.height);
    str_free(&bar.tooltip);
}
