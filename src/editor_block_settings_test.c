// Exercise Org and MEPML settings through the headless editor.
#include "pure_c/tests/fixture.h"
#include <string.h>

static int find_row(EditorState *ed, const char *key) {
    const EditorSettingRowList *rows = &ed->org_settings_rows_;
    for (size_t i = 0; i < rows->len; i++)
        if (sv_eq_cstr(str_view(&rows->items[i].spec.key), key)) return (int)i;
    return -1;
}
static bool option(EditorState *ed, const char *key, const char *value) {
    int i = find_row(ed, key);
    return i < 0 ? !*value : sv_eq_cstr(str_view(&ed->org_settings_rows_.items[i].value), value);
}
static void set_option(EditorState *ed, const char *key, const char *value) {
    int i = find_row(ed, key);
    expect(i >= 0, *key ? key : "Add option");
    if (i < 0) return;
    EditorSettingRowList rows = ed_org_settings_rows(ed);
    const OrgDocHeaderArgSpec *spec = &rows.items[i].spec;
    ed_org_settings_select(ed, i, true);
    if (spec->list_popup) {
        size_t j = 0;
        while (j < spec->choices.len && !sv_eq_cstr(str_view(&spec->choices.items[j]), value))
            j++;
        if (j < spec->choices.len)
            ed_org_settings_list_choose(ed, (int)j);
        else {
            keys(ed, value);
            press(ed, GFX_KEY_ENTER);
        }
    } else {
        Str pending = ed_org_settings_pending(ed);
        for (size_t j = 0; j < pending.len; j++)
            press(ed, GFX_KEY_BACKSPACE);
        str_free(&pending);
        keys(ed, value);
        press(ed, GFX_KEY_ENTER);
    }
    editor_setting_rows_free(&rows);
}

typedef struct {
    int freed, measured;
    Str text;
    EditorState *ed;
} Context;
static void release(void *ptr) {
    ((Context *)ptr)->freed++;
}
static void prompt_done(void *ptr, StrView text) {
    Context *ctx = ptr;
    str_free(&ctx->text);
    ctx->text = str_from(text);
}
static void confirm_done(void *ptr, bool yes) {
    prompt_done(ptr, sv_from_cstr(yes ? "yes" : "no"));
}
static void nested(void *ptr, StrView text) {
    Context *ctx = ptr;
    prompt_done(ptr, text);
    ed_begin_confirm_native(ctx->ed, SV_LIT("Nested"), true, (EditorConfirmCallback){confirm_done, ctx, release},
                            false);
}
static int measure(void *ptr, StrView html, StrView base, int cols) {
    if (sv_eq_cstr(html, "<div>measure</div>") && base.len && cols > 0) ((Context *)ptr)->measured++;
    return 7;
}
static int measure_again(void *ptr, StrView html, StrView base, int cols) {
    (void)html;
    (void)base;
    (void)cols;
    ((Context *)ptr)->measured++;
    return 8;
}
static void check_callbacks(void) {
    EditorState *ed = editor_new();
    Context ctx = {.ed = ed};
    EditorPromptCallback prompt = {prompt_done, &ctx, release};
    EditorConfirmCallback confirm = {confirm_done, &ctx, release};
    ed_begin_prompt_native(ed, SV_LIT("Prompt"), SV_LIT("accept"), prompt, false);
    press(ed, GFX_KEY_ENTER);
    expect(sv_eq_cstr(str_view(&ctx.text), "accept") && ctx.freed == 1, "prompt runs once and releases context");
    ed_begin_prompt_native(ed, SV_LIT("Prompt"), SV_LIT("discard"), prompt, false);
    press(ed, GFX_KEY_ESCAPE);
    expect(sv_eq_cstr(str_view(&ctx.text), "accept") && ctx.freed == 2,
           "prompt cancellation releases without invoking");
    ed_begin_confirm_native(ed, SV_LIT("Confirm"), true, confirm, false);
    press(ed, GFX_KEY_ESCAPE);
    expect(sv_eq_cstr(str_view(&ctx.text), "no") && ctx.freed == 3,
           "confirmation cancellation reports false and releases");
    ed_begin_confirm_native(ed, SV_LIT("Confirm"), true, confirm, false);
    ed_begin_confirm(ed, SV_LIT("Replace confirmation"), false, 0);
    press(ed, GFX_KEY_ENTER);
    expect(ctx.freed == 4 && sv_eq_cstr(str_view(&ctx.text), "no"),
           "Lua confirmation replaces and releases native context");
    ed_begin_prompt_native(ed, SV_LIT("Prompt"), SV_LIT("boxed"), (EditorPromptCallback){nested, &ctx, NULL}, false);
    press(ed, GFX_KEY_ENTER);
    expect(sv_eq_cstr(str_view(&ctx.text), "boxed") && ed_current_mode(ed) == EDITOR_MODE_CONFIRM,
           "callback can open another modal");
    press(ed, GFX_KEY_ENTER);
    expect(sv_eq_cstr(str_view(&ctx.text), "yes") && ctx.freed == 5, "nested confirmation runs and releases once");
    int id = ed_current_buffer_id(ed);
    filename(ed, id, "callbacks.mepml");
    set_lines(ed, id, LINES("<div>measure</div>", "", "text"));
    ed_set_html_measure_hook(ed, (EditorHtmlMeasureCallback){measure, &ctx, release});
    ed_mepml_scan(ed, ed_create_namespace(ed, SV_LIT("callback-test")), true);
    const IntMap *renders = &ed_get_buffer(ed, id)->mepml_html_rows;
    const OrgLatexRowEntry *row = editor_org_row_map_get(renders, 0);
    expect(ctx.measured == 1 && row && row->value.slots == 7,
           "HTML measurement receives markup, base directory and width");
    ed_set_html_measure_hook(ed, (EditorHtmlMeasureCallback){measure_again, &ctx, NULL});
    ed_set_line_at(ed, id, 0, SV_LIT("<div>measure again</div>"));
    ed_mepml_scan(ed, ed_create_namespace(ed, SV_LIT("callback-test")), true);
    row = editor_org_row_map_get(renders, 0);
    expect(ctx.freed == 6 && ctx.measured == 2 && row && row->value.slots == 8,
           "HTML measurement replaces and releases the previous callback");
    ed_begin_prompt_native(ed, SV_LIT("Pending"), SV_LIT(""), prompt, false);
    editor_free(ed);
    expect(ctx.freed == 7, "destroying the editor releases a pending callback");
    str_free(&ctx.text);
}
static const char *line(EditorState *ed, int buf, size_t i) {
    const StrList *lines = &ed_get_buffer(ed, buf)->lines;
    return i < lines->len ? str_cstr(&lines->items[i]) : "";
}
int main(void) {
    test_setup();
    EditorState *ed = editor_new();
    int buf = ed_current_buffer_id(ed);
    filename(ed, buf, "settings.mepml");
    set_lines(ed, buf,
              LINES("//? Option: file=\"old plot.png\"", "//? Option: eval=false",
                    "```{cpp, eval=true, flags=\"-O2\", custom=\"a,b\"}", "int main() { return 0; }", "```", "",
                    "```python", "print(1)", "```"));
    ed_set_cursor_for_lua(ed, 3, 0);
    expect(ed_open_org_block_settings_at_cursor(ed), "a MEPML code block opens the shared settings menu");
    expect(sv_eq_cstr(str_view(&ed->org_settings_title_), "cpp block settings"), "menu identifies the block language");
    const char *const names[] = {"eval",   "results", "file", "exports", "echo", "include", "lines", "region",
                                 "dedent", "rows",    "cols", "flags",   "libs", "custom",  NULL};
    for (size_t i = 0; names[i]; i++)
        expect(find_row(ed, names[i]) >= 0, names[i]);
    expect(option(ed, "eval", "true") && option(ed, "file", "old plot.png"),
           "values combine affiliated options with fence overrides");
    set_option(ed, "results", "exec-gui");
    expect(option(ed, "results", "exec-gui"), "MEPML results dropdown writes its own execution modes");
    set_option(ed, "file", "new plot, v2.png");
    expect(!strcmp(line(ed, buf, 0), "//? Option: file=\"new plot, v2.png\""),
           "editing an affiliated option writes it back to its own line");
    set_option(ed, "eval", "");
    expect(option(ed, "eval", "") && strstr(line(ed, buf, 1), "eval=") == NULL,
           "clearing an overridden option removes all copies rather than revealing an older value");
    expect(ed_cursor(ed).row == 2 && !strcmp(line(ed, buf, 2), "int main() { return 0; }"),
           "removing an option-only line preserves the code and cursor location");
    set_option(ed, "flags", "-DNAME=\"a,b\" -O3");
    expect(option(ed, "flags", "-DNAME=\"a,b\" -O3"), "compiler flags survive quoting and reparsing");
    set_option(ed, "custom", "");
    expect(find_row(ed, "custom") < 0, "unknown options can be removed");
    set_option(ed, "", "timeout=10");
    expect(option(ed, "timeout", "10"), "new custom options become editable rows");
    set_option(ed, "rows", "24");
    expect(option(ed, "rows", "24"), "numeric fields write MEPML numeric values");
    ed_close_org_block_settings(ed);
    expect(ed_current_mode(ed) == EDITOR_MODE_NORMAL && ed_get_buffer(ed, buf)->modified,
           "closing the popup leaves an ordinary unsaved source edit");
    keys(ed, "u");
    expect(strstr(line(ed, buf, 1), "rows=") == NULL, "one undo reverses one committed option");
    ed_set_cursor_for_lua(ed, 6, 0);
    expect(ed_open_org_block_settings_at_cursor(ed), "a second block gets its own settings");
    expect(find_row(ed, "python") >= 0 && find_row(ed, "flags") < 0,
           "language-specific settings follow the selected block");
    set_option(ed, "include", "src/a file.py");
    expect(strstr(line(ed, buf, 5), "include=\"src/a file.py\"") != NULL,
           "new options attach to the selected block's fence");
    ed_close_org_block_settings(ed);
    filename(ed, buf, "settings.org");
    set_lines(ed, buf, LINES("#+begin_src python :results output :file old.png", "print(1)", "#+end_src"));
    ed_set_cursor_for_lua(ed, 1, 0);
    expect(ed_open_org_block_settings_at_cursor(ed), "Org settings still open");
    set_option(ed, "file", "updated.png");
    expect(!strcmp(line(ed, buf, 0), "#+begin_src python :results output :file updated.png"),
           "Org settings retain Org syntax and result facets");
    ed_close_org_block_settings(ed);
    check_callbacks();
    editor_free(ed);
    return test_finish();
}
