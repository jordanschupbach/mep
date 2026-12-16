// Drive the actual keyboard dispatch without a window.
#include "pure_c/tests/fixture.h"
#include <string.h>

static const char *const paragraphs[] = {
    "First line.", "Second line.", "  \t", "", "Next paragraph.", "", "Last paragraph.", NULL};
static void reset(EditorState *ed, int buf, int row) {
    keys(ed, "\x1b");
    set_lines(ed, buf, paragraphs);
    ed_set_cursor_for_lua(ed, row, 4);
}
static bool selected(EditorState *ed, const char *want) {
    Str text = ed_current_visual_selection_text(ed);
    bool ok = sv_eq_cstr(str_view(&text), want);
    str_free(&text);
    return ok;
}
static void selection(EditorState *ed, int first, int last, const char *text, const char *label) {
    CursorPos start, end;
    ed_visual_range(ed, &start, &end);
    expect(ed_current_mode(ed) == EDITOR_MODE_VISUAL_LINE && start.row == first && end.row == last &&
               selected(ed, text),
           label);
}
static bool at(EditorState *ed, int row, int col) {
    CursorPos cursor = ed_cursor(ed);
    return cursor.row == row && cursor.col == col;
}
int main(void) {
    test_setup();
    EditorState *ed = editor_new();
    int buf = ed_current_buffer_id(ed);
    reset(ed, buf, 1);
    keys(ed, "vip");
    selection(ed, 0, 1, "First line.\nSecond line.\n", "vip stops at whitespace-only separators");
    keys(ed, "ip");
    selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "repeating ip extends through the separator run");
    keys(ed, "ip");
    selection(ed, 0, 4, "First line.\nSecond line.\n  \t\n\nNext paragraph.\n",
              "repeating ip again includes the next paragraph");
    reset(ed, buf, 1);
    keys(ed, "vap");
    selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "vap includes trailing blank lines");
    reset(ed, buf, 1);
    keys(ed, "v2ip");
    selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "visual paragraph counts include successive runs");
    keys(ed, "j");
    CursorPos start = {0}, end = {0};
    ed_visual_range(ed, &start, &end);
    expect(end.row == 4, "the paragraph count does not leak into the next motion");
    reset(ed, buf, 1);
    keys(ed, "v2ap");
    selection(ed, 0, 5, "First line.\nSecond line.\n  \t\n\nNext paragraph.\n\n",
              "counted ap includes two paragraphs and their separators");
    reset(ed, buf, 2);
    keys(ed, "vip");
    selection(ed, 2, 3, "  \t\n\n", "vip on whitespace selects only the blank run");
    reset(ed, buf, 6);
    keys(ed, "vap");
    selection(ed, 5, 6, "\nLast paragraph.\n", "vap at EOF includes the preceding separator");
    reset(ed, buf, 4);
    keys(ed, "vipoip");
    selection(ed, 2, 4, "  \t\n\nNext paragraph.\n", "repeated ip expands backwards after o");
    reset(ed, buf, 1);
    keys(ed, "dip");
    expect(lines_equal(ed, buf, LINES("  \t", "", "Next paragraph.", "", "Last paragraph.")),
           "dip uses the same whitespace-aware paragraph range");
    reset(ed, buf, 1);
    keys(ed, "d2ip");
    expect(lines_equal(ed, buf, LINES("Next paragraph.", "", "Last paragraph.")),
           "operator paragraph counts use the same resolver");
    reset(ed, buf, 1);
    keys(ed, "vipiw");
    expect(ed_current_mode(ed) == EDITOR_MODE_VISUAL && selected(ed, "Second"),
           "a word object after vip returns to characterwise selection");
    reset(ed, buf, 1);
    keys(ed, "v3iwj");
    ed_visual_range(ed, &start, &end);
    expect(end.row == 2, "an unsupported word-object count is consumed rather than changing the next motion");
    reset(ed, buf, 1);
    keys(ed, "viwip");
    selection(ed, 0, 1, "First line.\nSecond line.\n", "ip expands a partial word selection to its paragraph");
    reset(ed, buf, 1);
    keys(ed, "vipoy");
    expect(!ed_has_visual_selection(ed) && lines_equal(ed, buf, paragraphs),
           "yanking a reversed paragraph leaves the buffer unchanged");
    reset(ed, buf, 1);
    keys(ed, "vipd");
    expect(lines_equal(ed, buf, LINES("  \t", "", "Next paragraph.", "", "Last paragraph.")),
           "visual delete agrees with the highlighted paragraph");
    reset(ed, buf, 0);
    keys(ed, "v99ip");
    expect(ed_current_mode(ed) == EDITOR_MODE_VISUAL,
           "an out-of-range paragraph count leaves the previous selection intact");
    keys(ed, "\x1b");
    set_lines(ed, buf, LINES("Only paragraph.", " \t", ""));
    ed_set_cursor_for_lua(ed, 1, 0);
    keys(ed, "vap");
    selection(ed, 1, 2, " \t\n\n", "vap in trailing whitespace does not select the preceding paragraph");
    keys(ed, "\x1b");
    set_lines(ed, buf, LINES(""));
    ed_set_cursor_for_lua(ed, 0, 0);
    keys(ed, "vip");
    selection(ed, 0, 0, "\n", "vip works in an empty buffer");
    keys(ed, "\x1b");
    char long_line[321];
    memset(long_line, 'x', 320);
    long_line[320] = 0;
    set_lines(ed, buf, LINES(long_line, "Last source line.", "", "Another paragraph."));
    ed_set_cursor_for_lua(ed, 0, 0);
    Pane *pane = &ed_mutable_active_tab_root(ed)->pane;
    pane->scroll_row = pane->scroll_sub = pane->scroll_sub_row = 0;
    keys(ed, "vip");
    ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), 10, 20);
    expect(pane->scroll_row == 0 && pane->scroll_sub == 7,
           "vip keeps wrapped paragraph text visible instead of scrolling it off screen");
    ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), 10, 20);
    expect(pane->scroll_row == 0 && pane->scroll_sub == 7,
           "the wrapped paragraph highlight remains stable on subsequent frames");
    keys(ed, "\x1b");
    filename(ed, buf, "example.mepml");
    set_lines(ed, buf, LINES("# Heading", "", "A *styled* paragraph.", "Its second line.", "\t", "Another paragraph."));
    ed_mepml_scan(ed, ed_create_namespace(ed, SV_LIT("mepml-test")), true);
    ed_set_cursor_for_lua(ed, 3, 4);
    keys(ed, "vip");
    selection(ed, 2, 3, "A *styled* paragraph.\nIts second line.\n",
              "rendered MEPML preserves source paragraph endpoints");
    // r{char}: replaces the character under the cursor, including chars the
    // dispatcher would otherwise read as a count or a register prefix.
    keys(ed, "\x1b");
    filename(ed, buf, "replace.txt");
    for (const char *ch = "x50\"jr"; *ch; ch++) {
        set_lines(ed, buf, LINES("abcdef"));
        ed_set_cursor_for_lua(ed, 0, 2);
        char command[] = {'r', *ch, 0};
        keys(ed, command);
        char want[] = "ab def";
        want[2] = *ch;
        char label[80];
        snprintf(label, sizeof label, "%s replaces the character under the cursor", command);
        expect(lines_equal(ed, buf, LINES(want)) && ed_current_mode(ed) == EDITOR_MODE_NORMAL, label);
        keys(ed, "\x1b");
    }
    set_lines(ed, buf, LINES("abcdef"));
    ed_set_cursor_for_lua(ed, 0, 1);
    keys(ed, "3rz");
    expect(lines_equal(ed, buf, LINES("azzzef")), "3rz replaces three characters");

    set_lines(ed, buf, LINES("one word two"));
    ed_set_cursor_for_lua(ed, 0, 5);
    keys(ed, "viwr");
    expect(ed_has_visual_selection(ed) && lines_equal(ed, buf, LINES("one word two")),
           "Visual r waits for a replacement character");
    keys(ed, "5");
    expect(ed_current_mode(ed) == EDITOR_MODE_NORMAL && lines_equal(ed, buf, LINES("one 5555 two")),
           "Visual r replaces the highlighted word and takes a digit literally");
    keys(ed, "u");
    expect(lines_equal(ed, buf, LINES("one word two")), "one undo restores the whole word");
    ed_set_cursor_for_lua(ed, 0, 5);
    keys(ed, "viwr\x1b");
    expect(ed_current_mode(ed) == EDITOR_MODE_NORMAL && lines_equal(ed, buf, LINES("one word two")),
           "Escape cancels a pending Visual replacement");
    keys(ed, "viwr ");
    expect(lines_equal(ed, buf, LINES("one      two")), "Visual r takes a space literally");

    set_lines(ed, buf, LINES("abcd", "efgh"));
    ed_set_cursor_for_lua(ed, 0, 2);
    keys(ed, "vjhorx");
    expect(lines_equal(ed, buf, LINES("abxx", "xxgh")),
           "Visual r replaces a reversed multiline selection across the same line break");
    keys(ed, "Vjr0");
    expect(lines_equal(ed, buf, LINES("0000", "0000")), "Visual Line r replaces complete lines");

    set_lines(ed, buf, LINES("abcd", "e", "fghi"));
    ed_set_cursor_for_lua(ed, 0, 1);
    ctrl(ed, GFX_KEY_V);
    keys(ed, "l2jr\"");
    expect(lines_equal(ed, buf, LINES("a\"\"d", "e", "f\"\"i")),
           "Visual Block r replaces the selected columns and takes a quote literally");

    set_lines(ed, buf, LINES("aéz"));
    ed_set_cursor_for_lua(ed, 0, 1);
    keys(ed, "vr");
    type_char(ed, 0x2605);
    expect(lines_equal(ed, buf, LINES("a★z")), "Visual r replaces a whole UTF-8 character");

    // Ctrl-J/Ctrl-K move the cursor's line (or the selected lines) and the cursor with it.
    keys(ed, "\x1b");
    set_lines(ed, buf, LINES("one", "two", "three", "four"));
    ed_set_cursor_for_lua(ed, 1, 2);
    ctrl(ed, GFX_KEY_J);
    expect(lines_equal(ed, buf, LINES("one", "three", "two", "four")) && at(ed, 2, 2), "Ctrl-J moves the line down");
    ctrl(ed, GFX_KEY_K);
    ctrl(ed, GFX_KEY_K);
    expect(lines_equal(ed, buf, LINES("two", "one", "three", "four")) && at(ed, 0, 2),
           "Ctrl-K moves it up, cursor along");
    ctrl(ed, GFX_KEY_K);
    expect(lines_equal(ed, buf, LINES("two", "one", "three", "four")) && at(ed, 0, 2),
           "Ctrl-K at the top does nothing");
    keys(ed, "2");
    ctrl(ed, GFX_KEY_J);
    expect(lines_equal(ed, buf, LINES("one", "three", "two", "four")) && at(ed, 2, 2), "2 Ctrl-J moves two rows");
    keys(ed, "9");
    ctrl(ed, GFX_KEY_J);
    expect(lines_equal(ed, buf, LINES("one", "three", "four", "two")) && at(ed, 3, 2),
           "a count past the end stops at the bottom");
    keys(ed, "u");
    expect(lines_equal(ed, buf, LINES("one", "three", "two", "four")), "u undoes one move");
    set_lines(ed, buf, LINES("one", "two", "three", "four", "five"));
    ed_set_cursor_for_lua(ed, 1, 0);
    keys(ed, "Vj");
    ctrl(ed, GFX_KEY_J);
    expect(lines_equal(ed, buf, LINES("one", "four", "two", "three", "five")),
           "Visual Ctrl-J moves the selected lines");
    expect(ed_current_mode(ed) == EDITOR_MODE_VISUAL_LINE && selected(ed, "two\nthree\n"),
           "the selection moves with them");
    ctrl(ed, GFX_KEY_K);
    ctrl(ed, GFX_KEY_K);
    expect(lines_equal(ed, buf, LINES("two", "three", "one", "four", "five")) && selected(ed, "two\nthree\n"),
           "Visual Ctrl-K moves them back up");

    // A figure taller than the scroll walk's cap (2 * visible + 2), part-
    // way scrolled off the top of a short pane (a document split above a
    // terminal), with the cursor stepping down the rows under it. The
    // cursor's offset must count from the pane's real top edge: clamping
    // the figure's height to the cap *before* taking its scrolled-off part
    // away put the cursor far above where it was drawn, so the view froze
    // while the cursor ran off the bottom of the pane.
    keys(ed, "\x1b");
    filename(ed, buf, "figure.org");
    set_lines(ed, buf, LINES("[[file:tall.png]]", "a", "b", "c", "d", "e", "f", "g", "h"));
    ed_set_render_char_metrics(ed, 8.0, 16.0);
    ed_set_pane_text_cols(ed, ed_active_pane_id(ed), 80);
    Str image = test_path("tall.png");
    ed_set_org_image_row(ed, 0, str_view(&image));
    str_free(&image);
    ed_set_org_image_row_size(ed, buf, 0, 200, 2000);
    {
        Pane *fig_pane = &ed_mutable_active_tab_root(ed)->pane;
        const int visible = 6;
        const int fig_slots = ed_pane_figure_slots(ed, fig_pane, ed_get_buffer(ed, buf), 0);
        expect(fig_slots > 2 * visible + 2, "the test figure is taller than the slot walk's cap");
        // Two lines of the figure still showing, then rows 1..4 below it:
        // row 4's top sits at slot 2 + 3 = 5, the pane's last line.
        fig_pane->scroll_row = fig_pane->scroll_sub_row = 0;
        fig_pane->scroll_sub = fig_slots - 2;
        ed_set_cursor_for_lua(ed, 4, 0);
        ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), visible, 0);
        ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), visible, 0);
        expect(fig_pane->scroll_row == 0 && fig_pane->scroll_sub == fig_slots - 2,
               "a cursor already on screen below a part-scrolled figure leaves the view alone");
        ed_set_cursor_for_lua(ed, 5, 0);
        ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), visible, 0);
        expect(fig_pane->scroll_row == 0 && fig_pane->scroll_sub == fig_slots - 1,
               "one more row down scrolls the figure off by exactly one line");
        ed_set_cursor_for_lua(ed, 7, 0);
        ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), visible, 0);
        expect(fig_pane->scroll_row == 2 && fig_pane->scroll_sub == 0,
               "the view keeps following the cursor once the figure is gone");
        // The mirror case: the cursor on that figure with more than the
        // cap of it already scrolled off. Only two of its lines are left,
        // above the middle of the pane, so it has been passed and the
        // next step down belongs to the cursor, not the view.
        fig_pane->scroll_row = fig_pane->scroll_sub_row = 0;
        fig_pane->scroll_sub = fig_slots - 2;
        ed_set_cursor_for_lua(ed, 0, 0);
        ed_update_scroll_for_pane(ed, ed_active_pane_id(ed), visible, 0);
        expect(!ed_scroll_figure_step(ed, true), "a figure scrolled off further than the cap counts as passed");
    }
    editor_free(ed);
    return test_finish();
}
