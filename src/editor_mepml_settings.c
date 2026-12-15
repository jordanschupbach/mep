// A mepml code block's settings popup (Mode::OrgBlockSettings with
// settings_source_ MepmlBlock): its rows are the block's options, and a
// committed value is written onto the block's fence or its `//?` lines.
// The popup itself is editor_org.c's.

#include "editor_mepml.h"

#include <string.h>

#include "base/array.h"
#include "editor_buffer_core.h"
#include "editor_org.h"
#include "editor_state.h"
#include "org_doc.h"

static void editor_mepml_set_lower(Str *out, StrView s) {
    str_set(out, s);
    str_ascii_lower(out);
}

static OrgDocHeaderArgSpec *editor_mepml_spec_push(OrgDocHeaderArgSpecArray *out, const char *section, const char *key,
                                                   const char *hint) {
    OrgDocHeaderArgSpec spec;
    org_header_arg_spec_init(&spec);
    str_set(&spec.section, sv_from_cstr(section));
    str_set(&spec.key, sv_from_cstr(key));
    str_set(&spec.label, sv_from_cstr(key));
    str_set(&spec.hint, sv_from_cstr(hint));
    array_push(out, spec);
    return &out->items[out->len - 1];
}

static void editor_mepml_spec_choice(OrgDocHeaderArgSpecArray *out, const char *section, const char *key,
                                     const char *const *values, size_t n, const char *hint) {
    OrgDocHeaderArgSpec *spec = editor_mepml_spec_push(out, section, key, hint);
    spec->kind = ORG_HEADER_ARG_CHOICE;
    for (size_t i = 0; i < n; i++) strlist_push(&spec->choices, sv_from_cstr(values[i]));
    spec->list_popup = true;
    spec->allow_custom = true;
}

#define EDITOR_MEPML_N(a) (sizeof(a) / sizeof((a)[0]))

static void editor_mepml_setting_specs(StrView lang, OrgDocHeaderArgSpecArray *out) {
    static const char *const eval[] = {"", "true", "false", "no", "never"};
    static const char *const results[] = {"", "verbatim", "html", "svg", "markdown", "terminal", "exec", "exec-gui", "web", "video"};
    static const char *const exports[] = {"", "both", "code", "results", "none"};
    static const char *const flag[] = {"", "true", "false"};
    editor_mepml_spec_choice(out, "Execution", "eval", eval, EDITOR_MEPML_N(eval),
                             "Whether this block may run. Clear to use the default.");
    editor_mepml_spec_choice(out, "Results", "results", results, EDITOR_MEPML_N(results),
                             "Printed text, rendered markup, or an interactive program. Clear to use the default.");
    editor_mepml_spec_push(out, "", "file", "Figure or video path, relative to the document; the program receives it as MEP_FILE.");
    editor_mepml_spec_choice(out, "Export", "exports", exports, EDITOR_MEPML_N(exports),
                             "Which parts of this block an export includes; clear to inherit the document's Exports header.");
    editor_mepml_spec_choice(out, "", "echo", flag, EDITOR_MEPML_N(flag), "Show the code in exports; false leaves just the results.");
    editor_mepml_spec_push(out, "Included source", "include",
                           "Source file to read, run and edit inside this block, relative to the document.");
    editor_mepml_spec_push(out, "", "lines", "Included line range: 10-20, 10, 10- or -20.");
    editor_mepml_spec_push(out, "", "region", "Named region of the included file.");
    editor_mepml_spec_choice(out, "", "dedent", flag, EDITOR_MEPML_N(flag), "Strip the included lines' shared indentation.");
    for (int k = 0; k < 2; k++) {
        const bool rows = k == 0;
        OrgDocHeaderArgSpec *spec = editor_mepml_spec_push(out, rows ? "Interactive display" : "", rows ? "rows" : "cols",
                                                           "Terminal or embedded window size. Clear to use its default.");
        spec->kind = ORG_HEADER_ARG_NUMBER;
        spec->min_value = rows ? 3 : 10;
        spec->max_value = rows ? 200 : 400;
        spec->default_value = rows ? 16 : 80;
    }
    // Reuse the language backend's catalogue, but omit Org's result facets,
    // tangling/session/cache settings and switches: MEPML runs those paths
    // differently. Custom options remain editable below regardless.
    static const char *const common[] = {"cmdline", "cmd", "nix-shell", "stdin", "prologue", "epilogue", "noweb", "noweb-ref", "noweb-sep"};
    bool language_section = false;
    Str section = STR_INIT, shown_section = STR_INIT;
    OrgDocHeaderArgSpecArray specs = ARRAY_INIT;
    org_header_arg_specs_for(sv_from_cstr("src"), lang, &specs);
    for (size_t i = 0; i < specs.len; i++) {
        OrgDocHeaderArgSpec *spec = &specs.items[i];
        if (spec->section.len) {
            str_set(&section, str_view(&spec->section));
            language_section = sv_eq(str_view(&section), sv_from_cstr("Compilation")) || sv_starts_with(str_view(&section), sv_from_cstr("Language:"));
        }
        bool is_common = false;
        for (size_t c = 0; c < EDITOR_MEPML_N(common) && !is_common; c++) is_common = sv_eq(str_view(&spec->key), sv_from_cstr(common[c]));
        if (spec->kind == ORG_HEADER_ARG_SWITCH || (!language_section && !is_common)) continue;
        str_set(&spec->label, str_view(&spec->key));
        if (sv_eq(str_view(&section), str_view(&shown_section))) str_clear(&spec->section);
        else str_set(&spec->section, str_view(&section));
        str_set(&shown_section, str_view(&section));
        if (spec->kind == ORG_HEADER_ARG_CHOICE) {
            spec->list_popup = true;
            spec->allow_custom = true;
        }
        array_push(out, *spec);
        org_header_arg_spec_init(spec);  // moved out
    }
    org_header_arg_specs_free(&specs);
    str_free(&section);
    str_free(&shown_section);
}

// The (last) code block of `doc` whose fence is row `fence_row`, or NULL.
static const MepmlBlock *editor_mepml_settings_block(const MepmlDocument *doc, int fence_row) {
    const MepmlBlock *block = NULL;
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len == 0 && b->kind == MEPML_BLOCK_CODE && b->code_line_start - 1 == fence_row) block = b;
    }
    return block;
}

void editor_mepml_settings_begin(EditorState *ed, const EditorOrgSettingsHost *host, int fence_row) {
    editor_org_settings_end_panel_session(ed, host);
    ed->settings_source_ = EDITOR_SETTINGS_MEPML_BLOCK;
    ed->org_settings_buffer_ = editor_mepml_host_current_buffer(ed);
    ed->org_settings_begin_row_ = fence_row;
    ed->org_settings_index_ = 0;
    ed->org_settings_editing_ = false;
    str_clear(&ed->org_settings_pending_);
    ed->org_settings_pending_cursor_ = 0;
    ed->overlay_previous_mode_ = ed->mode_;
    ed->mode_ = EDITOR_MODE_ORG_BLOCK_SETTINGS;
    editor_mepml_settings_reload(ed, host);
}

void editor_mepml_settings_reload(EditorState *ed, const EditorOrgSettingsHost *host) {
    editor_setting_rows_clear(&ed->org_settings_rows_);
    const BufferCore *buf = editor_mepml_host_buffer_at(ed, ed->org_settings_buffer_);
    if (!buf) {
        editor_org_settings_close(ed, host);
        return;
    }
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    const MepmlBlock *block = editor_mepml_settings_block(&doc, ed->org_settings_begin_row_);
    if (!block) {
        mepml_document_free(&doc);
        editor_org_settings_close(ed, host);
        return;
    }
    str_set(&ed->org_settings_title_, block->lang.len ? str_view(&block->lang) : sv_from_cstr("Code"));
    str_append_cstr(&ed->org_settings_title_, " block settings");
    OrgDocHeaderArgSpecArray specs = ARRAY_INIT;
    editor_mepml_setting_specs(str_view(&block->lang), &specs);
    StrList keys = STRLIST_INIT;
    for (size_t i = 0; i < specs.len; i++) strlist_push(&keys, str_view(&specs.items[i].key));
    bool additional = false;
    Str key = STR_INIT;
    for (size_t o = 0; o < block->options.len; o++) {
        const MepmlOption *option = &block->options.items[o];
        editor_mepml_set_lower(&key, str_view(&option->name));
        bool seen = false;
        for (size_t k = 0; k < keys.len && !seen; k++) seen = sv_eq(str_view(&keys.items[k]), str_view(&key));
        if (seen) continue;
        strlist_push(&keys, str_view(&key));
        OrgDocHeaderArgSpec spec;
        org_header_arg_spec_init(&spec);
        str_set(&spec.section, sv_from_cstr(additional ? "" : "Additional options"));
        str_set(&spec.key, str_view(&key));
        str_set(&spec.label, str_view(&option->name));
        additional = true;
        str_set(&spec.hint, sv_from_cstr("Option written on this block. Clear its value to remove it."));
        array_push(&specs, spec);
    }
    for (size_t i = 0; i < specs.len; i++) {
        EditorSettingRow *row = editor_setting_rows_push(&ed->org_settings_rows_);
        org_header_arg_spec_free(&row->spec);
        row->spec = specs.items[i];
        org_header_arg_spec_init(&specs.items[i]);  // moved into the row
        for (size_t o = 0; o < block->options.len; o++) {
            const MepmlOption *option = &block->options.items[o];
            editor_mepml_set_lower(&key, str_view(&option->name));
            if (sv_eq(str_view(&key), str_view(&row->spec.key))) {
                str_set(&row->value, str_view(&option->value.s));
                row->row = option->line;
            }
        }
    }
    EditorSettingRow *add = editor_setting_rows_push(&ed->org_settings_rows_);
    str_set(&add->spec.section, sv_from_cstr(additional ? "" : "Additional options"));
    str_set(&add->spec.label, sv_from_cstr("Add option"));
    str_set(&add->spec.hint, sv_from_cstr("Enter name=value to add any other block option. Changes are undoable source edits."));
    const int last = (int)ed->org_settings_rows_.len - 1;
    if (ed->org_settings_index_ > last) ed->org_settings_index_ = last;
    if (ed->org_settings_index_ < 0) ed->org_settings_index_ = 0;
    str_free(&key);
    strlist_free(&keys);
    org_header_arg_specs_free(&specs);
    mepml_document_free(&doc);
}

static StrView editor_mepml_trim_blanks(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && (s.ptr[a] == ' ' || s.ptr[a] == '\t')) a++;
    while (b > a && (s.ptr[b - 1] == ' ' || s.ptr[b - 1] == '\t')) b--;
    return sv_make(s.ptr + a, b - a);
}

void editor_mepml_settings_apply(EditorState *ed, const EditorOrgSettingsHost *host, int index, StrView value) {
    if (index < 0 || index >= (int)ed->org_settings_rows_.len) return;
    const EditorSettingRow *row = &ed->org_settings_rows_.items[index];
    if (sv_eq(str_view(&row->value), value)) return;
    Str key = STR_INIT, setting = STR_INIT, lowered_key = STR_INIT, name = STR_INIT;
    str_set(&key, str_view(&row->spec.key));
    str_set(&setting, value);
    MepmlDocument doc;
    mepml_document_init(&doc);
    if (key.len == 0) {
        const size_t eq = sv_find_char(value, '=', 0);
        const StrView k = editor_mepml_trim_blanks(eq == SV_NPOS ? value : sv_sub(value, 0, eq));
        bool bad = eq == SV_NPOS || k.len == 0;
        for (size_t i = 0; i < k.len && !bad; i++) bad = strchr(" \t\n,{}\"'\\:", k.ptr[i]) != NULL && k.ptr[i] != '\0';
        if (bad) {
            host->notify(ed, sv_from_cstr("Use name=value to add a block option"), true);
            goto done;
        }
        str_set(&key, k);
        MepmlValue parsed;
        mepml_value_init(&parsed);
        mepml_value_parse(sv_tail(value, eq + 1), &parsed);
        str_set(&setting, str_view(&parsed.s));
        mepml_value_free(&parsed);
    }
    const int buffer_id = ed->org_settings_buffer_;
    const BufferCore *buf = editor_mepml_host_buffer_at(ed, buffer_id);
    if (!buf) goto done;
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    const MepmlBlock *block = editor_mepml_settings_block(&doc, ed->org_settings_begin_row_);
    if (!block) {
        editor_org_settings_close(ed, host);
        goto done;
    }
    int target = ed->org_settings_begin_row_;
    editor_mepml_set_lower(&lowered_key, str_view(&key));
    for (size_t o = 0; o < block->options.len; o++) {
        editor_mepml_set_lower(&name, str_view(&block->options.items[o].name));
        if (sv_eq(str_view(&name), str_view(&lowered_key))) target = block->options.items[o].line;
    }
    StrList header = STRLIST_INIT;
    Str after = STR_INIT;
    for (int r = block->line_start; r <= ed->org_settings_begin_row_; r++) {
        str_clear(&after);
        mepml_set_code_option_on_line(str_view(&buf->lines.items[r]), str_view(&key),
                                      r == target ? str_view(&setting) : sv_from_cstr(""), &after);
        if (after.len) strlist_push(&header, str_view(&after));
    }
    str_free(&after);
    const int line_start = block->line_start;
    const int new_fence = line_start + (int)header.len - 1;
    const int previous_fence = ed->org_settings_begin_row_;
    editor_mepml_host_replace_lines(ed, buffer_id, line_start, previous_fence + 1, &header);
    strlist_free(&header);
    int cur_buffer = -1, cur_row = 0;
    editor_mepml_host_pane_cursor(ed, &cur_buffer, &cur_row);
    if (cur_buffer == buffer_id) {
        if (cur_row > previous_fence) editor_mepml_host_set_cursor_row(ed, cur_row + new_fence - previous_fence);
        else if (cur_row >= line_start) editor_mepml_host_set_cursor_row(ed, cur_row < new_fence ? cur_row : new_fence);
    }
    ed->org_settings_begin_row_ = new_fence;
    editor_mepml_settings_reload(ed, host);
done:
    mepml_document_free(&doc);
    str_free(&key);
    str_free(&setting);
    str_free(&lowered_key);
    str_free(&name);
}
