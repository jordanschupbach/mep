#include "crystal_format_text.h"
#include "crystal_lex_text.h"

#include <string.h>

/* The formatter's slices retain the original permissive byte decoding. */
static size_t decode_at(const char* text, size_t size, size_t index, uint32_t* value) {
    const unsigned char first = (unsigned char)text[index];
    const size_t remaining = size - index;
    size_t width;
    uint32_t codepoint;
    if (first >= 0xf0 && remaining >= 4) {
        width = 4;
        codepoint = first & 0x07u;
    } else if (first >= 0xe0 && remaining >= 3) {
        width = 3;
        codepoint = first & 0x0fu;
    } else if (first >= 0xc0 && remaining >= 2) {
        width = 2;
        codepoint = first & 0x1fu;
    } else {
        *value = first;
        return 1;
    }
    for (size_t i = 1; i < width; ++i) {
        codepoint = (codepoint << 6) | ((unsigned char)text[index + i] & 0x3fu);
    }
    *value = codepoint;
    return width;
}

static bool ascii_whitespace(uint32_t c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

static bool unicode_whitespace(uint32_t c) {
    if (ascii_whitespace(c)) return true;
    switch (c) {
    case 0x85: case 0xa0: case 0x1680: case 0x2028: case 0x2029: case 0x202f: case 0x205f: case 0x3000:
        return true;
    default:
        return c >= 0x2000 && c <= 0x200a;
    }
}

size_t crystal_format_byte_of_char(const char* text, size_t size, size_t index, bool* found) {
    size_t offset = 0;
    size_t count = 0;
    while (count < index && offset < size) {
        uint32_t codepoint;
        offset += decode_at(text, size, offset, &codepoint);
        ++count;
    }
    *found = count == index;
    return offset;
}

uint32_t crystal_format_char_at(const char* text, size_t size, size_t index) {
    bool found;
    const size_t offset = crystal_format_byte_of_char(text, size, index, &found);
    if (!found || offset >= size) return 0;
    uint32_t codepoint;
    decode_at(text, size, offset, &codepoint);
    return codepoint;
}

size_t crystal_format_lstrip(const char* text, size_t size) {
    size_t start = 0;
    while (start < size) {
        uint32_t codepoint;
        const size_t width = decode_at(text, size, start, &codepoint);
        if (!unicode_whitespace(codepoint)) break;
        start += width;
    }
    return start;
}

size_t crystal_format_rstrip(const char* text, size_t size) {
    size_t end = size;
    while (end > 0) {
        size_t start = end - 1;
        while (start > 0 && ((unsigned char)text[start] & 0xc0u) == 0x80u) --start;
        uint32_t codepoint;
        decode_at(text, size, start, &codepoint);
        if (!unicode_whitespace(codepoint)) break;
        end = start;
    }
    return end;
}

bool crystal_format_same_nonspace(const char* left, size_t left_size, const char* right, size_t right_size) {
    size_t a = 0;
    size_t b = 0;
    while (true) {
        while (a < left_size && ascii_whitespace((unsigned char)left[a])) ++a;
        while (b < right_size && ascii_whitespace((unsigned char)right[b])) ++b;
        if (a == left_size || b == right_size) return a == left_size && b == right_size;
        if (left[a++] != right[b++]) return false;
    }
}

bool crystal_format_text_at(const char* text, size_t size, int line, int column, const char* word, size_t word_size) {
    size_t offset = 0;
    for (int row = 1; row < line; ++row) {
        if (offset == size) return false;
        const char* newline = memchr(text + offset, '\n', size - offset);
        if (!newline) return false;
        offset = (size_t)(newline - text) + 1;
    }
    for (int col = 1; col < column && offset < size; ++col) {
        ++offset;
        while (offset < size && ((unsigned char)text[offset] & 0xc0u) == 0x80u) ++offset;
    }
    return word_size == 0 || (word_size <= size - offset && memcmp(text + offset, word, word_size) == 0);
}

CrystalFormatStatus crystal_format_run(CrystalFormatView source, bool verify, const CrystalFormatOps* ops,
                                      void* context, CrystalFormatStep* result) {
    *result = (CrystalFormatStep){0};
    const CrystalFormatStatus status = ops->layout(context, source, result);
    if (status != CRYSTAL_FORMAT_OK) return status;
    const CrystalFormatView formatted = result->text;
    if (!verify || (source.size == formatted.size &&
                    (source.size == 0 || memcmp(source.data, formatted.data, source.size) == 0))) {
        return CRYSTAL_FORMAT_OK;
    }
    CrystalFormatStep before = {0};
    CrystalFormatStep after = {0};
    const bool before_ok = ops->parse(context, source, false, &before);
    const bool after_ok = ops->parse(context, formatted, true, &after);
    if (!before_ok) {
        *result = before;
        return CRYSTAL_FORMAT_SOURCE_ERROR;
    }
    if (!after_ok) {
        *result = after;
        return CRYSTAL_FORMAT_OUTPUT_ERROR;
    }
    if (!ops->same_tree(context, source, formatted)) return CRYSTAL_FORMAT_TREE_CHANGED;
    if (!ops->same_comments(context)) return CRYSTAL_FORMAT_COMMENTS_CHANGED;
    return CRYSTAL_FORMAT_OK;
}

static bool comment_spacing(unsigned char c) {
    return c == '#' || ascii_whitespace(c);
}

void crystal_format_proof_comment(const char* text, size_t size, bool* in_fence,
                                  CrystalFormatWriteText write_text, void* context) {
    size_t offset = 0;
    unsigned ticks = 0;
    while (offset < size && ticks < 3) {
        const unsigned char c = (unsigned char)text[offset++];
        if (comment_spacing(c)) continue;
        if (c != '`') break;
        ++ticks;
    }
    if (ticks == 3) {
        *in_fence = !*in_fence;
        write_text(context, "```", 3);
    } else if (!*in_fence) {
        size_t start = 0;
        while (start < size) {
            while (start < size && comment_spacing((unsigned char)text[start])) ++start;
            size_t end = start;
            while (end < size && !comment_spacing((unsigned char)text[end])) ++end;
            if (end > start) write_text(context, text + start, end - start);
            start = end;
        }
    }
}

void crystal_format_write_lines(size_t count, CrystalFormatOutputLine line_at, const void* lines,
                                CrystalFormatWriteText write_text, void* output) {
    for (size_t i = 0; i < count; ++i) {
        size_t size;
        bool preserve;
        const char* line = line_at(lines, i, &size, &preserve);
        if (!preserve) size = crystal_format_rstrip(line, size);
        if (size == 0 && count == 1) return;
        if (size != 0) write_text(output, line, size);
        write_text(output, "\n", 1);
    }
}

void crystal_format_lines(const char* text, size_t size, bool chomp, CrystalFormatLineSink emit, void* context) {
    size_t start = 0;
    while (start < size) {
        const char* newline = memchr(text + start, '\n', size - start);
        if (!newline) {
            emit(context, start, size - start);
            return;
        }
        const size_t next = (size_t)(newline - text) + 1;
        size_t length = next - start - 1;
        if (chomp && length > 0 && newline[-1] == '\r') --length;
        emit(context, start, length);
        start = next;
    }
    if (!chomp) emit(context, size, 0);
}

static int heredoc_indent(CrystalFormatReadLine read_line, const void* context, int index, int limit) {
    size_t size;
    const char* line = read_line(context, index, &size);
    int indent = 0;
    while (indent < limit && (size_t)indent < size && line[indent] == ' ') ++indent;
    return indent;
}

bool crystal_format_fix_heredocs(const CrystalFormatHeredocFix* fixes, size_t count,
                                 CrystalFormatReadLine read_line, CrystalFormatTrimLine trim_line, void* context) {
    for (size_t i = 0; i < count; ++i) {
        const CrystalFormatHeredocFix fix = fixes[i];
        if (fix.start_line > fix.end_line) return false;
        int min_indent = fix.difference;
        for (int line = fix.start_line; ; ++line) {
            const int indent = heredoc_indent(read_line, context, line, fix.difference);
            if (indent < min_indent) min_indent = indent;
            if (line == fix.end_line) break;
        }
        const int previous = heredoc_indent(read_line, context, fix.start_line - 1, fix.difference);
        if (min_indent <= previous) continue;
        const size_t trim = (size_t)(min_indent - previous);
        for (int line = fix.start_line; ; ++line) {
            trim_line(context, line, trim);
            if (line == fix.end_line) break;
        }
    }
    return true;
}

static int align_info_width(const CrystalFormatAlignInfo* info) {
    return info->end_column - info->start_column;
}

void crystal_format_align_infos(const CrystalFormatAlignInfo* infos, size_t count, int* comments,
                                size_t comment_count, int no_column, CrystalFormatPadLine pad, void* context) {
    size_t last = 0;
    int max_width = 0;
    for (size_t i = 0; i < count; ++i) {
        const CrystalFormatAlignInfo* info = &infos[i];
        if (i == 0 || i > last) {
            last = i;
            max_width = align_info_width(info);
            while (last + 1 < count && infos[last + 1].id == info->id &&
                   (int64_t)infos[last + 1].line - infos[last].line == 1) {
                const int width = align_info_width(&infos[++last]);
                if (width > 0 && width > max_width) max_width = width;
            }
        }
        const int gap = max_width - align_info_width(info);
        if (gap == 0) continue;
        pad(context, info->line, info->number ? info->start_column : info->middle_column, gap);
        if (info->line >= 0 && (size_t)info->line < comment_count && comments[info->line] != no_column) {
            comments[info->line] += gap;
        }
    }
}

void crystal_format_align_comments(size_t lines, const int* comments, size_t comment_count,
                                   int no_column, CrystalFormatPadLine pad, void* context) {
    size_t end = 0;
    int max_column = 0;
    for (size_t i = 0; i < lines && i < comment_count; ++i) {
        const int column = comments[i];
        if (column == no_column) continue;
        if (i >= end) {
            max_column = column;
            end = i + 1;
            while (end < comment_count && comments[end] != no_column) {
                if (comments[end] > max_column) max_column = comments[end];
                ++end;
            }
        }
        if (column != max_column) pad(context, (int)i, column, max_column - column);
    }
}

size_t crystal_format_macro_literal_size(CrystalFormatView raw, int line, size_t nesting,
                                        CrystalFormatPreserveLine preserve, void* context) {
    size_t output_size = raw.size;
    for (size_t i = 0; i < raw.size; ++i) {
        if (raw.data[i] == '\n') {
            preserve(context, --line);
        } else if (raw.data[i] == '\\') {
            output_size = nesting > SIZE_MAX - output_size ? SIZE_MAX : output_size + nesting;
        }
    }
    return output_size;
}

void crystal_format_macro_literal_escape(CrystalFormatView raw, size_t nesting, char* output) {
    for (size_t i = 0; i < raw.size; ++i) {
        const char c = raw.data[i];
        if (c == '\\') {
            memset(output, '\\', nesting);
            output += nesting;
        }
        *output++ = c;
    }
}

void crystal_format_escape_bidi(CrystalFormatView raw, CrystalFormatWriteText write, void* context) {
    static const char hex[] = "0123456789ABCDEF";
    size_t start = 0;
    for (size_t i = 0; i < raw.size && raw.size - i >= 3; ++i) {
        const unsigned char first = (unsigned char)raw.data[i];
        const unsigned char second = (unsigned char)raw.data[i + 1];
        const unsigned char third = (unsigned char)raw.data[i + 2];
        if (first != 0xE2) continue;
        unsigned code;
        if (second == 0x80 && third >= 0xAA && third <= 0xAE) code = 0x202A + third - 0xAAu;
        else if (second == 0x81 && third >= 0xA6 && third <= 0xA9) code = 0x2066 + third - 0xA6u;
        else continue;

        if (i != start) write(context, raw.data + start, i - start);
        const char escape[] = {'\\', 'u', hex[(code >> 12) & 15u], hex[(code >> 8) & 15u],
                               hex[(code >> 4) & 15u], hex[code & 15u]};
        write(context, escape, sizeof(escape));
        i += 2;
        start = i + 1;
    }
    if (start < raw.size) write(context, raw.data + start, raw.size - start);
}

bool crystal_format_space_then(uint32_t expected, CrystalFormatCurrentChar current,
                               CrystalFormatAdvanceChar advance, void* context) {
    uint32_t c = current(context);
    while (c == ' ' || c == '\t') {
        advance(context);
        c = current(context);
    }
    return c == expected;
}

void crystal_format_regex_modifiers(CrystalFormatCurrentChar current, CrystalFormatAdvanceChar advance,
                                    CrystalFormatWriteText write, void* context) {
    for (;;) {
        const uint32_t c = current(context);
        if (c != 'i' && c != 'm' && c != 'x') return;
        const char byte = (char)c;
        write(context, &byte, 1);
        advance(context);
    }
}

static CrystalFormatView trim_comment_view(CrystalFormatView view) {
    const size_t left = crystal_format_lstrip(view.data, view.size);
    view.data += left;
    view.size = crystal_format_rstrip(view.data, view.size - left);
    return view;
}

static bool comment_ascii_space(uint32_t c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

CrystalFormatComment crystal_format_comment(CrystalFormatView raw, bool standalone) {
    CrystalFormatComment result = {0};
    result.body = trim_comment_view(raw);
    if (!result.body.size) return result;
    bool found;
    const size_t start = crystal_format_byte_of_char(result.body.data, result.body.size, 1, &found);
    const CrystalFormatView after = trim_comment_view((CrystalFormatView){result.body.data + start,
                                                                        result.body.size - start});
    if (after.size >= 2 && memcmp(after.data, "=>", 2) == 0) {
        result.prefix = (CrystalFormatView){"# => ", 5};
        result.body = trim_comment_view((CrystalFormatView){after.data + 2, after.size - 2});
    } else {
        size_t i = 0;
        while (i < after.size && (comment_ascii_space((unsigned char)after.data[i]) || after.data[i] == '#')) ++i;
        const uint32_t first = crystal_format_char_at(result.body.data, result.body.size, 1);
        if (i < after.size && first && !comment_ascii_space(first)) {
            result.prefix = (CrystalFormatView){"# ", 2};
            result.body = after;
        }
    }

    if (standalone && after.size >= 3 && memcmp(after.data, "```", 3) == 0) {
        const CrystalFormatView language = trim_comment_view((CrystalFormatView){after.data + 3, after.size - 3});
        const bool crystal = (language.size == 2 && memcmp(language.data, "cr", 2) == 0) ||
                             (language.size == 7 && memcmp(language.data, "crystal", 7) == 0);
        result.fence = true;
        result.bare_fence = language.size == 0;
        result.format_fence = result.bare_fence || crystal;
        if (crystal && result.body.size >= language.size &&
            memcmp(result.body.data + result.body.size - language.size, language.data, language.size) == 0)
            result.body.size -= language.size;
    }
    return result;
}

void crystal_format_comments(bool indent, bool consume_newline, bool next_end,
                             const CrystalFormatCommentOps* ops, void* context) {
    while (ops->is_comment(context)) {
        const bool empty = ops->empty_line(context);
        if (empty && indent) ops->indent(context);
        const CrystalFormatComment text = crystal_format_comment(ops->raw(context), empty);
        if (ops->needs_space(context)) ops->space(context);
        ops->align(context);
        if (text.fence) ops->fence(context, text.bare_fence, text.format_fence);
        ops->write(context, text);
        ops->advance(context);
        if (consume_newline) ops->next_line(context, next_end);
    }
}

CrystalFormatDocStatus crystal_format_extract_doc(int first, int last, CrystalFormatDocLine line_at,
    const void* lines, CrystalFormatWriteText write, void* output, size_t* column) {
    const CrystalFormatView first_line = line_at(lines, first);
    const char* marker = memchr(first_line.data, '#', first_line.size);
    if (!marker) return CRYSTAL_DOC_MISSING_MARKER;
    *column = crystal_utf8_length(first_line.data, (size_t)(marker - first_line.data));

    for (int i = first;; ++i) {
        CrystalFormatView line = trim_comment_view(line_at(lines, i));
        if (!line.size) return CRYSTAL_DOC_EMPTY_LINE;
        bool found;
        const size_t start = crystal_format_byte_of_char(line.data, line.size, 1, &found);
        line.data += start;
        line.size -= start;
        if (line.size && line.data[0] == ' ') {
            ++line.data;
            --line.size;
        }
        if (line.size) write(output, line.data, line.size);
        write(output, "\n", 1);
        if (i == last) break;
    }
    return CRYSTAL_DOC_OK;
}

typedef struct {
    const CrystalFormatDocsOps* ops;
    void* context;
    size_t column;
    CrystalFormatView formatted;
} CrystalDocRender;

static void render_doc_line(void* context, size_t offset, size_t length) {
    const CrystalDocRender* render = context;
    render->ops->render(render->context, render->column,
                        (CrystalFormatView){render->formatted.data + offset, length});
}

CrystalFormatDocStatus crystal_format_docs(size_t count, const CrystalFormatDocsOps* ops, void* context) {
    while (count) {
        int first, last;
        ops->range(context, --count, &first, &last);
        if (first > last) continue;
        ops->reset(context);
        CrystalDocRender render = {ops, context, 0, {0}};
        const CrystalFormatDocStatus status = crystal_format_extract_doc(first, last, ops->line_at,
            context, ops->write, context, &render.column);
        if (status != CRYSTAL_DOC_OK) return status;
        if (ops->format(context, &render.formatted)) {
            crystal_format_lines(render.formatted.data, render.formatted.size, true, render_doc_line, &render);
            ops->replace(context, first, last);
        }
    }
    return CRYSTAL_DOC_OK;
}
