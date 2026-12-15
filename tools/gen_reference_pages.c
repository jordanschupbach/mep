// Generate the Lua API pages, command index and key index for help/.
// Usage: mep-gen-reference-pages [repo-root]
#include "help_text.h"
#include "base/array.h"
#include "base/map.h"
#include "base/fs.h"

#include <stdio.h>

#ifndef MEP_SOURCE_DIR
#define MEP_SOURCE_DIR "."
#endif

typedef struct Family {
    const char *slug;
    const char *title;
    int order;
    const char *intro;
    const char *prefixes[32];
} Family;

// First match wins. The last family catches all remaining bindings.
static const Family families[] = {
    {"api-docs", "Documents and formats", 50,
     "Org, Markdown, HTML, PDF, office, spreadsheet, notebook, image, 3D model and "
     "learning-deck bindings -- everything that drives one of mep's document viewers or editors.",
     {"org_", "md_", "html_", "pdf_", "office_", "sheet_", "notebook_", "model_", "image_", "buf_",
      "learn_", "doc_export", "ansi_render", "babel_", "roam_graph", "is_image_path", "is_pdf_buffer"}},
    {"api-lang", "Language tooling", 40,
     "Language servers, completion, snippets, syntax, spell checking, formatting, debugging and git.",
     {"lsp_", "completion_", "snippet_", "spell_", "syntax_", "dap_", "git_", "docs_", "colorize",
      "accept_inline", "clear_inline", "inline_suggestion", "set_inline", "set_completion",
      "set_insert_tab_hook", "leetcode_", "diff_lines", "ts_"}},
    {"api-ui", "Panes, panels and pickers", 20,
     "Everything that puts something on screen: panes and tabs, sidebars, pickers, floats, hovers, "
     "notifications, themes and icons.",
     {"pane_", "tab_new", "sidebar_", "picker_", "float_", "hover_", "notify", "layout",
      "set_statusline", "set_winbar_click", "icon_for_file", "hl_for_file", "colorscheme",
      "current_theme", "theme_names", "font_size", "hint_jump", "quick_jump", "pick_pane_open",
      "resize_pane", "nav_pane", "focus_top_left_pane", "deco_add", "ns_"}},
    {"api-workspace", "Workspaces, files and processes", 30,
     "Workspaces and projects, the filesystem, subprocesses, HTTP and the environment mep runs in.",
     {"workspace_", "project_", "fs_", "list_dir", "getcwd", "chdir", "setenv", "unsetenv", "platform",
      "job_", "http_", "run_config", "direnv", "participant", "bundled_help_root", "list_urls_scan",
      "fuzzy_score", "read_lines", "open$", "scratch", "quit", "now"}},
    {"api-events", "Commands, keys and events", 60,
     "Defining commands and key bindings, and reacting to what happens in the editor.",
     {"on_", "command", "map", "map_", "leader_", "mapping_descriptions", "set_leader", "set_mod1", "cmd",
      "enter_insert", "enter_normal", "is_insert_mode", "is_terminal_buffer", "terminal_",
      "active_todo_set", "activity_", "stt_", "set_on_directory_open", "set_completion_accept_hook",
      "set_completion_resolve_hook"}},
    {"api-editing", "Buffers, text and the cursor", 10,
     "Reading and changing buffer contents, moving the cursor, the clipboard, folds and undo.", {""}},
};

static bool name_char(char c, bool upper) {
    return (c >= 'a' && c <= 'z') || c == '_' || (c >= '0' && c <= '9') ||
           (upper && c >= 'A' && c <= 'Z');
}

static size_t name_end(StrView text, size_t pos, bool upper) {
    while (pos < text.len && name_char(text.ptr[pos], upper)) ++pos;
    return pos;
}

static size_t previous_character(StrView text, size_t pos) {
    --pos;
    while (pos && ((unsigned char)text.ptr[pos] & 0xc0u) == 0x80u) --pos;
    return pos;
}

static bool family_matches(const Family *family, StrView name) {
    for (size_t i = 0; i < sizeof(family->prefixes) / sizeof(family->prefixes[0]) && family->prefixes[i]; ++i) {
        const StrView prefix = sv_from_cstr(family->prefixes[i]);
        if (sv_ends_with(prefix, SV_LIT("$"))) {
            if (sv_eq(name, sv_sub(prefix, 0, prefix.len - 1))) return true;
        } else if (sv_starts_with(name, prefix)) {
            return true;
        }
    }
    return false;
}

// `{"name", l_impl}`, with optional whitespace before the implementation.
static void bindings(StrView text, StrMap *names) {
    size_t pos = 0;
    while ((pos = sv_find(text, SV_LIT("{\""), pos)) != SV_NPOS) {
        const size_t start = pos + 2;
        const size_t end = name_end(text, start, false);
        if (end > start && at(text, end, SV_LIT("\","))) {
            const size_t impl = skip_space(text, end + 2);
            if (at(text, impl, SV_LIT("l_"))) {
                const size_t close = name_end(text, impl + 2, false);
                if (close > impl + 2 && at(text, close, SV_LIT("}"))) {
                    strmap_put(names, sv_sub(text, start, end - start), NULL);
                    pos = close + 1;
                    continue;
                }
            }
        }
        ++pos;
    }
}

static StrView strip_chars(StrView text, const char *chars) {
    size_t first = 0, end = text.len;
    while (first < end && text.ptr[first] != '\0' && strchr(chars, text.ptr[first])) ++first;
    while (end > first && text.ptr[end - 1] != '\0' && strchr(chars, text.ptr[end - 1])) --end;
    return sv_sub(text, first, end - first);
}

static StrView strip_trailing_periods(StrView text) {
    while (text.len && text.ptr[text.len - 1] == '.') --text.len;
    return text;
}

static size_t brief_terminator(StrView text, size_t newline) {
    const size_t star = skip_space(text, newline + 1);
    if (!at(text, star, SV_LIT("*"))) return 0;
    const size_t tag = skip_space(text, star + 1);
    if (at(text, tag, SV_LIT("@"))) return tag + 1 - newline;
    if (at(text, star + 1, SV_LIT("/"))) return star + 2 - newline;
    return 0;
}

static StrView implements_name(StrView text) {
    const StrView keyword = SV_LIT("Implements mep.");
    for (size_t pos = sv_find(text, keyword, 0); pos != SV_NPOS; pos = sv_find(text, keyword, pos + 1)) {
        const size_t start = pos + keyword.len;
        const size_t end = name_end(text, start, false);
        if (end > start) return sv_sub(text, start, end - start);
    }
    return SV_LIT("");
}

static StrView strip_implements(StrView text) {
    const StrView keyword = SV_LIT("Implements mep.");
    if (!sv_starts_with(text, keyword)) return text;
    size_t end = name_end(text, keyword.len, false);
    if (end == keyword.len) return text;
    if (at(text, end, SV_LIT("("))) {
        const size_t close = sv_find_char(text, ')', end + 1);
        if (close != SV_NPOS) end = close + 1;
    }
    if (at(text, end, SV_LIT(":"))) ++end;
    return sv_tail(text, skip_space(text, end));
}

static void put_first(StrMap *descriptions, StrView name, StrView description) {
    bool added;
    Str *slot = strmap_put(descriptions, name, &added);
    if (added) *slot = str_from(strip_trailing_periods(description));
}

static void briefs(StrView text, StrMap *descriptions) {
    const StrView brief = SV_LIT("@brief");
    size_t pos = 0;
    while ((pos = sv_find(text, brief, pos)) != SV_NPOS) {
        const size_t start = pos + brief.len;
        size_t body = skip_space(text, start);
        bool matched = false;
        // Greedy whitespace can back off when it consumed the terminator's newline.
        for (; body > start; body = previous_character(text, body)) {
            size_t term = 0;
            size_t end = sv_find_char(text, '\n', body);
            // A one-line `/** @brief ... */` ends at its own `*/`; without
            // this the scan ran on into the next comment block's terminator.
            const size_t close = sv_find(text, SV_LIT("*/"), body);
            if (close != SV_NPOS && (end == SV_NPOS || close < end)) {
                end = close;
                term = 2;
            }
            for (; !term && end != SV_NPOS; end = sv_find_char(text, '\n', end + 1)) {
                term = brief_terminator(text, end);
                if (term) break;
            }
            if (!term) continue;
            Str blurb = STR_INIT;
            StrView rest = sv_sub(text, body, end - body), line;
            bool first = true;
            while (sv_split_next(&rest, '\n', &line)) {
                if (!first) str_push(&blurb, ' ');
                str_append(&blurb, strip_chars(line, " *"));
                first = false;
            }
            const StrView trimmed = trim_text(str_view(&blurb));
            const StrView name = implements_name(trimmed);
            if (name.len) put_first(descriptions, name, strip_implements(trimmed));
            str_free(&blurb);
            pos = end + term;
            matched = true;
            break;
        }
        if (!matched) ++pos;
    }

    const StrView comment = SV_LIT("// mep.");
    pos = 0;
    while ((pos = sv_find(text, comment, pos)) != SV_NPOS) {
        const size_t start = pos + comment.len;
        const size_t end = name_end(text, start, false);
        if ((pos && text.ptr[pos - 1] != '\n') || end == start || !at(text, end, SV_LIT("("))) {
            ++pos;
            continue;
        }
        const size_t close = sv_find_char(text, ')', end + 1);
        if (close == SV_NPOS) break;
        size_t line_end = sv_find_char(text, '\n', close + 1);
        if (line_end == SV_NPOS) line_end = text.len;
        size_t desc = close + 1;
        while (desc < line_end && text.ptr[desc] != '\0' && strchr(" .->:", text.ptr[desc])) ++desc;
        put_first(descriptions, sv_sub(text, start, end - start), sv_sub(text, desc, line_end - desc));
        pos = line_end;
    }
}

static Str first_sentence(StrView raw) {
    Str text = STR_INIT;
    for (size_t pos = skip_space(raw, 0); pos < raw.len;) {
        uint32_t cp;
        pos += utf8_decode(raw.ptr + pos, raw.len - pos, &cp);
        if (unicode_space(cp)) {
            pos = skip_space(raw, pos);
            if (pos == raw.len) break;
            cp = ' ';
        }
        str_push_codepoint(&text, cp);
    }

    size_t count = 0, limit = 0, end = text.len;
    for (size_t i = 0; i < text.len;) {
        if (i > 0 && i + 2 < text.len && text.ptr[i] == '.' && text.ptr[i + 1] == ' ' &&
            text.ptr[i + 2] >= 'A' && text.ptr[i + 2] <= 'Z') {
            const char before = text.ptr[i - 1];
            if ((before >= 'a' && before <= 'z') || (before >= '0' && before <= '9') || before == ')') {
                end = i;
                break;
            }
        }
        uint32_t cp;
        i += utf8_decode(text.ptr + i, text.len - i, &cp);
        if (++count == 150) limit = i;
    }
    if (count > 150) {
        end = sv_rfind_char(sv_sub(str_view(&text), 0, limit), ' ');
        if (end == SV_NPOS) end = limit;
    }
    Str result = STR_INIT;
    for (size_t i = 0; i < end; ++i) {
        if (text.ptr[i] != '=') str_push(&result, text.ptr[i] == '|' ? '/' : text.ptr[i]);
    }
    if (count > 150) str_append_cstr(&result, "...");
    str_free(&text);
    return result;
}

static bool write_page(StrView help, StrView name, const Str *page) {
    Str path = path_join(help, name);
    const bool ok = fs_write_file(str_cstr(&path), str_view(page));
    if (!ok) fprintf(stderr, "gen_reference_pages: cannot write %s\n", str_cstr(&path));
    str_free(&path);
    return ok;
}

static void page_header(Str *page, const char *title, const char *section, int order) {
    str_appendf(page, "#+TITLE: %s\n"
                     "#+HTML_HEAD: <meta name=\"help-section\" content=\"%s\">\n"
                     "#+HTML_HEAD: <meta name=\"help-order\" content=\"%d\">\n"
                     "#+HTML_HEAD: <link rel=\"stylesheet\" href=\"help.css\">\n\n", title, section, order);
}

static bool write_family(StrView help, const Family *family, const StrList *names, const StrMap *descriptions) {
    Str page = STR_INIT;
    page_header(&page, family->title, "Lua API", family->order);
    str_appendf(&page, "* What is here\n\n%s\n\n"
                       "This page is generated from mep's own binding table, so it lists what\n"
                       "the running editor actually exposes. Call any of these from\n"
                       "=init.lua=, from =:lua=, or from a =mep-lua= org block.\n\n"
                       "* The bindings (%zu)\n\n"
                       "A dash means that binding has no doc comment in the source yet, not\n"
                       "that it does nothing.\n\n"
                       "| Function | Does |\n"
                       "|----------+------|\n", family->intro, names->len);
    for (size_t i = 0; i < names->len; ++i) {
        const Str *name = &names->items[i];
        const Str *description = strmap_get(descriptions, str_view(name));
        Str sentence = first_sentence(description ? str_view(description) : SV_LIT(""));
        str_appendf(&page, "| =mep.%s= | ", str_cstr(name));
        str_append(&page, sentence.len ? str_view(&sentence) : SV_LIT("--"));
        str_append_cstr(&page, " |\n");
        str_free(&sentence);
    }
    str_append_cstr(&page, "\n* See also\n\n"
                           "- [[file:config.html][Configuration]] -- where to call these from.\n"
                           "- [[file:recipes.html][Configuration recipes]] -- worked examples.\n");
    Str file = str_from_cstr(family->slug);
    str_append_cstr(&file, ".org");
    const bool ok = write_page(help, str_view(&file), &page);
    str_free(&file);
    str_free(&page);
    return ok;
}

typedef struct HelpPage {
    Str stem, title, body;
} HelpPage;
typedef ARRAY(HelpPage) HelpPages;

static bool find_title(StrView text, Str *title) {
    const StrView marker = SV_LIT("#+TITLE:");
    for (size_t pos = sv_find(text, marker, 0); pos != SV_NPOS; pos = sv_find(text, marker, pos + 1)) {
        const size_t start = pos + marker.len;
        const size_t after_space = skip_space(text, start);
        // The greedy whitespace scan can back off so a whitespace-only
        // title still matches when there is a non-newline character.
        for (size_t i = after_space;; i = previous_character(text, i)) {
            if (i < text.len && text.ptr[i] != '\n') {
                const size_t end = sv_find_char(text, '\n', i);
                str_set(title, trim_text(sv_sub(text, i, end == SV_NPOS ? SV_NPOS : end - i)));
                return true;
            }
            if (i == start) break;
        }
    }
    return false;
}

static int compare_pages(const void *left, const void *right) {
    const HelpPage *a = left, *b = right;
    return strcmp(str_cstr(&a->stem), str_cstr(&b->stem));
}

static void read_help_pages(StrView help, HelpPages *pages) {
    Str directory = str_from(help);
    StrList files = STRLIST_INIT;
    fs_list_dir(str_cstr(&directory), &files);
    str_free(&directory);
    for (size_t i = 0; i < files.len; ++i) {
        const StrView file = str_view(&files.items[i]);
        if (!sv_eq(path_extension(file), SV_LIT("org")) || sv_starts_with(file, SV_LIT("_")) ||
            sv_starts_with(file, SV_LIT("api-")) || sv_starts_with(file, SV_LIT("command-index")) ||
            sv_starts_with(file, SV_LIT("key-index"))) continue;
        Str path = path_join(help, file);
        const FsKind kind = fs_kind(str_cstr(&path), false);
        HelpPage page = {0};
        if ((kind == FS_FILE || kind == FS_SYMLINK) && read_tool_text(str_cstr(&path), &page.body)) {
            page.stem = str_from(sv_sub(file, 0, file.len - 4));
            if (!find_title(str_view(&page.body), &page.title)) str_set(&page.title, str_view(&page.stem));
            array_push(pages, page);
        }
        str_free(&path);
    }
    strlist_free(&files);
    if (pages->len > 1) qsort(pages->items, pages->len, sizeof(*pages->items), compare_pages);
}

static void free_help_pages(HelpPages *pages) {
    for (size_t i = 0; i < pages->len; ++i) {
        str_free(&pages->items[i].stem);
        str_free(&pages->items[i].title);
        str_free(&pages->items[i].body);
    }
    array_free(pages);
}

static const HelpPage *page_for(StrView token, const HelpPages *pages, bool leader) {
    Str needle = STR_INIT;
    const HelpPage *best = NULL;
    if (!leader) {
        str_append_cstr(&needle, "=:");
        str_append(&needle, token);
        str_push(&needle, '=');
        for (size_t i = 0; i < pages->len; ++i) {
            const StrView body = str_view(&pages->items[i].body);
            needle.ptr[needle.len - 1] = '=';
            const bool exact = sv_find(body, str_view(&needle), 0) != SV_NPOS;
            needle.ptr[needle.len - 1] = ' ';
            if (exact || sv_find(body, str_view(&needle), 0) != SV_NPOS) {
                best = &pages->items[i];
                break;
            }
        }
    }
    if (!best) {
        str_set(&needle, leader ? SV_LIT("<leader>") : SV_LIT(""));
        str_append(&needle, token);
        for (size_t i = 0; i < pages->len; ++i) {
            if (sv_find(str_view(&pages->items[i].body), str_view(&needle), 0) != SV_NPOS) {
                best = &pages->items[i];
                break;
            }
        }
    }
    str_free(&needle);
    return best;
}

static void append_page_link(Str *out, const HelpPage *page) {
    if (!page) {
        str_append_cstr(out, "--");
        return;
    }
    str_appendf(out, "[[file:%s.html][", str_cstr(&page->stem));
    str_append(out, str_view(&page->title));
    str_append_cstr(out, "]]");
}

static bool read_source(StrView repo, StrView name, Str *out) {
    Str path = path_join(repo, name);
    const bool ok = read_tool_text(str_cstr(&path), out);
    str_free(&path);
    return ok;
}

static void lua_commands(StrView text, StrMap *commands) {
    const StrView prefix = SV_LIT("mep.command('");
    size_t pos = 0;
    while ((pos = sv_find(text, prefix, pos)) != SV_NPOS) {
        const size_t start = pos + prefix.len;
        const size_t end = name_end(text, start, true);
        if (end > start && at(text, end, SV_LIT("'"))) {
            strmap_put(commands, sv_sub(text, start, end - start), NULL);
            pos = end + 1;
        } else {
            ++pos;
        }
    }
}

static void native_commands(StrView text, StrMap *commands) {
    const StrView prefix = SV_LIT("static const char *const kBuiltinCommandNames[] = {");
    const size_t open = sv_find(text, prefix, 0);
    if (open == SV_NPOS) return;
    const size_t start = open + prefix.len;
    const size_t end = sv_find(text, SV_LIT("};"), start);
    if (end == SV_NPOS) return;
    const StrView body = sv_sub(text, start, end - start);
    size_t pos = 0;
    while ((pos = sv_find_char(body, '"', pos)) != SV_NPOS) {
        const size_t close = sv_find_char(body, '"', pos + 1);
        if (close == SV_NPOS) break;
        if (close > pos + 1) {
            strmap_put(commands, sv_sub(body, pos + 1, close - pos - 1), NULL);
            pos = close + 1;
        } else {
            ++pos;
        }
    }
}

static unsigned char ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int compare_commands(const void *left, const void *right) {
    const Str *a = left, *b = right;
    const size_t length = a->len < b->len ? a->len : b->len;
    for (size_t i = 0; i < length; ++i) {
        const int diff = (int)ascii_lower((unsigned char)a->ptr[i]) - (int)ascii_lower((unsigned char)b->ptr[i]);
        if (diff) return diff;
    }
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return strcmp(str_cstr(a), str_cstr(b));
}

static bool command_index(StrView repo, StrView help, StrView lua_text, const HelpPages *pages, size_t *count) {
    Str editor = STR_INIT;
    if (!read_source(repo, SV_LIT("src/pure_c/editor_impl_5.c"), &editor)) {
        fprintf(stderr, "gen_reference_pages: cannot read the command sources in src/\n");
        return false;
    }
    StrMap lua, native;
    strmap_init(&lua, 1);
    strmap_init(&native, 1);
    lua_commands(lua_text, &lua);
    native_commands(str_view(&editor), &native);
    str_free(&editor);
    StrList commands = STRLIST_INIT;
    for (size_t i = 0; i < strmap_len(&lua); ++i) strlist_push(&commands, strmap_key_at(&lua, i));
    for (size_t i = 0; i < strmap_len(&native); ++i) {
        const StrView name = strmap_key_at(&native, i);
        if (!strmap_has(&lua, name)) strlist_push(&commands, name);
    }
    if (commands.len > 1) qsort(commands.items, commands.len, sizeof(*commands.items), compare_commands);

    Str page = STR_INIT;
    page_header(&page, "Command index", "Reference", 10);
    str_appendf(&page, "* Every command\n\n"
                       "All %zu ex commands mep defines: %zu built in and %zu registered from Lua.\n\n"
                       "=Tab= at the =:= prompt completes these, and =<leader>hk= lists the key\n"
                       "bindings instead. A dash means no page covers that command yet.\n\n"
                       "| Command | Documented in |\n"
                       "|---------+---------------|\n", commands.len, strmap_len(&native), strmap_len(&lua));
    for (size_t i = 0; i < commands.len; ++i) {
        str_appendf(&page, "| =:%s= | ", str_cstr(&commands.items[i]));
        append_page_link(&page, page_for(str_view(&commands.items[i]), pages, false));
        str_append_cstr(&page, " |\n");
    }
    str_append_cstr(&page, "\n* See also\n\n"
                           "- [[file:key-index.html][Key index]] -- the same, for keys.\n"
                           "- [[file:command-line.html][The command line]] -- how to run one.\n");
    *count = commands.len;
    const bool ok = write_page(help, SV_LIT("command-index.org"), &page);
    str_free(&page);
    strlist_free(&commands);
    strmap_free(&native);
    strmap_free(&lua);
    return ok;
}

typedef struct Leader {
    StrView sequence, description;
} Leader;
typedef ARRAY(Leader) Leaders;

static void leader_maps(StrView text, Leaders *leaders) {
    const StrView prefix = SV_LIT("mep.leader_map('");
    size_t pos = 0;
    while ((pos = sv_find(text, prefix, pos)) != SV_NPOS) {
        const size_t start = pos + prefix.len;
        const size_t end = sv_find_char(text, '\'', start);
        if (end == SV_NPOS) break;
        const size_t comma = skip_space(text, end + 1);
        if (end > start && at(text, comma, SV_LIT(","))) {
            const size_t quote = skip_space(text, comma + 1);
            if (at(text, quote, SV_LIT("'"))) {
                const size_t close = sv_find_char(text, '\'', quote + 1);
                if (close != SV_NPOS) {
                    const Leader row = {sv_sub(text, start, end - start), sv_sub(text, quote + 1, close - quote - 1)};
                    array_push(leaders, row);
                    pos = close + 1;
                    continue;
                }
            }
        }
        ++pos;
    }
}

static int compare_view(StrView a, StrView b) {
    const size_t length = a.len < b.len ? a.len : b.len;
    const int diff = length ? memcmp(a.ptr, b.ptr, length) : 0;
    return diff ? diff : (a.len > b.len) - (a.len < b.len);
}

static int compare_leaders(const void *left, const void *right) {
    const Leader *a = left, *b = right;
    const int sequence = compare_view(a->sequence, b->sequence);
    return sequence ? sequence : compare_view(a->description, b->description);
}

static bool key_index(StrView help, StrView lua_text, const HelpPages *pages, size_t *count) {
    Leaders leaders = ARRAY_INIT;
    leader_maps(lua_text, &leaders);
    if (leaders.len > 1) qsort(leaders.items, leaders.len, sizeof(*leaders.items), compare_leaders);
    size_t unique = 0;
    for (size_t i = 0; i < leaders.len; ++i) {
        if (!unique || compare_leaders(&leaders.items[unique - 1], &leaders.items[i]))
            leaders.items[unique++] = leaders.items[i];
    }

    Str page = STR_INIT;
    page_header(&page, "Key index", "Reference", 20);
    str_appendf(&page, "* Leader bindings\n\n"
                       "All %zu =<leader>= sequences registered at startup. Press\n"
                       "=<Space>= for the same list as a popup, or =<leader>hk= for every\n"
                       "binding including your own.\n\n"
                       "Motions, operators and the other Normal-mode keys are on the pages in\n"
                       "the Editing section; this index covers the leader layer, which is where\n"
                       "the features live.\n\n"
                       "| Key | Does | Documented in |\n"
                       "|-----+------+---------------|\n", unique);
    for (size_t i = 0; i < unique; ++i) {
        const Leader *leader = &leaders.items[i];
        str_append_cstr(&page, "| =<leader>");
        str_append(&page, leader->sequence);
        str_append_cstr(&page, "= | ");
        str_append(&page, leader->description);
        str_append_cstr(&page, " | ");
        append_page_link(&page, page_for(leader->sequence, pages, true));
        str_append_cstr(&page, " |\n");
    }
    str_append_cstr(&page, "\n* See also\n\n"
                           "- [[file:command-index.html][Command index]] -- the same, for commands.\n"
                           "- [[file:which-key.html][Leader and which-key]] -- the groups.\n"
                           "- [[file:keymaps.html][Remapping keys]] -- changing them.\n");
    *count = unique;
    const bool ok = write_page(help, SV_LIT("key-index.org"), &page);
    str_free(&page);
    array_free(&leaders);
    return ok;
}

static bool api_pages(StrView repo, StrView help, size_t *total, size_t *undocumented) {
    // The bindings: kMepFuncs and the C++ ones in lua_bind.cpp, the rest in
    // src/lua_bind_*.c. Their doc comments are read from all of them.
    Str path = path_join(repo, SV_LIT("src/lua_bind.cpp"));
    Str text = STR_INIT;
    bool read = read_tool_text(str_cstr(&path), &text);
    if (!read) fprintf(stderr, "gen_reference_pages: cannot read %s\n", str_cstr(&path));
    str_free(&path);
    if (!read) return false;
    Str src_dir = path_join(repo, SV_LIT("src"));
    StrList names_in_src = STRLIST_INIT;
    fs_list_dir(str_cstr(&src_dir), &names_in_src);
    strlist_sort(&names_in_src);
    for (size_t i = 0; i < names_in_src.len && read; ++i) {
        const StrView name = str_view(&names_in_src.items[i]);
        if (!sv_starts_with(name, SV_LIT("lua_bind_")) || !sv_ends_with(name, SV_LIT(".c"))) continue;
        Str more = STR_INIT;
        Str file = path_join(str_view(&src_dir), name);
        read = read_tool_text(str_cstr(&file), &more);
        if (!read) fprintf(stderr, "gen_reference_pages: cannot read %s\n", str_cstr(&file));
        str_push(&text, '\n');
        str_append(&text, str_view(&more));
        str_free(&file);
        str_free(&more);
    }
    strlist_free(&names_in_src);
    str_free(&src_dir);
    if (!read) {
        str_free(&text);
        return false;
    }

    StrMap names, descriptions;
    strmap_init(&names, 1);
    strmap_init(&descriptions, sizeof(Str));
    bindings(str_view(&text), &names);
    const size_t family_count = sizeof(families) / sizeof(families[0]);
    StrList groups[sizeof(families) / sizeof(families[0])] = {0};
    *total = strmap_len(&names);
    bool ok = *total > 0;
    if (ok) {
        briefs(str_view(&text), &descriptions);
        size_t *order = strmap_sorted_order(&names);
        for (size_t i = 0; i < *total; ++i) {
            const StrView name = strmap_key_at(&names, order[i]);
            const Str *description = strmap_get(&descriptions, name);
            if (!description || !description->len) ++*undocumented;
            for (size_t family = 0; family < family_count; ++family) {
                if (family_matches(&families[family], name)) {
                    strlist_push(&groups[family], name);
                    break;
                }
            }
        }
        free(order);
        for (size_t i = 0; i < family_count && ok; ++i) ok = write_family(help, &families[i], &groups[i], &descriptions);
    } else {
        fprintf(stderr, "gen_reference_pages: found no bindings -- has lua_bind.cpp changed shape?\n");
    }
    for (size_t i = 0; i < family_count; ++i) strlist_free(&groups[i]);
    for (size_t i = 0; i < strmap_len(&descriptions); ++i) str_free(strmap_value_at(&descriptions, i));
    strmap_free(&descriptions);
    strmap_free(&names);
    str_free(&text);
    return ok;
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "Usage: mep-gen-reference-pages [repo-root]\n");
        return 2;
    }
    const StrView repo = sv_from_cstr(argc == 2 ? argv[1] : MEP_SOURCE_DIR);
    Str help = path_join(repo, SV_LIT("help"));
    size_t total = 0, undocumented = 0, commands = 0, keys = 0;
    bool ok = api_pages(repo, str_view(&help), &total, &undocumented);
    if (ok) {
        HelpPages pages = ARRAY_INIT;
        read_help_pages(str_view(&help), &pages);
        Str lua = STR_INIT, main_source = STR_INIT;
        if (!read_source(repo, SV_LIT("src/pure_c/main.c"), &main_source) ||
            !read_source(repo, SV_LIT("src/builtin_lua.c"), &lua)) {
            fprintf(stderr, "gen_reference_pages: cannot read the command sources in src/\n");
            ok = false;
        } else {
            str_push(&lua, '\n');
            str_append(&lua, str_view(&main_source));
            ok = command_index(repo, str_view(&help), str_view(&lua), &pages, &commands) &&
                 key_index(str_view(&help), str_view(&lua), &pages, &keys);
        }
        str_free(&lua);
        str_free(&main_source);
        free_help_pages(&pages);
    }
    str_free(&help);
    if (!ok) return 1;
    printf("gen_reference_pages: %zu commands, %zu leader keys indexed\n", commands, keys);
    printf("gen_reference_pages: %zu bindings across %zu pages (%zu with no doc comment in src/lua_bind*)\n",
           total, sizeof(families) / sizeof(families[0]), undocumented);
    return 0;
}
