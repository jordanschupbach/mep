#include "vb_lsp_source.h"

#include <stdlib.h>
#include "base/mem.h"
#include "base/fs.h"

typedef struct VbLspLine {
    size_t offset, length;
    VbLexTokens tokens;
    bool lexed;
} VbLspLine;

struct VbLspSource {
    Str text;
    VbLspLine *lines;
    size_t count;
    TSTree *tree;
};

VbLspSource *vb_lsp_source_create(TSParser *parser, const StrView *lines, size_t count) {
    VbLspSource *source = xcalloc(1, sizeof(*source));
    source->count = count ? count : 1;
    source->lines = xcalloc(source->count, sizeof(*source->lines));
    for (size_t i = 0; i < count; i++) {
        StrView line = lines[i];
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        if (i) str_push(&source->text, '\n');
        source->lines[i].offset = source->text.len;
        source->lines[i].length = line.len;
        str_append(&source->text, line);
    }
    source->tree = ts_parser_parse_string(parser, NULL, str_cstr(&source->text), (uint32_t)source->text.len);
    return source;
}

VbLspSource *vb_lsp_source_read(TSParser *parser, const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return NULL;
    }
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView rest = str_view(&text), line;
    while (sv_split_next(&rest, '\n', &line)) array_push(&lines, line);
    VbLspSource *source = vb_lsp_source_create(parser, lines.items, lines.len);
    array_free(&lines);
    str_free(&text);
    return source;
}

void vb_lsp_source_free(VbLspSource *source) {
    if (!source) return;
    if (source->tree) ts_tree_delete(source->tree);
    for (size_t i = 0; i < source->count; i++) array_free(&source->lines[i].tokens);
    free(source->lines);
    str_free(&source->text);
    free(source);
}

StrView vb_lsp_source_text(const VbLspSource *source) {
    return str_view(&source->text);
}

size_t vb_lsp_source_line_count(const VbLspSource *source) {
    return source->count;
}

StrView vb_lsp_source_line(const VbLspSource *source, size_t line) {
    if (line >= source->count) return SV_LIT("");
    return sv_sub(str_view(&source->text), source->lines[line].offset, source->lines[line].length);
}

const TSTree *vb_lsp_source_tree(const VbLspSource *source) {
    return source->tree;
}

const VbLexTokens *vb_lsp_source_tokens(VbLspSource *source, size_t line) {
    if (line >= source->count) return NULL;
    VbLspLine *entry = &source->lines[line];
    if (!entry->lexed) {
        vb_lex(vb_lsp_source_line(source, line), &entry->tokens);
        size_t count = 0;
        for (size_t i = 0; i < entry->tokens.len; i++) {
            if (entry->tokens.items[i].kind != VB_LEX_NEWLINE)
                entry->tokens.items[count++] = entry->tokens.items[i];
        }
        entry->tokens.len = count;
        entry->lexed = true;
    }
    return &entry->tokens;
}
