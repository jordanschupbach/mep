#include "cobol_lsp_unit.h"

#include <ctype.h>

typedef struct PendingDoc {
    StrList lines;
    int first;
} PendingDoc;

typedef struct UnitParser {
    CobolLspParsedUnit unit;
    IntMap docs;  // first code line following each documentation block
    bool procedure;
    CobolLspIndices groups, headers;
    int last_data, last_section;
} UnitParser;

static bool token_word(const CobolLspUnitToken *token, const char *word) {
    return token->lex.kind == COBOL_LSP_WORD && sv_eq_cstr(str_view(&token->lex.value), word);
}

static bool blank(StrView text) {
    for (size_t i = 0; i < text.len; i++) {
        if (!isspace((unsigned char)text.ptr[i])) return false;
    }
    return true;
}

static StrList copy_lines(const StrList *lines) {
    StrList copy = STRLIST_INIT;
    for (size_t i = 0; i < lines->len; i++) strlist_push(&copy, str_view(&lines->items[i]));
    return copy;
}

static void tokenize(UnitParser *p, const StrView *lines, size_t count) {
    ARRAY(CobolSourceFormat) formats = {0};
    array_reserve(&formats, count);
    cobol_line_formats(lines, count, formats.items);
    PendingDoc pending = {0};
    int pending_last = -1;
    for (size_t row = 0; row < count; row++) {
        const StrView line = lines[row];
        StrView text;
        if (cobol_doc_comment_text(line, &text)) {
            if (!pending.lines.len) pending.first = (int)row;
            strlist_push(&pending.lines, text);
            pending_last = (int)row;
            continue;
        }
        const CobolLineInfo info = cobol_classify_line(line, formats.items[row]);
        if (info.directive || info.comment_line) continue;
        int col = info.code_start;
        CobolLspUnitToken token = {.line = (int)row, .first_on_line = true};
        while (cobol_lsp_lex_next(line, info.code_end, &col, &token.lex)) {
            array_push(&p->unit.tokens, token);
            token.first_on_line = false;
        }
        if (!token.first_on_line) {
            p->unit.last_code_line = (int)row;
            if (pending.lines.len) {
                *(PendingDoc *)intmap_put(&p->docs, row, NULL) = pending;
                array_push(&p->unit.doc_blocks, ((CobolLspDocSpan){pending.first, pending_last}));
                pending = (PendingDoc){0};
            }
        }
    }
    if (pending.lines.len) {
        array_push(&p->unit.doc_blocks, ((CobolLspDocSpan){pending.first, pending_last}));
        strlist_free(&pending.lines);
    }
    array_free(&formats);
}

static Str source_text(const CobolLspParsedUnit *unit, size_t first, size_t last) {
    Str source = STR_INIT;
    int prev_line = -1, prev_end = -1;
    for (size_t i = first; i <= last; i++) {
        const CobolLspUnitToken *token = &unit->tokens.items[i];
        if (prev_line >= 0 && (token->line != prev_line || token->lex.col > prev_end)) str_push(&source, ' ');
        str_append(&source, token->lex.text);
        prev_line = token->line;
        prev_end = token->lex.end_col;
    }
    Str squeezed = cobol_lsp_squeeze(str_view(&source));
    str_free(&source);
    return squeezed;
}

CobolLspDocText cobol_lsp_item_doc(const CobolLspUnitItem *item) {
    ARRAY(StrView) lines = {0};
    for (size_t i = 0; i < item->doc.len; i++) array_push(&lines, str_view(&item->doc.items[i]));
    CobolLspDocText doc = cobol_lsp_split_doc(lines.items, lines.len);
    array_free(&lines);
    return doc;
}

static void attach_doc(const UnitParser *p, const CobolLspUnitToken *token, CobolLspUnitItem *item) {
    if (!token->first_on_line) return;
    const PendingDoc *doc = intmap_get(&p->docs, (uint64_t)token->line);
    if (!doc) return;
    item->doc = copy_lines(&doc->lines);
    item->doc_line = doc->first;
    CobolLspDocText parsed = cobol_lsp_item_doc(item);
    for (size_t i = 0; i < parsed.calls.len; i++) strlist_push(&item->calls, str_view(&parsed.calls.items[i].name));
    if (item->calls.len) item->call_name = str_view(&item->calls.items[0]);
    cobol_lsp_doc_free(&parsed);
}

static void locate(CobolLspUnitItem *item, const CobolLspUnitToken *token) {
    item->line = token->line;
    item->col = token->lex.col;
    item->end_col = token->lex.end_col;
}

static void name_item(CobolLspUnitItem *item, const CobolLspUnitToken *token) {
    item->name = token->lex.text;
    item->key = str_view(&token->lex.value);
    locate(item, token);
}

static bool continues_level_clause(const CobolLspUnitToken *token) {
    static const char *const words[] = {
        "VALUE", "VALUES", "IS", "ARE", "TO", "THRU", "THROUGH", "OCCURS", "TIMES", "ALL", "FROM", "BY",
    };
    if (token->lex.kind != COBOL_LSP_WORD) return false;
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) {
        if (sv_eq_cstr(str_view(&token->lex.value), words[i])) return true;
    }
    return false;
}

static size_t sentence_end(const UnitParser *p, size_t first) {
    const CobolLspUnitToken *tokens = p->unit.tokens.items;
    size_t end = first;
    while (end < p->unit.tokens.len && tokens[end].lex.kind != COBOL_LSP_PERIOD) {
        const CobolLspUnitToken *token = &tokens[end];
        if (end > first && !p->procedure && token->first_on_line && token->lex.kind == COBOL_LSP_NUMBER &&
            cobol_lsp_valid_level(token->lex.text) && !continues_level_clause(&tokens[end - 1])) break;
        end++;
    }
    return end;
}

static void scan_sentence(UnitParser *p, size_t first, size_t end) {
    const CobolLspUnitToken *tokens = p->unit.tokens.items;
    for (size_t k = first; k + 1 < end; k++) {
        const CobolLspUnitToken *a = &tokens[k], *b = &tokens[k + 1];
        if (token_word(a, "COPY") && (b->lex.kind == COBOL_LSP_WORD || b->lex.kind == COBOL_LSP_STRING)) {
            const CobolLspUnitCopy copy = {
                .name = b->lex.kind == COBOL_LSP_STRING ? str_view(&b->lex.value) : b->lex.text,
                .line = b->line, .col = b->lex.col, .end_col = b->lex.end_col,
                .kw_line = a->line, .kw_col = a->lex.col, .kw_end_col = a->lex.end_col,
            };
            array_push(&p->unit.copies, copy);
        }
        if (a->lex.kind == COBOL_LSP_WORD && token_word(b, "DIVISION")) {
            p->procedure = token_word(a, "PROCEDURE");
            array_push(&p->unit.divisions, a->line);
            p->groups.len = 0;
        }
        if (token_word(a, "END") && (token_word(b, "PROGRAM") || token_word(b, "FUNCTION"))) p->procedure = false;
    }
}

static void append_item(UnitParser *p, CobolLspUnitItem item) {
    const int index = (int)p->unit.items.len;
    if (item.parent >= 0) array_push(&p->unit.items.items[item.parent].children, index);
    array_push(&p->unit.items, item);
}

static void parse_data_item(UnitParser *p, size_t first, size_t end, size_t last) {
    const CobolLspUnitToken *tokens = p->unit.tokens.items;
    const StrView digits = tokens[first].lex.text;
    int level = digits.ptr[0] - '0';
    if (digits.len == 2) level = level * 10 + digits.ptr[1] - '0';
    CobolLspUnitItem item = {.level = level, .end_line = tokens[last].line, .doc_line = -1, .parent = -1};
    locate(&item, &tokens[first]);
    size_t clause = first + 1;
    if (clause < end && tokens[clause].lex.kind == COBOL_LSP_WORD) {
        const CobolLspUnitToken *name = &tokens[clause];
        if (token_word(name, "FILLER")) {
            item.name = SV_LIT("FILLER");
            clause++;
        } else if (!cobol_is_keyword(str_view(&name->lex.value))) {
            name_item(&item, name);
            clause++;
        }
    }
    item.decl = source_text(&p->unit, first, last);
    if (clause < end) item.clauses = source_text(&p->unit, clause, end - 1);
    attach_doc(p, &tokens[first], &item);

    const int index = (int)p->unit.items.len;
    if (level >= 1 && level <= 49) {
        while (p->groups.len && p->unit.items.items[array_last(&p->groups)].level >= level) p->groups.len--;
        if (p->groups.len) item.parent = array_last(&p->groups);
        array_push(&p->groups, index);
        p->last_data = index;
    } else if (level == 88) {
        item.parent = p->last_data;
    } else if (level == 66) {
        if (p->groups.len) item.parent = p->groups.items[0];
    } else {
        p->groups.len = 0;
        p->last_data = level == 77 ? index : -1;
    }
    append_item(p, item);
}

static void parse_items(UnitParser *p) {
    const size_t count = p->unit.tokens.len;
    const CobolLspUnitToken *tokens = p->unit.tokens.items;
    for (size_t first = 0; first < count;) {
        const size_t end = sentence_end(p, first);
        if (end == first) {
            first++;
            continue;
        }
        // A token starting the next sentence can stand in for a missing period.
        const size_t last = end < count ? end : end - 1;
        scan_sentence(p, first, end);
        const CobolLspUnitToken *start = &tokens[first];
        const CobolLspUnitToken *next = end > first + 1 ? &tokens[first + 1] : NULL;
        if (!p->procedure && start->lex.kind == COBOL_LSP_NUMBER && cobol_lsp_valid_level(start->lex.text)) {
            parse_data_item(p, first, end, last);
        } else if (!p->procedure && next && next->lex.kind == COBOL_LSP_WORD &&
                   (token_word(start, "FD") || token_word(start, "SD"))) {
            CobolLspUnitItem item = {.level = -2, .end_line = tokens[last].line, .doc_line = -1, .parent = -1};
            name_item(&item, next);
            item.decl = source_text(&p->unit, first, last);
            attach_doc(p, start, &item);
            p->groups.len = 0;
            append_item(p, item);
        } else if (p->procedure && start->first_on_line && start->lex.kind == COBOL_LSP_WORD &&
                   !cobol_is_keyword(str_view(&start->lex.value)) &&
                   (!next || (end == first + 2 && token_word(next, "SECTION")))) {
            CobolLspUnitItem item = {.level = next ? -1 : 0, .doc_line = -1, .parent = -1};
            name_item(&item, start);
            item.decl = source_text(&p->unit, first, last);
            attach_doc(p, start, &item);
            const int index = (int)p->unit.items.len;
            if (item.level == -1) p->last_section = index;
            else item.parent = p->last_section;
            array_push(&p->headers, index);
            append_item(p, item);
        }
        first = end < count ? end + 1 : end;
    }
}

static void finish_items(UnitParser *p, const StrView *lines) {
    CobolLspParsedUnit *unit = &p->unit;
    // An uninterrupted run of level 78 constants shares its first item's documentation.
    for (size_t i = 1; i < unit->items.len; i++) {
        CobolLspUnitItem *item = &unit->items.items[i];
        const CobolLspUnitItem *prev = &unit->items.items[i - 1];
        if (item->level == 78 && prev->level == 78 && !item->doc.len && prev->doc.len &&
            item->line == prev->end_line + 1) {
            item->doc = copy_lines(&prev->doc);
            item->doc_shared = true;
        }
    }

    // A paragraph stops at the next header, a section at the next section.
    for (size_t i = 0; i < p->headers.len; i++) {
        CobolLspUnitItem *item = &unit->items.items[p->headers.items[i]];
        int end = unit->last_code_line;
        for (size_t j = i + 1; j < p->headers.len; j++) {
            const CobolLspUnitItem *next = &unit->items.items[p->headers.items[j]];
            if (item->level == 0 || next->level == -1) {
                end = (next->doc_line >= 0 ? next->doc_line : next->line) - 1;
                break;
            }
        }
        for (size_t j = 0; j < unit->divisions.len; j++) {
            const int division = unit->divisions.items[j];
            if (division > item->line && division - 1 < end) end = division - 1;
        }
        while (end > item->line && blank(lines[end])) end--;
        item->end_line = end > item->line ? end : item->line;
    }
}

static void build_index(CobolLspParsedUnit *unit) {
    strmap_init(&unit->index.names, sizeof(CobolLspIndices));
    strmap_init(&unit->index.calls, sizeof(CobolLspIndexedCall));
    for (size_t i = 0; i < unit->items.len; i++) {
        const CobolLspUnitItem *item = &unit->items.items[i];
        if (item->key.len) {
            CobolLspIndices *matches = strmap_put(&unit->index.names, item->key, NULL);
            array_push(matches, (int)i);
        }
        for (size_t j = 0; j < item->calls.len; j++) {
            const StrView name = str_view(&item->calls.items[j]);
            Str lower = str_from(name);
            for (size_t k = 0; k < lower.len; k++) lower.ptr[k] = (char)tolower((unsigned char)lower.ptr[k]);
            bool added;
            CobolLspIndexedCall *call = strmap_put(&unit->index.calls, str_view(&lower), &added);
            if (added) *call = (CobolLspIndexedCall){(int)i, str_from(name)};
            str_free(&lower);
        }
    }
}

CobolLspParsedUnit cobol_lsp_parse_unit(const StrView *lines, size_t count) {
    UnitParser parser = {.last_data = -1, .last_section = -1};
    intmap_init(&parser.docs, sizeof(PendingDoc));
    tokenize(&parser, lines, count);
    parse_items(&parser);
    finish_items(&parser, lines);
    build_index(&parser.unit);

    for (size_t i = 0; i < intmap_len(&parser.docs); i++) {
        PendingDoc *doc = intmap_value_at(&parser.docs, i);
        strlist_free(&doc->lines);
    }
    intmap_free(&parser.docs);
    array_free(&parser.groups);
    array_free(&parser.headers);
    return parser.unit;
}

void cobol_lsp_unit_index_free(CobolLspUnitIndex *index) {
    for (size_t i = 0; i < strmap_len(&index->names); i++) {
        CobolLspIndices *matches = strmap_value_at(&index->names, i);
        array_free(matches);
    }
    for (size_t i = 0; i < strmap_len(&index->calls); i++) {
        CobolLspIndexedCall *call = strmap_value_at(&index->calls, i);
        str_free(&call->name);
    }
    strmap_free(&index->names);
    strmap_free(&index->calls);
}

void cobol_lsp_unit_free(CobolLspParsedUnit *unit) {
    for (size_t i = 0; i < unit->tokens.len; i++) str_free(&unit->tokens.items[i].lex.value);
    for (size_t i = 0; i < unit->items.len; i++) {
        CobolLspUnitItem *item = &unit->items.items[i];
        str_free(&item->decl);
        str_free(&item->clauses);
        strlist_free(&item->doc);
        strlist_free(&item->calls);
        array_free(&item->children);
    }
    array_free(&unit->tokens);
    array_free(&unit->items);
    array_free(&unit->copies);
    array_free(&unit->divisions);
    array_free(&unit->doc_blocks);
    cobol_lsp_unit_index_free(&unit->index);
}

int cobol_lsp_unit_token_at(const CobolLspParsedUnit *unit, int line, int col) {
    size_t first = 0, last = unit->tokens.len;
    while (first < last) {
        const size_t mid = first + (last - first) / 2;
        if (unit->tokens.items[mid].line < line) first = mid + 1;
        else last = mid;
    }
    int touching = -1;
    for (size_t i = first; i < unit->tokens.len; i++) {
        const CobolLspUnitToken *token = &unit->tokens.items[i];
        if (token->line != line) break;
        if (col >= token->lex.col && col < token->lex.end_col) return (int)i;
        if (col == token->lex.end_col) touching = (int)i;
    }
    return touching;
}

int cobol_lsp_unit_copy_at(const CobolLspParsedUnit *unit, int line, int col) {
    for (size_t i = 0; i < unit->copies.len; i++) {
        const CobolLspUnitCopy *copy = &unit->copies.items[i];
        if (copy->line == line && col >= copy->col && col <= copy->end_col) return (int)i;
        if (copy->kw_line == line && col >= copy->kw_col && col < copy->kw_end_col) return (int)i;
    }
    return -1;
}
