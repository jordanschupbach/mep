#include "office_doc.h"
#include "sheet_doc.h"

// XLSX read/write -- Phase 2 (read) / part of Phase 4 (save-back) of
// NVIM_PARITY_PLAN.md's spreadsheet-pane phase. Same zip+XML approach as
// office_doc.c's DOCX support (a .xlsx is a ZIP of XML parts too):
// office_doc.h's office_read_zip_entry/office_write_zip_replacing_entries
// for the container, xml_doc.h (see PUGIXML_REMOVAL_PLAN.md) for the XML
// itself. Kept in its own translation unit, same reasoning as office_odt.c
// staying separate from office_doc.c.
//
// Scope matches sheet_doc.h's own documented exclusions -- no merged
// cells, cell styles/number formats (beyond the plain float/string/bool/
// formula distinction), frozen panes, or dates-as-a-real-type (a date/
// time cell's ISO value text loads as a Text literal, not parsed into
// anything date-arithmetic-aware). One real-world XLSX feature IS
// supported: shared formulas (<f t="shared">), since skipping them would
// silently blank out every non-master cell in a filled-down formula
// range -- too common in real files to treat as an acceptable v1 loss the
// way e.g. merged cells are.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "formula.h"
#include "xml_doc.h"

// Two's-complement int arithmetic (what the C++ original's overflowing
// position arithmetic produced), without the undefined behaviour.
static int wrap_add(int a, int b) { return (int)(unsigned)((unsigned)a + (unsigned)b); }
static int wrap_sub(int a, int b) { return (int)(unsigned)((unsigned)a - (unsigned)b); }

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

// Reads every <t> descendant's text within an <si> shared-string entry,
// concatenated -- handles both the simple <si><t>text</t></si> form and
// the rich-text-run form <si><r><t>run1</t></r><r><t>run2</t></r></si>
// (per-run formatting is discarded; sheet cells have no rich-text model).
/**
 * @brief Concatenates every <t> descendant's text within a shared-string <si> entry.
 * @param si The <si> XML node to read.
 * @param out Receives (appended) the entry's combined text.
 */
static void collect_shared_string_text(const XmlNode *si, Str *out) {
    for (size_t i = 0; i < nkids(si); i++) {
        const XmlNode *child = si->children[i];
        const char *name = xml_node_name(child);
        if (!strcmp(name, "t")) {
            str_append_cstr(out, xml_text_get(child));
        } else if (!strcmp(name, "r")) {
            const XmlNode *t = xml_node_child(child, "t");
            if (t) str_append_cstr(out, xml_text_get(t));
        }
    }
}

// Reads and parses a zip entry; false (doc left empty or partial) when it
// is missing or does not parse, with `desc` the parser's description.
static bool load_zip_xml(const unsigned char *bytes, size_t len, const char *name, XmlDocument *doc, bool *missing,
                         Str *desc) {
    Str data = STR_INIT;
    if (!office_read_zip_entry(bytes, len, name, &data)) {
        if (missing) *missing = true;
        return false;
    }
    if (missing) *missing = false;
    const bool ok = xml_document_load(doc, data.ptr, data.len, desc);
    str_free(&data);
    return ok;
}

// xl/sharedStrings.xml is optional (a workbook with no text cells at all
// may omit it entirely) -- an empty result here just means every text
// cell must be inlineStr instead, not a load failure.
/**
 * @brief Loads and parses xl/sharedStrings.xml into an index-ordered list of shared-string texts.
 * @param zip_bytes Pointer to the raw .xlsx (zip) file contents.
 * @param zip_len Length in bytes of the buffer pointed to by zip_bytes.
 * @param out Receives the shared strings in file order; empty if the part is absent or unparsable.
 */
static void parse_shared_strings(const unsigned char *zip_bytes, size_t zip_len, StrList *out) {
    XmlDocument doc;
    xml_document_init(&doc);
    if (load_zip_xml(zip_bytes, zip_len, "xl/sharedStrings.xml", &doc, NULL, NULL)) {
        const XmlNode *sst = xml_node_child(doc.root, "sst");
        for (size_t i = 0; i < nkids(sst); i++) {
            if (!node_named(sst->children[i], "si")) continue;
            Str s = STR_INIT;
            collect_shared_string_text(sst->children[i], &s);
            strlist_push(out, str_view(&s));
            str_free(&s);
        }
    }
    xml_document_free(&doc);
}

// Parses xl/workbook.xml (sheet name + r:id, in document order) joined
// with xl/_rels/workbook.xml.rels (r:id -> Target path) into an ordered
// sheet list. Tolerant, matching office_load_docx's own philosophy: a
// missing rels part or an unmatched r:id falls back to the conventional
// "worksheets/sheetN.xml" path (1-indexed by document order) rather than
// failing the whole load.
/**
 * @brief Parses xl/workbook.xml joined with xl/_rels/workbook.xml.rels into an ordered list of sheet name/zip-path pairs.
 * @param zip_bytes Pointer to the raw .xlsx (zip) file contents.
 * @param zip_len Length in bytes of the buffer pointed to by zip_bytes.
 * @param names Receives the sheet names in document order.
 * @param paths Receives the matching zip paths; an unmatched r:id or missing rels part falls back to a conventional "worksheets/sheetN.xml" path.
 * @param error Receives a message if xl/workbook.xml is missing, malformed, or has no <sheets> (the lists stay empty).
 */
static void parse_workbook_sheet_list(const unsigned char *zip_bytes, size_t zip_len, StrList *names, StrList *paths,
                                      Str *error) {
    XmlDocument doc;
    xml_document_init(&doc);
    bool missing = false;
    Str desc = STR_INIT;
    if (!load_zip_xml(zip_bytes, zip_len, "xl/workbook.xml", &doc, &missing, &desc)) {
        if (missing) {
            str_set(error, SV_LIT("not a valid .xlsx (missing xl/workbook.xml)"));
        } else {
            str_set(error, SV_LIT("malformed xl/workbook.xml: "));
            str_append(error, str_view(&desc));
        }
        str_free(&desc);
        xml_document_free(&doc);
        return;
    }
    str_free(&desc);
    const XmlNode *sheets_node = xml_node_child(xml_node_child(doc.root, "workbook"), "sheets");
    if (!sheets_node) {
        str_set(error, SV_LIT("xl/workbook.xml has no <sheets>"));
        xml_document_free(&doc);
        return;
    }

    StrMap rid_to_target;
    strmap_init(&rid_to_target, sizeof(Str));
    XmlDocument rels_doc;
    xml_document_init(&rels_doc);
    if (load_zip_xml(zip_bytes, zip_len, "xl/_rels/workbook.xml.rels", &rels_doc, NULL, NULL)) {
        const XmlNode *rels = xml_node_child(rels_doc.root, "Relationships");
        for (size_t i = 0; i < nkids(rels); i++) {
            const XmlNode *rel = rels->children[i];
            if (!node_named(rel, "Relationship")) continue;
            const char *id = attr_str(rel, "Id");
            const char *target = attr_str(rel, "Target");
            if (*id && *target) str_set((Str *)strmap_put(&rid_to_target, sv_from_cstr(id), NULL), sv_from_cstr(target));
        }
    }
    xml_document_free(&rels_doc);

    int fallback_index = 1;
    for (size_t i = 0; i < sheets_node->nchildren; i++) {
        const XmlNode *sheet_node = sheets_node->children[i];
        if (!node_named(sheet_node, "sheet")) continue;
        const char *rid = attr_str(sheet_node, "r:id");
        const Str *found = *rid ? (const Str *)strmap_get(&rid_to_target, sv_from_cstr(rid)) : NULL;
        Str target = STR_INIT;
        if (found) str_set(&target, str_view(found));
        else str_appendf(&target, "worksheets/sheet%d.xml", fallback_index);
        // Targets in workbook.xml.rels are relative to xl/ -- normalize
        // both a "worksheets/sheet1.xml" relative form and a
        // "/xl/worksheets/sheet1.xml" absolute form some producers use.
        if (sv_starts_with(str_view(&target), SV_LIT("/xl/"))) {
            str_erase(&target, 0, 1);
        } else if (!sv_starts_with(str_view(&target), SV_LIT("xl/"))) {
            str_insert(&target, 0, SV_LIT("xl/"));
        }
        const char *name = attr_str(sheet_node, "name");
        if (*name) {
            strlist_push_cstr(names, name);
        } else {
            char buf[32];
            snprintf(buf, sizeof buf, "Sheet%d", fallback_index);
            strlist_push_cstr(names, buf);
        }
        strlist_push(paths, str_view(&target));
        str_free(&target);
        fallback_index++;
    }
    for (size_t i = 0; i < strmap_len(&rid_to_target); i++) str_free((Str *)strmap_value_at(&rid_to_target, i));
    strmap_free(&rid_to_target);
    xml_document_free(&doc);
}

// One XLSX shared-formula group's master: the cell that carries the
// group's actual formula text (every other member cell's <f t="shared">
// has an `si` back-reference but no text of its own).
typedef struct SharedFormulaMaster {
    int row, col;
    Str formula;  // native syntax, no leading '='
} SharedFormulaMaster;

/**
 * @brief Populates one sheet's cells from a parsed worksheet XML document, resolving shared strings and expanding shared formulas.
 * @param doc Parsed worksheet XML document (its <worksheet><sheetData> is read).
 * @param wb Workbook whose sheet at sheet_index is populated.
 * @param sheet_index Index of the destination sheet in wb->sheets.
 * @param shared_strings Index-ordered shared-string table used to resolve t="s" cells.
 */
static void parse_xlsx_sheet_xml(const XmlDocument *doc, Workbook *wb, int sheet_index, const StrList *shared_strings) {
    const XmlNode *sheet_data = xml_node_child(xml_node_child(doc->root, "worksheet"), "sheetData");
    if (!sheet_data) return;

    IntMap shared_masters;  // si -> SharedFormulaMaster
    intmap_init(&shared_masters, sizeof(SharedFormulaMaster));
    int implicit_row = 0;

    for (size_t ri = 0; ri < sheet_data->nchildren; ri++) {
        const XmlNode *row_node = sheet_data->children[ri];
        if (!node_named(row_node, "row")) continue;
        int row = has_attr(row_node, "r") ? wrap_sub(xml_attr_as_int(row_node, xml_node_attribute(row_node, "r"), 0), 1)
                                          : implicit_row;
        if (row < 0) row = implicit_row;
        int implicit_col = 0;

        for (size_t ci = 0; ci < row_node->nchildren; ci++) {
            const XmlNode *c_node = row_node->children[ci];
            if (!node_named(c_node, "c")) continue;
            const char *r_attr = attr_str(c_node, "r");
            int col = implicit_col;
            if (*r_attr) {
                int pr_row = -1, pr_col = -1;
                bool row_abs = false, col_abs = false;
                if (!formula_parse_cell_address(sv_from_cstr(r_attr), &pr_row, &pr_col, &row_abs, &col_abs)) pr_col = -1;
                if (pr_col >= 0) col = pr_col;
            }
            implicit_col = wrap_add(col, 1);

            const XmlNode *f_node = xml_node_child(c_node, "f");
            const XmlNode *v_node = xml_node_child(c_node, "v");
            Str raw = STR_INIT;

            if (f_node) {
                const char *ftype = attr_str(f_node, "t");
                const char *ftext = xml_text_get(f_node);
                if (!strcmp(ftype, "shared")) {
                    const char *si_attr = attr_str(f_node, "si");
                    int si = *si_attr ? atoi(si_attr) : -1;
                    if (*ftext) {
                        if (si >= 0) {
                            bool added = false;
                            SharedFormulaMaster *m =
                                (SharedFormulaMaster *)intmap_put(&shared_masters, (uint64_t)si, &added);
                            if (added) m->formula = (Str)STR_INIT;
                            m->row = row;
                            m->col = col;
                            str_set(&m->formula, sv_from_cstr(ftext));
                        }
                        str_set(&raw, SV_LIT("="));
                        str_append_cstr(&raw, ftext);
                    } else if (si >= 0) {
                        const SharedFormulaMaster *m =
                            (const SharedFormulaMaster *)intmap_get(&shared_masters, (uint64_t)si);
                        if (m) {
                            Str parse_err = STR_INIT;
                            FormulaAst *ast = formula_parse(str_view(&m->formula), &parse_err);
                            str_free(&parse_err);
                            if (ast) {
                                FormulaAst *shifted = formula_shift_refs(ast, wrap_sub(row, m->row), wrap_sub(col, m->col));
                                Str ser = formula_serialize(shifted, /*ods_style=*/false);
                                str_set(&raw, SV_LIT("="));
                                str_append(&raw, str_view(&ser));
                                str_free(&ser);
                                formula_ast_free(shifted);
                                formula_ast_free(ast);
                            }
                        }
                        // No master seen yet (out-of-order/malformed) and no
                        // inline text of its own: falls through to the
                        // cached <v> below, same tolerance as any other
                        // unrecognized cell -- never fails the whole load.
                    }
                } else {
                    str_set(&raw, SV_LIT("="));
                    str_append_cstr(&raw, ftext);
                }
            }

            if (raw.len == 0) {
                const char *t = attr_str(c_node, "t");  // "" | "s" | "str" | "inlineStr" | "b" | "e" | "n"
                if (!strcmp(t, "s")) {
                    if (v_node) {
                        int idx = atoi(xml_text_get(v_node));
                        if (idx >= 0 && idx < (int)shared_strings->len) str_set(&raw, str_view(&shared_strings->items[idx]));
                    }
                } else if (!strcmp(t, "inlineStr")) {
                    const XmlNode *is = xml_node_child(c_node, "is");
                    if (is) {
                        str_clear(&raw);
                        collect_shared_string_text(is, &raw);
                    }
                } else if (!strcmp(t, "b")) {
                    // sheet_set_cell_raw's own literal parser treats bare
                    // "TRUE"/"FALSE" text as Text, not Bool (see
                    // sheet_doc.c's literal_value_from_text) -- wrapping as
                    // a trivial formula is the only way to get a real Bool
                    // kind out of it. Shows as "=TRUE"/"=FALSE" in the
                    // formula bar rather than bare "TRUE" -- a visible v1
                    // quirk, not a correctness bug (sheet_evaluate_cell
                    // still returns a genuine Bool either way).
                    if (v_node) str_set(&raw, !strcmp(xml_text_get(v_node), "1") ? SV_LIT("=TRUE") : SV_LIT("=FALSE"));
                } else {
                    // "str": a cached formula-string-result with no <f> of
                    // its own (rare); "e": a raw error token ("#DIV/0!")
                    // with no backing formula. Both stored as plain text --
                    // there's no formula to re-derive a real Error/live
                    // value from. "n" or no `t` at all: plain number,
                    // verbatim.
                    if (v_node) str_set(&raw, sv_from_cstr(xml_text_get(v_node)));
                }
            }

            if (raw.len) sheet_set_cell_raw(wb, sheet_index, row, col, str_view(&raw));
            str_free(&raw);
        }
        implicit_row = wrap_add(row, 1);
    }
    for (size_t i = 0; i < intmap_len(&shared_masters); i++)
        str_free(&((SharedFormulaMaster *)intmap_value_at(&shared_masters, i))->formula);
    intmap_free(&shared_masters);
}

/**
 * @brief Writes a computed SheetValue's cached representation (a <v>, and a type attribute for bool/text/error) onto a <c> XML node.
 * @param c_node The <c> node to write attributes/children onto.
 * @param v The value to write (a formula's evaluated result, or a literal's own value).
 */
static void write_xlsx_cached_value(XmlNode *c_node, const SheetValue *v) {
    Str f = sheet_format_value(v);
    switch (v->kind) {
    case SHEET_CELL_NUMBER: xml_text_set(xml_node_append_element(c_node, "v"), str_cstr(&f)); break;
    case SHEET_CELL_BOOL:
        set_attr(c_node, "t", "b");
        xml_text_set(xml_node_append_element(c_node, "v"), v->boolean ? "1" : "0");
        break;
    case SHEET_CELL_TEXT:
        set_attr(c_node, "t", "str");
        xml_text_set(xml_node_append_element(c_node, "v"), str_cstr(&v->text));
        break;
    case SHEET_CELL_ERROR:
        set_attr(c_node, "t", "e");
        xml_text_set(xml_node_append_element(c_node, "v"), str_cstr(&f));
        break;
    default:
        break;  // Empty: no <v>, matching a blank computed result
    }
    str_free(&f);
}

// Rebuilds `sheet_data`'s <row>/<c> children from `wb->sheets[sheet_index]`.
// Text cells are written as inlineStr (an XML-inline value directly on the
// cell) rather than shared strings -- avoids also having to grow/rewrite
// xl/sharedStrings.xml's index and count attributes in lockstep on every
// save; a real, if slightly larger-than-necessary, tradeoff Excel/LO both
// read back correctly regardless.
/**
 * @brief Appends one <row>/<c> per non-empty row/cell in a sheet, writing formulas (as inline <f>/<v>), numbers, and text/error literals (as inlineStr).
 * @param wb Workbook whose sheet at sheet_index is serialized (formula cells are evaluated to get their cached value).
 * @param sheet_index Index of the source sheet in wb->sheets.
 * @param sheet_data The <sheetData> XML node to append rows/cells to.
 */
static void serialize_xlsx_sheet_data(Workbook *wb, int sheet_index, XmlNode *sheet_data) {
    const Sheet *sh = &wb->sheets.items[sheet_index];
    for (int r = 0; r <= sh->max_row; r++) {
        bool row_has_content = false;
        for (int c = 0; c <= sh->max_col; c++) {
            if (sheet_find_cell(sh, r, c)) {
                row_has_content = true;
                break;
            }
        }
        if (!row_has_content) continue;  // sparse: <row> elements needn't be contiguous per the OOXML schema

        XmlNode *row_node = xml_node_append_element(sheet_data, "row");
        char rbuf[16];
        snprintf(rbuf, sizeof rbuf, "%d", r + 1);
        set_attr(row_node, "r", rbuf);

        for (int c = 0; c <= sh->max_col; c++) {
            const Cell *cell = sheet_find_cell(sh, r, c);
            if (!cell) continue;
            XmlNode *c_node = xml_node_append_element(row_node, "c");
            Str addr = formula_cell_address_to_string(r, c);
            set_attr(c_node, "r", str_cstr(&addr));
            str_free(&addr);

            if (cell->kind == SHEET_CELL_FORMULA) {
                SheetValue v;
                sheet_evaluate_cell(wb, sheet_index, r, c, &v);
                Str formula_text = str_from(sv_tail(str_view(&cell->raw), 1));  // strip leading '='
                xml_text_set(xml_node_append_element(c_node, "f"), str_cstr(&formula_text));
                str_free(&formula_text);
                write_xlsx_cached_value(c_node, &v);
                sheet_value_free(&v);
            } else if (cell->kind == SHEET_CELL_NUMBER) {
                Str f = sheet_format_value(&cell->cached);
                xml_text_set(xml_node_append_element(c_node, "v"), str_cstr(&f));
                str_free(&f);
            } else {
                // Text, or the rare Error-kind literal (an unparsable
                // "=..." raw from sheet_set_cell_raw's own failure path) --
                // either way, preserved verbatim as inline display text so
                // nothing is silently dropped on save.
                set_attr(c_node, "t", "inlineStr");
                xml_text_set(xml_node_append_element(xml_node_append_element(c_node, "is"), "t"), str_cstr(&cell->raw));
            }
        }
    }
}

bool sheet_load_xlsx(const unsigned char *bytes, size_t len, Workbook *out, Str *error) {
    StrList names = STRLIST_INIT, paths = STRLIST_INIT;
    parse_workbook_sheet_list(bytes, len, &names, &paths, error);
    if (names.len == 0) {
        if (error->len == 0) str_set(error, SV_LIT("xl/workbook.xml declares no sheets"));
        strlist_free(&names);
        strlist_free(&paths);
        return false;
    }
    StrList shared_strings = STRLIST_INIT;
    parse_shared_strings(bytes, len, &shared_strings);

    sheet_workbook_clear_sheets(out);
    strlist_free(&out->xlsx_sheet_paths);
    str_set(&out->source_format, SV_LIT("xlsx"));
    for (size_t i = 0; i < names.len; i++) {
        sheet_workbook_add_sheet(out, str_view(&names.items[i]));
        strlist_push(&out->xlsx_sheet_paths, str_view(&paths.items[i]));
    }

    for (size_t i = 0; i < names.len; i++) {
        XmlDocument doc;
        xml_document_init(&doc);
        // Tolerant: skip an unreadable or unparsable sheet part.
        if (load_zip_xml(bytes, len, str_cstr(&paths.items[i]), &doc, NULL, NULL))
            parse_xlsx_sheet_xml(&doc, out, (int)i, &shared_strings);
        xml_document_free(&doc);
    }
    strlist_free(&shared_strings);
    strlist_free(&names);
    strlist_free(&paths);
    return true;
}

static const char *const kSheetDataAnchors[] = {"sheetCalcPr", "sheetProtection", "mergeCells", "conditionalFormatting",
                                                "dataValidations", "hyperlinks", "pageMargins", "pageSetup",
                                                "headerFooter"};

bool sheet_save_xlsx(Workbook *wb, const unsigned char *original_bytes, size_t original_len, Str *out, Str *error) {
    if (wb->sheets.len != wb->xlsx_sheet_paths.len) {
        str_set(error, SV_LIT("internal error: sheet count doesn't match the workbook's own zip-path list"));
        return false;
    }
    ZipEntries entries = {NULL, 0, 0};
    for (size_t i = 0; i < wb->sheets.len; i++) {
        const Str *path = &wb->xlsx_sheet_paths.items[i];
        XmlDocument doc;
        xml_document_init(&doc);
        bool missing = false;
        Str desc = STR_INIT;
        if (!load_zip_xml(original_bytes, original_len, str_cstr(path), &doc, &missing, &desc)) {
            if (missing) {
                str_set(error, SV_LIT("missing worksheet part: "));
                str_append(error, str_view(path));
            } else {
                str_set(error, SV_LIT("malformed "));
                str_append(error, str_view(path));
                str_append_cstr(error, ": ");
                str_append(error, str_view(&desc));
            }
            str_free(&desc);
            xml_document_free(&doc);
            zip_entries_free(&entries);
            return false;
        }
        str_free(&desc);
        XmlNode *worksheet = xml_node_child(doc.root, "worksheet");
        if (!worksheet) {
            str_set(error, str_view(path));
            str_append_cstr(error, " has no <worksheet>");
            xml_document_free(&doc);
            zip_entries_free(&entries);
            return false;
        }

        XmlNode *sheet_data = xml_node_child(worksheet, "sheetData");
        if (sheet_data) {
            // Reparse-and-replace-children-in-place (not remove+reinsert
            // the node itself) keeps <sheetData>'s required position
            // between <cols>/<sheetFormatPr> and <mergeCells>/
            // <pageMargins>/etc. correct for free -- same convention as
            // office_save_docx's own <w:body> child-replacement.
            XmlNode *child;
            while ((child = xml_node_first_child(sheet_data)) != NULL) xml_node_remove_child(sheet_data, child);
        } else {
            const XmlNode *anchor = NULL;
            for (size_t k = 0; k < worksheet->nchildren && !anchor; k++) {
                const char *name = xml_node_name(worksheet->children[k]);
                for (size_t a = 0; a < sizeof kSheetDataAnchors / sizeof kSheetDataAnchors[0]; a++)
                    if (!strcmp(name, kSheetDataAnchors[a])) {
                        anchor = worksheet->children[k];
                        break;
                    }
            }
            sheet_data = anchor ? xml_node_insert_element_before(worksheet, "sheetData", anchor)
                                : xml_node_append_element(worksheet, "sheetData");
        }

        serialize_xlsx_sheet_data(wb, (int)i, sheet_data);

        Str ss = STR_INIT;
        xml_document_save(&doc, &ss);
        xml_document_free(&doc);
        zip_entries_push(&entries, str_view(path), str_view(&ss), false);
        str_free(&ss);
    }
    const bool ok = office_write_zip_replacing_entries(original_bytes, original_len, entries.items, entries.len, out, error);
    zip_entries_free(&entries);
    return ok;
}
