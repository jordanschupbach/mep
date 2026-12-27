#ifndef MEP_LUA_BIND_ORG_H
#define MEP_LUA_BIND_ORG_H

// The Org-mode, Markdown, babel and Roam bindings (lua_bind_org.c,
// lua_bind_org_babel.c) and the helpers the two share.

#include "base/str.h"

struct lua_State;

// The string array at `idx`: every element checked (luaL_optstring at -1),
// then copied up to its first NUL (nil reads as ""). Check before allocating.
void lua_org_check_string_array(struct lua_State *L, int idx);
void lua_org_read_string_array(struct lua_State *L, int idx, StrList *out);
// Views of `lines` (xmalloc'd; free it).
StrView *lua_org_views(const StrList *lines);
void lua_org_push_lines(struct lua_State *L, const StrList *items);
void lua_org_push_sorted_map(struct lua_State *L, const StrList *names, const StrList *values);
void lua_org_push_set(struct lua_State *L, const StrList *words);

int l_org_roam_slugify(struct lua_State *L);
int l_org_export_heading(struct lua_State *L);
int l_org_html_escape(struct lua_State *L);
int l_org_subtree_end_lines(struct lua_State *L);
int l_org_collect_macros(struct lua_State *L);
int l_org_expand_macro_line(struct lua_State *L);
int l_org_babel_should_wrap_main_global(struct lua_State *L);
int l_org_babel_format_literal(struct lua_State *L);
int l_org_parse_vars(struct lua_State *L);
int l_org_parse_results(struct lua_State *L);
int l_org_header_arg(struct lua_State *L);
int l_org_shell_expand(struct lua_State *L);
int l_org_merge_header_args(struct lua_State *L);
int l_org_format_results(struct lua_State *L);
int l_org_results_is_raw(struct lua_State *L);
int l_org_results_handling(struct lua_State *L);
int l_org_noweb_expand(struct lua_State *L);
int l_org_noweb_expands_in(struct lua_State *L);
int l_org_apply_block_switches(struct lua_State *L);
int l_org_tangle_options(struct lua_State *L);
int l_org_tangle_comment(struct lua_State *L);
int l_org_exports(struct lua_State *L);
int l_org_splice_results(struct lua_State *L);
int l_org_find_results(struct lua_State *L);
int l_org_apply_export_gates(struct lua_State *L);
int l_babel_cache_load(struct lua_State *L);
int l_babel_cache_save(struct lua_State *L);
int l_org_highlight_emphasis(struct lua_State *L);
int l_org_link_scan(struct lua_State *L);
int l_org_rescan_rows(struct lua_State *L);
int l_org_table_auto_align(struct lua_State *L);
int l_org_conceal_toggle(struct lua_State *L);
int l_org_conceal_visible(struct lua_State *L);
int l_org_heading_scale_toggle(struct lua_State *L);
int l_org_plain_toggle(struct lua_State *L);
int l_org_plain_visible(struct lua_State *L);
int l_org_plain_cursor_line_toggle(struct lua_State *L);
int l_org_plain_cursor_line_visible(struct lua_State *L);
int l_org_latex_popup_toggle(struct lua_State *L);
int l_org_latex_popup_visible(struct lua_State *L);
int l_org_table_wrap_toggle(struct lua_State *L);
int l_org_table_wrap_scan(struct lua_State *L);
int l_org_table_wrap_stale(struct lua_State *L);
int l_md_toggle_checkbox(struct lua_State *L);
int l_md_fold(struct lua_State *L);
int l_md_table_align(struct lua_State *L);
int l_md_table_insert_row(struct lua_State *L);
int l_md_table_insert_col(struct lua_State *L);
int l_md_conceal_scan(struct lua_State *L);
int l_md_conceal_moved(struct lua_State *L);
int l_buf_set_image_row(struct lua_State *L);
int l_buf_clear_image_rows(struct lua_State *L);
int l_org_images_toggle(struct lua_State *L);
int l_org_image_invalidate(struct lua_State *L);
int l_buf_set_latex_row(struct lua_State *L);
int l_buf_clear_latex_rows(struct lua_State *L);
int l_org_latex_toggle(struct lua_State *L);
int l_org_block_cards_toggle(struct lua_State *L);
int l_org_block_cards_visible(struct lua_State *L);
int l_org_block_settings(struct lua_State *L);
int l_org_lsp_status_toggle(struct lua_State *L);
int l_org_lsp_status_visible(struct lua_State *L);
int l_buf_set_org_lsp_status(struct lua_State *L);
int l_buf_clear_org_lsp_status(struct lua_State *L);
int l_org_latex_visible(struct lua_State *L);
int l_buf_add_latex_inline(struct lua_State *L);
int l_buf_latex_inline_list(struct lua_State *L);
int l_buf_clear_latex_inline(struct lua_State *L);
int l_buf_set_latex_preview(struct lua_State *L);
int l_buf_clear_latex_preview(struct lua_State *L);
int l_roam_graph_open(struct lua_State *L);
int l_org_parse_headline_global(struct lua_State *L);
int l_org_current_headline_row_global(struct lua_State *L);
int l_org_subtree_end_global(struct lua_State *L);
int l_org_clock_in(struct lua_State *L);
int l_org_clock_out(struct lua_State *L);
int l_org_clock_table_items(struct lua_State *L);
int l_org_property_get(struct lua_State *L);
int l_org_property_set(struct lua_State *L);
int l_org_property_remove(struct lua_State *L);
int l_org_drill_grade(struct lua_State *L);
int l_org_agenda_expand_glob(struct lua_State *L);
int l_org_agenda_scan_lines(struct lua_State *L);
int l_org_expand_capture_template(struct lua_State *L);
int l_org_refile_move(struct lua_State *L);
int l_org_literal_spans(struct lua_State *L);
int l_org_latex_scan_fragments(struct lua_State *L);
int l_org_latex_scan_delta(struct lua_State *L);
int l_ref_data_dir(struct lua_State *L);
int l_ref_can_insert(struct lua_State *L);
int l_ref_open_file(struct lua_State *L);
int l_org_bib_parse_files(struct lua_State *L);
int l_org_bib_cite_at_cursor_global(struct lua_State *L);
int l_org_roam_files_in(struct lua_State *L);
int l_org_roam_title_of(struct lua_State *L);
int l_org_roam_ensure_id(struct lua_State *L);
int l_org_roam_find_backlink_lines(struct lua_State *L);
int l_org_roam_parse_file_index(struct lua_State *L);
int l_org_table_align(struct lua_State *L);
int l_org_link_at_cursor(struct lua_State *L);
int l_org_timestamp_insert(struct lua_State *L);
int l_org_timestamp_shift(struct lua_State *L);
int l_org_timestamp_at(struct lua_State *L);
int l_org_footnote_jump(struct lua_State *L);
int l_org_set_planning(struct lua_State *L);
int l_org_src_block_at_global(struct lua_State *L);
int l_org_src_blocks_all_global(struct lua_State *L);
int l_org_resolve_path_global(struct lua_State *L);
int l_org_doc_dir_global(struct lua_State *L);
int l_org_doc_base_global(struct lua_State *L);
int l_org_image_scan(struct lua_State *L);

#endif
