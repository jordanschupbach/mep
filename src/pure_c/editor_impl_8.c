// Pure-C core, slice E8 of src/editor.cpp (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md): every definition whose first line is
// in src/editor.cpp:12700-14432 -- file preview and the file tree, the
// colorizer, URLs, org links, org tables (grids, alignment, the wrapped
// layout), the Lua buffer accessors and the participant-addressed
// (collab cursor) editing section. Translated from the C++ as written;
// the C++ comments that explain behaviour are kept.

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"
#include "base/str.h"
#include "base/umap.h"
#include "editor_decoration.h"
#include "editor_mepml.h"
#include "editor_normal.h"
#include "editor_org.h"
#include "editor_org_render.h"
#include "editor_rows.h"
#include "editor_term.h"
#include "folds.h"
#include "mepml_element.h"
#include "mepml_style.h"
#include "org_doc.h"

// A Str's text as a NUL-terminated C string ("" for an empty Str).
static const char *cstr_of(const Str *s) { return s->ptr ? s->ptr : ""; }

static bool buffer_id_valid(const EditorState *e, int buffer_id) {
    return buffer_id >= 0 && buffer_id < (int)e->buffers_.len;
}

static int line_count(const BufferCore *buf) { return (int)buf->lines.len; }

static StrView line_at(const BufferCore *buf, int row) { return str_view(&buf->lines.items[(size_t)row]); }

// LspFiletype(name) == lit.
static bool filetype_is(StrView filename, const char *lit) {
    Str ft = LspFiletype(filename);
    const bool eq = sv_eq_cstr(str_view(&ft), lit);
    str_free(&ft);
    return eq;
}

// DocSheetStyle({mepml::Element(names[0]), ...}, media).
static const MepmlComputed *sheet_style(EditorState *e, const char *const *names, size_t n, StrView media) {
    MepmlElements chain = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) {
        MepmlElement el;
        mepml_element_make(&el, sv_from_cstr(names[i]));
        array_push(&chain, el);
    }
    const MepmlComputed *st = ed_doc_sheet_style(e, &chain, media);
    mepml_elements_free(&chain);
    return st;
}

// ---------------------------------------------------------------------------
// Picker file preview, file tree, project README
// ---------------------------------------------------------------------------

// std::getline: false when nothing was extracted before EOF; the '\n' is
// consumed and not stored.
static bool read_line(FILE *f, Str *line) {
    str_clear(line);
    int c;
    bool any = false;
    while ((c = getc(f)) != EOF) {
        any = true;
        if (c == '\n') return true;
        str_push(line, (char)c);
    }
    return any;
}

void ed_preview_file(EditorState *e, StrView path, int max_lines, bool visual) {
    const PickerHlSpanList no_spans = {0};
    if (visual) {
        Str kind = ed_file_preview_kind(path);
        if (sv_eq_cstr(str_view(&kind), "pdf") || sv_eq_cstr(str_view(&kind), "image")) {
            str_free(&kind);
            ed_set_picker_preview(e, SV_LIT(""), &no_spans, SV_LIT(""));
            ed_request_file_preview(e, &e->picker_file_preview_, path);
            return;
        }
        if (!sv_eq_cstr(str_view(&kind), "text")) {
            Str text = str_from(path);
            str_append_cstr(&text, "\n\n");
            str_append_cstr(&text, sv_eq_cstr(str_view(&kind), "binary") ? "Binary file" : "Preview unavailable");
            ed_set_picker_preview(e, str_view(&text), &no_spans, SV_LIT(""));
            str_free(&text);
            str_free(&kind);
            return;
        }
        str_free(&kind);
    }
    Str cpath = str_from(path);
    FILE *f = fopen(cstr_of(&cpath), "rb");
    str_free(&cpath);
    if (!f) {
        Str msg = str_from_cstr("(cannot open ");
        str_append(&msg, path);
        str_push(&msg, ')');
        ed_set_picker_preview(e, str_view(&msg), &no_spans, SV_LIT(""));
        str_free(&msg);
        return;
    }
    if (max_lines <= 0) max_lines = 40;
    StrList lines = STRLIST_INIT;
    Str line = STR_INIT;
    bool truncated = false;
    while (read_line(f, &line)) {
        if ((int)lines.len >= max_lines) {
            truncated = true;
            break;
        }
        strlist_push(&lines, str_view(&line));
    }
    fclose(f);
    str_free(&line);
    if (truncated) strlist_push(&lines, SV_LIT("..."));
    Str text = STR_INIT;
    for (size_t i = 0; i < lines.len; i++) {
        if (i > 0) str_push(&text, '\n');
        str_append(&text, str_view(&lines.items[i]));
    }
    strlist_free(&lines);
    if (visual && text.len == 0) {
        Str msg = str_from(path);
        str_append_cstr(&msg, "\n\nEmpty file");
        ed_set_picker_preview(e, str_view(&msg), &no_spans, SV_LIT(""));
        str_free(&msg);
    } else {
        ed_set_picker_preview(e, str_view(&text), &no_spans, SV_LIT(""));
    }
    str_free(&text);
}

/**
 * @brief Joins a directory path and an entry name with a single '/' separator.
 * @param dir The directory path, with or without a trailing slash.
 * @param name The entry name to append.
 * @return `dir` and `name` joined by exactly one '/'.
 */
static Str join_tree_path(StrView dir, StrView name) {
    Str out = str_from(dir);
    if (!(dir.len > 0 && dir.ptr[dir.len - 1] == '/')) str_push(&out, '/');
    str_append(&out, name);
    return out;
}

// Sorts directory entries directories-first, then alphabetically by name.
static int dir_entry_tree_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const DirEntry *a = pa, *b = pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return sv_cmp(str_view(&a->name), str_view(&b->name));
}

/**
 * @brief Recursively appends file-tree rows for `dir` and, for each expanded subdirectory, its children.
 * @param e The editor used to list each directory's contents.
 * @param root The tree's root directory, used to compute entries' paths relative to it.
 * @param dir The directory currently being listed.
 * @param depth The nesting depth of `dir` below `root`, used as each row's indent level.
 * @param expanded_paths The set of full directory paths that should be recursed into.
 * @param show_hidden Whether dotfiles/dot-directories should be included.
 * @param ignored_relpaths Paths (relative to `root`) to exclude entirely.
 * @param out The row list to append to.
 */
static void build_file_tree_rows_recursive(EditorState *e, StrView root, StrView dir, int depth, const StrMap *expanded_paths,
                                           bool show_hidden, const StrMap *ignored_relpaths, FileTreeRowList *out) {
    DirEntryList entries = ed_list_directory(e, dir);
    sort_like_std(entries.items, entries.len, sizeof *entries.items, dir_entry_tree_cmp, NULL);
    for (size_t i = 0; i < entries.len; i++) {
        const DirEntry *de = &entries.items[i];
        const StrView name = str_view(&de->name);
        const bool hidden = name.len > 0 && name.ptr[0] == '.';
        const StrView rel = dir.len > root.len ? sv_tail(dir, root.len + 1) : SV_LIT("");
        Str relpath = STR_INIT;
        if (rel.len == 0) {
            str_set(&relpath, name);
        } else {
            str_set(&relpath, rel);
            str_push(&relpath, '/');
            str_append(&relpath, name);
        }
        if ((show_hidden || !hidden) && !strmap_has(ignored_relpaths, str_view(&relpath))) {
            Str full = join_tree_path(dir, name);
            const bool expanded = de->is_dir && strmap_has(expanded_paths, str_view(&full));
            FileTreeRow row;
            file_tree_row_init(&row);
            str_set(&row.full_path, str_view(&full));
            str_set(&row.name, name);
            row.is_dir = de->is_dir;
            row.depth = depth;
            row.expanded = expanded;
            array_push(out, row);
            if (expanded)
                build_file_tree_rows_recursive(e, root, str_view(&full), depth + 1, expanded_paths, show_hidden,
                                               ignored_relpaths, out);
            str_free(&full);
        }
        str_free(&relpath);
    }
    dir_entry_list_free(&entries);
}

FileTreeRowList ed_build_file_tree_rows(EditorState *e, StrView root, const StrList *expanded_paths, bool show_hidden,
                                        const StrList *ignored_relpaths) {
    StrMap expanded_set, ignored_set;
    strmap_init(&expanded_set, sizeof(char));
    strmap_init(&ignored_set, sizeof(char));
    for (size_t i = 0; i < expanded_paths->len; i++) strmap_put(&expanded_set, str_view(&expanded_paths->items[i]), NULL);
    for (size_t i = 0; i < ignored_relpaths->len; i++) strmap_put(&ignored_set, str_view(&ignored_relpaths->items[i]), NULL);
    FileTreeRowList rows = {0};
    build_file_tree_rows_recursive(e, root, root, 0, &expanded_set, show_hidden, &ignored_set, &rows);
    strmap_free(&expanded_set);
    strmap_free(&ignored_set);
    return rows;
}

Str ed_project_readme_path(EditorState *e, StrView dir) {
    static const char *const kNames[] = {"README.mepml", "README.org", "README.md", "README.txt", "README"};
    DirEntryList entries = ed_list_directory(e, dir);
    for (size_t n = 0; n < sizeof kNames / sizeof kNames[0]; n++) {
        for (size_t i = 0; i < entries.len; i++) {
            const DirEntry *de = &entries.items[i];
            if (!de->is_dir && sv_eq_cstr(str_view(&de->name), kNames[n])) {
                Str out = str_from(dir);
                str_push(&out, '/');
                str_append_cstr(&out, kNames[n]);
                dir_entry_list_free(&entries);
                return out;
            }
        }
    }
    dir_entry_list_free(&entries);
    return (Str)STR_INIT;
}

// ---------------------------------------------------------------------------
// Colorizer
// ---------------------------------------------------------------------------

// CSS3/SVG named-color keywords (148 entries, incl. both gray/grey
// spellings and rebeccapurple) -- mep.colorize's own MEP_CSS_COLORS,
// mechanically extracted from the original Lua table (not user-facing
// config -- a Lua local, not a mep.* global). Sorted by name (bytewise),
// so a lookup is a binary search (the C++ used an unordered_map; only
// find() was used, so no order was observable).
typedef struct CssColor {
    const char *name;
    const char *hex;
} CssColor;
static const CssColor kCssColors[] = {
    {"aliceblue", "f0f8ff"}, {"antiquewhite", "faebd7"}, {"aqua", "00ffff"}, {"aquamarine", "7fffd4"},
    {"azure", "f0ffff"}, {"beige", "f5f5dc"}, {"bisque", "ffe4c4"}, {"black", "000000"},
    {"blanchedalmond", "ffebcd"}, {"blue", "0000ff"}, {"blueviolet", "8a2be2"}, {"brown", "a52a2a"},
    {"burlywood", "deb887"}, {"cadetblue", "5f9ea0"}, {"chartreuse", "7fff00"}, {"chocolate", "d2691e"},
    {"coral", "ff7f50"}, {"cornflowerblue", "6495ed"}, {"cornsilk", "fff8dc"}, {"crimson", "dc143c"},
    {"cyan", "00ffff"}, {"darkblue", "00008b"}, {"darkcyan", "008b8b"}, {"darkgoldenrod", "b8860b"},
    {"darkgray", "a9a9a9"}, {"darkgreen", "006400"}, {"darkgrey", "a9a9a9"}, {"darkkhaki", "bdb76b"},
    {"darkmagenta", "8b008b"}, {"darkolivegreen", "556b2f"}, {"darkorange", "ff8c00"}, {"darkorchid", "9932cc"},
    {"darkred", "8b0000"}, {"darksalmon", "e9967a"}, {"darkseagreen", "8fbc8f"}, {"darkslateblue", "483d8b"},
    {"darkslategray", "2f4f4f"}, {"darkslategrey", "2f4f4f"}, {"darkturquoise", "00ced1"}, {"darkviolet", "9400d3"},
    {"deeppink", "ff1493"}, {"deepskyblue", "00bfff"}, {"dimgray", "696969"}, {"dimgrey", "696969"},
    {"dodgerblue", "1e90ff"}, {"firebrick", "b22222"}, {"floralwhite", "fffaf0"}, {"forestgreen", "228b22"},
    {"fuchsia", "ff00ff"}, {"gainsboro", "dcdcdc"}, {"ghostwhite", "f8f8ff"}, {"gold", "ffd700"},
    {"goldenrod", "daa520"}, {"gray", "808080"}, {"green", "008000"}, {"greenyellow", "adff2f"}, {"grey", "808080"},
    {"honeydew", "f0fff0"}, {"hotpink", "ff69b4"}, {"indianred", "cd5c5c"}, {"indigo", "4b0082"},
    {"ivory", "fffff0"}, {"khaki", "f0e68c"}, {"lavender", "e6e6fa"}, {"lavenderblush", "fff0f5"},
    {"lawngreen", "7cfc00"}, {"lemonchiffon", "fffacd"}, {"lightblue", "add8e6"}, {"lightcoral", "f08080"},
    {"lightcyan", "e0ffff"}, {"lightgoldenrodyellow", "fafad2"}, {"lightgray", "d3d3d3"}, {"lightgreen", "90ee90"},
    {"lightgrey", "d3d3d3"}, {"lightpink", "ffb6c1"}, {"lightsalmon", "ffa07a"}, {"lightseagreen", "20b2aa"},
    {"lightskyblue", "87cefa"}, {"lightslategray", "778899"}, {"lightslategrey", "778899"},
    {"lightsteelblue", "b0c4de"}, {"lightyellow", "ffffe0"}, {"lime", "00ff00"}, {"limegreen", "32cd32"},
    {"linen", "faf0e6"}, {"magenta", "ff00ff"}, {"maroon", "800000"}, {"mediumaquamarine", "66cdaa"},
    {"mediumblue", "0000cd"}, {"mediumorchid", "ba55d3"}, {"mediumpurple", "9370db"}, {"mediumseagreen", "3cb371"},
    {"mediumslateblue", "7b68ee"}, {"mediumspringgreen", "00fa9a"}, {"mediumturquoise", "48d1cc"},
    {"mediumvioletred", "c71585"}, {"midnightblue", "191970"}, {"mintcream", "f5fffa"}, {"mistyrose", "ffe4e1"},
    {"moccasin", "ffe4b5"}, {"navajowhite", "ffdead"}, {"navy", "000080"}, {"oldlace", "fdf5e6"},
    {"olive", "808000"}, {"olivedrab", "6b8e23"}, {"orange", "ffa500"}, {"orangered", "ff4500"},
    {"orchid", "da70d6"}, {"palegoldenrod", "eee8aa"}, {"palegreen", "98fb98"}, {"paleturquoise", "afeeee"},
    {"palevioletred", "db7093"}, {"papayawhip", "ffefd5"}, {"peachpuff", "ffdab9"}, {"peru", "cd853f"},
    {"pink", "ffc0cb"}, {"plum", "dda0dd"}, {"powderblue", "b0e0e6"}, {"purple", "800080"},
    {"rebeccapurple", "663399"}, {"red", "ff0000"}, {"rosybrown", "bc8f8f"}, {"royalblue", "4169e1"},
    {"saddlebrown", "8b4513"}, {"salmon", "fa8072"}, {"sandybrown", "f4a460"}, {"seagreen", "2e8b57"},
    {"seashell", "fff5ee"}, {"sienna", "a0522d"}, {"silver", "c0c0c0"}, {"skyblue", "87ceeb"},
    {"slateblue", "6a5acd"}, {"slategray", "708090"}, {"slategrey", "708090"}, {"snow", "fffafa"},
    {"springgreen", "00ff7f"}, {"steelblue", "4682b4"}, {"tan", "d2b48c"}, {"teal", "008080"}, {"thistle", "d8bfd8"},
    {"tomato", "ff6347"}, {"turquoise", "40e0d0"}, {"violet", "ee82ee"}, {"wheat", "f5deb3"}, {"white", "ffffff"},
    {"whitesmoke", "f5f5f5"}, {"yellow", "ffff00"}, {"yellowgreen", "9acd32"},
};

static const char *css_color_find(StrView word) {
    // Most words of a text are ruled out by their length and first letters:
    // the names are 3 to 20 letters, all lower case.
    static unsigned second[26];  // per first letter, the second letters in use
    static bool ready = false;
    if (!ready) {
        for (size_t i = 0; i < sizeof kCssColors / sizeof kCssColors[0]; i++)
            second[kCssColors[i].name[0] - 'a'] |= 1u << (kCssColors[i].name[1] - 'a');
        ready = true;
    }
    if (word.len < 3 || word.len > 20) return NULL;
    const char a = word.ptr[0], b = word.ptr[1];
    if (a < 'a' || a > 'z' || b < 'a' || b > 'z' || !(second[a - 'a'] >> (b - 'a') & 1u)) return NULL;
    size_t lo = 0, hi = sizeof kCssColors / sizeof kCssColors[0];
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = sv_cmp(word, sv_from_cstr(kCssColors[mid].name));
        if (c == 0) return kCssColors[mid].hex;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

/**
 * @brief Converts a single hex digit character to its numeric value.
 * @param c The hex digit character ('0'-'9', 'a'-'f', or 'A'-'F'); behavior is undefined for any other character.
 * @return The digit's value from 0 to 15.
 */
static int hex_digit_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return 10 + (c - 'a');
}

/**
 * @brief Converts a pair of hex digit characters to the byte value they encode.
 * @param hi The high-nibble hex digit.
 * @param lo The low-nibble hex digit.
 * @return The combined byte value from 0 to 255.
 */
static int hex_pair_val(char hi, char lo) { return hex_digit_val(hi) * 16 + hex_digit_val(lo); }

/**
 * @brief Checks whether `count` characters of `line` starting at `start` are all hex digits.
 * @param line The line of text to check.
 * @param start The starting index of the range to check.
 * @param count The number of characters to check.
 * @return True if every character in the range is a hex digit.
 */
static bool all_hex_digits(StrView line, int start, int count) {
    for (int k = 0; k < count; k++) {
        if (!isxdigit((unsigned char)line.ptr[(size_t)start + (size_t)k])) return false;
    }
    return true;
}

/**
 * @brief Adds a color-swatch decoration spanning a column range of a line.
 * @param e The editor to add the decoration through.
 * @param ns The decoration namespace to add it under.
 * @param row The zero-based row the swatch belongs to.
 * @param col_start The starting column of the swatch span.
 * @param col_end The ending column (exclusive) of the swatch span.
 * @param r The swatch color's red component (0-255).
 * @param g The swatch color's green component (0-255).
 * @param b The swatch color's blue component (0-255).
 */
// The literal drawn on its own colour (Decoration::has_bg_color), over
// every other colouring of the span: the point is the colour itself.
static void add_swatch(EditorState *e, int ns, int row, int col_start, int col_end, int r, int g, int b) {
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    d.col_start = col_start;
    d.col_end = col_end;
    d.has_bg_color = true;
    d.bg_color.r = (unsigned char)r;
    d.bg_color.g = (unsigned char)g;
    d.bg_color.b = (unsigned char)b;
    d.bg_color.a = 255;  // ThemeColor's default member initialiser
    d.priority = 50;
    ed_add_decoration(e, ns, d);
}
// Buffers past this many lines are left uncoloured: the scan runs again
// after every edit (kBuiltinTextTools), and a whole-buffer pass over a
// huge file would be paid on each keystroke.
#define kColorizeMaxLines 20000

// std::stoi of a run of ASCII digits: false where it would have thrown
// std::out_of_range (the value does not fit an int).
static bool stoi_digits(StrView digits, int *out) {
    long long v = 0;
    for (size_t i = 0; i < digits.len; i++) {
        v = v * 10 + (digits.ptr[i] - '0');
        if (v > INT_MAX) return false;
    }
    *out = (int)v;
    return true;
}

void ed_colorize(EditorState *e) {
    int ns = ed_create_namespace(e, SV_LIT("colorizer"));
    ed_clear_namespace(e, ns);
    const int n = line_count(ed_buf(e));
    if (n > kColorizeMaxLines) return;
    bool *covered = NULL;
    size_t covered_cap = 0;
    for (int row = 0; row < n; row++) {
        const StrView line = line_at(ed_buf(e), row);
        const char *s = line.ptr;
        const int len = (int)line.len;
        if ((size_t)len >= covered_cap) {
            free(covered);
            covered_cap = (size_t)len * 2 + 64;
            covered = xmalloc(covered_cap * sizeof *covered);
        }
        memset(covered, 0, (size_t)len * sizeof *covered);
        // The `#` passes only when the line has one.
        const int hash_len = len && memchr(s, '#', (size_t)len) ? len : 0;

        // #RRGGBBAA (8 hex) -- unconditional (first to claim), alpha
        // consumed but unused for the swatch color.
        for (int i = 0; i < hash_len;) {
            if (s[i] == '#' && i + 9 <= len && all_hex_digits(line, i + 1, 8)) {
                add_swatch(e, ns, row, i, i + 9, hex_pair_val(s[i + 1], s[i + 2]), hex_pair_val(s[i + 3], s[i + 4]),
                           hex_pair_val(s[i + 5], s[i + 6]));
                for (int k = i; k < i + 9; k++) covered[k] = true;
                i += 9;
            } else {
                i++;
            }
        }
        // #RRGGBB (6 hex) -- only if not already claimed by the 8-hex
        // pass, but the scan itself still advances past every match
        // found either way (mirrors gmatch's own non-overlapping
        // progression, independent of the covered check).
        for (int i = 0; i < hash_len;) {
            if (s[i] == '#' && i + 7 <= len && all_hex_digits(line, i + 1, 6)) {
                if (!covered[i]) {
                    add_swatch(e, ns, row, i, i + 7, hex_pair_val(s[i + 1], s[i + 2]), hex_pair_val(s[i + 3], s[i + 4]),
                               hex_pair_val(s[i + 5], s[i + 6]));
                    for (int k = i; k < i + 7; k++) covered[k] = true;
                }
                i += 7;
            } else {
                i++;
            }
        }
        // #RGB (3 hex, each digit doubled) -- same claim-check as above,
        // but (matching the original exactly) doesn't itself mark
        // covered afterward.
        for (int i = 0; i < hash_len;) {
            if (s[i] == '#' && i + 4 <= len && all_hex_digits(line, i + 1, 3)) {
                if (!covered[i]) {
                    int r = hex_pair_val(s[i + 1], s[i + 1]);
                    int g = hex_pair_val(s[i + 2], s[i + 2]);
                    int b = hex_pair_val(s[i + 3], s[i + 3]);
                    add_swatch(e, ns, row, i, i + 4, r, g, b);
                }
                i += 4;
            } else {
                i++;
            }
        }
        // rgb(r,g,b)/rgba(r,g,b,...) -- independent of the claim-tracking
        // entirely (no covered check, doesn't mark it either); the swatch
        // deliberately only spans the "rgb"/"rgba" keyword itself (3
        // chars), matching the original's own col_end = s+3, not the
        // whole call. `i` advances to the end of the *whole* matched
        // text (through the 3rd number), mirroring gmatch's real
        // progression, not the narrower decorated span.
        for (int i = 0; i < len;) {
            int p = i;
            bool matched = false;
            if (s[p] == 'r' && p + 3 <= len && memcmp(s + p, "rgb", 3) == 0) {
                p += 3;
                if (p < len && s[p] == 'a') p++;
                if (p < len && s[p] == '(') {
                    p++;
                    while (p < len && isspace((unsigned char)s[p])) p++;
                    int r_start = p;
                    while (p < len && isdigit((unsigned char)s[p])) p++;
                    if (p > r_start) {
                        int r = 0;
                        // TODO(pure-c): std::stoi threw std::out_of_range here for a
                        // number past INT_MAX, abandoning the rest of the scan
                        // (decorations already added stay); made explicit as a return.
                        if (!stoi_digits(sv_make(s + r_start, (size_t)(p - r_start)), &r)) {
                            free(covered);
                            return;
                        }
                        while (p < len && isspace((unsigned char)s[p])) p++;
                        if (p < len && s[p] == ',') {
                            p++;
                            while (p < len && isspace((unsigned char)s[p])) p++;
                            int g_start = p;
                            while (p < len && isdigit((unsigned char)s[p])) p++;
                            if (p > g_start) {
                                int g = 0;
                                if (!stoi_digits(sv_make(s + g_start, (size_t)(p - g_start)), &g)) {
                                    free(covered);
                                    return;
                                }
                                while (p < len && isspace((unsigned char)s[p])) p++;
                                if (p < len && s[p] == ',') {
                                    p++;
                                    while (p < len && isspace((unsigned char)s[p])) p++;
                                    int b_start = p;
                                    while (p < len && isdigit((unsigned char)s[p])) p++;
                                    if (p > b_start) {
                                        int b = 0;
                                        if (!stoi_digits(sv_make(s + b_start, (size_t)(p - b_start)), &b)) {
                                            free(covered);
                                            return;
                                        }
                                        // The whole call, through its `)` when it closes on
                                        // this line (an rgba()'s alpha included).
                                        int close = p;
                                        while (close < len && s[close] != ')' && s[close] != ';') ++close;
                                        add_swatch(e, ns, row, i, close < len && s[close] == ')' ? close + 1 : p, r, g, b);
                                        matched = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (matched) {
                i = p;
            } else {
                i++;
            }
        }
        // CSS/SVG named colors -- every maximal run of letters (word-
        // boundary-anchored, same as gmatch's %f[%a](%a+)%f[%A]), only
        // decorated when it's an exact (case-sensitive) key in
        // kCssColors and not already claimed.
        for (int i = 0; i < len;) {
            if (isalpha((unsigned char)s[i])) {
                int start = i;
                while (i < len && isalpha((unsigned char)s[i])) i++;
                const char *hex = css_color_find(sv_make(s + start, (size_t)(i - start)));
                if (hex && !covered[start]) {
                    add_swatch(e, ns, row, start, i, hex_pair_val(hex[0], hex[1]), hex_pair_val(hex[2], hex[3]),
                               hex_pair_val(hex[4], hex[5]));
                }
            } else {
                i++;
            }
        }
    }
    free(covered);
}

// ---------------------------------------------------------------------------
// URLs
// ---------------------------------------------------------------------------

/**
 * @brief Checks whether a character is valid inside the body of a URL (after "scheme://").
 * @param c The character to test.
 * @return True if `c` is alphanumeric or one of the allowed URL body punctuation characters.
 */
static bool is_url_body_char(unsigned char c) {
    if (isalnum(c)) return true;
    static const char *const kExtra = "-._~:/?#[]@!$&'()*+,;=%";
    return strchr(kExtra, (char)c) != NULL;
}

typedef struct UrlSpan {
    int col_start;
    int col_end;  // exclusive
} UrlSpan;
typedef ARRAY(UrlSpan) UrlSpanList;

// mep.nvim's own MEP_URL_PATTERN
// ("https?://[%w%-%._~:/?#%[%]@!$&'()*+,;=%%]+"): "http" + optional 's'
// + "://" + one-or-more of the body charset above.
/**
 * @brief Finds all http(s):// URLs in a line of text.
 * @param line The line of text to scan.
 * @return The column spans of every URL found, in order of appearance.
 */
static UrlSpanList find_url_spans(StrView line) {
    UrlSpanList spans = {0};
    const int len = (int)line.len;
    const char *s = line.ptr;
    int i = 0;
    while (i < len) {
        if (i + 4 <= len && memcmp(s + i, "http", 4) == 0) {
            int j = i + 4;
            if (j < len && s[j] == 's') j++;
            if (j + 3 <= len && memcmp(s + j, "://", 3) == 0) {
                int body_start = j + 3;
                int k = body_start;
                while (k < len && is_url_body_char((unsigned char)s[k])) k++;
                if (k > body_start) {
                    UrlSpan sp = {i, k};
                    array_push(&spans, sp);
                    i = k;
                    continue;
                }
            }
        }
        i++;
    }
    return spans;
}

Str ed_url_under_cursor(EditorState *e) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    if (row < 0 || row >= line_count(ed_buf(e))) return (Str)STR_INIT;
    const StrView line = line_at(ed_buf(e), row);
    UrlSpanList spans = find_url_spans(line);
    for (size_t i = 0; i < spans.len; i++) {
        const UrlSpan sp = spans.items[i];
        if (col >= sp.col_start && col < sp.col_end) {
            array_free(&spans);
            return str_from(sv_sub(line, (size_t)sp.col_start, (size_t)(sp.col_end - sp.col_start)));
        }
    }
    array_free(&spans);
    return (Str)STR_INIT;
}

StrList ed_list_urls(EditorState *e) {
    StrList urls = STRLIST_INIT;
    const int n = line_count(ed_buf(e));
    for (int row = 0; row < n; row++) {
        const StrView line = line_at(ed_buf(e), row);
        UrlSpanList spans = find_url_spans(line);
        for (size_t i = 0; i < spans.len; i++) {
            strlist_push(&urls, sv_sub(line, (size_t)spans.items[i].col_start,
                                       (size_t)(spans.items[i].col_end - spans.items[i].col_start)));
        }
        array_free(&spans);
    }
    return urls;
}

// ---------------------------------------------------------------------------
// Org headlines and links
// ---------------------------------------------------------------------------

// Both of these are thin forwards onto org_doc.c's own pure scans --
// see org_doc.h for why the parsing half lives there (it is testable
// without a GL context; org_doc_test.c covers it) and only the
// editor-state half is here.
int ed_org_headline_level_of(StrView line) { return org_headline_level(line); }

int ed_org_heading_extra_slots_for(StrView line) {
    const int level = ed_org_headline_level_of(line);
    if (level <= 0) return 0;
    const int kCount = ORG_HEADING_STYLE_COUNT;
    return kOrgHeadingStyles[(level < kCount ? level : kCount) - 1].slots - 1;
}

// OrgLinkScan's process_row lambda: its captures.
typedef struct OrgLinkRowCtx {
    EditorState *e;
    int ns;
    int cur_row;
    bool conceal;
    const MepmlComputed *ls;
    StrView link_hl;
} OrgLinkRowCtx;

static void org_link_process_row(const OrgLinkRowCtx *c, int row) {
    EditorState *e = c->e;
    const StrView line = line_at(ed_buf(e), row);
    OrgDocLinkSpanArray found = {0};
    org_scan_link_spans(line, &found);
    if (found.len == 0) {
        org_link_spans_free(&found);
        editor_org_row_map_remove(&ed_buf(e)->org_link_spans, row, org_link_span_row_entry_free);
        return;
    }
    // (The C++ copied each OrgLinkSpanInfo into a Buffer::OrgLinkSpan; in C
    // the scan already yields those.)
    for (size_t i = 0; i < found.len; i++) {
        const OrgDocLinkSpan *sp = &found.items[i];
        Decoration d;
        editor_decoration_init(&d);
        d.row = row;
        d.col_start = sp->col_start;
        d.col_end = sp->col_end;
        d.priority = 10;
        if (c->conceal && sp->bracketed && row != c->cur_row) {
            str_set(&d.virt_text, str_view(&sp->display));
            str_set(&d.virt_text_hl, c->link_hl);
            d.virt_overlay = true;
            d.bold = c->ls->bold;
            d.italic = c->ls->italic;
            d.underline = c->ls->underline;
            d.strikethrough = c->ls->strike;
            ed_add_decoration(e, c->ns, d);
        } else {
            // Not concealed (a bare URL, the cursor's own row, or
            // concealment off): the raw span coloured and underlined
            // in place. The underline is what makes a link look
            // clickable, which it is either way -- OrgFollowLinkAt
            // works off the registry, not off whether the markup
            // happens to be hidden. (Two decorations: one carrying
            // `underline` colours only the line.)
            str_set(&d.hl_group, c->link_hl);
            Decoration u;
            editor_decoration_init(&u);
            editor_decoration_copy(&u, &d);
            ed_add_decoration(e, c->ns, d);
            u.underline = true;
            ed_add_decoration(e, c->ns, u);
        }
    }
    OrgLinkSpanRowEntry *entry = editor_org_row_map_put(&ed_buf(e)->org_link_spans, row, sizeof(OrgLinkSpanRowEntry),
                                                        org_link_span_row_entry_init, NULL);
    org_link_spans_free(&entry->value);
    entry->value = found;
}

static bool int_list_contains(const EdIntList *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

bool ed_org_link_scan(EditorState *e, int ns, EdIntList *only_rows) {
    if (!only_rows) editor_org_link_spans_clear(ed_buf(e));
    if (!filetype_is(str_view(&ed_current_buffer(e)->filename), "org")) return false;
    int cur_row = 0, cur_col = 0;
    ed_get_cursor_for_lua(e, &cur_row, &cur_col);
    // View mode (Buffer::mepml_view, :OrgViewToggle): no row is the
    // cursor's, and concealment is on.
    if (ed_buf(e)->mepml_view) cur_row = -1;
    const bool conceal = e->org_conceal_visible_ || ed_buf(e)->mepml_view;
    // A link looks as the sheet's `link` says (the default: Blue,
    // underlined), like a mepml link.
    static const char *const kLinkChain[] = {"paragraph", "link"};
    const MepmlComputed *ls = sheet_style(e, kLinkChain, 2, SV_LIT("org"));
    Str link_hl = ls->has_color ? DocStyleHl(&ls->color) : str_from_cstr("Blue");
    const int n = line_count(ed_buf(e));
    // `#+begin_.../#+end_...` interiors are literal text -- example
    // blocks in this repo's own help/*.org document `[[file:...]]` syntax
    // by writing it out, and concealing those would hide the very thing
    // the example is showing. Same skip ed_org_highlight_emphasis
    // makes, for the same reason.
    const OrgLinkRowCtx ctx = {e, ns, cur_row, conceal, ls, str_view(&link_hl)};
    BufferCore *buf = ed_buf(e);
    if (only_rows) {
        const OrgRowScanState *st = &e->org_row_scan_;
        bool stale = !st->links_valid || st->buffer_id != ed_current_buffer_id(e);
        if (!stale) {
            BufferContentKey key = ed_content_key_of(e, buf);
            stale = !buffer_content_key_equal(&st->key, &key);
            buffer_content_key_free(&key);
        }
        if (stale || st->links.len != (size_t)n) {
            str_free(&link_hl);
            return false;
        }
        EdIntList rows = {0};
        for (size_t i = 0; i < only_rows->len; i++) {
            const int r = only_rows->items[i];
            if (r >= 0 && r < n) array_push(&rows, r);
        }
        DecorationList *have = editor_decorations_get(&buf->decorations, ns);
        size_t kept = 0;
        for (size_t i = 0; i < have->len; i++) {
            if (int_list_contains(&rows, have->items[i].row)) {
                editor_decoration_free(&have->items[i]);
            } else {
                have->items[kept++] = have->items[i];
            }
        }
        have->len = kept;
        for (size_t i = 0; i < rows.len; i++)
            if (st->links.items[(size_t)rows.items[i]] == 0) org_link_process_row(&ctx, rows.items[i]);
        e->doc_conceal_namespaces_[1] = ns;
        ed_doc_conceal_runs_rebuild_rows(e, &rows);
        array_free(&rows);
        str_free(&link_hl);
        return true;
    }
    EdByteList state = {0};
    array_resize(&state, (size_t)n);
    bool in_block = false;
    for (int row = 0; row < n; row++) {
        const StrView line = line_at(ed_buf(e), row);
        if (in_block) {
            if (edh_matches_org_block_marker(line, "end_")) in_block = false;
            state.items[row] = 1;
            continue;
        }
        if (edh_matches_org_block_marker(line, "begin_")) {
            in_block = true;
            state.items[row] = 1;
            continue;
        }
        org_link_process_row(&ctx, row);
    }
    bool rekey = e->org_row_scan_.buffer_id != ed_current_buffer_id(e);
    if (!rekey) {
        BufferContentKey key = ed_content_key_of(e, buf);
        rekey = !buffer_content_key_equal(&e->org_row_scan_.key, &key);
        buffer_content_key_free(&key);
    }
    if (rekey) {
        e->org_row_scan_.emphasis_valid = false;
        e->org_row_scan_.buffer_id = ed_current_buffer_id(e);
        BufferContentKey key = ed_content_key_of(e, buf);
        buffer_content_key_free(&e->org_row_scan_.key);
        e->org_row_scan_.key = key;
    }
    array_free(&e->org_row_scan_.links);
    e->org_row_scan_.links = state;
    e->org_row_scan_.links_valid = true;
    e->doc_conceal_namespaces_[1] = ns;
    ed_doc_conceal_runs_rebuild(e);
    str_free(&link_hl);
    return true;
}

bool ed_org_follow_link_target_on(EditorState *e, int row, StrView target) {
    const OrgLinkSpanList *spans = ed_org_link_spans_for_row(e, ed_current_buffer_id(e), row);
    if (!spans) return false;
    for (size_t i = 0; i < spans->len; i++) {
        if (sv_eq(str_view(&spans->items[i].target), target)) return ed_org_follow_link_at(e, row, spans->items[i].col_start);
    }
    return false;
}

const OrgLinkSpanList *ed_org_link_spans_for_row(EditorState *e, int buffer_id, int row) {
    if (!buffer_id_valid(e, buffer_id)) return NULL;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    const OrgDocLinkSpanArray *spans = editor_org_link_spans_at(buf, row);
    if (spans == NULL || spans->len == 0) return NULL;
    return spans;
}

bool ed_org_follow_link_at(EditorState *e, int row, int col) {
    const OrgLinkSpanList *spans = ed_org_link_spans_for_row(e, ed_current_buffer_id(e), row);
    // mepml fills the same registry (ed_mepml_scan) but its links are
    // plain url/path targets, followed by kBuiltinMepml's own dispatcher.
    if (spans && ed_is_mepml_buffer(e)) {
        for (size_t i = 0; i < spans->len; i++) {
            const OrgDocLinkSpan *sp = &spans->items[i];
            if (col < sp->col_start || col >= sp->col_end) continue;
            ed_set_cursor_for_lua(e, row, sp->col_start);
            ed_run_command(e, SV_LIT("MepmlLinkFollow"));
            return true;
        }
        return false;
    }
    if (!spans) return false;
    for (size_t i = 0; i < spans->len; i++) {
        const OrgDocLinkSpan *sp = &spans->items[i];
        if (col < sp->col_start || col >= sp->col_end) continue;
        // Move the cursor onto the link and hand off to the one dispatcher
        // that already knows every target form -- http/mailto, `file:`
        // with its `::line`/`::*heading` suffixes, `id:`, `#custom_id`, a
        // bare `*Heading`, and citations (kBuiltinOrgLinks'
        // mep.org_link_follow). Re-implementing that dispatch here to
        // avoid the round trip would mean two copies of it that have to
        // stay in agreement, for a path that runs once per click.
        ed_set_cursor_for_lua(e, row, sp->col_start);
        ed_run_command(e, SV_LIT("MepOrgLinkFollow"));
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Org tables: grids
// ---------------------------------------------------------------------------

const OrgTableGridList *ed_org_tables(EditorState *e, int buffer_id) {
    static const OrgTableGridList kNone = {0};
    if (!buffer_id_valid(e, buffer_id)) return &kNone;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    BufferContentKey key = ed_content_key_of(e, buf);
    if (sv_eq_cstr(str_view(&key.filetype), "mepml")) {
        buffer_content_key_free(&key);
        OrgTableGridList **it = intmap_get(&e->mepml_table_grids_, (uint64_t)buffer_id);
        return it ? *it : &kNone;
    }
    if (!sv_eq_cstr(str_view(&key.filetype), "org") && !IsMarkdownFiletype(str_view(&key.filetype))) {
        buffer_content_key_free(&key);
        return &kNone;
    }
    // The wrapped rows' rendered lines are what grids are measured against.
    size_t wrap = intmap_len(&buf->org_table_wrap_rows);
    for (size_t i = 0; i < intmap_len(&buf->org_table_wrap_rows); i++) {
        const OrgTableWrapRowEntry *w = intmap_value_at(&buf->org_table_wrap_rows, i);
        wrap = wrap * 1000003u + (size_t)w->row;
        wrap = wrap * 1000003u + w->value.lines.len;
        if (w->value.lines.len > 0)
            wrap ^= (size_t)editor_org_table_wrap_hash(str_view(&w->value.lines.items[0].text)) + (size_t)0x9e3779b97f4a7c15ull +
                    (wrap << 6);
    }
    bool added = false;
    OrgTablesCache **slot = intmap_put(&e->org_tables_cache_, (uint64_t)buffer_id, &added);
    if (added) {
        *slot = malloc(sizeof **slot);
        org_tables_cache_init(*slot);
    }
    OrgTablesCache *c = *slot;
    if (buffer_content_key_equal(&c->key, &key) && c->wrap_signature == wrap) {
        buffer_content_key_free(&key);
        return &c->tables;
    }
    org_table_grid_list_copy(&c->tables, ed_scan_org_tables(e, buffer_id));
    buffer_content_key_free(&c->key);
    c->key = key;
    c->wrap_signature = wrap;
    return &c->tables;
}

// ScanOrgTables' lambdas: their captures.
typedef struct OrgTableScanCtx {
    const BufferCore *buf;
    int n;
    bool md;
    bool any_wrapped;
} OrgTableScanCtx;

/**
 * @brief Reports whether a line is an org table row (a `|` after optional leading whitespace).
 * @param r The row to test.
 * @return True if the row is part of a table.
 */
static bool scan_is_table_row(const OrgTableScanCtx *c, int r) {
    if (!(r >= 0 && r < c->n)) return false;
    EdhOrgTableRow pr = edh_parse_org_table_row_impl(line_at(c->buf, r));
    const bool is_row = pr.is_row;
    edh_org_table_row_free(&pr);
    return is_row;
}

// A Markdown (GFM) table's delimiter row: `| --- | :---: |`, every
// cell dashes with optional colons. Org's own `|---+---|` is read by
// ParseOrgTableRowImpl; a `|` then a blank then dashes is only a
// separator here.
static bool scan_is_md_sep_row(const OrgTableScanCtx *c, int r) {
    if (!c->md || r < 0 || r >= c->n) return false;
    const StrView line = line_at(c->buf, r);
    size_t first = 0;  // line.find_first_not_of(" \t")
    while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) first++;
    if (first >= line.len || line.ptr[first] != '|') return false;
    bool dashes = false;
    for (size_t k = first + 1; k < line.len; ++k) {
        const char ch = line.ptr[k];
        if (ch == '-') dashes = true;
        else if (ch != '|' && ch != ':' && ch != ' ' && ch != '\t') return false;
    }
    return dashes;
}

static bool scan_is_sep_row(const OrgTableScanCtx *c, StrView line, int r) {
    EdhOrgTableRow pr = edh_parse_org_table_row_impl(line);
    const bool sep = pr.is_sep;
    edh_org_table_row_free(&pr);
    return sep || scan_is_md_sep_row(c, r);
}

// What a row actually *draws* as, which is what the grid has to be
// measured against: a row belonging to a table rendered wrapped
// (Buffer::org_table_wrap_rows) draws the layout's own lines, not its
// raw text, and those lines have different pipe columns. Every line
// of one such row carries its `|` at identical columns by
// construction, so the first stands in for all of them.
/**
 * @brief Returns the line whose pipe columns a row's grid geometry should be measured from.
 * @param r The row to resolve.
 * @return The row's rendered first line when it is drawn wrapped, else its raw text.
 */
static StrView scan_rendered_line(const OrgTableScanCtx *c, int r) {
    const OrgTableWrapRowEntry *it = editor_org_row_map_get(&c->buf->org_table_wrap_rows, r);
    if (it && it->value.lines.len > 0) return str_view(&it->value.lines.items[0].text);
    return line_at(c->buf, r);
}

/**
 * @brief Reports whether a row of this table draws its stored text inside an otherwise-wrapped table.
 * @param r The row to test.
 * @return True when the table renders wrapped but this row stepped aside.
 */
static bool scan_is_raw_row(const OrgTableScanCtx *c, int r) {
    if (!c->any_wrapped) return false;
    const OrgTableWrapRowEntry *it = editor_org_row_map_get(&c->buf->org_table_wrap_rows, r);
    return it == NULL || it->value.lines.len == 0;
}

typedef ARRAY(bool) BoolList;

const OrgTableGridList *ed_scan_org_tables(EditorState *e, int buffer_id) {
    org_table_grid_list_free(&e->org_tables_);
    if (!buffer_id_valid(e, buffer_id)) return &e->org_tables_;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    const StrView fname = str_view(&buf->filename);
    if (filetype_is(fname, "mepml")) {
        OrgTableGridList **it = intmap_get(&e->mepml_table_grids_, (uint64_t)buffer_id);
        if (it) org_table_grid_list_copy(&e->org_tables_, *it);
        return &e->org_tables_;
    }
    Str ft = LspFiletype(fname);
    const bool md = IsMarkdownFiletype(str_view(&ft));
    str_free(&ft);
    if (!filetype_is(fname, "org") && !md) return &e->org_tables_;
    const int n = line_count(buf);
    OrgTableScanCtx ctx = {buf, n, md, false};
    // A `|`-heavy line inside a `#+begin_src`/`#+begin_example` block is
    // code or sample text, not a table -- drawing a grid over an ASCII
    // diagram or a shell pipeline would be worse than drawing nothing.
    bool in_block = false;
    Str fence = STR_INIT;
    for (int row = 0; row < n; row++) {
        const StrView block_line = line_at(buf, row);
        if (md) {
            // (A Markdown fence's interior is code, the same way.)
            if (fence.len > 0) {
                if (MdFenceCloseLine(block_line, str_view(&fence))) str_clear(&fence);
                continue;
            }
            Str info = STR_INIT;
            const bool open = MdFenceOpenLine(block_line, &fence, &info);
            str_free(&info);
            if (open) continue;
        } else {
            if (in_block) {
                if (edh_matches_org_block_marker(block_line, "end_")) in_block = false;
                continue;
            }
            if (edh_matches_org_block_marker(block_line, "begin_")) {
                in_block = true;
                continue;
            }
        }
        if (!scan_is_table_row(&ctx, row)) continue;
        int end = row;
        while (scan_is_table_row(&ctx, end + 1)) end++;
        // A Markdown table is one only with its delimiter row under the header.
        if (md && !scan_is_md_sep_row(&ctx, row + 1)) {
            row = end;
            continue;
        }
        OrgTableGrid g;
        org_table_grid_init(&g);
        g.start_row = row;
        g.end_row = end;
        // A table rendered wrapped steps one row aside for the cursor
        // (ed_org_table_wrap_scan), and that row draws its *stored*
        // columns -- pipes at entirely different places from the wrapped
        // rows around it. Measuring the grid against it would collapse
        // the pipe-column intersection below and cost the whole table its
        // rules, so it is left out of the geometry and recorded as a row
        // the renderer decorates nothing on: showing its raw text is the
        // point of the step-aside.
        ctx.any_wrapped = false;
        for (int r = row; r <= end; r++) {
            const OrgTableWrapRowEntry *it = editor_org_row_map_get(&buf->org_table_wrap_rows, r);
            if (it && it->value.lines.len > 0) {
                ctx.any_wrapped = true;
                break;
            }
        }
        // Every column that carries a `|` on *every* body row is a column
        // rule. An intersection rather than any one row's own pipes, so a
        // table whose rows aren't aligned to each other (one still being
        // typed, say) simply draws fewer rules instead of drawing them
        // through the middle of cell text.
        BoolList common = {0};
        bool first_body = true;
        BoolList here = {0};
        for (int r = row; r <= end; r++) {
            const StrView line = scan_rendered_line(&ctx, r);
            const bool raw = scan_is_raw_row(&ctx, r);
            if (raw) array_push(&g.raw_rows, r);
            if (scan_is_sep_row(&ctx, line, r)) {
                // Recorded even when it is the stepped-aside row, so the
                // header block below is still found: the renderer skips
                // every raw row's decoration anyway, so this can't put a
                // drawn rule over the dashes the step-aside is showing.
                array_push(&g.sep_rows, r);
                continue;
            }
            if (raw) continue;
            if (g.header_end_row < 0 && g.sep_rows.len > 0) {
                // Body rows have started, so the header block ended at the
                // row above the first rule.
                g.header_end_row = g.sep_rows.items[0] - 1;
            }
            // Indexed by *display column* (one per codepoint), not byte
            // offset: the rules this feeds are drawn at rc * g_char_width
            // (DrawBufferPane), and a row carrying any multi-byte
            // character -- the readme's own "…" cell -- would otherwise
            // report its `|` two columns right of where it is drawn, so
            // the intersection below would drop every rule past it.
            array_clear(&here);
            int first_bar = -1, last_bar = -1;
            for (size_t c = 0; c < line.len; c += (size_t)editor_insert_utf8_width((unsigned char)line.ptr[c])) {
                if (line.ptr[c] == '|') {
                    if (first_bar < 0) first_bar = (int)here.len;
                    last_bar = (int)here.len;
                    array_push(&here, true);
                } else {
                    array_push(&here, false);
                }
            }
            if (first_body) {
                array_clear(&common);
                for (size_t c = 0; c < here.len; c++) array_push(&common, here.items[c]);
                first_body = false;
                g.indent = first_bar;
                g.width = last_bar - first_bar + 1;
            } else {
                for (size_t c = 0; c < common.len; c++) {
                    if (c >= here.len || !here.items[c]) common.items[c] = false;
                }
            }
        }
        array_free(&here);
        // A table with a rule but nothing after it is all header; one with
        // no rule at all has no header block to tint.
        if (g.header_end_row < 0 && g.sep_rows.len > 0 && g.sep_rows.items[0] > row) {
            g.header_end_row = g.sep_rows.items[0] - 1;
        }
        for (size_t c = 0; c < common.len; c++) {
            if (common.items[c]) array_push(&g.rule_cols, (int)c);
        }
        array_free(&common);
        // Its colours are the sheet's `table` (as a mepml table's are).
        ed_doc_table_look(e, &g, md ? SV_LIT("md") : SV_LIT("org"));
        if (g.rule_cols.len > 0) array_push(&e->org_tables_, g);
        else org_table_grid_free(&g);
        row = end;
    }
    str_free(&fence);
    return &e->org_tables_;
}

// ---------------------------------------------------------------------------
// Org tables: alignment
// ---------------------------------------------------------------------------

static bool row_is_table_row(StrView line) {
    EdhOrgTableRow pr = edh_parse_org_table_row_impl(line);
    const bool is_row = pr.is_row;
    edh_org_table_row_free(&pr);
    return is_row;
}

typedef struct AlignRow {
    int first;
    EdhOrgTableRow second;
} AlignRow;
typedef ARRAY(AlignRow) AlignRowList;

bool ed_org_table_align_at(EditorState *e, int row) {
    const int n = line_count(ed_buf(e));
    if (row < 0 || row >= n || !row_is_table_row(line_at(ed_buf(e), row))) return false;
    int top = row;
    while (top > 0 && row_is_table_row(line_at(ed_buf(e), top - 1))) top--;
    int bot = row;
    while (bot + 1 < n && row_is_table_row(line_at(ed_buf(e), bot + 1))) bot++;

    EdIntList widths = {0};
    AlignRowList rows = {0};
    for (int i = top; i <= bot; i++) {
        EdhOrgTableRow r = edh_parse_org_table_row_impl(line_at(ed_buf(e), i));
        if (!r.is_sep) {
            for (size_t ci = 0; ci < r.cells.len; ci++) {
                if (ci >= widths.len) array_push(&widths, 0);
                const int w = edh_org_table_cell_width(str_view(&r.cells.items[ci]));
                if (w > widths.items[ci]) widths.items[ci] = w;
            }
        }
        AlignRow entry = {i, r};
        array_push(&rows, entry);
    }
    bool changed = false;
    Str line = STR_INIT;
    for (size_t k = 0; k < rows.len; k++) {
        const int i = rows.items[k].first;
        const EdhOrgTableRow *r = &rows.items[k].second;
        str_set(&line, SV_LIT("|"));
        if (r->is_sep) {
            for (size_t wi = 0; wi < widths.len; wi++) {
                if (wi > 0) str_push(&line, '+');
                for (int q = 0; q < widths.items[wi] + 2; q++) str_push(&line, '-');
            }
        } else {
            for (size_t ci = 0; ci < widths.len; ci++) {
                if (ci > 0) str_push(&line, '|');
                const StrView cell = ci < r->cells.len ? str_view(&r->cells.items[ci]) : SV_LIT("");
                str_push(&line, ' ');
                str_append(&line, cell);
                for (int q = 0; q < widths.items[ci] - edh_org_table_cell_width(cell); q++) str_push(&line, ' ');
                str_push(&line, ' ');
            }
        }
        str_push(&line, '|');
        // Only touch rows that actually change: an already-aligned table
        // must not mark the buffer modified every time the cursor leaves
        // it (the auto-align hook, kBuiltinOrgLinks, runs on every such
        // move).
        if (!sv_eq(line_at(ed_buf(e), i), str_view(&line))) {
            ed_set_line_for_lua(e, i, str_view(&line));
            changed = true;
        }
    }
    str_free(&line);
    for (size_t k = 0; k < rows.len; k++) edh_org_table_row_free(&rows.items[k].second);
    array_free(&rows);
    array_free(&widths);
    return changed;
}

/**
 * @brief Reports whether a row index names a table row in the current buffer.
 * @param r The 0-based row to test.
 * @return True if `r` is in range and is an org table row.
 */
static bool auto_align_is_table_row(EditorState *e, int n, int r) {
    return r >= 0 && r < n && row_is_table_row(line_at(ed_buf(e), r));
}

void ed_org_table_auto_align(EditorState *e) {
    const int buffer_id = ed_current_buffer_id(e);
    if (buffer_id != e->org_table_last_buffer_) {
        e->org_table_last_buffer_ = buffer_id;
        e->org_table_last_row_ = -1;
    }
    if (!filetype_is(str_view(&ed_current_buffer(e)->filename), "org")) {
        e->org_table_last_row_ = -1;
        return;
    }
    int row = 0, col = 0;
    ed_get_cursor_for_lua(e, &row, &col);
    const int n = line_count(ed_buf(e));
    const int prev = e->org_table_last_row_;
    e->org_table_last_row_ = row;
    const bool now_in_table = auto_align_is_table_row(e, n, row);
    // Entering a table: remember how many edits the buffer had made by
    // then. Realigning is a *write*, so it has to be earned -- without
    // this, merely scrolling the cursor through a ragged table in a file
    // you only opened to read would silently mark it modified.
    if (now_in_table && !auto_align_is_table_row(e, n, prev)) {
        e->org_table_entry_undo_depth_ = (int)editor_buffer_undo_depth(ed_buf(e));
        return;
    }
    if (prev < 0 || prev == row || !auto_align_is_table_row(e, n, prev)) return;
    // Still inside the same table (moved between its own rows): nothing to
    // do yet, the alignment is only settled once the cursor is out of it.
    if (now_in_table) {
        const int step = prev < row ? 1 : -1;
        bool same_table = true;
        for (int r = prev; r != row; r += step) {
            if (!auto_align_is_table_row(e, n, r)) {
                same_table = false;
                break;
            }
        }
        if (same_table) return;
        // Stepped straight from one table into another: the one just left
        // gets aligned, and the one just entered starts its own watch.
        e->org_table_entry_undo_depth_ = (int)editor_buffer_undo_depth(ed_buf(e));
    }
    if ((int)editor_buffer_undo_depth(ed_buf(e)) == e->org_table_entry_undo_depth_) return;  // read-only visit
    ed_org_table_align_at(e, prev);
}

// ---------------------------------------------------------------------------
// Org toggles
// ---------------------------------------------------------------------------

bool ed_toggle_org_conceal(EditorState *e) {
    e->org_conceal_visible_ = !e->org_conceal_visible_;
    // A table's layout is planned from its cells as *drawn*
    // (OrgTableWrapScan), so concealment decides both how wide a cell
    // holding a link is and, for a table that fits, whether the layout
    // is drawn at all. The plan has to be thrown away with the toggle
    // rather than waiting for a cursor move to invalidate it. A no-op
    // unless this is an org buffer with table layout on; the scan
    // checks both.
    ed_org_table_wrap_scan(e, true);
    return e->org_conceal_visible_;
}

// <leader>otr. Per pane, so this flips the *active* pane's own flag --
// every other Toggle* around it writes an editor-wide field.
bool ed_toggle_org_plain_pane(EditorState *e) {
    Pane *pane = ed_cur_pane(e);
    pane->org_plain = !pane->org_plain;
    return pane->org_plain;
}

bool ed_org_plain_active_pane(EditorState *e) { return ed_cur_pane_2(e)->org_plain; }

bool ed_pane_org_plain(EditorState *e, const Pane *pane) { return editor_pane_org_plain(e, pane); }

bool ed_toggle_org_table_wrap(EditorState *e) {
    e->org_table_wrap_visible_ = !e->org_table_wrap_visible_;
    // The registry is the only thing standing in for a wrapped table's
    // raw text, so turning the toggle off has to drop it here rather
    // than waiting for the next frame's scan -- same reason
    // ToggleOrgLatex clears org_latex_rows.
    if (!e->org_table_wrap_visible_) editor_org_table_wrap_rows_clear(ed_buf(e));
    else ed_org_table_wrap_scan(e, true);
    // A mepml buffer's tables are laid out by its scan, which runs again.
    editor_mepml_scan_states_invalidate(e);
    return e->org_table_wrap_visible_;
}

// ---------------------------------------------------------------------------
// Org tables: the wrapped layout
// ---------------------------------------------------------------------------

// The bytes that stand in a laid-out org row's text for its formulas'
// renders (ed_org_table_wrap_scan), one per formula on the row, in
// order: control characters no cell holds, none of them whitespace to a
// trim or a wrap. A row with more formulas than this lays the rest out
// as their source.
static const char kOrgTableMathIds[] =
    "\x01\x02\x03\x04\x05\x06\x07\x08\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f";

typedef ARRAY(const OrgLatexInlineSpan *) MathSpanPtrList;

/**
 * @brief Turns a laid-out row's formula placeholders into the runs its renders are drawn by, blanking them.
 * @param entry The row's layout; its lines are edited in place and its runs appended to.
 * @param maths The row's formulas, indexed as their placeholders are in kOrgTableMathIds.
 *
 * A placeholder the wrap had to split (a render wider than its whole
 * column) is drawn on the first of its pieces, squeezed to it.
 */
static void org_table_math_runs(OrgTableWrapRow *entry, const MathSpanPtrList *maths) {
    if (maths->len == 0) return;
    bool *placed = calloc(maths->len, sizeof *placed);
    for (size_t li = 0; li < entry->lines.len; ++li) {
        Str *t = &entry->lines.items[li].text;
        for (size_t i = 0; i < t->len;) {
            const char *id = t->ptr[i] != '\0' ? strchr(kOrgTableMathIds, t->ptr[i]) : NULL;
            if (id == NULL) {
                ++i;
                continue;
            }
            const size_t k = (size_t)(id - kOrgTableMathIds);
            const char c = t->ptr[i];
            size_t j = i;
            while (j < t->len && t->ptr[j] == c) t->ptr[j++] = ' ';
            if (k < maths->len && !placed[k]) {
                placed[k] = true;
                const OrgLatexInlineSpan *sp = maths->items[k];
                OrgDocTableWrapRun run;
                org_table_wrap_run_init(&run);
                run.src_start = sp->col_start;
                run.src_end = sp->col_end;
                run.line = (int)li;
                run.col_start = (int)i;
                run.col_end = (int)j;
                run.verbatim = false;
                str_set(&run.math, str_view(&sp->path));
                run.math_height = sp->height;
                run.math_baseline = sp->baseline;
                array_push(&entry->runs, run);
            }
            i = j;
        }
    }
    free(placed);
}

/** @brief One inline-maths span's part of OrgTableMathSignature (summed, so order does not matter). */
static size_t org_table_math_span_hash(int row, const OrgLatexInlineSpan *sp) {
    size_t h = (size_t)row * (size_t)0x9e3779b97f4a7c15ull;
    const int vs[] = {sp->col_start, sp->col_end, sp->width, sp->height, sp->path.len == 0 ? 0 : 1};
    for (size_t i = 0; i < sizeof vs / sizeof vs[0]; i++) h = (h ^ (size_t)vs[i]) * (size_t)0x100000001b3ull;
    return h;
}

size_t ed_org_table_math_signature(EditorState *e) {
    const BufferCore *buf = ed_buf(e);
    size_t sig = (size_t)(e->render_char_width_ * 1000.0);
    for (size_t i = 0; i < intmap_len(&buf->org_latex_inline); i++) {
        const OrgLatexInlineRowEntry *ent = intmap_value_at(&buf->org_latex_inline, i);
        const int row = ent->row;
        if (row < 0 || row >= (int)e->org_table_wrap_math_rows_.len || !e->org_table_wrap_math_rows_.items[row]) continue;
        for (size_t k = 0; k < ent->value.len; k++) sig += org_table_math_span_hash(row, &ent->value.items[k]);
    }
    return sig;
}

bool ed_org_table_wrap_stale(EditorState *e) {
    if (!e->org_table_wrap_math_stale_ || !e->org_table_wrap_visible_ || e->org_table_wrap_buffer_ != ed_current_buffer_id(e))
        return false;
    // A LaTeX scan clears every span and registers them all again, the
    // same ones nearly always: only a change in what the tables were
    // planned around is worth planning them again for.
    if (ed_org_table_math_signature(e) == e->org_table_wrap_math_sig_) {
        e->org_table_wrap_math_stale_ = false;
        return false;
    }
    return true;
}

static int math_span_ptr_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const OrgLatexInlineSpan *a = *(const OrgLatexInlineSpan *const *)pa;
    const OrgLatexInlineSpan *b = *(const OrgLatexInlineSpan *const *)pb;
    return a->col_start < b->col_start ? -1 : b->col_start < a->col_start ? 1 : 0;
}

/**
 * @brief Returns a stored table row's width in display columns, up to its last `|`.
 * @param line The row's stored text.
 * @return The width through the closing `|`, or 0 when the row has none.
 */
static int stored_row_width(StrView line) {
    const size_t last = sv_rfind_char(line, '|');
    return last == SV_NPOS ? 0 : org_table_display_width(sv_sub(line, 0, last + 1));
}

// One emphasis style with the highlight name it views kept alive.
typedef struct OwnedEmphasis {
    Str hl;
    OrgDocCellEmphasisStyle style;
} OwnedEmphasis;

static void owned_emphasis_from(OwnedEmphasis *out, const MepmlComputed *st) {
    out->hl = st->has_color ? DocStyleHl(&st->color) : (Str)STR_INIT;
    out->style.hl = str_view(&out->hl);
    out->style.bold = st->bold;
    out->style.italic = st->italic;
    out->style.underline = st->underline;
    out->style.strike = st->strike;
}

typedef ARRAY(OrgDocTableCells) OrgDocTableCellsList;

void ed_org_table_wrap_scan(EditorState *e, bool force) {
    e->org_table_wrap_math_stale_ = false;
    BufferCore *buf = ed_buf(e);
    if (!e->org_table_wrap_visible_) {
        editor_org_table_wrap_rows_clear(buf);
        return;
    }
    const StrView fname = str_view(&buf->filename);
    Str ft = LspFiletype(fname);
    const bool md_table = IsMarkdownFiletype(str_view(&ft));
    str_free(&ft);
    if (!filetype_is(fname, "org") && !md_table) {
        // (A mepml buffer's are its own scan's: the mepml table layout.)
        if (!filetype_is(fname, "mepml")) editor_org_table_wrap_rows_clear(buf);
        return;
    }
    const int n = line_count(buf);
    const int budget = ed_text_width(e);
    if (budget < 8) {  // nothing sane to lay a table out in
        editor_org_table_wrap_rows_clear(buf);
        return;
    }
    // (In view mode -- Buffer::mepml_view -- no row steps aside for the cursor.)
    const int cursor_row = buf->mepml_view ? -1 : ed_cur_pane(e)->cursor.row;
    // The rows a Visual selection covers, which step the wrapping aside
    // the same way the cursor's own row does (see the insert loop below
    // for why).
    int sel_lo = -1, sel_hi = -1;
    if (ed_has_visual_selection(e)) {
        if (ed_current_mode(e) == EDITOR_MODE_VISUAL_BLOCK) {
            int left = 0, right = 0;
            ed_visual_block_range(e, &sel_lo, &sel_hi, &left, &right);
        } else {
            CursorPos sel_start = {0}, sel_end = {0};
            ed_visual_range(e, &sel_start, &sel_end);
            sel_lo = sel_start.row;
            sel_hi = sel_end.row;
        }
    }
    // Nothing but a cursor move since the last plan, and one that neither
    // entered nor left a table row: what is already in
    // Buffer::org_table_wrap_rows is still exactly right (see the
    // org_table_wrap_cursor_row_ group's own comment). Only the cursor's
    // own row steps aside, so a move *within* a table does change the
    // layout and has to re-plan -- but a move anywhere outside one leaves
    // this at -1 and re-plans nothing, which is what the early-out is
    // there for.
    const int cursor_in_table =
        (cursor_row >= 0 && cursor_row < n && row_is_table_row(line_at(buf, cursor_row))) ? cursor_row : -1;
    if (!force && e->org_table_wrap_buffer_ == ed_current_buffer_id(e) && e->org_table_wrap_cursor_row_ == cursor_in_table &&
        e->org_table_wrap_sel_lo_ == sel_lo && e->org_table_wrap_sel_hi_ == sel_hi) {
        return;
    }
    e->org_table_wrap_buffer_ = ed_current_buffer_id(e);
    e->org_table_wrap_cursor_row_ = cursor_in_table;
    e->org_table_wrap_sel_lo_ = sel_lo;
    e->org_table_wrap_sel_hi_ = sel_hi;
    editor_org_table_wrap_rows_clear(buf);
    array_clear(&e->org_table_wrap_math_rows_);
    array_resize(&e->org_table_wrap_math_rows_, (size_t)n);

    static const char *const kEmphasisElements[] = {"bold", "italic", "underline", "strike", "mono", "verbatim"};
    static const char *const kMdElements[] = {"bold",      "italic",    "underline", "strike", "mono",  "verbatim", "link",
                                              "superscript", "subscript", "highlight", "insert", "delete", "small",    "big"};
    enum { kMdElementCount = (int)(sizeof kMdElements / sizeof kMdElements[0]) };

    // A `|`-heavy line inside a `#+begin_src`/`#+begin_example` block is
    // code or sample text, not a table -- the same exclusion (and the
    // same reason) as ed_org_tables.
    bool in_block = false;
    for (int row = 0; row < n; row++) {
        const StrView block_line = line_at(buf, row);
        if (in_block) {
            if (edh_matches_org_block_marker(block_line, "end_")) in_block = false;
            continue;
        }
        if (edh_matches_org_block_marker(block_line, "begin_")) {
            in_block = true;
            continue;
        }
        if (!row_is_table_row(block_line)) continue;
        int end = row;
        while (end + 1 < n && row_is_table_row(line_at(buf, end + 1))) end++;
        for (int r = row; r <= end; r++) e->org_table_wrap_math_rows_.items[r] = 1;
        OrgDocTableCellsList parsed = {0};
        array_reserve(&parsed, (size_t)(end - row + 1));
        // Each row's inline maths, by placeholder (kMathIds): what stands
        // in the row's text for the columns its render draws across.
        const size_t nrows = (size_t)(end - row + 1);
        MathSpanPtrList *row_maths = calloc(nrows, sizeof *row_maths);
        int indent = 0;
        bool have_indent = false;
        for (int r = row; r <= end; r++) {
            const StrView line = line_at(buf, r);
            MathSpanPtrList *maths = &row_maths[r - row];
            // A formula is planned at its render's width, not its TeX's,
            // exactly as a link is planned at its description's: `$\mathbf{w}_h$`
            // draws in three columns, and budgeting fourteen for it wraps a
            // table that fits. Its source is swapped for a run of one
            // placeholder byte per drawn column -- one word, so the wrap
            // keeps it together -- and the layout's runs put the render
            // where that run lands (below).
            Str math_line = STR_INIT;
            if (!md_table && ed_org_latex_visible(e)) {
                const OrgLatexInlineRowEntry *it = editor_org_row_map_get(&buf->org_latex_inline, r);
                if (it) {
                    MathSpanPtrList spans = {0};
                    for (size_t k = 0; k < it->value.len; k++) array_push(&spans, &it->value.items[k]);
                    sort_like_std(spans.items, spans.len, sizeof *spans.items, math_span_ptr_cmp, NULL);
                    int pos = 0;
                    for (size_t k = 0; k < spans.len; k++) {
                        const OrgLatexInlineSpan *sp = spans.items[k];
                        if (maths->len >= sizeof kOrgTableMathIds - 1) break;
                        if (sp->path.len == 0 || sp->col_start < pos || sp->col_end > (int)line.len || sp->col_end <= sp->col_start)
                            continue;
                        const StrView src = sv_sub(line, (size_t)sp->col_start, (size_t)(sp->col_end - sp->col_start));
                        // Spans from before an edit, until the LaTeX scan
                        // catches up, and a formula holding a `|` -- which
                        // splits the cell in org as in every grid here --
                        // keep their source.
                        if ((src.ptr[0] != '$' && src.ptr[0] != '\\') || sv_find_char(src, '|', 0) != SV_NPOS) continue;
                        const int cols = ed_latex_inline_draw_cols(e, str_view(&sp->path));
                        if (cols <= 0) continue;
                        if (math_line.len == 0) str_set(&math_line, line);
                        const size_t at = (size_t)((long)sp->col_start + ((long)math_line.len - (long)line.len));
                        const char id = kOrgTableMathIds[maths->len];
                        str_erase(&math_line, at, src.len);
                        Str ids = STR_INIT;
                        for (int q = 0; q < cols; q++) str_push(&ids, id);
                        str_insert(&math_line, at, str_view(&ids));
                        str_free(&ids);
                        array_push(maths, sp);
                        pos = sp->col_end;
                    }
                    array_free(&spans);
                }
            }
            EdhOrgTableRow pr = edh_parse_org_table_row_impl(math_line.len == 0 ? line : str_view(&math_line));
            OrgDocTableCells cells;
            memset(&cells, 0, sizeof cells);
            cells.is_sep = pr.is_sep;
            // Planned from the cells as *drawn*, not as stored: a
            // `[[file:docs/lua-api.org][Lua API]]` cell is seven columns
            // wide on screen, not fifty, and budgeting the column for
            // the markup wraps tables that fit and splits the URL inside
            // one that doesn't (OrgTableCellDisplayText, org_doc.h).
            // Concealment's own toggle decides which it is, the same
            // switch OrgLinkScan renders the row itself by.
            // ... and so does its emphasis: `~code~` in a cell is drawn as
            // the sheet's `verbatim`, the way OrgHighlightEmphasis draws it
            // on an ordinary row.
            OwnedEmphasis emphasis_owned[6];
            OrgDocCellEmphasisStyle emphasis[6];
            for (int k = 0; k < 6; ++k) {
                const char *const chain[] = {"table", "table-cell", kEmphasisElements[k]};
                owned_emphasis_from(&emphasis_owned[k], sheet_style(e, chain, 3, SV_LIT("org")));
                emphasis[k] = emphasis_owned[k].style;
            }
            // A Markdown cell: its own markup, the same elements.
            OwnedEmphasis md_owned[kMdElementCount];
            StrView md_names[kMdElementCount];
            OrgDocCellEmphasisStyle md_styles[kMdElementCount];
            size_t md_count = 0;
            if (md_table) {
                for (int k = 0; k < kMdElementCount; k++) {
                    const char *const chain[] = {"table", "table-cell", kMdElements[k]};
                    owned_emphasis_from(&md_owned[k], sheet_style(e, chain, 3, SV_LIT("md")));
                    md_names[k] = sv_from_cstr(kMdElements[k]);
                    md_styles[k] = md_owned[k].style;
                    md_count++;
                }
            }
            const bool cell_conceal = e->org_conceal_visible_ || buf->mepml_view;
            array_resize(&cells.links, pr.cells.len);
            // A link in a cell looks as the sheet's `link` says (colour,
            // underline), like one on an ordinary row.
            static const char *const kCellLinkChain[] = {"table", "table-cell", "link"};
            const MepmlComputed *cell_link = sheet_style(e, kCellLinkChain, 3, md_table ? SV_LIT("md") : SV_LIT("org"));
            for (size_t ci = 0; ci < pr.cells.len; ci++) {
                const StrView cell = str_view(&pr.cells.items[ci]);
                Str shown = STR_INIT;
                if (md_table) {
                    shown = edh_md_table_cell_display_text(cell, cell_conceal, &cells.links.items[ci], md_names, md_styles, md_count);
                } else {
                    org_table_cell_display_text(cell, cell_conceal, &cells.links.items[ci], emphasis, &shown);
                }
                strlist_push(&cells.cells, str_view(&shown));
                str_free(&shown);
                if (md_table) continue;  // (its spans carry the sheet's look already)
                OrgDocTableCellLinkArray *links = &cells.links.items[ci];
                for (size_t q = 0; q < links->len; q++) {
                    OrgDocTableCellLink *lk = &links->items[q];
                    if (lk->target.len == 0 || !cell_conceal) continue;
                    if (cell_link->has_color) {
                        Str hl = DocStyleHl(&cell_link->color);
                        str_free(&lk->hl);
                        lk->hl = hl;
                    }
                    lk->bold = cell_link->bold;
                    lk->italic = cell_link->italic;
                    lk->underline = cell_link->underline;
                    lk->strike = cell_link->strike;
                }
            }
            for (int k = 0; k < 6; ++k) str_free(&emphasis_owned[k].hl);
            for (size_t k = 0; k < md_count; ++k) str_free(&md_owned[k].hl);
            edh_org_table_row_free(&pr);
            str_free(&math_line);
            array_push(&parsed, cells);
            if (!have_indent) {
                // In display columns, not bytes -- consistent with the
                // rest of the table geometry (OrgTables' own rule_cols).
                const size_t bar = sv_find_char(line, '|', 0);
                indent = org_table_display_width(sv_sub(line, 0, bar == SV_NPOS ? line.len : bar));
                have_indent = true;
            }
        }
        OrgDocTableWrapPlan plan;
        memset(&plan, 0, sizeof plan);
        org_plan_table_wrap(parsed.items, parsed.len, budget, indent, &plan);
        // Two reasons to draw a table from the layout rather than from
        // its own text.
        //
        // The first is what this scan was written for: it doesn't fit
        // `:set textwidth` and its columns had to be re-budgeted
        // (plan.wrapped).
        //
        // The second is concealment. A table of
        // `[[file:docs/lua-api.org][Lua API]]` cells is padded in the
        // *file* to its markup's width -- which is the right thing for
        // the file, and :MepOrgTableAlign keeps doing it -- and the
        // renderer holds every `|` at the column the raw text puts it
        // (the cell-local conceal collapse, DrawPane), so the link
        // column draws as a short description followed by thirty columns
        // of dead gutter. Laying the table out on its rendered widths
        // closes that gutter. Only when the result is genuinely narrower
        // than what is stored, though: a table already as tight as its
        // layout gains nothing and would only pay the step-aside below,
        // and an unaligned table whose layout comes out *wider* is left
        // alone rather than silently aligned on screen.
        int stored_width = 0;
        for (int r = row; r <= end; r++) {
            const int w = stored_row_width(line_at(buf, r));
            if (w > stored_width) stored_width = w;
        }
        // Every line of the layout is the same width by construction, so
        // the first stands in for all of them.
        const int plan_width = (plan.rows.len == 0 || plan.rows.items[0].len == 0)
                                   ? 0
                                   : org_table_display_width(str_view(&plan.rows.items[0].items[0].text));
        // And a third: inline maths, which the stored row can only draw
        // in the columns its TeX takes -- a render wider than that runs
        // over the next `|` -- where the layout gives it its own.
        bool has_math = false;
        for (size_t k = 0; k < nrows; k++)
            if (row_maths[k].len > 0) {
                has_math = true;
                break;
            }
        if (plan.wrapped || has_math || (plan_width > 0 && plan_width < stored_width)) {
            int cols = 0;
            for (size_t k = 0; k < plan.col_widths.len; k++) cols += plan.col_widths.items[k] + 3;
            const int width = cols + 1;  // the trailing `|`
            for (int r = row; r <= end; r++) {
                // A Visual selection steps a row aside to its stored
                // text: the selection fill is drawn against the stored
                // line's columns, so a covered row has to be showing them.
                if (sel_lo >= 0 && r >= sel_lo && r <= sel_hi) continue;
                const StrView stored = line_at(buf, r);
                if (r == cursor_row) {
                    // The cursor's row shows its markup. Where its stored
                    // text draws exactly as tall as its layout -- a table
                    // only condensed for concealment, one line a row, whose
                    // stored row fits the pane -- it simply steps aside to
                    // that text, which the grid around it doesn't move for.
                    // Otherwise stepping aside would change the row's
                    // height and shift the table, so it stays in the
                    // layout at the table's own widths, its raw cells
                    // wrapped inside them, with a map for the caret.
                    if (!plan.wrapped && stored_row_width(stored) <= budget) continue;
                    OrgTableWrapRow entry;
                    org_table_wrap_row_init(&entry);
                    entry.indent = indent;
                    entry.width = width;
                    const EdIntList widths = {plan.col_widths.items, plan.col_widths.len, plan.col_widths.cap};
                    entry.caret = edh_org_table_cursor_row_layout(stored, &widths, indent, &entry.lines);
                    if (entry.lines.len == 0) {
                        org_table_wrap_row_free(&entry);
                        continue;
                    }
                    editor_org_table_wrap_row_set(buf, r, &entry);
                    org_table_wrap_row_free(&entry);
                    continue;
                }
                OrgTableWrapRow entry;
                org_table_wrap_row_init(&entry);
                const OrgDocTableWrapLineArray *src_lines = &plan.rows.items[r - row];
                for (size_t k = 0; k < src_lines->len; k++) {
                    OrgDocTableWrapLine copy;
                    org_table_wrap_line_copy(&copy, &src_lines->items[k]);
                    array_push(&entry.lines, copy);
                }
                entry.indent = indent;
                entry.width = width;
                if (entry.lines.len == 0) {
                    org_table_wrap_row_free(&entry);
                    continue;
                }
                org_table_math_runs(&entry, &row_maths[r - row]);
                editor_org_table_wrap_row_set(buf, r, &entry);
                org_table_wrap_row_free(&entry);
            }
        }
        org_table_wrap_plan_free(&plan);
        for (size_t k = 0; k < parsed.len; k++) org_table_cells_free(&parsed.items[k]);
        array_free(&parsed);
        for (size_t k = 0; k < nrows; k++) array_free(&row_maths[k]);
        free(row_maths);
        row = end;
    }
    // What this plan was made around (OrgTableWrapStale).
    e->org_table_wrap_math_sig_ = ed_org_table_math_signature(e);
}

// ---------------------------------------------------------------------------
// Buffers: file text, Lua line edits
// ---------------------------------------------------------------------------

bool ed_buffer_has_file_text(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return false;
    // Every pane kind whose Buffer::lines is a placeholder rather than
    // the file's own text -- see this function's doc comment (old C++ editor.h).
    // Notebook panes are deliberately NOT here: a .ipynb buffer really
    // does hold editable text (NotebookSyncFromText), which `:w` writes
    // back, so diffing it is meaningful even though its text is the
    // cell-marker form rather than the raw JSON.
    return !(ed_is_image_buffer(e, buffer_id) || ed_get_image_editor(e, buffer_id) || ed_is_pdf_buffer(e, buffer_id) ||
             ed_is_video_buffer(e, buffer_id) || ed_is_music_buffer(e, buffer_id) || ed_is_youtube_buffer(e, buffer_id) ||
             ed_is_model3_d_buffer(e, buffer_id) || ed_is_cad_buffer(e, buffer_id) || ed_is_cad_sketch_buffer(e, buffer_id) ||
             ed_is_office_buffer(e, buffer_id) || ed_is_sheet_buffer(e, buffer_id) || ed_is_html_buffer(e, buffer_id) ||
             ed_is_terminal_buffer(e, buffer_id) || ed_is_exec_app_buffer(e, buffer_id));
}

// FoldAnchorsFor(buf.folds, *buf.lines.c()): one anchor per fold.
static EdFoldAnchorList fold_anchors_for(const FoldList *folds, const StrList *lines) {
    EdFoldAnchorList out = {0};
    StrView *views = malloc((lines->len ? lines->len : 1) * sizeof *views);
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    array_reserve(&out, folds->len);
    for (size_t i = 0; i < folds->len; i++) {
        FoldAnchorC anchor = fold_anchor_for(views, lines->len, folds->items[i].start_row, folds->items[i].end_row);
        array_push(&out, anchor);
    }
    free(views);
    return out;
}

static void fold_anchor_list_free(EdFoldAnchorList *l) {
    for (size_t i = 0; i < l->len; i++) fold_anchor_free(&l->items[i]);
    array_free(l);
}

// buf.lines.erase(begin + start_row, begin + end_row); buf.lines.insert(begin + start_row, lines...).
static void splice_lines_copy(BufferCore *buf, int start_row, int end_row, const StrList *lines) {
    StrList replacement = STRLIST_INIT;
    for (size_t i = 0; i < lines->len; i++) strlist_push(&replacement, str_view(&lines->items[i]));
    editor_buffer_lines_splice(&buf->lines, (size_t)start_row, (size_t)(end_row - start_row), &replacement);
}

void ed_replace_lines_for_lua(EditorState *e, int start_row, int end_row, const StrList *lines) {
    BufferCore *buf = ed_buf(e);
    start_row = start_row < line_count(buf) ? start_row : line_count(buf);
    if (start_row < 0) start_row = 0;
    end_row = end_row < line_count(buf) ? end_row : line_count(buf);
    if (end_row < start_row) end_row = start_row;
    ed_push_undo(e);
    // Where this buffer's folds are, in the text as it reads right now --
    // four strings per fold, taken before the edit (see ShiftFoldsForReplace).
    EdFoldAnchorList anchors = fold_anchors_for(&buf->folds, &buf->lines);
    splice_lines_copy(buf, start_row, end_row, lines);
    if (buf->lines.len == 0) strlist_push(&buf->lines, SV_LIT(""));
    // Same recovery as ReplaceLinesAt. This is the primitive the whole
    // org-mode command family is built on (logbook entries, property
    // drawers, subtree promote/demote/move, TODO cycling) *and* what
    // :Format rewrites a whole file through, so without it any of those
    // that changes the line count leaves every fold below it offset --
    // and a whole-file replace wiped the fold set outright -- in exactly
    // the files most likely to be folded in the first place.
    ed_shift_folds_for_replace(e, buf, &anchors, start_row, end_row - start_row, (int)lines->len);
    ed_shift_marks_for_line_edit_2(e, buf, start_row, -(end_row - start_row));
    ed_shift_marks_for_line_edit_2(e, buf, start_row, (int)lines->len);
    buf->modified = true;
    ed_clamp_cursor(e);
    fold_anchor_list_free(&anchors);
}

void ed_set_buffer_lines_for_lua(EditorState *e, int buffer_id, const StrList *lines, bool reset_undo) {
    if (!buffer_id_valid(e, buffer_id)) return;
    StrList replacement = STRLIST_INIT;
    for (size_t i = 0; i < lines->len; i++) strlist_push(&replacement, str_view(&lines->items[i]));
    ed_set_buffer_lines_for_lua_2(e, buffer_id, &replacement, reset_undo);
    strlist_free(&replacement);
}

void ed_set_buffer_lines_for_lua_2(EditorState *e, int buffer_id, StrList *lines, bool reset_undo) {
    if (!buffer_id_valid(e, buffer_id)) return;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    // No PushUndo/undo-stack entry -- this is for streaming external
    // process output (Part VI Phase 27's terminal/Run/REPL) into a
    // dedicated buffer that isn't the active pane's, where "undo" has no
    // sensible meaning (there's nothing the user typed to undo).
    //
    // It is also what `buffer.setLines` / mep_buffer_set_lines is, though
    // -- the agent tool whose whole job is "replace this file's contents",
    // and MEP_AGENT_API.md tells agents to edit the human's open files
    // through exactly that rather than writing to disk behind mep's back.
    // Replacing the line vector under a folded buffer and telling the
    // folds nothing left every one of them on its old rows: an agent that
    // rewrote the top of a Python file moved every fold below it off its
    // own function, live, with no reload or restart involved. So a buffer
    // that has folds or marks in it gets the same text-swap recovery a
    // reload does (each fold is re-found by its own text), and one that
    // has neither -- every streaming-output buffer -- pays nothing but a
    // move of the old vector it was going to drop anyway.
    const bool recover = buf->folds.len > 0 || buf->mark_mask != 0 || buf->has_last_jump;
    StrList before = STRLIST_INIT;
    if (recover) {
        before = buf->lines;
        buf->lines = (StrList)STRLIST_INIT;
    }
    if (reset_undo) editor_buffer_undo_reset(buf, false);
    if (!lines->len) strlist_push(lines, (StrView){NULL, 0});
    editor_buffer_lines_splice(&buf->lines, 0, buf->lines.len, lines);
    buf->modified = false;
    if (recover) {
        ed_shift_folds_for_text_swap(e, buf, &before);
        ed_shift_marks_for_text_swap(e, buf, &before);
        ed_normalize_folds_if_stale(buf);
    }
    strlist_free(&before);
}

// --- Participant-addressed editing (COLLAB_CURSORS_PLAN.md) ---------------

void ed_push_undo_for_buffer(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_push_undo_in(e, ed_buffer_at(e, (size_t)buffer_id));
}

CursorPos ed_clamp_position_in_buffer(EditorState *e, int buffer_id, CursorPos pos) {
    CursorPos out = {0, 0};
    if (!buffer_id_valid(e, buffer_id)) return out;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    int row = pos.row < (int)buf->lines.len - 1 ? pos.row : (int)buf->lines.len - 1;
    if (row < 0) row = 0;
    const int len = (int)buf->lines.items[(size_t)row].len;
    int col = pos.col < len ? pos.col : len;
    if (col < 0) col = 0;
    out.row = row;
    out.col = col;
    return out;
}

void ed_set_line_at(EditorState *e, int buffer_id, int row, StrView text) {
    if (!buffer_id_valid(e, buffer_id)) return;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (row < 0 || row >= (int)buf->lines.len) return;
    ed_push_undo_for_buffer(e, buffer_id);
    Str copy = str_from(text);  // (text may view the line it replaces)
    str_free(&buf->lines.items[(size_t)row]);
    buf->lines.items[(size_t)row] = copy;
    buf->modified = true;
}

void ed_replace_lines_at(EditorState *e, int buffer_id, int start_row, int end_row, const StrList *lines) {
    if (!buffer_id_valid(e, buffer_id)) return;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    start_row = start_row < (int)buf->lines.len ? start_row : (int)buf->lines.len;
    if (start_row < 0) start_row = 0;
    end_row = end_row < (int)buf->lines.len ? end_row : (int)buf->lines.len;
    if (end_row < start_row) end_row = start_row;
    ed_push_undo_for_buffer(e, buffer_id);
    EdFoldAnchorList anchors = fold_anchors_for(&buf->folds, &buf->lines);  // before the edit
    splice_lines_copy(buf, start_row, end_row, lines);
    if (buf->lines.len == 0) strlist_push(&buf->lines, SV_LIT(""));
    // The replaced run and the replacement rarely have the same length,
    // and every fold below the difference moves by it; a replacement that
    // covers a fold moves it nowhere the row maths can work out at all,
    // which is why each fold is looked for by its own text first
    // (ShiftFoldsForReplace). Marks keep the two-step arithmetic, in
    // order, for the same reason ExMoveOrCopy does it that way: a mark
    // *between* the two rows moves by the delete alone.
    ed_shift_folds_for_replace(e, buf, &anchors, start_row, end_row - start_row, (int)lines->len);
    ed_shift_marks_for_line_edit_2(e, buf, start_row, -(end_row - start_row));
    ed_shift_marks_for_line_edit_2(e, buf, start_row, (int)lines->len);
    buf->modified = true;
    fold_anchor_list_free(&anchors);
}

// Splices `text` in as raw bytes at an explicit buffer_id/position --
// see this method's declaration in the old C++ editor.h for why it doesn't reuse
// InsertChar/InsertNewline (their ASCII-only/byte-wise handling silently
// drops non-ASCII text). Both marks and folds follow the splice: the
// buffer-scoped ShiftMarksForLineEdit/ShiftFoldsForLineEdit overloads
// exist for exactly these by-id editing paths, so a remote participant
// inserting lines in a buffer that isn't currently active no longer
// leaves that buffer's own bookkeeping behind. ClampPositionInBuffer's
// fold-unaware clamping is still the one documented gap here.
CursorPos ed_insert_text_at(EditorState *e, int buffer_id, CursorPos at, StrView text) {
    if (!buffer_id_valid(e, buffer_id)) return at;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    const CursorPos start = ed_clamp_position_in_buffer(e, buffer_id, at);

    // (The C++ copied each segment out of `text`; one copy here keeps the
    // views valid should `text` view this buffer's own lines.)
    Str text_copy = str_from(text);
    text = str_view(&text_copy);
    EdStrViewList segments = {0};
    size_t begin = 0;
    for (;;) {
        const size_t nl = sv_find_char(text, '\n', begin);
        array_push(&segments, sv_sub(text, begin, nl == SV_NPOS ? SV_NPOS : nl - begin));
        if (nl == SV_NPOS) break;
        begin = nl + 1;
    }

    ed_push_undo_for_buffer(e, buffer_id);
    Str *line = &buf->lines.items[(size_t)start.row];
    Str tail = str_from(sv_tail(str_view(line), (size_t)start.col));
    str_truncate(line, (size_t)start.col);
    str_append(line, segments.items[0]);

    CursorPos result;
    if (segments.len == 1) {
        str_append(line, str_view(&tail));
        result.row = start.row;
        result.col = start.col + (int)segments.items[0].len;
    } else {
        StrList inserted = STRLIST_INIT;
        for (size_t i = 1; i + 1 < segments.len; i++) strlist_push(&inserted, segments.items[i]);
        Str last = str_from(segments.items[segments.len - 1]);
        str_append(&last, str_view(&tail));
        array_push(&inserted, last);
        editor_buffer_lines_splice(&buf->lines, (size_t)start.row + 1, 0, &inserted);
        ed_shift_folds_for_line_edit_2(e, buf, start.row + 1, (int)segments.len - 1);
        ed_shift_marks_for_line_edit_2(e, buf, start.row + 1, (int)segments.len - 1);
        result.row = start.row + (int)segments.len - 1;
        result.col = (int)segments.items[segments.len - 1].len;
    }
    str_free(&tail);
    array_free(&segments);
    str_free(&text_copy);
    buf->modified = true;
    return result;
}

// ---------------------------------------------------------------------------
// Buffers: Lua accessors
// ---------------------------------------------------------------------------

Str ed_buffer_label_for_lua(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return (Str)STR_INIT;
    // `:bd`/`:bdelete`'d (Buffer::deleted) -- l_buffer_list (lua_bind_lines.c)
    // already skips any buffer_id whose label comes back empty, so this
    // is what actually keeps a deleted buffer out of the Buffers picker
    // without needing a second, separate filter there.
    if (ed_buffer_at_2(e, (size_t)buffer_id)->deleted) return (Str)STR_INIT;
    // A sidebar opened as a pane (SidebarOpenPane) backs it with a
    // synthetic "sidebar/<Title>" buffer, purely so the pane machinery --
    // which has no title-override concept, a buffer's filename IS its
    // displayed name -- has something to show in the tab strip. It is not
    // a document: there is nothing to save, nothing to edit, and "switch
    // to it" already has its own gestures (mod1+o, the top-bar chips). It
    // has no business in a list of the user's open files, so it comes back
    // empty here and drops out of the Buffers sidebar and the <leader>bb
    // picker alike -- same one-filter-serves-both-lists route the deleted
    // check above takes. Still reachable everywhere it was: this hides it
    // from the two buffer *lists* only, not from :bnext/:bprev or the tab
    // strip of the pane actually showing it.
    if (ed_is_sidebar_pane_buffer(e, buffer_id)) return (Str)STR_INIT;
    // Same exclusion, self-declared: a panel that owns an ordinary buffer
    // instead of going through mep.sidebar_open_pane (kBuiltinFileTree's
    // tree view) has nothing about it the editor can recognise, so it marks
    // itself. See Buffer::unlisted.
    if (ed_buffer_at_2(e, (size_t)buffer_id)->unlisted) return (Str)STR_INIT;
    // The empty, never-touched buffer a pane is *born* on, rather than one
    // the user asked for: every pane must point at some buffer, so the
    // bootstrap project (ed_init, the one the dashboard renders
    // over), every new workspace and project (MakeWorkspace -- one more
    // per adopted git worktree), `:wsreset` and BufferDelete's
    // last-buffer fallback each mint one. They are indistinguishable
    // "[No Name]" rows that the user never opened, and the startup one is
    // unscoped (workspace_id -1), so it followed them into every project
    // and workspace they ever switched to. Nothing is lost by hiding
    // them: an empty, unmodified, nameless buffer holds nothing to come
    // back to, and the pane showing it names it in its own header
    // regardless. Deliberately *not* a stored flag but a live property
    // (BufferIsPristine, the same predicate the dashboard's own
    // "untouched" test uses): the instant the user types into one it
    // stops being pristine and takes its place in the list as an ordinary
    // unsaved buffer. The scratch buffer (<leader>bs/:MepScratch) is
    // exempt by construction -- Buffer::scratch fails BufferIsPristine --
    // so the one pathless buffer the user creates on purpose is the one
    // pathless buffer that shows up, labelled below.
    if (ed_buffer_is_pristine(e, buffer_id)) return (Str)STR_INIT;
    // Terminal buffers have no filename (they're never saved), so without
    // this they'd all show as the same indistinguishable "[No Name]" --
    // defeating the point of surfacing them here at all now that closing
    // their pane no longer kills them (see ClosePane/TabDelete): this is
    // how a backgrounded terminal actually gets found again to switch back
    // into view. Same live-title-over-argv[0] preference as DrawPane's own
    // pane-header label, for the same reason (a shell's OSC title update).
    const EditorTerminalSession *sess = ed_get_terminal(e, buffer_id);
    if (sess) {
        Str label = str_from_cstr("[Terminal] ");
        str_append(&label, editor_term_session_title(sess));
        if (sess->exited) str_appendf(&label, " [exited: %d]", sess->exit_code);
        return label;
    }
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    // "[Scratch]", not "[No Name]", for the session scratch buffer -- what
    // the pane header, the status line and the pane-drag label have always
    // called it (the UI), and the only way to tell it apart from a
    // genuinely unsaved buffer now that it is the one pathless row the
    // lists still show.
    Str label = buf->scratch              ? str_from_cstr("[Scratch]")
                : buf->filename.len == 0 ? str_from_cstr("[No Name]")
                                         : ed_display_path_for_buffer(e, buf);
    if (buf->filename.len == 0 && ed_get_image_editor(e, buffer_id)) str_set(&label, SV_LIT("[Drawing]"));
    if (buf->modified) str_append_cstr(&label, " [+]");
    return label;
}

Str ed_display_path_for_buffer(EditorState *e, const BufferCore *buf) {
    // Buffer::filename is stored exactly as the file was opened, so the
    // same file reads as "README.org" or "/mnt/projects/mep/README.org"
    // purely by how it was reached (`:e README.org` vs a file-tree click,
    // an LSP/quickfix jump, an agent's buffer.open, a restored session).
    // That inconsistency is only ever noise in a list of open buffers, so
    // anything under the project root is shown relative to it; anything
    // outside keeps its absolute path, which is the only thing that
    // locates it.
    const Workspace *ws = buf->workspace_id == -1 ? NULL : ed_find_workspace(e, buf->workspace_id);
    Str root = ws ? str_from(str_view(&ws->root)) : ed_active_root(e);
    // The root directory itself, opened as a buffer (an oil.nvim-style
    // directory buffer, mep.oil_open, names its buffer after the directory
    // it is listing): relative would be the empty string, so use the
    // directory's own name -- the same thing the project chip and that
    // pane's header already call it.
    Str out = (root.len > 0 && sv_eq(str_view(&buf->filename), str_view(&root)))
                  ? edh_basename_or_path(str_view(&root))
                  : edh_relative_to_root(str_view(&buf->filename), str_view(&root));
    str_free(&root);
    return out;
}

Str ed_buffer_filename_for_lua(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return (Str)STR_INIT;
    if (ed_get_terminal(e, buffer_id)) return (Str)STR_INIT;
    return str_from(str_view(&ed_buffer_at_2(e, (size_t)buffer_id)->filename));
}

void ed_set_buffer_filename_for_lua(EditorState *e, int buffer_id, StrView name) {
    if (!buffer_id_valid(e, buffer_id)) return;
    Str copy = str_from(name);
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    str_free(&buf->filename);
    buf->filename = copy;
}

void ed_set_buffer_hide_line_numbers(EditorState *e, int buffer_id, bool hide) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_buffer_at(e, (size_t)buffer_id)->hide_line_numbers = hide;
}

void ed_set_buffer_footer(EditorState *e, int buffer_id, StrView text, StrView hl) {
    if (!buffer_id_valid(e, buffer_id)) return;
    Str t = str_from(text), h = str_from(hl);
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    str_free(&buf->footer_hint);
    buf->footer_hint = t;
    str_free(&buf->footer_hint_hl);
    buf->footer_hint_hl = h;
}

void ed_set_buffer_no_wrap(EditorState *e, int buffer_id, bool no_wrap) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_buffer_at(e, (size_t)buffer_id)->no_wrap = no_wrap;
}

void ed_set_buffer_row_cursor(EditorState *e, int buffer_id, bool row_cursor) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_buffer_at(e, (size_t)buffer_id)->row_cursor = row_cursor;
}

void ed_set_buffer_unlisted(EditorState *e, int buffer_id, bool unlisted) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_buffer_at(e, (size_t)buffer_id)->unlisted = unlisted;
}

bool ed_buffer_modified_for_lua(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return false;
    return ed_buffer_at_2(e, (size_t)buffer_id)->modified;
}

void ed_switch_to_buffer_for_lua(EditorState *e, int buffer_id) {
    if (!buffer_id_valid(e, buffer_id)) return;
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

StrList ed_lua_command_names(EditorState *e) {
    StrList names = STRLIST_INIT;
    // ORDER: the C++ iterated an unordered_map<std::string, int> (libstdc++
    // bucket order); lua_commands_ is a StrMap, which iterates in insertion
    // order.
    for (size_t i = 0; i < strmap_len(&e->lua_commands_); i++) strlist_push(&names, strmap_key_at(&e->lua_commands_, i));
    return names;
}

void ed_get_cursor_for_lua(EditorState *e, int *row, int *col) {
    *row = ed_cur_pane_2(e)->cursor.row;
    *col = ed_cur_pane_2(e)->cursor.col;
}

void ed_set_cursor_for_lua(EditorState *e, int row, int col) {
    ed_cur_pane(e)->cursor.row = row;
    ed_cur_pane(e)->cursor.col = col;
    ed_clamp_cursor(e);
}

void ed_insert_text_for_lua(EditorState *e, StrView text) {
    // Called from an async job callback (mep.insert_text) an arbitrary
    // time after the request that produced `text` was kicked off --
    // AI chat streaming and speech-to-text dictation both land their
    // response/transcript this way, one chunk per callback, over a
    // period of several seconds. Neither pins down which buffer/pane it
    // targets: every chunk just inserts at whatever CurPane().cursor
    // happens to be *at that moment*, matching typed-text semantics but
    // meaning the cursor can have moved -- buffer switched, lines
    // deleted, a shorter file opened in the same pane -- since the
    // stream started. InsertNewline/InsertChar index Buf().lines[row]
    // with no bounds check at all, so a stale row/col (most reliably hit
    // with two such streams live at once, e.g. dictating while an AI
    // response streams in) reads past the vector into uninitialized
    // memory and corrupts/crashes on the very next edit -- confirmed via
    // two independent core dumps, both faulting inside InsertNewline's
    // vector<string>::insert on a garbage length read this way. Re-clamp
    // against whatever Buf() actually is right now, right before
    // touching it, the same way ordinary cursor motion already does via
    // ClampCursor() -- but with insert-mode column bounds (col == line
    // length is valid, appending at end-of-line) regardless of the
    // current mode_, since typed/dictated/streamed text always behaves
    // like Insert-mode input here even if a stream never called
    // mep.enter_insert() first (mep.ai_send_text doesn't).
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    {
        const int last = line_count(ed_buf(e)) - 1;
        cursor->row = cursor->row < last ? cursor->row : last;
        if (cursor->row < 0) cursor->row = 0;
        const int len = ed_line_len(e, cursor->row);
        cursor->col = cursor->col < len ? cursor->col : len;
        if (cursor->col < 0) cursor->col = 0;
    }
    ed_push_undo(e);
    for (size_t i = 0; i < text.len;) {
        size_t length = 0;
        const int codepoint = edh_decode_inserted_codepoint(text, i, &length);
        const size_t start = i;
        i += length;
        if (codepoint < 0) continue;
        if (codepoint < 0x80) {
            if (codepoint == '\n') ed_insert_newline(e, false);
            else ed_insert_char(e, codepoint);
            continue;
        }
        const StrView line = line_at(ed_buf(e), cursor->row);
        while (cursor->col > 0 && (size_t)cursor->col < line.len && ed_internal_is_utf8_cont(line.ptr[cursor->col])) {
            --cursor->col;
        }
        *cursor = ed_insert_charwise_text_at(e, *cursor, sv_sub(text, start, length));
        ed_buf(e)->modified = true;
    }
}

void ed_change_visual_selection_for_lua(EditorState *e) { ed_apply_operator_to_selection_or_current_line(e, 'c'); }

void ed_enter_normal_for_lua(EditorState *e) { ed_enter_normal(e); }

void ed_enter_insert_for_lua(EditorState *e) {
    ed_push_undo(e);
    ed_enter_insert(e);
}

void ed_register_lua_command(EditorState *e, StrView name, int lua_ref) {
    int *slot = strmap_put(&e->lua_commands_, name, NULL);
    *slot = lua_ref;
}

void ed_register_lua_mapping(EditorState *e, EditorMode mode, StrView key, int lua_ref, StrView description) {
    char mode_char = 'n';
    if (mode == EDITOR_MODE_NORMAL) {
        editor_keymap_set(e, EDITOR_MAP_NORMAL, key, lua_ref);
    } else if (mode == EDITOR_MODE_VISUAL || mode == EDITOR_MODE_VISUAL_LINE) {
        editor_keymap_set(e, EDITOR_MAP_VISUAL, key, lua_ref);
        mode_char = 'v';
    } else {
        return;
    }
    if (description.len > 0) {
        Str k = STR_INIT;
        str_push(&k, mode_char);
        str_push(&k, ':');
        str_append(&k, key);
        umap_set(&e->mapping_descriptions_, str_view(&k), description);
        str_free(&k);
    }
}

MappingDescriptionList ed_all_mapping_descriptions(EditorState *e) {
    MappingDescriptionList out = {0};
    array_reserve(&out, e->mapping_descriptions_.size);
    // (UMap iterates in libstdc++'s unordered_map order, as the C++ did.)
    for (const UMapNode *kv = umap_first(&e->mapping_descriptions_); kv; kv = kv->next) {
        // kv.first is "<mode-char>:<key>" -- split back apart.
        MappingDescription d;
        mapping_description_init(&d);
        d.mode = kv->key.ptr[0];
        str_set(&d.key, sv_tail(str_view(&kv->key), 2));
        str_set(&d.description, str_view(&kv->value));
        array_push(&out, d);
    }
    return out;
}
