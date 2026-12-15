// text/tabwriter port: see go_tabwriter.h.
#include "go_tabwriter.h"

#include "base/array.h"
#include "base/mem.h"

typedef struct Cell {
    size_t size;
    int64_t width;
    bool htab;
} Cell;

typedef ARRAY(Cell) CellArray;

struct GoTabWriter {
    Str *out;
    int minwidth;
    int tabwidth;
    int padding;
    char padchar;
    unsigned flags;

    Str buf;
    size_t counted;
    Cell cell;
    char end_char;
    ARRAY(CellArray) lines;
    ARRAY(int64_t) widths;
};

static void add_line(GoTabWriter *writer) {
    CellArray line = ARRAY_INIT;
    array_push(&writer->lines, line);
}

static void clear_lines(GoTabWriter *writer) {
    for (size_t i = 0; i < writer->lines.len; ++i) array_free(&writer->lines.items[i]);
    array_clear(&writer->lines);
}

GoTabWriter *go_tab_create(Str *out, int minwidth, int tabwidth, int padding, char padchar, unsigned flags) {
    GoTabWriter *writer = xcalloc(1, sizeof *writer);
    writer->out = out;
    writer->minwidth = minwidth;
    writer->tabwidth = tabwidth;
    writer->padding = padding;
    writer->padchar = padchar;
    writer->flags = padchar == '\t' ? flags & ~(unsigned)GO_TAB_ALIGN_RIGHT : flags;
    add_line(writer);
    return writer;
}

void go_tab_destroy(GoTabWriter *writer) {
    clear_lines(writer);
    array_free(&writer->lines);
    array_free(&writer->widths);
    str_free(&writer->buf);
    free(writer);
}

static void write_padding(GoTabWriter *writer, int64_t text_width, int64_t cell_width, bool use_tabs) {
    char pad = writer->padchar;
    int64_t count;
    if (pad == '\t' || use_tabs) {
        const int64_t tab = writer->tabwidth;
        if (tab == 0) return;
        cell_width = (cell_width + tab - 1) / tab * tab;
        count = cell_width > text_width ? (cell_width - text_width + tab - 1) / tab : 0;
        pad = '\t';
    } else {
        count = cell_width - text_width;
    }
    if (count <= 0) return;
    Str *out = writer->out;
    str_reserve(out, out->len + (size_t)count);
    memset(out->ptr + out->len, pad, (size_t)count);
    out->len += (size_t)count;
    out->ptr[out->len] = '\0';
}

static size_t write_lines(GoTabWriter *writer, size_t pos, size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
        const CellArray *line = &writer->lines.items[i];
        bool use_tabs = (writer->flags & GO_TAB_INDENT) != 0;
        const bool right = (writer->flags & GO_TAB_ALIGN_RIGHT) != 0;
        for (size_t j = 0; j < line->len; ++j) {
            const Cell *cell = &line->items[j];
            const bool padded = j < writer->widths.len;
            if (j > 0 && (writer->flags & GO_TAB_DEBUG)) str_push(writer->out, '|');
            if (cell->size == 0) {
                if (padded) write_padding(writer, cell->width, writer->widths.items[j], use_tabs);
                continue;
            }
            use_tabs = false;
            if (padded && right) write_padding(writer, cell->width, writer->widths.items[j], false);
            str_append_n(writer->out, writer->buf.ptr + pos, cell->size);
            pos += cell->size;
            if (padded && !right) write_padding(writer, cell->width, writer->widths.items[j], false);
        }
        if (i + 1 < writer->lines.len) {
            str_push(writer->out, '\n');
        } else if (writer->cell.size) {
            str_append_n(writer->out, writer->buf.ptr + pos, writer->cell.size);
            pos += writer->cell.size;
        }
    }
    return pos;
}

static size_t format(GoTabWriter *writer, size_t pos, size_t first, size_t end) {
    const size_t column = writer->widths.len;
    for (size_t line = first; line < end; ++line) {
        if (column + 1 >= writer->lines.items[line].len) continue;
        pos = write_lines(writer, pos, first, line);
        first = line;
        int64_t width = writer->minwidth;
        bool discardable = true;
        for (; line < end; ++line) {
            const CellArray *cells = &writer->lines.items[line];
            if (column + 1 >= cells->len) break;
            const Cell *cell = &cells->items[column];
            const int64_t padded = cell->width + writer->padding;
            if (padded > width) width = padded;
            if (cell->width > 0 || cell->htab) discardable = false;
        }
        if (discardable && (writer->flags & GO_TAB_DISCARD_EMPTY_COLUMNS)) width = 0;
        array_push(&writer->widths, width);
        pos = format(writer, pos, first, line);
        --writer->widths.len;
        first = line;
    }
    return write_lines(writer, pos, first, end);
}

static void append(GoTabWriter *writer, StrView text) {
    str_append(&writer->buf, text);
    writer->cell.size += text.len;
}

static void update_width(GoTabWriter *writer) {
    if (writer->counted < writer->buf.len) {
        StrView text = sv_tail(str_view(&writer->buf), writer->counted);
        writer->cell.width += (int64_t)utf8_count(text);
    }
    writer->counted = writer->buf.len;
}

static void end_escape(GoTabWriter *writer) {
    if (writer->end_char == GO_TAB_ESCAPE) {
        update_width(writer);
        if (!(writer->flags & GO_TAB_STRIP_ESCAPE)) writer->cell.width -= 2;
    } else if (writer->end_char == ';') {
        ++writer->cell.width;
    }
    writer->counted = writer->buf.len;
    writer->end_char = 0;
}

static size_t terminate_cell(GoTabWriter *writer, bool htab) {
    writer->cell.htab = htab;
    CellArray *line = &array_last(&writer->lines);
    array_push(line, writer->cell);
    writer->cell = (Cell){0};
    return line->len;
}

void go_tab_flush(GoTabWriter *writer) {
    if (writer->cell.size) {
        if (writer->end_char) end_escape(writer);
        terminate_cell(writer, false);
    }
    format(writer, 0, 0, writer->lines.len);
    str_clear(&writer->buf);
    writer->counted = 0;
    writer->cell = (Cell){0};
    writer->end_char = 0;
    clear_lines(writer);
    add_line(writer);
}

void go_tab_write(GoTabWriter *writer, StrView text) {
    if (!text.len) return;
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (writer->end_char) {
            if (ch == writer->end_char) {
                const bool strip = ch == GO_TAB_ESCAPE && (writer->flags & GO_TAB_STRIP_ESCAPE);
                append(writer, sv_sub(text, start, i - start + (strip ? 0u : 1u)));
                start = i + 1;
                end_escape(writer);
            }
            continue;
        }
        switch (ch) {
            case '\t':
            case '\v':
            case '\n':
            case '\f': {
                append(writer, sv_sub(text, start, i - start));
                update_width(writer);
                start = i + 1;
                const size_t cells = terminate_cell(writer, ch == '\t');
                if (ch == '\n' || ch == '\f') {
                    add_line(writer);
                    if (ch == '\f' || cells == 1) {
                        go_tab_flush(writer);
                        if (ch == '\f' && (writer->flags & GO_TAB_DEBUG)) str_append_cstr(writer->out, "---\n");
                    }
                }
                break;
            }
            case GO_TAB_ESCAPE:
                append(writer, sv_sub(text, start, i - start));
                update_width(writer);
                start = i + ((writer->flags & GO_TAB_STRIP_ESCAPE) ? 1u : 0u);
                writer->end_char = GO_TAB_ESCAPE;
                break;
            case '<':
            case '&':
                if (writer->flags & GO_TAB_FILTER_HTML) {
                    append(writer, sv_sub(text, start, i - start));
                    update_width(writer);
                    start = i;
                    writer->end_char = ch == '<' ? '>' : ';';
                }
                break;
            default:
                break;
        }
    }
    append(writer, sv_sub(text, start, SV_NPOS));
}
