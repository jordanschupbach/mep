#include "go_doc_comment.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"

typedef ARRAY(StrView) ViewList;

typedef struct LinkDef {
    StrView text;
    StrView url;
    bool used;
} LinkDef;

typedef ARRAY(LinkDef) LinkList;

typedef struct ListItem {
    StrView number;
    ViewList content;
} ListItem;

typedef enum BlockKind { CODE = 1, HEADING, LIST, OLD_HEADING, PARA } BlockKind;

typedef struct Block {
    BlockKind kind;
    StrView raw;
    ARRAY(ListItem) items;
    bool force_blank_before;
    bool force_blank_between;
} Block;

typedef struct Doc {
    ARRAY(Block) content;
    LinkList links;
    StrMap link_index;
    Arena strings;
} Doc;

static bool blank_between(const Block *block) {
    if (block->force_blank_between) return true;
    for (size_t i = 0; i < block->items.len; ++i) {
        if (block->items.items[i].content.len != 1) return true;
    }
    return false;
}

static uint32_t rune_at(StrView text, size_t pos, size_t *width) {
    uint32_t rune = UTF8_REPLACEMENT;
    *width = pos < text.len ? utf8_decode(text.ptr + pos, text.len - pos, &rune) : 0;
    return rune;
}

static bool has_suffix(StrView text, StrView suffix) {
    return text.len >= suffix.len && sv_eq(sv_tail(text, text.len - suffix.len), suffix);
}

static const char *const kStdPkgs[] = {
    "bufio", "bytes", "cmp", "context", "crypto", "embed", "encoding", "errors", "expvar", "flag",
    "fmt", "hash", "html", "image", "io", "iter", "log", "maps", "math", "mime",
    "net", "os", "path", "plugin", "reflect", "regexp", "runtime", "slices", "sort", "strconv",
    "strings", "structs", "sync", "syscall", "testing", "time", "unicode", "unique", "unsafe", "weak",
};

static bool is_blank(StrView s) { return !s.len || (s.len == 1 && s.ptr[0] == '\n'); }

static StrView leading_space(StrView s) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) i++;
    return sv_sub(s, 0, i);
}

static StrView common_prefix(StrView a, StrView b) {
    size_t i = 0;
    while (i < a.len && i < b.len && a.ptr[i] == b.ptr[i]) i++;
    return sv_sub(a, 0, i);
}

static bool indented(StrView line) { return line.len && (line.ptr[0] == ' ' || line.ptr[0] == '\t'); }

static bool list_marker(StrView line, StrView *num, StrView *rest) {
    line = go_unicode_trim_space(line);
    if (!line.len) return false;
    size_t n;
    uint32_t r = rune_at(line, 0, &n);
    StrView nm = SV_LIT("");
    StrView rs;
    if (r == 0x2022 || r == '*' || r == '+' || r == '-') {
        rs = sv_tail(line, n);
    } else if (line.ptr[0] >= '0' && line.ptr[0] <= '9') {
        size_t k = 1;
        while (k < line.len && line.ptr[k] >= '0' && line.ptr[k] <= '9') k++;
        if (k >= line.len || (line.ptr[k] != '.' && line.ptr[k] != ')')) return false;
        nm = sv_sub(line, 0, k);
        rs = sv_tail(line, k + 1);
    } else {
        return false;
    }
    if (!indented(rs) || !go_unicode_trim_space(rs).len) return false;
    if (num) *num = nm;
    if (rest) *rest = rs;
    return true;
}

static bool is_list(StrView line) { return list_marker(line, NULL, NULL); }

static bool is_heading(StrView line) {
    return line.len >= 2 && line.ptr[0] == '#' && (line.ptr[1] == ' ' || line.ptr[1] == '\t') && !sv_eq_cstr(go_unicode_trim_space(line), "#");
}

static bool is_old_heading(StrView line, const ViewList *all, size_t off) {
    if (off == 0 || all->items[off - 1].len || off + 2 >= all->len || all->items[off + 1].len ||
        leading_space(all->items[off + 2]).len)
        return false;
    line = go_unicode_trim_space(line);
    size_t w;
    uint32_t r = rune_at(line, 0, &w);
    if (!go_unicode_is_letter(r) || !go_unicode_is_upper(r)) return false;
    int last_width;
    r = go_unicode_decode_last(line, &last_width);
    if (!go_unicode_is_letter(r) && !go_unicode_is_digit(r)) return false;
    // strings.ContainsAny over runes: the set includes U+00B0 and U+00A7.
    for (size_t i = 0; i < line.len;) {
        size_t width;
        const uint32_t rune = rune_at(line, i, &width);
        if (rune == 0xb0 || rune == 0xa7 ||
            (rune > 0 && rune < 0x80 && strchr(";:!?+*/=[]{}_^&~%#@<>\"\\", (int)rune))) return false;
        i += width;
    }
    for (StrView b = line;;) {
        size_t k = sv_find_char(b, '\'', 0);
        if (k == SV_NPOS) break;
        b = sv_tail(b, k + 1);
        if (!sv_eq_cstr(b, "s") && !sv_starts_with(b, SV_LIT("s "))) return false;
    }
    for (StrView b = line;;) {
        size_t k = sv_find_char(b, '.', 0);
        if (k == SV_NPOS) break;
        b = sv_tail(b, k + 1);
        if (!b.len || sv_starts_with(b, SV_LIT(" "))) return false;
    }
    return true;
}

static bool is_scheme(StrView s) {
    return sv_eq_cstr(s, "file") || sv_eq_cstr(s, "ftp") || sv_eq_cstr(s, "gopher") || sv_eq_cstr(s, "http") || sv_eq_cstr(s, "https") || sv_eq_cstr(s, "mailto") || sv_eq_cstr(s, "nntp");
}

static bool in_set(unsigned char c, const char *extra, bool alnum) {
    if (c >= 0x80) return false;
    if (alnum && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return true;
    for (const char *p = extra; *p; p++)
        if ((unsigned char)*p == c) return true;
    return false;
}
static bool is_host(char c) { return in_set((unsigned char)c, "_@-.[]:", true); }
static bool is_punct_b(char c) { return in_set((unsigned char)c, ".,:;?!", false); }
static bool is_path(char c) { return in_set((unsigned char)c, "$'()*+&#=@~_/-[]{}%", true); }
static bool is_ident_ascii(char c) { return in_set((unsigned char)c, "_", true); }
static bool import_path_ok(char c) { return in_set((unsigned char)c, "-.~_+", true); }

static bool auto_url(StrView s, StrView *url) {
    size_t i;
    if (s.len < 7) return false;
    if (s.ptr[3] == ':') i = 3;
    else if (s.ptr[4] == ':') i = 4;
    else if (s.ptr[5] == ':') i = 5;
    else if (s.ptr[6] == ':') i = 6;
    else return false;
    if (i + 3 > s.len || !sv_eq_cstr(sv_sub(s, i, 3), "://")) return false;
    if (!is_scheme(sv_sub(s, 0, i))) return false;
    i += 3;
    if (i >= s.len || !is_host(s.ptr[i]) || is_punct_b(s.ptr[i])) return false;
    i++;
    size_t end = i;
    while (i < s.len && is_host(s.ptr[i])) {
        if (!is_punct_b(s.ptr[i])) end = i + 1;
        i++;
    }
    i = end;
    Str stk = STR_INIT;
    end = i;
    for (; i < s.len; i++) {
        if (is_punct_b(s.ptr[i])) continue;
        if (!is_path(s.ptr[i])) break;
        bool brk = false;
        switch (s.ptr[i]) {
        case '(': str_push(&stk, ')'); break;
        case '{': str_push(&stk, '}'); break;
        case '[': str_push(&stk, ']'); break;
        case ')': case '}': case ']':
            if (!stk.len || stk.ptr[stk.len - 1] != s.ptr[i]) brk = true;
            else str_truncate(&stk, stk.len - 1);
            break;
        default: break;
        }
        if (brk) break;
        if (!stk.len) end = i + 1;
    }
    *url = sv_sub(s, 0, end);
    str_free(&stk);
    return true;
}

static size_t ident(StrView s) {
    size_t n = 0;
    while (n < s.len) {
        unsigned char c = (unsigned char)s.ptr[n];
        if (c < 0x80) {
            if (is_ident_ascii((char)c) && (n > 0 || c < '0' || c > '9')) {
                n++;
                continue;
            }
            break;
        }
        size_t w;
        uint32_t r = rune_at(s, n, &w);
        if (go_unicode_is_letter(r)) {
            n += w;
            continue;
        }
        break;
    }
    return n;
}

static bool is_name(StrView s) {
    size_t n = ident(s);
    if (n == 0 || n != s.len) return false;
    size_t w;
    return go_unicode_is_upper(rune_at(s, 0, &w));
}

static bool valid_import_path_elem(StrView e) {
    if (!e.len || e.ptr[0] == '.' || e.ptr[e.len - 1] == '.') return false;
    for (size_t i = 0; i < e.len; ++i)
        if (!import_path_ok(e.ptr[i])) return false;
    return true;
}

static bool valid_import_path(StrView p) {
    if (!utf8_valid(p) || !p.len || p.ptr[0] == '-' || sv_find(p, SV_LIT("//"), 0) != SV_NPOS || p.ptr[p.len - 1] == '/')
        return false;
    StrView field;
    while (sv_split_next(&p, '/', &field)) {
        if (!valid_import_path_elem(field)) return false;
    }
    return true;
}

static bool split_doc_name(StrView text, StrView *before, StrView *name) {
    size_t i = sv_rfind_char(text, '.');
    StrView nm = i == SV_NPOS ? text : sv_tail(text, i + 1);
    if (!is_name(nm)) {
        *before = text;
        *name = SV_LIT("");
        return false;
    }
    *before = i == SV_NPOS ? SV_LIT("") : sv_sub(text, 0, i);
    *name = nm;
    return true;
}

static bool parse_link(StrView line, LinkDef *def) {
    if (!line.len || line.ptr[0] != '[') return false;
    size_t i = sv_find(line, SV_LIT("]:"), 0);
    if (i == SV_NPOS || i + 3 >= line.len || (line.ptr[i + 2] != ' ' && line.ptr[i + 2] != '\t'))
        return false;
    StrView text = sv_sub(line, 1, i - 1);
    StrView url = go_unicode_trim_space(sv_tail(line, i + 3));
    size_t j = sv_find(url, SV_LIT("://"), 0);
    if (j == SV_NPOS || !is_scheme(sv_sub(url, 0, j))) return false;
    def->text = text;
    def->url = url;
    return true;
}

typedef struct Span {
    size_t start, end;
    BlockKind kind;
} Span;

typedef ARRAY(Span) SpanList;

static SpanList parse_spans(const ViewList *lines) {
    SpanList spans = ARRAY_INIT;
    long watchdog = 2 * (long)lines->len;
    size_t i = 0, force_indent = 0;
    while (true) {
        while (i < lines->len && !lines->items[i].len) i++;
        if (i >= lines->len) break;
        if (--watchdog < 0) break;  // go panics
        BlockKind kind;
        size_t start = i, end = i;
        if (i < force_indent || indented(lines->items[i])) {
            bool unindented_list_ok = is_list(lines->items[i]) && i < force_indent;
            i++;
            while (i < lines->len && (!lines->items[i].len || i < force_indent || indented(lines->items[i]) ||
                                        (unindented_list_ok && is_list(lines->items[i])))) {
                if (!lines->items[i].len) unindented_list_ok = false;
                i++;
            }
            end = i;
            while (end > start && !lines->items[end - 1].len) end--;
            if (end < lines->len && sv_starts_with(lines->items[end], SV_LIT("}"))) end++;
            kind = is_list(lines->items[start]) ? LIST : CODE;
        } else {
            i++;
            while (i < lines->len && lines->items[i].len && !indented(lines->items[i])) i++;
            end = i;
            if (i < lines->len && lines->items[i].len && !is_list(lines->items[i])) {
                if (is_list(lines->items[i - 1])) {
                    force_indent = end;
                    end--;
                    while (end > start && is_list(lines->items[end - 1])) end--;
                } else if (has_suffix(lines->items[i - 1], SV_LIT("{")) || has_suffix(lines->items[i - 1], SV_LIT("\\"))) {
                    force_indent = end;
                    end--;
                }
                if (start == end && force_indent > start) {
                    i = start;
                    continue;
                }
            }
            if (end - start == 1 && is_heading(lines->items[start])) kind = HEADING;
            else if (end - start == 1 && is_old_heading(lines->items[start], lines, start)) kind = OLD_HEADING;
            else kind = PARA;
        }
        Span span = {start, end, kind};
        array_push(&spans, span);
        i = end;
    }
    return spans;
}

static bool is_std_pkg(StrView pkg) {
    size_t lo = 0;
    size_t hi = sizeof kStdPkgs / sizeof *kStdPkgs;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int order = sv_cmp(pkg, sv_from_cstr(kStdPkgs[mid]));
        if (order == 0) return true;
        if (order < 0) hi = mid;
        else lo = mid + 1;
    }
    return false;
}

static ViewList unindent(const StrView *lines, size_t count) {
    ViewList out = ARRAY_INIT;
    size_t first = 0;
    while (first < count && is_blank(lines[first])) ++first;
    while (count > first && is_blank(lines[count - 1])) --count;
    if (first == count) return out;

    StrView prefix = leading_space(lines[first]);
    for (size_t i = first + 1; i < count; ++i) {
        if (!is_blank(lines[i])) prefix = common_prefix(prefix, leading_space(lines[i]));
    }
    for (size_t i = first; i < count; ++i) {
        StrView line = lines[i];
        if (line.len && sv_starts_with(line, prefix)) line = sv_tail(line, prefix.len);
        if (!go_unicode_trim_space(line).len) line = SV_LIT("");
        if (out.len || line.len) array_push(&out, line);
    }
    while (out.len && !array_last(&out).len) --out.len;
    return out;
}

static StrView join(Arena *arena, const StrView *lines, size_t count, bool trailing_newline) {
    size_t len = 0;
    for (size_t i = 0; i < count; ++i) len += lines[i].len + (i != 0 || trailing_newline);
    if (!len) return SV_LIT("");
    char *text = arena_alloc(arena, len);
    size_t pos = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i && !trailing_newline) text[pos++] = '\n';
        if (lines[i].len) {
            memcpy(text + pos, lines[i].ptr, lines[i].len);
            pos += lines[i].len;
        }
        if (trailing_newline) text[pos++] = '\n';
    }
    return sv_make(text, len);
}

static bool paragraph(Doc *doc, const StrView *lines, size_t count, StrView *out) {
    const size_t saved = doc->links.len;
    for (size_t i = 0; i < count; ++i) {
        LinkDef link = {0};
        if (!parse_link(lines[i], &link)) {
            doc->links.len = saved;
            *out = join(&doc->strings, lines, count, false);
            return true;
        }
        array_push(&doc->links, link);
    }
    for (size_t i = saved; i < doc->links.len; ++i) {
        bool added;
        size_t *slot = strmap_put(&doc->link_index, doc->links.items[i].text, &added);
        if (added) *slot = i;
    }
    return false;
}

static void flush_item(Doc *doc, ListItem *item, ViewList *text) {
    if (item) {
        StrView raw;
        if (paragraph(doc, text->items, text->len, &raw)) array_push(&item->content, raw);
    }
    array_clear(text);
}

static Block parse_list(Doc *doc, const StrView *lines, size_t count, bool blank_before) {
    StrView number = SV_LIT("");
    list_marker(lines[0], &number, NULL);
    Block block = {.kind = LIST, .force_blank_before = blank_before};
    ListItem *item = NULL;
    ViewList text = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        StrView line = lines[i];
        StrView marker, rest;
        if (list_marker(line, &marker, &rest) && (!marker.len == !number.len)) {
            flush_item(doc, item, &text);
            ListItem next = {.number = marker};
            array_push(&block.items, next);
            item = &array_last(&block.items);
            line = rest;
        }
        line = go_unicode_trim_space(line);
        if (!line.len) {
            block.force_blank_between = true;
            flush_item(doc, item, &text);
        } else {
            array_push(&text, line);
        }
    }
    flush_item(doc, item, &text);
    array_free(&text);
    return block;
}

static bool link_boundary(uint32_t rune) {
    return go_unicode_is_punct(rune) || rune == ' ' || rune == '\t' || rune == '\n';
}

static bool doc_link(StrView text, StrView before, StrView after) {
    if (before.len) {
        int width;
        if (!link_boundary(go_unicode_decode_last(before, &width))) return false;
    }
    if (after.len) {
        size_t width;
        if (!link_boundary(rune_at(after, 0, &width))) return false;
    }
    if (sv_starts_with(text, SV_LIT("*"))) text = sv_tail(text, 1);
    StrView pkg, name, receiver;
    if (split_doc_name(text, &pkg, &name)) split_doc_name(pkg, &pkg, &receiver);
    if (!pkg.len) return false;
    return sv_find_char(pkg, '/', 0) != SV_NPOS ? valid_import_path(pkg) : is_std_pkg(pkg);
}

static void indent(Str *out, StrView prefix, StrView text) {
    while (text.len) {
        const size_t newline = sv_find_char(text, '\n', 0);
        if (newline == SV_NPOS) {
            str_append(out, text);
            break;
        }
        str_append(out, sv_sub(text, 0, newline + 1));
        str_append(out, prefix);
        text = sv_tail(text, newline + 1);
    }
}

static void print_text(Str *out, StrView prefix, StrView text, bool auto_link) {
    size_t written = 0;
    for (size_t i = 0; i < text.len;) {
        const StrView tail = sv_tail(text, i);
        if (auto_link) {
            StrView url;
            if (auto_url(tail, &url)) {
                i += url.len;
                continue;
            }
            const size_t word = ident(tail);
            if (word) {
                i += word;
                continue;
            }
        }
        if (sv_starts_with(tail, SV_LIT("``"))) {
            if (tail.len >= 3 && tail.ptr[2] == '`') {
                // Go's parser uses the advanced index against the original tail here.
                i += 3;
                while (i < tail.len && tail.ptr[i] == '`') ++i;
                continue;
            }
            indent(out, prefix, sv_sub(text, written, i - written));
            str_push_codepoint(out, 0x201C);
            i += 2;
            written = i;
        } else if (sv_starts_with(tail, SV_LIT("''"))) {
            indent(out, prefix, sv_sub(text, written, i - written));
            str_push_codepoint(out, 0x201D);
            i += 2;
            written = i;
        } else {
            ++i;
        }
    }
    if (text.len) indent(out, prefix, sv_tail(text, written));
}

static void print_linked(Doc *doc, Str *out, StrView prefix, StrView text) {
    size_t written = 0;
    size_t start = SV_NPOS;
    Str key = STR_INIT;
    for (size_t i = 0; i < text.len; ++i) {
        char ch = text.ptr[i];
        if (ch == '\n' || ch == '\t') ch = ' ';
        if (ch == '[') {
            start = i;
        } else if (ch == ']') {
            if (start != SV_NPOS) {
                const size_t *index = strmap_get(&doc->link_index, str_view(&key));
                const StrView inside = sv_sub(text, start + 1, i - start - 1);
                if (index || doc_link(inside, sv_sub(text, 0, start), sv_tail(text, i + 1))) {
                    if (index) doc->links.items[*index].used = true;
                    if (written < start) print_text(out, prefix, sv_sub(text, written, start - written), true);
                    str_push(out, '[');
                    print_text(out, prefix, inside, false);
                    str_push(out, ']');
                    written = i + 1;
                }
            }
            start = SV_NPOS;
            str_clear(&key);
        }
        if (start != SV_NPOS && i != start) str_push(&key, ch);
    }
    if (written < text.len) print_text(out, prefix, sv_tail(text, written), true);
    str_free(&key);
}

static void print_list(Doc *doc, const Block *block, Str *out) {
    const bool loose = blank_between(block);
    for (size_t i = 0; i < block->items.len; ++i) {
        const ListItem *item = &block->items.items[i];
        if (i > 0 && loose) str_push(out, '\n');
        str_push(out, ' ');
        if (!item->number.len) {
            str_append_cstr(out, " - ");
        } else {
            str_append(out, item->number);
            str_append_cstr(out, ". ");
        }
        for (size_t j = 0; j < item->content.len; ++j) {
            if (j > 0) str_append_cstr(out, "\n    ");
            print_linked(doc, out, SV_LIT("    "), item->content.items[j]);
            str_push(out, '\n');
        }
    }
}

static void print_doc(Doc *doc, Str *out) {
    for (size_t i = 0; i < doc->content.len; ++i) {
        const Block *block = &doc->content.items[i];
        if (i > 0 && (block->kind != LIST || block->force_blank_before || blank_between(block))) str_push(out, '\n');
        switch (block->kind) {
            case PARA:
                print_linked(doc, out, SV_LIT(""), block->raw);
                str_push(out, '\n');
                break;
            case HEADING:
            case OLD_HEADING:
                str_append_cstr(out, "# ");
                str_append(out, block->raw);
                str_push(out, '\n');
                break;
            case CODE: {
                StrView code = block->raw;
                while (code.len) {
                    const size_t newline = sv_find_char(code, '\n', 0);
                    const StrView line = sv_sub(code, 0, newline);
                    if (line.len) {
                        str_push(out, '\t');
                        str_append(out, line);
                    }
                    str_push(out, '\n');
                    code = newline == SV_NPOS ? SV_LIT("") : sv_tail(code, newline + 1);
                }
                break;
            }
            case LIST:
                print_list(doc, block, out);
                break;
        }
    }
    for (int pass = 0; pass < 2; ++pass) {
        bool first = true;
        for (size_t i = 0; i < doc->links.len; ++i) {
            const LinkDef *link = &doc->links.items[i];
            if (link->used != (pass == 0)) continue;
            if (first) {
                str_push(out, '\n');
                first = false;
            }
            str_push(out, '[');
            str_append(out, link->text);
            str_append_cstr(out, "]: ");
            str_append(out, link->url);
            str_push(out, '\n');
        }
    }
}

void go_doc_reformat(StrView text, Str *out) {
    str_clear(out);
    if (!text.len) return;
    ViewList raw_lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&raw_lines, line);
    ViewList lines = unindent(raw_lines.items, raw_lines.len);
    array_free(&raw_lines);
    SpanList spans = parse_spans(&lines);
    Doc doc = {0};
    arena_init(&doc.strings);
    strmap_init(&doc.link_index, sizeof(size_t));

    size_t prev_end = 0;
    for (size_t i = 0; i < spans.len; ++i) {
        const Span span = spans.items[i];
        const StrView *start = lines.items + span.start;
        const size_t count = span.end - span.start;
        Block block = {.kind = span.kind};
        bool add = true;
        switch (span.kind) {
            case LIST:
                block = parse_list(&doc, start, count, prev_end < span.start);
                break;
            case CODE: {
                ViewList body = unindent(start, count);
                block.raw = join(&doc.strings, body.items, body.len, true);
                array_free(&body);
                break;
            }
            case OLD_HEADING:
                block.raw = go_unicode_trim_space(*start);
                break;
            case HEADING:
                block.raw = go_unicode_trim_space(sv_tail(*start, 1));
                break;
            case PARA:
                add = paragraph(&doc, start, count, &block.raw);
                break;
        }
        if (add) array_push(&doc.content, block);
        prev_end = span.end;
    }
    print_doc(&doc, out);

    for (size_t i = 0; i < doc.content.len; ++i) {
        Block *block = &doc.content.items[i];
        for (size_t j = 0; j < block->items.len; ++j) array_free(&block->items.items[j].content);
        array_free(&block->items);
    }
    array_free(&doc.content);
    array_free(&doc.links);
    strmap_free(&doc.link_index);
    arena_free(&doc.strings);
    array_free(&spans);
    array_free(&lines);
}
