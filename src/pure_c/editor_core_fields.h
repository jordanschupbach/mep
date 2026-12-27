// Included inside EditorState for the C editor in both build modes.
// Plain declarations only. The field types come from editor_core_types.h.
//
// Order is the old C++ editor.h's (declaration line in brackets). Default member
// initialisers are applied by ed_core_fields_init (editor_core_types.c);
// a field without a note starts zeroed/empty. ed_core_fields_free releases
// all of them. Map value types are given as `key -> value`; "(owned *)"
// means the map holds a heap pointer it owns (freed by
// ed_core_fields_free), so the value does not move when the map grows,
// as a std::unordered_map value did not.

// [4610] std::unordered_map<int, std::vector<OrgTableGrid>>: buffer id -> OrgTableGridList (owned *)
IntMap mepml_table_grids_;
// [4614] std::unordered_map<int, std::vector<OrgBlockCard>>: buffer id -> OrgBlockCardList (owned *)
IntMap mepml_block_cards_;
// [4655] mutable std::unordered_map<const EditorMepmlParse *, MepmlParseCache>:
// (uintptr_t)const EditorMepmlParse * -> MepmlParseCache (owned *)
IntMap mepml_parse_cxx_;
// [4672] mutable std::unordered_map<const MepmlComputed *, mepml::style::Computed>:
// (uintptr_t)const MepmlComputed * -> const MepmlComputed * (borrowed; the
// C style needs no conversion, so this cache is likely unused in C)
IntMap doc_sheet_styles_cxx_;
// [4673]
unsigned long doc_sheet_styles_cxx_gen_;
// [4678] = {-1, -1}
int doc_conceal_namespaces_[2];
// [4679] std::chrono::steady_clock::time_point{}: time_monotonic_ns()
// (base/thread.h) units, 0 = the clock's epoch; the C++ compared against
// 300 ms, i.e. 300000000 ns.
int64_t mepml_sheets_checked_;
// [6946]
OrgRowScanState org_row_scan_;
MdRowScanState md_row_scan_;
// [10019] = "python3"
Str notebook_python_;
// [10020] = "figures/"
Str notebook_fig_path_;
// [10024] = {{"python3", "Python 3", "py", {}, Mode::Python}} (NB_KERNEL_PYTHON)
NbKernelSpecArray notebook_kernels_;
// [10028]
NbKernelSpecArray notebook_kernels_configured_;
// [10031]
EditorHtmlMeasureCallback html_measure_;
// [10634]
void *native_window_handle_;
// [10635] std::unique_ptr<mep::gui_embed::Backend> (owned; gui_embed_backend_free)
GuiEmbedBackend *gui_backend_;
// [10682] std::unordered_map<std::string, std::string>: note-text hash -> PNG path
UMap pdf_note_latex_png_;
// [10720]
Str worktree_dir_override_;
// [10793] std::unordered_map<std::string, int>: namespace name -> id
StrMap namespace_ids_;
// [10802] spell::SpellChecker (spell_init / spell_free)
SpellDict spell_;
// [10813]
Str prompt_title_;
// [10814] mep_cxx::StrField
Str prompt_input_;
// [10819]
EditorPromptCallback prompt_native_callback_;
// [10820]
Str confirm_message_;
// [10825]
EditorConfirmCallback confirm_native_callback_;
// [10826]
Str select_title_;
// [10827] std::vector<std::string>
StrList select_items_;
// [10828]
Str preview_title_, preview_text_;
// [10829]
Str preview_action_hint_;
// [10833] std::vector<std::pair<size_t, size_t>>
EdSizePairList org_settings_wide_lines_;
// [10835] std::vector<SidebarInstance>
SidebarInstanceList sidebars_;
// [10837] std::unordered_map<int, int>: buffer id -> Lua ref
IntMap buffer_drag_resolvers_;
// [10843] std::map<std::string, int>: tab group -> sidebar id. A std::map:
// iterate in key order with strmap_sorted_order where order matters.
StrMap tab_group_active_;
// [10852] std::unordered_map<int, int>: pane buffer id -> sidebar id
// (iterated by IsNotifyPanelVisible; order not observable there)
IntMap sidebar_pane_buffers_;
// [10860]
Str sidebar_popout_preview_key_;
// [10861]
Str sidebar_popout_preview_title_, sidebar_popout_preview_text_;
// [10862] std::vector<PickerHlSpan>
PickerHlSpanList sidebar_popout_preview_spans_;
// [10864]
Str picker_title_;
// [10865]
Str picker_hint_;
// [10866] mep_cxx::StrField
Str picker_query_;
// [10867] std::vector<PickerItem>
PickerItemList picker_items_;
// [10868] mutable unsigned = ~0u
unsigned picker_filtered_generation_;
// [10869] mutable
Str picker_filtered_query_;
// [10870] mutable std::vector<PickerItem>
PickerItemList picker_filtered_;
// [10871]
Str picker_preview_text_;
// [10872]
Str picker_preview_glyph_;
// [10873] std::vector<PickerHlSpan>
PickerHlSpanList picker_preview_spans_;
// [10874] = PICKER_DOC_PREVIEW_INIT
PickerDocPreview picker_doc_preview_;
// [10875] (file_preview_init)
FilePreview file_preview_;
// [10876] (file_preview_init)
FilePreview picker_file_preview_;
// [10882]
PickerPreviewCache file_preview_cache_;
// [10883] std::vector<std::string>
StrList picker_tabs_;
// [10885]
Str roam_graph_title_;
// [10886] std::vector<RoamGraphNode>
RoamGraphNodeList roam_graph_nodes_;
// [10887] std::vector<RoamGraphEdge>
RoamGraphEdgeList roam_graph_edges_;
// [10888] mep_cxx::StrField
Str roam_graph_query_;
// [10890] std::vector<WhichKeyBinding>
WhichKeyBindingList whichkey_bindings_;
// [10891]
Str whichkey_prefix_;
// [10894] std::unordered_map<std::string, WhichKeyGroup>: prefix -> WhichKeyGroup (owned *)
StrMap whichkey_groups_;
// [10895]
Str active_todo_text_;
// [10896] = PomodoroPhase::Idle
PomodoroPhase pomodoro_phase_;
// [10897] std::vector<int>
EdIntList sidebars_hidden_docked_;
// [10899] std::vector<HintMatch>
HintMatchList hint_matches_;
// [10900]
Str hint_typed_;
// [10902] std::vector<QuickJumpMatch>
QuickJumpMatchList quickjump_matches_;
// [10903]
Str quickjump_query_;
// [10915]
Str inline_suggestion_;
// [10932] std::vector<CompletionCandidate>
CompletionCandidateList completion_items_;
// [10941] (editor_completion_query_free)
CompletionQuery completion_query_;
// [10945] std::map<std::string, std::vector<std::string>>: filetype -> StrList (owned *).
// A std::map: iterate with strmap_sorted_order where order matters.
StrMap completion_keyword_triggers_;
// [10953] std::vector<PickerItem>
PickerItemList cmdline_completion_items_;
// [10956]
Str hover_title_;
// [10957]
Str hover_text_;
// [10958] std::unordered_map<int, std::vector<PickerHlSpan>>: row -> PickerHlSpanList (owned *)
IntMap hover_spans_;
// [10959]
CursorPos hover_anchor_pos_;
// [10963] mep_cxx::StrField
Str command_line_;
// [10965]
Str preview_closed_by_leader_;
// [10972]
Str search_query_;
// [10973]
Str last_search_;
// [10980]
CursorPos search_anchor_;
// [10982] std::vector<char>
EdCharList org_table_wrap_math_rows_;
// [10985] std::vector<OrgTableGrid>
OrgTableGridList org_tables_;
// [10988] std::vector<OrgBlockCard>
OrgBlockCardList org_block_cards_;
// [11000] std::unordered_map<int, OrgCardsCache>: buffer id -> OrgCardsCache (owned *)
IntMap org_cards_cache_;
// [11006] std::unordered_map<int, OrgTablesCache>: buffer id -> OrgTablesCache (owned *)
IntMap org_tables_cache_;
// [11014]
StrList command_history_;
// [11015]
Str cmd_history_saved_;
// [11016] std::vector<std::string>
StrList search_history_;
// [11017]
Str search_history_saved_;
// [11024] std::unordered_map<char, Register>: (unsigned char)name -> Register (owned *).
// NOTE: the C++ order (editor_register_count/_at in editor_bridge.c walk
// it) was libstdc++'s bucket order; IntMap's is insertion order.
IntMap registers_;
// [11028]
Str clipboard_synced_text_;
// [11031]
Str pane_pick_path_;
// [11038]
Str block_insert_typed_;
// [11041]
FrameStats frame_stats_;
// [11055] LuaEnv * = nullptr (C: LuaEnvState, lua_env.h)
LuaEnvState *lua_;
// [11056] std::unordered_map<std::string, int>: command name -> Lua ref.
// NOTE: LuaCommandNames iterated it in libstdc++ order; StrMap's is insertion order.
StrMap lua_commands_;
// [11061] std::unordered_map<std::string, std::vector<int>>: filename -> EdIntList (owned *)
StrMap dap_breakpoints_;
// [11062] std::unordered_map<int, int>: source buffer id -> terminal buffer id
IntMap termsend_targets_;
// [11065]
SnippetSessions snip_stack_;
// [11068]
StrList snip_snapshot_;
// [11089] std::unordered_map<std::string, std::string>: "<mode>:<key>" -> description.
// UMap: AllMappingDescriptions lists it in libstdc++'s order.
UMap mapping_descriptions_;
