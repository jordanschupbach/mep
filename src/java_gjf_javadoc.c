// Copyright 2016 Google Inc., Apache License 2.0, ported from google-java-format 1.36.1
// (core/src/main/java/com/google/googlejavaformat/java/javadoc/).
//
// GJF's javadoc formatter (JavadocFormatter, JavadocLexer, JavadocWriter, Token,
// NestingStack, CharStream), ported nearly 1:1 so a diff against GJF can be
// localised to the Java method it came from. Names follow the Java ones.
//
// Only the classic `/** ... */` path is ported. GJF also has a Markdown `///`
// path (MarkdownPositions.java), but the reference GJF runs on JDK 21, where
// JavaInputAstVisitor never records markdown javadoc positions (it checks
// Runtime.version().feature() >= 23), so formatJavadoc is only ever called on
// `/** ... */` comments.
//
// Java semantics kept exactly: lengths and columns are UTF-16 code units
// (String.length()); every java.util.regex Pattern is a hand matcher with
// Java's meaning (`\s` = [ \t\n\x0B\f\r], `\w` = [a-zA-Z_0-9], `.` excludes
// line terminators unless DOTALL, CASE_INSENSITIVE is ASCII-only, and `\b`
// on JDK 21 is ASCII-word based but still treats a non-spacing mark (Mn) that
// follows a letter/digit as a word character).

#include "java_gjf_javadoc.h"
#include "java_gjf_javadoc_lex.h"

enum { MAX_LINE_LENGTH = 100 };

typedef enum Whitespace { NO_WHITESPACE, SPACE, NEWLINE, BLANK_LINE } Whitespace;

typedef struct Indents {
    ARRAY(int) values;
    int total;
} Indents;

typedef struct Writer {
    Str output;
    int block_indent;
    Indents list_items, lists;
    size_t modified_list_depth;
    int remaining, moe_end_indent;
    Whitespace requested;
    StrView moe_begin;
    bool at_line_start, wrote_content, continuing_item, continuing_footer;
} Writer;

static void push_indent(Indents *indents, int value) {
    array_push(&indents->values, value);
    indents->total += value;
}

static void pop_indent(Indents *indents) {
    if (indents->values.len) indents->total -= array_pop(&indents->values);
}

static void clear_indents(Indents *indents) {
    indents->values.len = 0;
    indents->total = 0;
}

static int inner_indent(const Writer *writer) {
    return writer->list_items.total + writer->lists.total + (writer->continuing_footer ? 4 : 0);
}

static void spaces(Str *output, int count) {
    static const char padding[] = "                                                                ";
    while (count > 0) {
        int chunk = count < (int)sizeof(padding) - 1 ? count : (int)sizeof(padding) - 1;
        str_append_n(output, padding, (size_t)chunk);
        count -= chunk;
    }
}

static void newline_start(Writer *writer) {
    str_push(&writer->output, '\n');
    spaces(&writer->output, writer->block_indent + 1);
    str_push(&writer->output, '*');
}

static void newline(Writer *writer, bool auto_indent) {
    newline_start(writer);
    str_push(&writer->output, ' ');
    writer->remaining = MAX_LINE_LENGTH - writer->block_indent - 3;
    if (auto_indent) {
        int indent = inner_indent(writer);
        spaces(&writer->output, indent);
        writer->remaining -= indent;
    }
    writer->at_line_start = true;
}

static void request(Writer *writer, Whitespace whitespace) {
    if (whitespace > writer->requested) writer->requested = whitespace;
}

static void flush_whitespace(Writer *writer) {
    if (writer->moe_begin.len) request(writer, NEWLINE);
    if (!writer->wrote_content) writer->requested = NO_WHITESPACE;
    if (writer->requested == BLANK_LINE && (writer->modified_list_depth || writer->continuing_footer)) {
        writer->requested = NEWLINE;
    }
    if (writer->requested == BLANK_LINE) newline_start(writer);
    if (writer->requested >= NEWLINE) {
        newline(writer, true);
        writer->requested = NO_WHITESPACE;
    }
}

static bool start_of_line_token(JavaGjfDocKind kind) {
    return kind == GJF_DOC_LIST_ITEM_OPEN_TAG || kind == GJF_DOC_HEADER_OPEN_TAG ||
           kind == GJF_DOC_PARAGRAPH_OPEN_TAG;
}

static void write_token(Writer *writer, JavaGjfDocToken token) {
    if (!token.value.len) return;
    int length = java_gjf_doc_utf16_length(token.value);
    for (;;) {
        flush_whitespace(writer);
        bool need_space = writer->requested == SPACE;
        if (!writer->at_line_start && length + (need_space ? 1 : 0) > writer->remaining) newline(writer, true);
        if (!writer->at_line_start && need_space) {
            str_push(&writer->output, ' ');
            writer->remaining--;
        }
        if (!writer->moe_begin.len) break;
        str_append(&writer->output, writer->moe_begin);
        writer->moe_begin = (StrView){0};
        writer->moe_end_indent = inner_indent(writer);
        writer->wrote_content = true;
        request(writer, NEWLINE);
    }
    str_append(&writer->output, token.value);
    if (!start_of_line_token(token.kind)) writer->at_line_start = false;
    writer->remaining -= length;
    writer->requested = NO_WHITESPACE;
    writer->wrote_content = true;
}

static bool ascii_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool java_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static JavaGjfDocToken standardize(JavaGjfDocToken token, StrView standard) {
    StrView text = token.value;
    if (!sv_starts_with(text, SV_LIT("<"))) return token;
    size_t i = 1;
    while (i < text.len && ascii_word(text.ptr[i])) i++;
    if (i == 1) return token;
    while (i < text.len && java_space(text.ptr[i])) i++;
    if (i < text.len && text.ptr[i] == '/') i++;
    while (i < text.len && java_space(text.ptr[i])) i++;
    if (i + 1 == text.len && text.ptr[i] == '>') token.value = standard;
    return token;
}

static void write_footer(Writer *writer, JavaGjfDocToken token) {
    writer->continuing_item = false;
    clear_indents(&writer->list_items);
    clear_indents(&writer->lists);
    writer->modified_list_depth = 0;
    if (writer->continuing_footer) {
        writer->continuing_footer = false;
        request(writer, NEWLINE);
    } else {
        request(writer, BLANK_LINE);
    }
    write_token(writer, token);
    writer->continuing_footer = true;
}

static void write_list(Writer *writer, JavaGjfDocToken token) {
    switch (token.kind) {
    case GJF_DOC_LIST_OPEN_TAG:
        request(writer, BLANK_LINE);
        write_token(writer, token);
        writer->continuing_item = false;
        push_indent(&writer->lists, token.value.len ? 2 : 0);
        writer->modified_list_depth++;
        request(writer, NEWLINE);
        break;
    case GJF_DOC_LIST_CLOSE_TAG:
        request(writer, NEWLINE);
        pop_indent(&writer->list_items);
        pop_indent(&writer->lists);
        write_token(writer, token);
        if (writer->modified_list_depth) writer->modified_list_depth--;
        request(writer, BLANK_LINE);
        break;
    default:  // List item opening.
        request(writer, NEWLINE);
        if (writer->continuing_item) {
            writer->continuing_item = false;
            pop_indent(&writer->list_items);
        }
        write_token(writer, token);
        writer->continuing_item = true;
        push_indent(&writer->list_items, java_gjf_doc_utf16_length(token.value));
        break;
    }
}

static void write(Writer *writer, JavaGjfDocToken token) {
    switch (token.kind) {
    case GJF_DOC_BEGIN_JAVADOC:
        str_append_cstr(&writer->output, "/**");
        newline(writer, true);
        break;
    case GJF_DOC_END_JAVADOC:
        str_push(&writer->output, '\n');
        spaces(&writer->output, writer->block_indent + 1);
        str_append_cstr(&writer->output, "*/");
        break;
    case GJF_DOC_FOOTER_JAVADOC_TAG_START:
        write_footer(writer, token);
        break;
    case GJF_DOC_LIST_OPEN_TAG:
    case GJF_DOC_LIST_CLOSE_TAG:
    case GJF_DOC_LIST_ITEM_OPEN_TAG:
        write_list(writer, token);
        break;
    case GJF_DOC_PARAGRAPH_OPEN_TAG:
        if (writer->wrote_content) {
            request(writer, BLANK_LINE);
            write_token(writer, standardize(token, SV_LIT("<p>")));
        }
        break;
    case GJF_DOC_SNIPPET_BEGIN:
    case GJF_DOC_HEADER_OPEN_TAG:
    case GJF_DOC_PRE_OPEN_TAG:
    case GJF_DOC_TABLE_OPEN_TAG:
    case GJF_DOC_BLOCK_QUOTE_OPEN_TAG:
        request(writer, BLANK_LINE);
        write_token(writer, token);
        if (token.kind == GJF_DOC_BLOCK_QUOTE_OPEN_TAG) request(writer, NEWLINE);
        break;
    case GJF_DOC_BLOCK_QUOTE_CLOSE_TAG:
    case GJF_DOC_SNIPPET_END:
    case GJF_DOC_HEADER_CLOSE_TAG:
    case GJF_DOC_PRE_CLOSE_TAG:
    case GJF_DOC_TABLE_CLOSE_TAG:
        if (token.kind == GJF_DOC_BLOCK_QUOTE_CLOSE_TAG) request(writer, NEWLINE);
        write_token(writer, token);
        request(writer, BLANK_LINE);
        break;
    case GJF_DOC_MOE_BEGIN_STRIP_COMMENT:
        writer->moe_begin = token.value;
        break;
    case GJF_DOC_MOE_END_STRIP_COMMENT:
        newline(writer, false);
        spaces(&writer->output, writer->moe_end_indent);
        write_token(writer, token);
        request(writer, NEWLINE);
        break;
    case GJF_DOC_HTML_COMMENT:
        request(writer, NEWLINE);
        write_token(writer, token);
        request(writer, NEWLINE);
        break;
    case GJF_DOC_BR_TAG:
        write_token(writer, standardize(token, SV_LIT("<br>")));
        request(writer, NEWLINE);
        break;
    case GJF_DOC_WHITESPACE:
        request(writer, SPACE);
        break;
    case GJF_DOC_FORCED_NEWLINE:
        newline(writer, false);
        break;
    case GJF_DOC_CODE_OPEN_TAG:
    case GJF_DOC_CODE_CLOSE_TAG:
    case GJF_DOC_LITERAL:
        write_token(writer, token);
        break;
    case GJF_DOC_LIST_ITEM_CLOSE_TAG:
    case GJF_DOC_OPTIONAL_LINE_BREAK:
    case GJF_DOC_PARAGRAPH_CLOSE_TAG:
        break;
    }
}

static bool line_terminator(StrView line) {
    return sv_find_any(line, "\n\r", 0) != SV_NPOS || sv_find(line, SV_LIT("\xC2\x85"), 0) != SV_NPOS ||
           sv_find(line, SV_LIT("\xE2\x80\xA8"), 0) != SV_NPOS || sv_find(line, SV_LIT("\xE2\x80\xA9"), 0) != SV_NPOS;
}

static StrView past_spaces(StrView line) {
    size_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') i++;
    return sv_tail(line, i);
}

static Str single_line(int indent, Str input) {
    StrView content = past_spaces(str_view(&input));
    if (!sv_starts_with(content, SV_LIT("/**\n"))) return input;
    content = past_spaces(sv_tail(content, 4));
    if (!sv_starts_with(content, SV_LIT("* "))) return input;
    content = sv_tail(content, 2);
    size_t end = sv_find_char(content, '\n', 0);
    if (end == SV_NPOS || !sv_eq_cstr(past_spaces(sv_tail(content, end + 1)), "*/")) return input;
    StrView line = sv_sub(content, 0, end);
    if (line_terminator(line)) return input;
    if (!line.len) {
        str_free(&input);
        return str_from_cstr("/** */");
    }
    if (java_gjf_doc_utf16_length(line) > MAX_LINE_LENGTH - 7 - indent ||
        (sv_starts_with(line, SV_LIT("@")) && !sv_eq_cstr(line, "@hide"))) return input;
    Str result = str_from_cstr("/** ");
    str_append(&result, line);
    str_append_cstr(&result, " */");
    str_free(&input);
    return result;
}

Str java_gjf_format_javadoc(StrView input, int block_indent) {
    JavaGjfDocLex lex;
    if (!java_gjf_doc_lex(&lex, input)) return str_from(input);
    Writer writer = {.block_indent = block_indent};
    for (size_t i = 0; i < lex.tokens.len; i++) write(&writer, lex.tokens.items[i]);
    array_free(&writer.list_items.values);
    array_free(&writer.lists.values);
    java_gjf_doc_lex_free(&lex);
    return single_line(block_indent, writer.output);
}
