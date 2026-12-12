#include "office_doc.h"
#include "sheet_doc.h"

// ODS read/write -- Phase 3 (read) / part of Phase 4 (save-back) of
// NVIM_PARITY_PLAN.md's spreadsheet-pane phase. Same content.xml-inside-
// a-ZIP shape as office_odt.c's ODT support (table:table/table:table-row/
// table:table-cell instead of office:text/text:p), reusing the same
// office_read_zip_entry/office_write_zip_replacing_entry (office_doc.h) +
// xml_doc.h pairing.
//
// The one real translation problem ODS has that XLSX doesn't: ODF
// formulas use a different textual syntax entirely (`of:=SUM([.A1:.A10])`,
// `;`-separated arguments, bracketed `[Sheet.Cell]` references) from what
// this engine's own formula.c parses. translate_ods_formula/
// translate_ods_bracket_ref below convert ODF syntax -> this engine's
// native syntax on load; formula_serialize(ast, /*ods_style=*/true)
// (formula.c) does the reverse on save, so this file never has to
// re-implement a second formula grammar of its own -- it only ever
// transforms text around an actual parsed AST.
//
// Scope matches sheet_doc.h's own documented exclusions -- no merged
// cells, cell styles/number formats, frozen panes, or dates-as-a-real-type
// (a date/time cell's ISO value text loads as a Text literal). A
// non-empty cell inside a `table:number-columns-repeated`/
// `table:number-rows-repeated` run (ODF's compact way to say "this exact
// cell/row repeats N times", almost always used only for *empty* trailing
// padding in real files) is written to the first `min(repeat, 10000)`
// columns/rows and no further -- a real, documented v1 loss for the
// (extremely rare in practice) case of a *non-empty* cell/row genuinely
// marked repeated, guarding against materializing a sparse-map-breaking
// number of cells the way sheet_doc.c's own SUM(A1:A1048576) guard does.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "formula.h"
#include "xml_doc.h"

// Two's-complement int addition (what the C++ original's overflowing
// position sums produced), without the undefined behaviour.
static int wrap_add(int a, int b) { return (int)(unsigned)((unsigned)a + (unsigned)b); }

static bool node_named(const XmlNode *c, const char *name) {
    return c->type == XML_NODE_ELEMENT && sv_eq(str_view(&c->name), sv_from_cstr(name));
}
static size_t nkids(const XmlNode *n) { return n ? n->nchildren : 0; }
static const char *attr_str(const XmlNode *n, const char *name) {
    return xml_attr_as_string(n, xml_node_attribute(n, name), "");
}
static bool has_attr(const XmlNode *n, const char *name) { return xml_attr_valid(n, xml_node_attribute(n, name)); }
static void set_attr(XmlNode *n, const char *name, const char *value) {
    xml_attr_set_value(n, xml_node_append_attribute(n, name), value);
}
static void append_text_child(XmlNode *n, const char *name, const char *text) {
    xml_text_set(xml_node_append_element(n, name), text);
}

/**
 * @brief Reports whether a sheet name needs single-quoting to lex correctly in this engine's native formula syntax.
 * @param name Sheet name to check.
 * @return True if name is non-empty and contains a character other than alphanumerics, '_', or '$'.
 */
static bool needs_native_quote(StrView name) {
    for (size_t i = 0; i < name.len; i++) {
        const char c = name.ptr[i];
        if (!(isalnum((unsigned char)c) || c == '_' || c == '$')) return true;
    }
    return false;
}

// One bracketed ODF reference's inner text (no surrounding `[` `]`) --
// "SheetName.A1" / ".A1" (this sheet) / "$SheetName.$A$1" (ODF's inert
// sheet-absolute `$`) -- translated into this engine's own
// "SheetName!A1" / "A1" syntax. An already-single-quoted sheet name
// ('My Sheet'.A1, from a name containing a space or other special
// character) is valid input to this engine's own lexer verbatim
// (formula.c's quoted-identifier lexing) and passed through as-is; an
// unquoted name that itself needs quoting to lex correctly natively
// (same characters, just not pre-quoted by this particular producer) gets
// quoted here instead.
/**
 * @brief Appends one bracketed ODF reference's inner text, translated into this engine's native "Sheet!Cell"/"Cell" syntax.
 * @param part ODF reference text with no surrounding brackets, e.g. "SheetName.A1", ".A1", or "$SheetName.$A$1".
 * @param out Receives part translated to native syntax, or part unchanged if it has no '.' (malformed).
 */
static void translate_ods_ref_part(StrView part, Str *out) {
    size_t dot = SV_NPOS;
    for (size_t i = part.len; i > 0; i--)
        if (part.ptr[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    if (dot == SV_NPOS) {  // malformed -- pass through rather than drop
        str_append(out, part);
        return;
    }
    StrView sheet = sv_sub(part, 0, dot);
    StrView cell = sv_tail(part, dot + 1);
    if (sheet.len && sheet.ptr[0] == '$') sheet = sv_tail(sheet, 1);
    if (sheet.len == 0) {
        str_append(out, cell);
        return;
    }
    const bool quote = sheet.ptr[0] != '\'' && needs_native_quote(sheet);
    if (quote) str_push(out, '\'');
    str_append(out, sheet);
    if (quote) str_push(out, '\'');
    str_push(out, '!');
    str_append(out, cell);
}

// A range's end side ("Sheet.A1:.B5" or "Sheet.A1:Sheet.B5") only ever
// needs its bare cell address -- this engine's own range grammar
// (formula.c) always inherits the start ref's sheet for the end side, the
// same convention ODF ranges themselves follow in every producer
// actually observed (the end side's own sheet qualifier, when present at
// all, always matches the start's).
/**
 * @brief Appends one bracketed ODF reference (single cell or range) translated into this engine's native reference syntax.
 * @param inner ODF reference text with no surrounding brackets, e.g. "Sheet.A1:.B5" or "Sheet.A1:Sheet.B5".
 * @param out Receives the translated single-cell reference, or "start:end_cell" for a range.
 */
static void translate_ods_bracket_ref(StrView inner, Str *out) {
    size_t colon = sv_find_char(inner, ':', 0);
    if (colon == SV_NPOS) {
        translate_ods_ref_part(inner, out);
        return;
    }
    translate_ods_ref_part(sv_sub(inner, 0, colon), out);
    StrView end_part = sv_tail(inner, colon + 1);
    size_t end_dot = sv_rfind_char(end_part, '.');
    str_push(out, ':');
    str_append(out, end_dot == SV_NPOS ? end_part : sv_tail(end_part, end_dot + 1));
}

// Strips the "of:=" / "oooc:=" namespace prefix, translates every
// bracketed `[...]` reference, and turns `;` argument separators into
// this engine's `,` -- all in one left-to-right scan that tracks whether
// it's inside a string literal (so a `;` or `[` that happens to appear
// inside a quoted formula string is left untouched). Returns "" (caller
// falls back to the cell's cached value) if `text` has no '=' at all.
/**
 * @brief Converts an ODF formula's raw text ("of:=..."/"oooc:=...") into this engine's native formula syntax.
 * @param text Full formula cell text, including the "of:="/"oooc:=" namespace prefix.
 * @return The translated formula text (no leading '='/prefix); "" if text has no '=' at all (the caller frees it).
 */
static Str translate_ods_formula(StrView text) {
    Str out = STR_INIT;
    size_t eq = sv_find_char(text, '=', 0);
    if (eq == SV_NPOS) return out;
    StrView s = sv_tail(text, eq + 1);
    bool in_string = false;
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (in_string) {
            str_push(&out, c);
            if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
            str_push(&out, c);
            continue;
        }
        if (c == ';') {
            str_push(&out, ',');
            continue;
        }
        if (c == '[') {
            size_t close = sv_find_char(s, ']', i);
            if (close == SV_NPOS) break;  // malformed -- stop, return what's translated so far
            translate_ods_bracket_ref(sv_sub(s, i + 1, close - i - 1), &out);
            i = close;
            continue;
        }
        str_push(&out, c);
    }
    return out;
}

// A single <table:table-cell>'s content as this engine's raw cell text
// ("" if genuinely empty). Formula cells always re-derive their value
// live from the translated formula text (never trust the file's own
// cached office:value/text:p for a formula cell -- same "recompute, don't
// trust a stale cache" discipline sheet_evaluate_cell itself follows).
/**
 * @brief Extracts a <table:table-cell>'s content as this engine's raw cell text (a formula, a literal value, or paragraph text).
 * @param cell The <table:table-cell> XML node to read.
 * @return The cell's raw text: "=..." if it carries a formula, the literal value/text for a recognized value-type, or the joined <text:p> paragraph text otherwise; "" if genuinely empty (the caller frees it).
 */
static Str ods_cell_raw_text(const XmlNode *cell) {
    if (has_attr(cell, "table:formula")) {
        Str translated = translate_ods_formula(sv_from_cstr(attr_str(cell, "table:formula")));
        if (translated.len) {
            Str r = str_from_cstr("=");
            str_append(&r, str_view(&translated));
            str_free(&translated);
            return r;
        }
        str_free(&translated);
    }

    const char *vtype = attr_str(cell, "office:value-type");
    if (!strcmp(vtype, "float") || !strcmp(vtype, "percentage") || !strcmp(vtype, "currency")) {
        if (has_attr(cell, "office:value")) return str_from_cstr(attr_str(cell, "office:value"));
    } else if (!strcmp(vtype, "boolean")) {
        // See sheet_xlsx.c's identical comment on its own "b"-type
        // branch -- sheet_set_cell_raw's literal parser never produces a
        // real Bool from bare "TRUE"/"FALSE" text, so this wraps as a
        // trivial formula instead.
        return str_from_cstr(!strcmp(attr_str(cell, "office:boolean-value"), "true") ? "=TRUE" : "=FALSE");
    } else if (!strcmp(vtype, "date")) {
        if (has_attr(cell, "office:date-value")) return str_from_cstr(attr_str(cell, "office:date-value"));
    } else if (!strcmp(vtype, "time")) {
        if (has_attr(cell, "office:time-value")) return str_from_cstr(attr_str(cell, "office:time-value"));
    }

    // "string" value-type, or no recognized value-type at all -- fall
    // back to the cell's own displayed text, joining multiple <text:p>
    // paragraphs (a genuinely multi-line cell) with '\n'.
    Str text = STR_INIT;
    bool first = true;
    for (size_t i = 0; i < nkids(cell); i++) {
        const XmlNode *p = cell->children[i];
        if (!node_named(p, "text:p")) continue;
        if (!first) str_push(&text, '\n');
        str_append_cstr(&text, xml_text_get(p));
        first = false;
    }
    return text;
}

static int max_int(int a, int b) { return a < b ? b : a; }

/**
 * @brief Populates one sheet's cells from a parsed <table:table>'s rows, expanding repeated (but non-empty) rows/columns.
 * @param table The <table:table> XML node to read.
 * @param wb Workbook whose sheet at sheet_index is populated.
 * @param sheet_index Index of the destination sheet in wb->sheets.
 */
static void parse_ods_table(const XmlNode *table, Workbook *wb, int sheet_index) {
    int row = 0;
    for (size_t i = 0; i < nkids(table); i++) {
        const XmlNode *row_node = table->children[i];
        if (!node_named(row_node, "table:table-row")) continue;
        int row_repeat =
            max_int(1, xml_attr_as_int(row_node, xml_node_attribute(row_node, "table:number-rows-repeated"), 1));
        int col = 0;
        for (size_t j = 0; j < row_node->nchildren; j++) {
            const XmlNode *cell_node = row_node->children[j];
            if (!node_named(cell_node, "table:table-cell")) continue;
            int col_repeat = max_int(
                1, xml_attr_as_int(cell_node, xml_node_attribute(cell_node, "table:number-columns-repeated"), 1));
            Str raw = ods_cell_raw_text(cell_node);
            if (raw.len) {
                int fanout = col_repeat < 10000 ? col_repeat : 10000;
                for (int k = 0; k < fanout; k++) sheet_set_cell_raw(wb, sheet_index, row, wrap_add(col, k), str_view(&raw));
            }
            str_free(&raw);
            col = wrap_add(col, col_repeat);
        }
        row = wrap_add(row, row_repeat);
    }
}

/**
 * @brief Writes a computed SheetValue's cached representation onto a <table:table-cell> XML node.
 * @param cell_node The <table:table-cell> node to write attributes/children onto.
 * @param v The value to write (a formula's evaluated result, or a literal's own value).
 */
static void write_ods_cached_value(XmlNode *cell_node, const SheetValue *v) {
    Str f = sheet_format_value(v);
    switch (v->kind) {
    case SHEET_CELL_NUMBER:
        set_attr(cell_node, "office:value-type", "float");
        set_attr(cell_node, "office:value", str_cstr(&f));
        append_text_child(cell_node, "text:p", str_cstr(&f));
        break;
    case SHEET_CELL_BOOL:
        set_attr(cell_node, "office:value-type", "boolean");
        set_attr(cell_node, "office:boolean-value", v->boolean ? "true" : "false");
        append_text_child(cell_node, "text:p", v->boolean ? "TRUE" : "FALSE");
        break;
    case SHEET_CELL_TEXT:
        set_attr(cell_node, "office:value-type", "string");
        append_text_child(cell_node, "text:p", str_cstr(&v->text));
        break;
    case SHEET_CELL_ERROR:
        set_attr(cell_node, "office:value-type", "string");
        append_text_child(cell_node, "text:p", str_cstr(&f));
        break;
    default:
        break;  // Empty: bare <table:table-cell/>, matching a blank computed result
    }
    str_free(&f);
}

/**
 * @brief Appends one <table:table-row>/<table:table-cell> per used cell in a sheet, writing formulas, numbers, and text/error literals.
 * @param wb Workbook whose sheet at sheet_index is serialized (formula cells are evaluated to get their cached value).
 * @param sheet_index Index of the source sheet in wb->sheets.
 * @param table The <table:table> XML node to append rows/cells to.
 */
static void serialize_ods_table(Workbook *wb, int sheet_index, XmlNode *table) {
    for (int r = 0; r <= wb->sheets.items[sheet_index].max_row; r++) {
        XmlNode *row_node = xml_node_append_element(table, "table:table-row");
        for (int c = 0; c <= wb->sheets.items[sheet_index].max_col; c++) {
            const Cell *cell = sheet_find_cell(&wb->sheets.items[sheet_index], r, c);
            XmlNode *cell_node = xml_node_append_element(row_node, "table:table-cell");
            if (!cell || cell->kind == SHEET_CELL_EMPTY) continue;

            if (cell->kind == SHEET_CELL_FORMULA) {
                // The formula is always valid here -- a formula that
                // failed to parse gets SHEET_CELL_ERROR instead
                // (sheet_set_cell_raw), not FORMULA.
                Str ods_formula = str_from_cstr("of:=");
                Str ser = formula_serialize(sheet_cell_formula(cell), /*ods_style=*/true);
                str_append(&ods_formula, str_view(&ser));
                str_free(&ser);
                set_attr(cell_node, "table:formula", str_cstr(&ods_formula));
                str_free(&ods_formula);
                SheetValue v;
                sheet_evaluate_cell(wb, sheet_index, r, c, &v);
                write_ods_cached_value(cell_node, &v);
                sheet_value_free(&v);
            } else if (cell->kind == SHEET_CELL_NUMBER) {
                Str f = sheet_format_value(&cell->cached);
                set_attr(cell_node, "office:value-type", "float");
                set_attr(cell_node, "office:value", str_cstr(&f));
                append_text_child(cell_node, "text:p", str_cstr(&f));
                str_free(&f);
            } else {
                // Text, or the rare Error-kind literal (an unparsable
                // "=..." raw) -- preserved verbatim as plain display text.
                set_attr(cell_node, "office:value-type", "string");
                append_text_child(cell_node, "text:p", str_cstr(&cell->raw));
            }
        }
    }
}

// Reads and parses content.xml; on success *spreadsheet is its
// <office:spreadsheet>. False with `error` set otherwise.
static bool load_content(const unsigned char *bytes, size_t len, XmlDocument *doc, XmlNode **spreadsheet, Str *error) {
    Str content = STR_INIT;
    if (!office_read_zip_entry(bytes, len, "content.xml", &content)) {
        str_set(error, SV_LIT("not a valid .ods (missing content.xml)"));
        return false;
    }
    Str desc = STR_INIT;
    const bool ok = xml_document_load(doc, content.ptr, content.len, &desc);
    str_free(&content);
    if (!ok) {
        str_set(error, SV_LIT("malformed content.xml: "));
        str_append(error, str_view(&desc));
        str_free(&desc);
        return false;
    }
    str_free(&desc);
    *spreadsheet = xml_node_child(
        xml_node_child(xml_node_child(doc->root, "office:document-content"), "office:body"), "office:spreadsheet");
    if (!*spreadsheet) {
        str_set(error, SV_LIT("content.xml has no <office:spreadsheet>"));
        return false;
    }
    return true;
}

bool sheet_load_ods(const unsigned char *bytes, size_t len, Workbook *out, Str *error) {
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *spreadsheet = NULL;
    if (!load_content(bytes, len, &doc, &spreadsheet, error)) {
        xml_document_free(&doc);
        return false;
    }

    sheet_workbook_clear_sheets(out);
    strlist_free(&out->xlsx_sheet_paths);
    str_set(&out->source_format, SV_LIT("ods"));

    int sheet_index = 0;
    for (size_t i = 0; i < spreadsheet->nchildren; i++) {
        const XmlNode *table = spreadsheet->children[i];
        if (!node_named(table, "table:table")) continue;
        const char *name = attr_str(table, "table:name");
        if (*name) {
            sheet_workbook_add_sheet(out, sv_from_cstr(name));
        } else {
            char buf[32];
            snprintf(buf, sizeof buf, "Sheet%d", sheet_index + 1);
            sheet_workbook_add_sheet(out, sv_from_cstr(buf));
        }
        parse_ods_table(table, out, sheet_index);
        sheet_index++;
    }
    xml_document_free(&doc);
    if (out->sheets.len == 0) {
        str_set(error, SV_LIT("content.xml has no <table:table>"));
        return false;
    }
    return true;
}

bool sheet_save_ods(Workbook *wb, const unsigned char *original_bytes, size_t original_len, Str *out, Str *error) {
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *spreadsheet = NULL;
    if (!load_content(original_bytes, original_len, &doc, &spreadsheet, error)) {
        xml_document_free(&doc);
        return false;
    }

    size_t ntables = 0;
    for (size_t i = 0; i < spreadsheet->nchildren; i++)
        if (node_named(spreadsheet->children[i], "table:table")) ntables++;
    if (ntables != wb->sheets.len) {
        str_set(error, SV_LIT("sheet count changed since load (not supported in v1)"));
        xml_document_free(&doc);
        return false;
    }

    int index = 0;
    for (size_t i = 0; i < spreadsheet->nchildren; i++) {
        XmlNode *table = spreadsheet->children[i];
        if (!node_named(table, "table:table")) continue;
        // Removes only <table:table-row> children -- <table:table-column>
        // definitions and any other structural children stay untouched
        // and, since rows always come last in the ODF schema's own content
        // model for table:table, appending fresh rows below still lands
        // in a valid position.
        XmlNode *child;
        while ((child = xml_node_child(table, "table:table-row")) != NULL) xml_node_remove_child(table, child);
        serialize_ods_table(wb, index, table);
        index++;
    }

    Str ss = STR_INIT;
    xml_document_save(&doc, &ss);
    xml_document_free(&doc);
    const bool ok = office_write_zip_replacing_entry(original_bytes, original_len, "content.xml", str_view(&ss), out, error);
    str_free(&ss);
    return ok;
}
