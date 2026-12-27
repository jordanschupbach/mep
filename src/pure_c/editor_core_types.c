// Pure-C core (plans/PURE_C_SPRINT_PLAN.md S3): init / free / copy for the
// types in editor_core_types.h, and the default member initialisers of
// editor_core_fields.h (ed_core_fields_init / ed_core_fields_free).

#include "editor_core_types.h"

#include <stdlib.h>
#include <string.h>

#include "editor_state.h"

const OrgHeadingStyle kOrgHeadingStyles[ORG_HEADING_STYLE_COUNT] = {
    {1.60f, 2},  // *
    {1.32f, 2},  // **
    {1.12f, 1},  // ***
    {1.00f, 1},  // **** and deeper
};

// --- Helpers ----------------------------------------------------------------

static void copy_str(Str *dst, const Str *src) {
    if (dst == src) return;
    str_set(dst, str_view(src));
}

void ed_strlist_copy(StrList *dst, const StrList *src) {
    if (dst == src) return;
    strlist_free(dst);
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

void ed_picker_span_list_copy(PickerHlSpanList *dst, const PickerHlSpanList *src) {
    if (dst == src) return;
    editor_picker_span_list_free(dst);
    for (size_t i = 0; i < src->len; i++) {
        PickerHlSpan span;
        editor_picker_span_init(&span);
        editor_picker_span_copy(&span, &src->items[i]);
        array_push(dst, span);
    }
}

void ed_int_list_free(EdIntList *l) { array_free(l); }

void ed_str_pair_init(EdStrPair *p) {
    str_init(&p->first);
    str_init(&p->second);
}

void ed_str_pair_free(EdStrPair *p) {
    str_free(&p->first);
    str_free(&p->second);
}

void ed_str_pair_copy(EdStrPair *dst, const EdStrPair *src) {
    copy_str(&dst->first, &src->first);
    copy_str(&dst->second, &src->second);
}

void ed_str_pair_list_free(EdStrPairList *l) {
    for (size_t i = 0; i < l->len; i++) ed_str_pair_free(&l->items[i]);
    array_free(l);
}

void ed_int_str_pair_list_free(EdIntStrPairList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].second);
    array_free(l);
}

// --- editor_types.h ------------------------------------------------------------

void sidebar_instance_init(SidebarInstance *s) {
    memset(s, 0, sizeof *s);
    s->position = str_from_cstr("right");
    s->size = 34;
    s->stack_share = 1.0f;
    s->parent_current_row = -1;
    s->last_current_row = -1;
}

void sidebar_instance_free(SidebarInstance *s) {
    str_free(&s->title);
    editor_sidebar_payload_free(&s->sections, NULL, NULL);
    str_free(&s->position);
    strlist_free(&s->tabs);
    str_free(&s->tab_group);
    str_free(&s->parent_text);
    str_free(&s->parent_title);
    editor_picker_span_list_free(&s->parent_spans);
    ed_str_pair_list_free(&s->help_keys);
    memset(s, 0, sizeof *s);  // (not re-initialised: init allocates `position`)
}

void sidebar_instance_list_free(SidebarInstanceList *l) {
    for (size_t i = 0; i < l->len; i++) sidebar_instance_free(&l->items[i]);
    array_free(l);
}

void sidebar_line_init(SidebarLine *l) {
    memset(l, 0, sizeof *l);
    l->kind = SIDEBAR_LINE_KIND_SECTION_HEADER;
    l->widget_index = -1;
}

void sidebar_line_free(SidebarLine *l) {
    str_free(&l->text);
    str_free(&l->hl);
    editor_picker_span_list_free(&l->spans);
    str_free(&l->image);
    sidebar_line_init(l);
}

void sidebar_line_copy(SidebarLine *dst, const SidebarLine *src) {
    if (dst == src) return;
    dst->kind = src->kind;
    dst->section_index = src->section_index;
    dst->widget_index = src->widget_index;
    copy_str(&dst->text, &src->text);
    copy_str(&dst->hl, &src->hl);
    dst->current = src->current;
    ed_picker_span_list_copy(&dst->spans, &src->spans);
    copy_str(&dst->image, &src->image);
    dst->image_index = src->image_index;
    dst->image_rows = src->image_rows;
}

void sidebar_line_list_free(SidebarLineList *l) {
    for (size_t i = 0; i < l->len; i++) sidebar_line_free(&l->items[i]);
    array_free(l);
}

void picker_item_init(PickerItem *p) { memset(p, 0, sizeof *p); }

void picker_item_free(PickerItem *p) {
    str_free(&p->display);
    str_free(&p->data);
    str_free(&p->key);
    editor_picker_span_list_free(&p->spans);
}

void picker_item_copy(PickerItem *dst, const PickerItem *src) {
    if (dst == src) return;
    copy_str(&dst->display, &src->display);
    copy_str(&dst->data, &src->data);
    copy_str(&dst->key, &src->key);
    ed_picker_span_list_copy(&dst->spans, &src->spans);
}

void picker_item_list_free(PickerItemList *l) { editor_picker_item_records_free(l); }

void picker_item_list_copy(PickerItemList *dst, const PickerItemList *src) {
    if (dst == src) return;
    picker_item_list_free(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        PickerItem item;
        picker_item_init(&item);
        picker_item_copy(&item, &src->items[i]);
        array_push(dst, item);
    }
}

void completion_candidate_init(CompletionCandidate *c) { memset(c, 0, sizeof *c); }

void completion_candidate_free(CompletionCandidate *c) {
    str_free(&c->text);
    str_free(&c->kind);
    str_free(&c->detail);
    str_free(&c->doc);
}

void completion_candidate_copy(CompletionCandidate *dst, const CompletionCandidate *src) {
    copy_str(&dst->text, &src->text);
    copy_str(&dst->kind, &src->kind);
    copy_str(&dst->detail, &src->detail);
    copy_str(&dst->doc, &src->doc);
}

void completion_candidate_list_free(CompletionCandidateList *l) {
    for (size_t i = 0; i < l->len; i++) completion_candidate_free(&l->items[i]);
    array_free(l);
}

void roam_graph_node_init(RoamGraphNode *n) { memset(n, 0, sizeof *n); }

void roam_graph_node_free(RoamGraphNode *n) {
    str_free(&n->id);
    str_free(&n->title);
    str_free(&n->path);
    n->hop = 0;
}

void roam_graph_node_copy(RoamGraphNode *dst, const RoamGraphNode *src) {
    copy_str(&dst->id, &src->id);
    copy_str(&dst->title, &src->title);
    copy_str(&dst->path, &src->path);
    dst->hop = src->hop;
}

void roam_graph_node_list_free(RoamGraphNodeList *l) {
    for (size_t i = 0; i < l->len; i++) roam_graph_node_free(&l->items[i]);
    array_free(l);
}

void hint_match_init(HintMatch *m) { memset(m, 0, sizeof *m); }

void hint_match_free(HintMatch *m) {
    str_free(&m->label);
    hint_match_init(m);
}

void hint_match_copy(HintMatch *dst, const HintMatch *src) {
    dst->row = src->row;
    dst->col = src->col;
    copy_str(&dst->label, &src->label);
}

void hint_match_list_free(HintMatchList *l) {
    for (size_t i = 0; i < l->len; i++) hint_match_free(&l->items[i]);
    array_free(l);
}

void quick_jump_match_init(QuickJumpMatch *m) {
    memset(m, 0, sizeof *m);
    m->pane_id = -1;
}

void quick_jump_match_free(QuickJumpMatch *m) {
    str_free(&m->label);
    quick_jump_match_init(m);
}

void quick_jump_match_copy(QuickJumpMatch *dst, const QuickJumpMatch *src) {
    dst->pane_id = src->pane_id;
    dst->row = src->row;
    dst->col = src->col;
    copy_str(&dst->label, &src->label);
}

void quick_jump_match_list_free(QuickJumpMatchList *l) {
    for (size_t i = 0; i < l->len; i++) quick_jump_match_free(&l->items[i]);
    array_free(l);
}

void which_key_binding_init(WhichKeyBinding *b) { memset(b, 0, sizeof *b); }

void which_key_binding_free(WhichKeyBinding *b) {
    str_free(&b->sequence);
    str_free(&b->description);
    str_free(&b->icon_hl);
    which_key_binding_init(b);
}

void which_key_binding_copy(WhichKeyBinding *dst, const WhichKeyBinding *src) {
    copy_str(&dst->sequence, &src->sequence);
    copy_str(&dst->description, &src->description);
    dst->lua_ref = src->lua_ref;
    dst->icon = src->icon;
    copy_str(&dst->icon_hl, &src->icon_hl);
}

void which_key_binding_list_free(WhichKeyBindingList *l) {
    for (size_t i = 0; i < l->len; i++) which_key_binding_free(&l->items[i]);
    array_free(l);
}

void which_key_group_init(WhichKeyGroup *g) { memset(g, 0, sizeof *g); }

void which_key_group_free(WhichKeyGroup *g) {
    str_free(&g->label);
    str_free(&g->icon_hl);
    which_key_group_init(g);
}

void which_key_group_copy(WhichKeyGroup *dst, const WhichKeyGroup *src) {
    copy_str(&dst->label, &src->label);
    dst->icon = src->icon;
    copy_str(&dst->icon_hl, &src->icon_hl);
}

void which_key_display_entry_init(WhichKeyDisplayEntry *d) { memset(d, 0, sizeof *d); }

void which_key_display_entry_free(WhichKeyDisplayEntry *d) {
    str_free(&d->key);
    str_free(&d->label);
    str_free(&d->icon_hl);
    which_key_display_entry_init(d);
}

void which_key_display_entry_copy(WhichKeyDisplayEntry *dst, const WhichKeyDisplayEntry *src) {
    copy_str(&dst->key, &src->key);
    copy_str(&dst->label, &src->label);
    dst->icon = src->icon;
    copy_str(&dst->icon_hl, &src->icon_hl);
}

void which_key_display_entry_list_free(WhichKeyDisplayEntryList *l) {
    for (size_t i = 0; i < l->len; i++) which_key_display_entry_free(&l->items[i]);
    array_free(l);
}

// --- Types nested in class Editor ------------------------------------------------

void notify_options_init(NotifyOptions *o) { memset(o, 0, sizeof *o); }

void notify_options_free(NotifyOptions *o) {
    str_free(&o->subtitle);
    notify_options_init(o);
}

void todo_match_init(TodoMatch *m) { memset(m, 0, sizeof *m); }

void todo_match_free(TodoMatch *m) {
    str_free(&m->keyword);
    todo_match_init(m);
}

void todo_match_list_free(TodoMatchList *l) {
    for (size_t i = 0; i < l->len; i++) todo_match_free(&l->items[i]);
    array_free(l);
}

void completion_path_prefix_init(CompletionPathPrefix *p) { memset(p, 0, sizeof *p); }

void completion_path_prefix_free(CompletionPathPrefix *p) {
    str_free(&p->dir);
    str_free(&p->base);
    completion_path_prefix_init(p);
}

void snippet_stop_init(SnippetStop *s) { memset(s, 0, sizeof *s); }

void snippet_stop_free(SnippetStop *s) {
    strlist_free(&s->choices);
    snippet_stop_init(s);
}

void snippet_stop_copy(SnippetStop *dst, const SnippetStop *src) {
    if (dst == src) return;
    dst->num = src->num;
    dst->s = src->s;
    dst->e = src->e;
    ed_strlist_copy(&dst->choices, &src->choices);
    dst->choice = src->choice;
}

void snippet_stop_list_free(SnippetStopList *l) {
    for (size_t i = 0; i < l->len; i++) snippet_stop_free(&l->items[i]);
    array_free(l);
}

void file_tree_row_init(FileTreeRow *r) { memset(r, 0, sizeof *r); }

void file_tree_row_free(FileTreeRow *r) {
    str_free(&r->full_path);
    str_free(&r->name);
    file_tree_row_init(r);
}

void file_tree_row_copy(FileTreeRow *dst, const FileTreeRow *src) {
    copy_str(&dst->full_path, &src->full_path);
    copy_str(&dst->name, &src->name);
    dst->is_dir = src->is_dir;
    dst->depth = src->depth;
    dst->expanded = src->expanded;
}

void file_tree_row_list_free(FileTreeRowList *l) {
    for (size_t i = 0; i < l->len; i++) file_tree_row_free(&l->items[i]);
    array_free(l);
}

void buffer_content_key_init(BufferContentKey *k) {
    memset(k, 0, sizeof *k);
    k->epoch = -1;
}

void buffer_content_key_free(BufferContentKey *k) {
    str_free(&k->filetype);
    buffer_content_key_init(k);
}

void buffer_content_key_copy(BufferContentKey *dst, const BufferContentKey *src) {
    dst->epoch = src->epoch;
    dst->lines = src->lines;
    dst->bytes = src->bytes;
    copy_str(&dst->filetype, &src->filetype);
}

bool buffer_content_key_equal(const BufferContentKey *a, const BufferContentKey *b) {
    return a->epoch == b->epoch && a->lines == b->lines && a->bytes == b->bytes &&
           sv_eq(str_view(&a->filetype), str_view(&b->filetype));
}

void mepml_parse_cache_init(MepmlParseCache *c) {
    memset(c, 0, sizeof *c);
    intmap_init(&c->part_styles, sizeof(const MepmlComputed *));
}

void mepml_parse_cache_free(MepmlParseCache *c) {
    intmap_free(&c->part_styles);
    mepml_parse_cache_init(c);
}

void lsp_text_edit_init(LspTextEdit *t) { memset(t, 0, sizeof *t); }

void lsp_text_edit_free(LspTextEdit *t) {
    str_free(&t->new_text);
    lsp_text_edit_init(t);
}

void lsp_text_edit_copy(LspTextEdit *dst, const LspTextEdit *src) {
    dst->start_line = src->start_line;
    dst->start_char = src->start_char;
    dst->end_line = src->end_line;
    dst->end_char = src->end_char;
    copy_str(&dst->new_text, &src->new_text);
}

void lsp_text_edit_list_free(LspTextEditList *l) {
    for (size_t i = 0; i < l->len; i++) lsp_text_edit_free(&l->items[i]);
    array_free(l);
}

void mapping_description_init(MappingDescription *m) { memset(m, 0, sizeof *m); }

void mapping_description_free(MappingDescription *m) {
    str_free(&m->key);
    str_free(&m->description);
    mapping_description_init(m);
}

void mapping_description_list_free(MappingDescriptionList *l) {
    for (size_t i = 0; i < l->len; i++) mapping_description_free(&l->items[i]);
    array_free(l);
}

void dir_entry_init(DirEntry *d) { memset(d, 0, sizeof *d); }

void dir_entry_free(DirEntry *d) {
    str_free(&d->name);
    dir_entry_init(d);
}

void dir_entry_copy(DirEntry *dst, const DirEntry *src) {
    copy_str(&dst->name, &src->name);
    dst->is_dir = src->is_dir;
    dst->mtime = src->mtime;
}

void dir_entry_list_free(DirEntryList *l) {
    for (size_t i = 0; i < l->len; i++) dir_entry_free(&l->items[i]);
    array_free(l);
}

void collaboration_peer_info_init(CollaborationPeerInfo *p) { memset(p, 0, sizeof *p); }

void collaboration_peer_info_free(CollaborationPeerInfo *p) {
    str_free(&p->id);
    str_free(&p->name);
    collaboration_peer_info_init(p);
}

void collaboration_peer_info_list_free(CollaborationPeerInfoList *l) {
    for (size_t i = 0; i < l->len; i++) collaboration_peer_info_free(&l->items[i]);
    array_free(l);
}

void participant_info_init(ParticipantInfo *p) {
    memset(p, 0, sizeof *p);
    p->kind = PARTICIPANT_KIND_HUMAN;
    p->buffer_id = -1;
    p->terminal_buffer_id = -1;
}

void participant_info_free(ParticipantInfo *p) {
    str_free(&p->id);
    str_free(&p->name);
    str_free(&p->status);
    participant_info_init(p);
}

void participant_info_copy(ParticipantInfo *dst, const ParticipantInfo *src) {
    copy_str(&dst->id, &src->id);
    copy_str(&dst->name, &src->name);
    dst->kind = src->kind;
    dst->buffer_id = src->buffer_id;
    dst->row = src->row;
    dst->col = src->col;
    dst->has_location = src->has_location;
    copy_str(&dst->status, &src->status);
    dst->terminal_buffer_id = src->terminal_buffer_id;
}

void participant_info_list_free(ParticipantInfoList *l) {
    for (size_t i = 0; i < l->len; i++) participant_info_free(&l->items[i]);
    array_free(l);
}

void mepml_gui_view_init(MepmlGuiView *v) { memset(v, 0, sizeof *v); }

void mepml_gui_view_free(MepmlGuiView *v) {
    str_free(&v->status);
    mepml_gui_view_init(v);
}

void exec_app_view_init(ExecAppView *v) { memset(v, 0, sizeof *v); }

void exec_app_view_free(ExecAppView *v) {
    str_free(&v->status);
    exec_app_view_init(v);
}

void doc_list_marker_args_init(DocListMarkerArgs *a) { memset(a, 0, sizeof *a); }

void doc_list_marker_args_free(DocListMarkerArgs *a) {
    str_free(&a->media);
    doc_list_marker_args_init(a);
}

void doc_list_marker_args_copy(DocListMarkerArgs *dst, const DocListMarkerArgs *src) {
    dst->conceal = src->conceal;
    dst->star_bullets = src->star_bullets;
    copy_str(&dst->media, &src->media);
}

void org_row_scan_state_init(OrgRowScanState *s) {
    memset(s, 0, sizeof *s);
    buffer_content_key_init(&s->key);
    s->buffer_id = -1;
}

void org_row_scan_state_free(OrgRowScanState *s) {
    buffer_content_key_free(&s->key);
    array_free(&s->emphasis);
    array_free(&s->links);
    org_row_scan_state_init(s);
}

void file_preview_init(FilePreview *p) {
    memset(p, 0, sizeof *p);
    p->kind = FILE_PREVIEW_KIND_NONE;
    p->anchor_buffer = -1;
}

void file_preview_free(FilePreview *p) {
    str_free(&p->title);
    str_free(&p->text);
    editor_picker_span_list_free(&p->spans);
    str_free(&p->pending_path);
    array_free(&p->rgba);
    str_free(&p->info);
    file_preview_init(p);
}

void file_preview_reset(FilePreview *p) { file_preview_free(p); }

void pending_pane_restore_init(PendingPaneRestore *p) {
    memset(p, 0, sizeof *p);
    p->saved_pane_id = -1;
    p->placeholder_buffer = -1;
}

void pending_pane_restore_free(PendingPaneRestore *p) {
    str_free(&p->kind);
    str_free(&p->file);
    strlist_free(&p->buffer_tabs);
    pending_pane_restore_init(p);
}

void pending_pane_restore_list_free(PendingPaneRestoreList *l) {
    for (size_t i = 0; i < l->len; i++) pending_pane_restore_free(&l->items[i]);
    array_free(l);
}

void org_cards_cache_init(OrgCardsCache *c) {
    memset(c, 0, sizeof *c);
    buffer_content_key_init(&c->key);
    c->theme = -1;
}

void org_cards_cache_free(OrgCardsCache *c) {
    buffer_content_key_free(&c->key);
    str_free(&c->sheets);
    org_block_cards_free(&c->cards);
    org_cards_cache_init(c);
}

void org_tables_cache_init(OrgTablesCache *c) {
    memset(c, 0, sizeof *c);
    buffer_content_key_init(&c->key);
}

void org_tables_cache_free(OrgTablesCache *c) {
    buffer_content_key_free(&c->key);
    org_table_grid_list_free(&c->tables);
    org_tables_cache_init(c);
}

void org_block_card_list_copy(OrgBlockCardList *dst, const OrgBlockCardList *src) {
    if (dst == src) return;
    org_block_cards_free(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        OrgBlockCard card;
        org_block_card_init(&card);
        org_block_card_copy(&card, &src->items[i]);
        array_push(dst, card);
    }
}

void org_table_grid_list_copy(OrgTableGridList *dst, const OrgTableGridList *src) {
    if (dst == src) return;
    org_table_grid_list_free(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        OrgTableGrid grid;
        org_table_grid_init(&grid);
        org_table_grid_copy(&grid, &src->items[i]);
        array_push(dst, grid);
    }
}

void nb_kernel_spec_copy(NbKernelSpec *dst, const NbKernelSpec *src) {
    if (dst == src) return;
    copy_str(&dst->name, &src->name);
    copy_str(&dst->display_name, &src->display_name);
    copy_str(&dst->language, &src->language);
    ed_strlist_copy(&dst->command, &src->command);
    dst->mode = src->mode;
}

void nb_kernel_spec_list_copy(NbKernelSpecArray *dst, const NbKernelSpecArray *src) {
    if (dst == src) return;
    editor_notebook_specs_free(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        NbKernelSpec spec;
        memset(&spec, 0, sizeof spec);
        nb_kernel_spec_copy(&spec, &src->items[i]);
        array_push(dst, spec);
    }
}

// --- The fields ---------------------------------------------------------------

// Construction order (ed_init, formerly Editor::Editor): the EditorState base
// (editor_state_init), then these members' default initialisers
// (ed_core_fields_init), then the constructor body -- which is ed_init's own:
//     editor_buffer_table_append(e, <new BufferCore>);
//     ed_bootstrap_initial_project(e);
//     ed_apply_theme(e, SV_LIT("mep-dark"));
// So ed_init is: editor_state_init(e); ed_core_fields_init(e); <body>.
void ed_core_fields_init(EditorState *e) {
    intmap_init(&e->mepml_table_grids_, sizeof(OrgTableGridList *));
    intmap_init(&e->mepml_block_cards_, sizeof(OrgBlockCardList *));
    intmap_init(&e->mepml_parse_cxx_, sizeof(MepmlParseCache *));
    intmap_init(&e->doc_sheet_styles_cxx_, sizeof(const MepmlComputed *));
    e->doc_sheet_styles_cxx_gen_ = 0;
    e->doc_conceal_namespaces_[0] = -1;
    e->doc_conceal_namespaces_[1] = -1;
    e->mepml_sheets_checked_ = 0;
    org_row_scan_state_init(&e->org_row_scan_);
    e->notebook_python_ = str_from_cstr("python3");
    e->notebook_fig_path_ = str_from_cstr("figures/");
    e->notebook_kernels_ = (NbKernelSpecArray)ARRAY_INIT;
    {
        NbKernelSpec python;
        memset(&python, 0, sizeof python);
        python.name = str_from_cstr("python3");
        python.display_name = str_from_cstr("Python 3");
        python.language = str_from_cstr("py");
        python.mode = NB_KERNEL_PYTHON;
        array_push(&e->notebook_kernels_, python);
    }
    e->notebook_kernels_configured_ = (NbKernelSpecArray)ARRAY_INIT;
    memset(&e->html_measure_, 0, sizeof e->html_measure_);
    e->native_window_handle_ = NULL;
    e->gui_backend_ = NULL;
    umap_init(&e->pdf_note_latex_png_);
    str_init(&e->worktree_dir_override_);
    strmap_init(&e->namespace_ids_, sizeof(int));
    spell_init(&e->spell_);
    str_init(&e->prompt_title_);
    str_init(&e->prompt_input_);
    memset(&e->prompt_native_callback_, 0, sizeof e->prompt_native_callback_);
    str_init(&e->confirm_message_);
    memset(&e->confirm_native_callback_, 0, sizeof e->confirm_native_callback_);
    str_init(&e->select_title_);
    e->select_items_ = (StrList)STRLIST_INIT;
    str_init(&e->preview_title_);
    str_init(&e->preview_text_);
    str_init(&e->preview_action_hint_);
    e->org_settings_wide_lines_ = (EdSizePairList)ARRAY_INIT;
    e->sidebars_ = (SidebarInstanceList)ARRAY_INIT;
    intmap_init(&e->buffer_drag_resolvers_, sizeof(int));
    strmap_init(&e->tab_group_active_, sizeof(int));
    intmap_init(&e->sidebar_pane_buffers_, sizeof(int));
    str_init(&e->sidebar_popout_preview_key_);
    str_init(&e->sidebar_popout_preview_title_);
    str_init(&e->sidebar_popout_preview_text_);
    e->sidebar_popout_preview_spans_ = (PickerHlSpanList)ARRAY_INIT;
    str_init(&e->picker_title_);
    str_init(&e->picker_hint_);
    str_init(&e->picker_query_);
    e->picker_items_ = (PickerItemList)ARRAY_INIT;
    e->picker_filtered_generation_ = ~0u;
    str_init(&e->picker_filtered_query_);
    e->picker_filtered_ = (PickerItemList)ARRAY_INIT;
    str_init(&e->picker_preview_text_);
    str_init(&e->picker_preview_glyph_);
    e->picker_preview_spans_ = (PickerHlSpanList)ARRAY_INIT;
    e->picker_doc_preview_ = (PickerDocPreview)PICKER_DOC_PREVIEW_INIT;
    file_preview_init(&e->file_preview_);
    file_preview_init(&e->picker_file_preview_);
    memset(&e->file_preview_cache_, 0, sizeof e->file_preview_cache_);
    e->picker_tabs_ = (StrList)STRLIST_INIT;
    str_init(&e->roam_graph_title_);
    e->roam_graph_nodes_ = (RoamGraphNodeList)ARRAY_INIT;
    e->roam_graph_edges_ = (RoamGraphEdgeList)ARRAY_INIT;
    str_init(&e->roam_graph_query_);
    e->whichkey_bindings_ = (WhichKeyBindingList)ARRAY_INIT;
    str_init(&e->whichkey_prefix_);
    strmap_init(&e->whichkey_groups_, sizeof(WhichKeyGroup *));
    str_init(&e->active_todo_text_);
    e->pomodoro_phase_ = POMODORO_PHASE_IDLE;
    e->sidebars_hidden_docked_ = (EdIntList)ARRAY_INIT;
    e->hint_matches_ = (HintMatchList)ARRAY_INIT;
    str_init(&e->hint_typed_);
    e->quickjump_matches_ = (QuickJumpMatchList)ARRAY_INIT;
    str_init(&e->quickjump_query_);
    str_init(&e->inline_suggestion_);
    e->completion_items_ = (CompletionCandidateList)ARRAY_INIT;
    memset(&e->completion_query_, 0, sizeof e->completion_query_);
    strmap_init(&e->completion_keyword_triggers_, sizeof(StrList *));
    e->cmdline_completion_items_ = (PickerItemList)ARRAY_INIT;
    str_init(&e->hover_title_);
    str_init(&e->hover_text_);
    intmap_init(&e->hover_spans_, sizeof(PickerHlSpanList *));
    e->hover_anchor_pos_ = (CursorPos){0};
    str_init(&e->command_line_);
    str_init(&e->preview_closed_by_leader_);
    str_init(&e->search_query_);
    str_init(&e->last_search_);
    e->search_anchor_ = (CursorPos){0};
    e->org_table_wrap_math_rows_ = (EdCharList)ARRAY_INIT;
    e->org_tables_ = (OrgTableGridList){NULL, 0, 0};
    e->org_block_cards_ = (OrgBlockCardList){NULL, 0, 0};
    intmap_init(&e->org_cards_cache_, sizeof(OrgCardsCache *));
    intmap_init(&e->org_tables_cache_, sizeof(OrgTablesCache *));
    e->command_history_ = (StrList)STRLIST_INIT;
    str_init(&e->cmd_history_saved_);
    e->search_history_ = (StrList)STRLIST_INIT;
    str_init(&e->search_history_saved_);
    intmap_init(&e->registers_, sizeof(Register *));
    str_init(&e->clipboard_synced_text_);
    str_init(&e->pane_pick_path_);
    str_init(&e->block_insert_typed_);
    e->frame_stats_ = (FrameStats){0};
    e->lua_ = NULL;
    strmap_init(&e->lua_commands_, sizeof(int));
    strmap_init(&e->dap_breakpoints_, sizeof(EdIntList *));
    intmap_init(&e->termsend_targets_, sizeof(int));
    e->snip_stack_ = (SnippetSessions)ARRAY_INIT;
    e->snip_snapshot_ = (StrList)STRLIST_INIT;
    umap_init(&e->mapping_descriptions_);
}

static void release_callback(void **ctx, ClosureFreeFn *ctx_free) {
    if (*ctx_free) (*ctx_free)(*ctx);
    *ctx = NULL;
    *ctx_free = NULL;
}

// Destruction (ed_free, formerly Editor::~Editor): its body runs first --
// that is ed_free's own, including editor_mepml_guis_free(e),
// which must run before gui_backend_ goes here, and ShutdownMedia and the
// *_free_all calls -- then the members (this function), then
// ~EditorState (editor_collab_free ... editor_buffer_table_free, also
// ed_free's). Several fields ~Editor's body already frees are freed again
// here; every free below leaves its field empty, so that is harmless.
void ed_core_fields_free(EditorState *e) {
    for (size_t i = 0; i < intmap_len(&e->mepml_table_grids_); i++) {
        OrgTableGridList *l = *(OrgTableGridList **)intmap_value_at(&e->mepml_table_grids_, i);
        org_table_grid_list_free(l);
        free(l);
    }
    intmap_free(&e->mepml_table_grids_);
    for (size_t i = 0; i < intmap_len(&e->mepml_block_cards_); i++) {
        OrgBlockCardList *l = *(OrgBlockCardList **)intmap_value_at(&e->mepml_block_cards_, i);
        org_block_cards_free(l);
        free(l);
    }
    intmap_free(&e->mepml_block_cards_);
    for (size_t i = 0; i < intmap_len(&e->mepml_parse_cxx_); i++) {
        MepmlParseCache *c = *(MepmlParseCache **)intmap_value_at(&e->mepml_parse_cxx_, i);
        mepml_parse_cache_free(c);
        free(c);
    }
    intmap_free(&e->mepml_parse_cxx_);
    intmap_free(&e->doc_sheet_styles_cxx_);
    org_row_scan_state_free(&e->org_row_scan_);
    buffer_content_key_free(&e->md_row_scan_.key);
    array_free(&e->md_row_scan_.skipped);
    str_free(&e->notebook_python_);
    str_free(&e->notebook_fig_path_);
    editor_notebook_specs_free(&e->notebook_kernels_);
    editor_notebook_specs_free(&e->notebook_kernels_configured_);
    release_callback(&e->html_measure_.ctx, &e->html_measure_.ctx_free);
    e->html_measure_.fn = NULL;
    gui_embed_backend_free(e->gui_backend_);
    e->gui_backend_ = NULL;
    e->native_window_handle_ = NULL;
    umap_free(&e->pdf_note_latex_png_);
    str_free(&e->worktree_dir_override_);
    strmap_free(&e->namespace_ids_);
    spell_free(&e->spell_);
    str_free(&e->prompt_title_);
    str_free(&e->prompt_input_);
    release_callback(&e->prompt_native_callback_.ctx, &e->prompt_native_callback_.ctx_free);
    e->prompt_native_callback_.fn = NULL;
    str_free(&e->confirm_message_);
    release_callback(&e->confirm_native_callback_.ctx, &e->confirm_native_callback_.ctx_free);
    e->confirm_native_callback_.fn = NULL;
    str_free(&e->select_title_);
    strlist_free(&e->select_items_);
    str_free(&e->preview_title_);
    str_free(&e->preview_text_);
    str_free(&e->preview_action_hint_);
    array_free(&e->org_settings_wide_lines_);
    sidebar_instance_list_free(&e->sidebars_);
    intmap_free(&e->buffer_drag_resolvers_);
    strmap_free(&e->tab_group_active_);
    intmap_free(&e->sidebar_pane_buffers_);
    str_free(&e->sidebar_popout_preview_key_);
    str_free(&e->sidebar_popout_preview_title_);
    str_free(&e->sidebar_popout_preview_text_);
    editor_picker_span_list_free(&e->sidebar_popout_preview_spans_);
    str_free(&e->picker_title_);
    str_free(&e->picker_hint_);
    str_free(&e->picker_query_);
    picker_item_list_free(&e->picker_items_);
    str_free(&e->picker_filtered_query_);
    picker_item_list_free(&e->picker_filtered_);
    str_free(&e->picker_preview_text_);
    str_free(&e->picker_preview_glyph_);
    editor_picker_span_list_free(&e->picker_preview_spans_);
    e->picker_doc_preview_ = (PickerDocPreview)PICKER_DOC_PREVIEW_INIT;
    file_preview_free(&e->file_preview_);
    file_preview_free(&e->picker_file_preview_);
    editor_picker_preview_clear(&e->file_preview_cache_);
    strlist_free(&e->picker_tabs_);
    str_free(&e->roam_graph_title_);
    roam_graph_node_list_free(&e->roam_graph_nodes_);
    array_free(&e->roam_graph_edges_);
    str_free(&e->roam_graph_query_);
    which_key_binding_list_free(&e->whichkey_bindings_);
    str_free(&e->whichkey_prefix_);
    for (size_t i = 0; i < strmap_len(&e->whichkey_groups_); i++) {
        WhichKeyGroup *g = *(WhichKeyGroup **)strmap_value_at(&e->whichkey_groups_, i);
        which_key_group_free(g);
        free(g);
    }
    strmap_free(&e->whichkey_groups_);
    str_free(&e->active_todo_text_);
    array_free(&e->sidebars_hidden_docked_);
    hint_match_list_free(&e->hint_matches_);
    str_free(&e->hint_typed_);
    quick_jump_match_list_free(&e->quickjump_matches_);
    str_free(&e->quickjump_query_);
    str_free(&e->inline_suggestion_);
    completion_candidate_list_free(&e->completion_items_);
    editor_completion_query_free(&e->completion_query_);
    for (size_t i = 0; i < strmap_len(&e->completion_keyword_triggers_); i++) {
        StrList *l = *(StrList **)strmap_value_at(&e->completion_keyword_triggers_, i);
        strlist_free(l);
        free(l);
    }
    strmap_free(&e->completion_keyword_triggers_);
    picker_item_list_free(&e->cmdline_completion_items_);
    str_free(&e->hover_title_);
    str_free(&e->hover_text_);
    for (size_t i = 0; i < intmap_len(&e->hover_spans_); i++) {
        PickerHlSpanList *l = *(PickerHlSpanList **)intmap_value_at(&e->hover_spans_, i);
        editor_picker_span_list_free(l);
        free(l);
    }
    intmap_free(&e->hover_spans_);
    str_free(&e->command_line_);
    str_free(&e->preview_closed_by_leader_);
    str_free(&e->search_query_);
    str_free(&e->last_search_);
    array_free(&e->org_table_wrap_math_rows_);
    org_table_grid_list_free(&e->org_tables_);
    org_block_cards_free(&e->org_block_cards_);
    for (size_t i = 0; i < intmap_len(&e->org_cards_cache_); i++) {
        OrgCardsCache *c = *(OrgCardsCache **)intmap_value_at(&e->org_cards_cache_, i);
        org_cards_cache_free(c);
        free(c);
    }
    intmap_free(&e->org_cards_cache_);
    for (size_t i = 0; i < intmap_len(&e->org_tables_cache_); i++) {
        OrgTablesCache *c = *(OrgTablesCache **)intmap_value_at(&e->org_tables_cache_, i);
        org_tables_cache_free(c);
        free(c);
    }
    intmap_free(&e->org_tables_cache_);
    strlist_free(&e->command_history_);
    str_free(&e->cmd_history_saved_);
    strlist_free(&e->search_history_);
    str_free(&e->search_history_saved_);
    for (size_t i = 0; i < intmap_len(&e->registers_); i++) {
        Register *r = *(Register **)intmap_value_at(&e->registers_, i);
        editor_register_free(r);
        free(r);
    }
    intmap_free(&e->registers_);
    str_free(&e->clipboard_synced_text_);
    str_free(&e->pane_pick_path_);
    str_free(&e->block_insert_typed_);
    e->lua_ = NULL;
    strmap_free(&e->lua_commands_);
    for (size_t i = 0; i < strmap_len(&e->dap_breakpoints_); i++) {
        EdIntList *l = *(EdIntList **)strmap_value_at(&e->dap_breakpoints_, i);
        array_free(l);
        free(l);
    }
    strmap_free(&e->dap_breakpoints_);
    intmap_free(&e->termsend_targets_);
    editor_snippet_sessions_free(&e->snip_stack_);
    strlist_free(&e->snip_snapshot_);
    umap_free(&e->mapping_descriptions_);
}
