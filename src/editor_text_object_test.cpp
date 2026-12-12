// Drive the actual keyboard dispatch without a window. Selection endpoints,
// selected text and subsequent operators must agree, including in documents.
#include "editor.h"
#include "gfx/backend.h"
#include "gfx/backend_native.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

float GetFontSizePx();
float GetFontSizePx() { return 16.0f; }
float GetCharWidthPx();
float GetCharWidthPx() { return 8.0f; }
void InvalidateOrgInlineImageTexture(const std::string &);
void InvalidateOrgInlineImageTexture(const std::string &) {}
void SetFontSizePx(float);
void SetFontSizePx(float) {}
std::string MathRenderFastPng(const std::string &, float, const std::string &);
std::string MathRenderFastPng(const std::string &, float, const std::string &) { return {}; }

namespace {
class Keyboard final : public gfx::IInputBackend {
public:
    int character = 0;
    bool escape = false;
    gfx::Key chord = gfx::Key::None;  // a Ctrl-<key> press this frame
    bool chord_queued = false;
    bool IsKeyPressed(gfx::Key key) override {
        return (escape && key == gfx::Key::Escape) || (chord != gfx::Key::None && key == chord);
    }
    bool IsKeyPressedRepeat(gfx::Key) override { return false; }
    bool IsKeyDown(gfx::Key key) override {
        return chord != gfx::Key::None && (key == gfx::Key::LeftControl || key == chord);
    }
    bool IsKeyReleased(gfx::Key) override { return false; }
    gfx::Key GetKeyPressed() override {
        if (!chord_queued) return gfx::Key::None;
        chord_queued = false;
        return chord;
    }
    int GetCharPressed() override { int c = character; character = 0; return c; }
    bool WindowFocusLostThisFrame() override { return false; }
    bool IsMouseButtonPressed(gfx::MouseButton) override { return false; }
    bool IsMouseButtonDown(gfx::MouseButton) override { return false; }
    bool IsMouseButtonReleased(gfx::MouseButton) override { return false; }
    gfx::Vector2 GetMousePosition() override { return {}; }
    gfx::Vector2 GetMouseWheelMoveV() override { return {}; }

    void Ctrl(Editor &ed, gfx::Key key) {
        chord = key;
        chord_queued = true;
        ed.HandleInput();
        chord = gfx::Key::None;
        chord_queued = false;
    }

    void Keys(Editor &ed, const std::string &keys) {
        for (char raw : keys) {
            const auto c = static_cast<unsigned char>(raw);
            character = c == 27 ? 0 : c;
            escape = c == 27;
            ed.HandleInput();
            escape = false;
        }
    }
};
int failures = 0;
void Expect(bool ok, const char *label) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", label);
    if (!ok) failures++;
}
void Selection(const Editor &ed, int first, int last, const std::string &text, const char *label) {
    CursorPos start{}, end{};
    ed.VisualRange(start, end);
    const std::string selected = ed.CurrentVisualSelectionText();
    const bool ok = ed.CurrentMode() == Mode::VisualLine && start.row == first && end.row == last && selected == text;
    Expect(ok, label);
    if (!ok) std::printf("  mode=%d rows=%d..%d text=[%s]\n", static_cast<int>(ed.CurrentMode()), start.row, end.row, selected.c_str());
}
}  // namespace

int main() {
    auto backends = gfx::ToBackends(gfx::CreateNativeBackendSet());
    Keyboard keyboard;
    backends.input = gfx::ToC(&keyboard);
    gfx::SetBackends(backends);
    const std::string scratch = (std::filesystem::temp_directory_path() / "mep-text-object-test").string();
    std::filesystem::create_directories(scratch);
#if defined(_WIN32)
    _putenv_s("XDG_DATA_HOME", scratch.c_str());
#else
    setenv("XDG_DATA_HOME", scratch.c_str(), 1);
#endif
    const std::vector<std::string> lines = {"First line.", "Second line.", "  \t", "", "Next paragraph.", "", "Last paragraph."};
    Editor ed;
    const int buf = ed.CurrentBufferId();
    auto reset = [&](int row) {
        keyboard.Keys(ed, "\x1b");
        ed.SetBufferLinesForLua(buf, lines);
        ed.SetCursorForLua(row, 4);
    };
    reset(1);
    keyboard.Keys(ed, "vip");
    Selection(ed, 0, 1, "First line.\nSecond line.\n", "vip stops at whitespace-only separators");
    keyboard.Keys(ed, "ip");
    Selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "repeating ip extends through the separator run");
    keyboard.Keys(ed, "ip");
    Selection(ed, 0, 4, "First line.\nSecond line.\n  \t\n\nNext paragraph.\n", "repeating ip again includes the next paragraph");
    reset(1);
    keyboard.Keys(ed, "vap");
    Selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "vap includes trailing blank lines");
    reset(1);
    keyboard.Keys(ed, "v2ip");
    Selection(ed, 0, 3, "First line.\nSecond line.\n  \t\n\n", "visual paragraph counts include successive runs");
    keyboard.Keys(ed, "j");
    CursorPos start{}, end{};
    ed.VisualRange(start, end);
    Expect(end.row == 4, "the paragraph count does not leak into the next motion");
    reset(1);
    keyboard.Keys(ed, "v2ap");
    Selection(ed, 0, 5, "First line.\nSecond line.\n  \t\n\nNext paragraph.\n\n", "counted ap includes two paragraphs and their separators");
    reset(2);
    keyboard.Keys(ed, "vip");
    Selection(ed, 2, 3, "  \t\n\n", "vip on whitespace selects only the blank run");
    reset(6);
    keyboard.Keys(ed, "vap");
    Selection(ed, 5, 6, "\nLast paragraph.\n", "vap at EOF includes the preceding separator");
    reset(4);
    keyboard.Keys(ed, "vipoip");
    Selection(ed, 2, 4, "  \t\n\nNext paragraph.\n", "repeated ip expands backwards after o");
    reset(1);
    keyboard.Keys(ed, "dip");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"  \t", "", "Next paragraph.", "", "Last paragraph."}), "dip uses the same whitespace-aware paragraph range");
    reset(1);
    keyboard.Keys(ed, "d2ip");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"Next paragraph.", "", "Last paragraph."}), "operator paragraph counts use the same resolver");
    reset(1);
    keyboard.Keys(ed, "vipiw");
    Expect(ed.CurrentMode() == Mode::Visual && ed.CurrentVisualSelectionText() == "Second", "a word object after vip returns to characterwise selection");
    reset(1);
    keyboard.Keys(ed, "v3iwj");
    ed.VisualRange(start, end);
    Expect(end.row == 2, "an unsupported word-object count is consumed rather than changing the next motion");
    reset(1);
    keyboard.Keys(ed, "viwip");
    Selection(ed, 0, 1, "First line.\nSecond line.\n", "ip expands a partial word selection to its paragraph");
    reset(1);
    keyboard.Keys(ed, "vipoy");
    Expect(!ed.HasVisualSelection() && ed.GetBuffer(buf).lines == lines, "yanking a reversed paragraph leaves the buffer unchanged");
    reset(1);
    keyboard.Keys(ed, "vipd");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"  \t", "", "Next paragraph.", "", "Last paragraph."}), "visual delete agrees with the highlighted paragraph");
    reset(0);
    keyboard.Keys(ed, "v99ip");
    Expect(ed.CurrentMode() == Mode::Visual, "an out-of-range paragraph count leaves the previous selection intact");
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferLinesForLua(buf, {"Only paragraph.", " \t", ""});
    ed.SetCursorForLua(1, 0);
    keyboard.Keys(ed, "vap");
    Selection(ed, 1, 2, " \t\n\n", "vap in trailing whitespace does not select the preceding paragraph");
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferLinesForLua(buf, {""});
    ed.SetCursorForLua(0, 0);
    keyboard.Keys(ed, "vip");
    Selection(ed, 0, 0, "\n", "vip works in an empty buffer");
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferLinesForLua(buf, {std::string(320, 'x'), "Last source line.", "", "Another paragraph."});
    ed.SetCursorForLua(0, 0);
    Pane &pane = ed.MutableActiveTabRoot()->pane;
    pane.scroll_row = pane.scroll_sub = pane.scroll_sub_row = 0;
    keyboard.Keys(ed, "vip");
    ed.UpdateScrollForPane(ed.ActivePaneId(), 10, 20);
    Expect(pane.scroll_row == 0 && pane.scroll_sub == 7, "vip keeps wrapped paragraph text visible instead of scrolling it off screen");
    ed.UpdateScrollForPane(ed.ActivePaneId(), 10, 20);
    Expect(pane.scroll_row == 0 && pane.scroll_sub == 7, "the wrapped paragraph highlight remains stable on subsequent frames");
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferFilenameForLua(buf, scratch + "/example.mepml");
    ed.SetBufferLinesForLua(buf, {"# Heading", "", "A *styled* paragraph.", "Its second line.", "\t", "Another paragraph."});
    ed.MepmlScan(ed.CreateNamespace("mepml-test"));
    ed.SetCursorForLua(3, 4);
    keyboard.Keys(ed, "vip");
    Selection(ed, 2, 3, "A *styled* paragraph.\nIts second line.\n", "rendered MEPML preserves source paragraph endpoints");
    // r{char}: replaces the character under the cursor, including chars the
    // dispatcher would otherwise read as a count or a register prefix.
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferFilenameForLua(buf, scratch + "/replace.txt");
    for (const std::string &ch : {std::string("x"), std::string("5"), std::string("0"), std::string("\""),
                                  std::string("j"), std::string("r")}) {
        ed.SetBufferLinesForLua(buf, {"abcdef"});
        ed.SetCursorForLua(0, 2);
        keyboard.Keys(ed, "r" + ch);
        const std::string want = "ab" + ch + "def";
        const bool ok = ed.GetBuffer(buf).lines == std::vector<std::string>({want}) && ed.CurrentMode() == Mode::Normal;
        Expect(ok, ("r" + ch + " replaces the character under the cursor").c_str());
        if (!ok) std::printf("  line=[%s]\n", ed.GetBuffer(buf).lines[0].c_str());
        keyboard.Keys(ed, "\x1b");
    }
    ed.SetBufferLinesForLua(buf, {"abcdef"});
    ed.SetCursorForLua(0, 1);
    keyboard.Keys(ed, "3rz");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"azzzef"}), "3rz replaces three characters");

    ed.SetBufferLinesForLua(buf, {"one word two"});
    ed.SetCursorForLua(0, 5);
    keyboard.Keys(ed, "viwr");
    Expect(ed.HasVisualSelection() && ed.GetBuffer(buf).lines == std::vector<std::string>({"one word two"}),
           "Visual r waits for a replacement character");
    keyboard.Keys(ed, "5");
    Expect(ed.CurrentMode() == Mode::Normal && ed.GetBuffer(buf).lines == std::vector<std::string>({"one 5555 two"}),
           "Visual r replaces the highlighted word and takes a digit literally");
    keyboard.Keys(ed, "u");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"one word two"}), "one undo restores the whole word");
    ed.SetCursorForLua(0, 5);
    keyboard.Keys(ed, "viwr\x1b");
    Expect(ed.CurrentMode() == Mode::Normal && ed.GetBuffer(buf).lines == std::vector<std::string>({"one word two"}),
           "Escape cancels a pending Visual replacement");
    keyboard.Keys(ed, "viwr ");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"one      two"}), "Visual r takes a space literally");

    ed.SetBufferLinesForLua(buf, {"abcd", "efgh"});
    ed.SetCursorForLua(0, 2);
    keyboard.Keys(ed, "vjhorx");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"abxx", "xxgh"}),
           "Visual r replaces a reversed multiline selection across the same line break");
    keyboard.Keys(ed, "Vjr0");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"0000", "0000"}), "Visual Line r replaces complete lines");

    ed.SetBufferLinesForLua(buf, {"abcd", "e", "fghi"});
    ed.SetCursorForLua(0, 1);
    keyboard.Ctrl(ed, gfx::Key::V);
    keyboard.Keys(ed, "l2jr\"");
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"a\"\"d", "e", "f\"\"i"}),
           "Visual Block r replaces the selected columns and takes a quote literally");

    ed.SetBufferLinesForLua(buf, {"aéz"});
    ed.SetCursorForLua(0, 1);
    keyboard.Keys(ed, "vr");
    keyboard.character = 0x2605;
    ed.HandleInput();
    Expect(ed.GetBuffer(buf).lines == std::vector<std::string>({"a★z"}), "Visual r replaces a whole UTF-8 character");

    // Ctrl-J/Ctrl-K move the cursor's line (or the selected lines) and the cursor with it.
    using L = std::vector<std::string>;
    auto at = [&](int row, int col) { return ed.Cursor().row == row && ed.Cursor().col == col; };
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferLinesForLua(buf, {"one", "two", "three", "four"});
    ed.SetCursorForLua(1, 2);
    keyboard.Ctrl(ed, gfx::Key::J);
    Expect(ed.GetBuffer(buf).lines == L({"one", "three", "two", "four"}) && at(2, 2), "Ctrl-J moves the line down");
    keyboard.Ctrl(ed, gfx::Key::K);
    keyboard.Ctrl(ed, gfx::Key::K);
    Expect(ed.GetBuffer(buf).lines == L({"two", "one", "three", "four"}) && at(0, 2), "Ctrl-K moves it up, cursor along");
    keyboard.Ctrl(ed, gfx::Key::K);
    Expect(ed.GetBuffer(buf).lines == L({"two", "one", "three", "four"}) && at(0, 2), "Ctrl-K at the top does nothing");
    keyboard.Keys(ed, "2");
    keyboard.Ctrl(ed, gfx::Key::J);
    Expect(ed.GetBuffer(buf).lines == L({"one", "three", "two", "four"}) && at(2, 2), "2 Ctrl-J moves two rows");
    keyboard.Keys(ed, "9");
    keyboard.Ctrl(ed, gfx::Key::J);
    Expect(ed.GetBuffer(buf).lines == L({"one", "three", "four", "two"}) && at(3, 2), "a count past the end stops at the bottom");
    keyboard.Keys(ed, "u");
    Expect(ed.GetBuffer(buf).lines == L({"one", "three", "two", "four"}), "u undoes one move");
    ed.SetBufferLinesForLua(buf, {"one", "two", "three", "four", "five"});
    ed.SetCursorForLua(1, 0);
    keyboard.Keys(ed, "Vj");
    keyboard.Ctrl(ed, gfx::Key::J);
    Expect(ed.GetBuffer(buf).lines == L({"one", "four", "two", "three", "five"}), "Visual Ctrl-J moves the selected lines");
    Expect(ed.CurrentMode() == Mode::VisualLine && ed.CurrentVisualSelectionText() == "two\nthree\n",
           "the selection moves with them");
    keyboard.Ctrl(ed, gfx::Key::K);
    keyboard.Ctrl(ed, gfx::Key::K);
    Expect(ed.GetBuffer(buf).lines == L({"two", "three", "one", "four", "five"}) &&
           ed.CurrentVisualSelectionText() == "two\nthree\n", "Visual Ctrl-K moves them back up");

    // A figure taller than the scroll walk's cap (2 * visible + 2), part-
    // way scrolled off the top of a short pane (a document split above a
    // terminal), with the cursor stepping down the rows under it. The
    // cursor's offset must count from the pane's real top edge: clamping
    // the figure's height to the cap *before* taking its scrolled-off part
    // away put the cursor far above where it was drawn, so the view froze
    // while the cursor ran off the bottom of the pane.
    keyboard.Keys(ed, "\x1b");
    ed.SetBufferFilenameForLua(buf, scratch + "/figure.org");
    ed.SetBufferLinesForLua(buf, {"[[file:tall.png]]", "a", "b", "c", "d", "e", "f", "g", "h"});
    ed.SetRenderCharMetrics(8.0, 16.0);
    ed.SetPaneTextCols(ed.ActivePaneId(), 80);
    ed.SetOrgImageRow(0, scratch + "/tall.png");
    ed.SetOrgImageRowSize(buf, 0, 200, 2000);
    {
        Pane &fig_pane = ed.MutableActiveTabRoot()->pane;
        const int visible = 6;
        const int fig_slots = ed.PaneFigureSlots(fig_pane, ed.GetBuffer(buf), 0);
        Expect(fig_slots > 2 * visible + 2, "the test figure is taller than the slot walk's cap");
        // Two lines of the figure still showing, then rows 1..4 below it:
        // row 4's top sits at slot 2 + 3 = 5, the pane's last line.
        fig_pane.scroll_row = fig_pane.scroll_sub_row = 0;
        fig_pane.scroll_sub = fig_slots - 2;
        ed.SetCursorForLua(4, 0);
        ed.UpdateScrollForPane(ed.ActivePaneId(), visible, 0);
        ed.UpdateScrollForPane(ed.ActivePaneId(), visible, 0);
        Expect(fig_pane.scroll_row == 0 && fig_pane.scroll_sub == fig_slots - 2,
               "a cursor already on screen below a part-scrolled figure leaves the view alone");
        ed.SetCursorForLua(5, 0);
        ed.UpdateScrollForPane(ed.ActivePaneId(), visible, 0);
        Expect(fig_pane.scroll_row == 0 && fig_pane.scroll_sub == fig_slots - 1,
               "one more row down scrolls the figure off by exactly one line");
        ed.SetCursorForLua(7, 0);
        ed.UpdateScrollForPane(ed.ActivePaneId(), visible, 0);
        Expect(fig_pane.scroll_row == 2 && fig_pane.scroll_sub == 0,
               "the view keeps following the cursor once the figure is gone");
        // The mirror case: the cursor on that figure with more than the
        // cap of it already scrolled off. Only two of its lines are left,
        // above the middle of the pane, so it has been passed and the
        // next step down belongs to the cursor, not the view.
        fig_pane.scroll_row = fig_pane.scroll_sub_row = 0;
        fig_pane.scroll_sub = fig_slots - 2;
        ed.SetCursorForLua(0, 0);
        ed.UpdateScrollForPane(ed.ActivePaneId(), visible, 0);
        Expect(!ed.ScrollFigureStep(true), "a figure scrolled off further than the cap counts as passed");
    }
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
