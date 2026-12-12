#include "pdf_outline.h"

#include <stdint.h>

#include "base/array.h"

// Appends `cp`'s UTF-8 encoding to `out` -- same small helper shape as
// pdf_font.c's own append_utf8 (duplicated rather than shared: both are
// a handful of lines, and this codebase's own established convention
// throughout the PDF engine is that file-local helpers
// this small stay local rather than growing a shared-utility header for
// them -- see pdf_font.c's own CMap tokenizer, which duplicated ideas
// from pdf_content.c's tokenizer the same way).
static void append_utf8(Str *out, uint32_t cp) {
    if (cp <= 0x7F) {
        str_push(out, (char)cp);
    } else if (cp <= 0x7FF) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

// Decodes a /Title string: UTF-16BE (spec 7.9.2.2, signaled by a leading
// U+FEFF byte-order-mark 0xFE 0xFF) if present, including surrogate
// pairs for supplementary-plane titles; otherwise PDFDocEncoded, treated
// here as already-ASCII-compatible bytes -- a Scoping simplification
// (true PDFDocEncoding remaps a handful of codepoints above 0x7F to
// symbols/accented Latin characters that differ from raw Latin-1), but
// the overwhelming majority of real bookmark titles are plain ASCII, and
// this degrades to "a few wrong bytes in a title," never a crash or a
// dropped bookmark.
static Str decode_title(StrView raw) {
    const unsigned char *b = (const unsigned char *)raw.ptr;
    if (raw.len < 2 || b[0] != 0xFE || b[1] != 0xFF) return str_from(raw);
    Str out = STR_INIT;
    for (size_t i = 2; i + 1 < raw.len; i += 2) {
        uint32_t cp = ((uint32_t)b[i] << 8) | (uint32_t)b[i + 1];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < raw.len) {
            uint32_t lo = ((uint32_t)b[i + 2] << 8) | (uint32_t)b[i + 3];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        append_utf8(&out, cp);
    }
    return out;
}

// `obj` itself, or what it references, into `*out`.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

// Depth-first search of one /Root/Names/Dests name-tree node (spec
// 7.9.6) for `name`, writing the matching value to `*out` and returning
// true on success. An intermediate node has /Kids (array of refs to more
// nodes); a leaf has /Names (a flat [name1 value1 name2 value2 ...]
// array). Every real name tree is supposed to keep each node's /Limits
// sorted so a lookup could binary-search/prune by range, but this walks
// every kid unconditionally instead: outline-sized name trees (a few
// hundred entries at most, one per section/figure/table a document
// cross-references) make that optimization not worth the extra code, and
// a tree that violates its own /Limits invariant still resolves
// correctly this way instead of silently missing the entry. `depth` caps
// recursion the same way walk_outline's own does, against a
// pathological/corrupt /Kids cycle.
static bool find_named_dest_rec(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *node,
                                StrView name, int depth, PdfObj *out) {
    if (depth > 64) return false;
    const PdfObj *kids = pdf_obj_find(node, "Kids");
    if (kids) {
        if (!pdf_obj_is_array(kids)) return false;
        for (size_t i = 0; i < kids->array_val.len; ++i) {
            const PdfObj *kid_ref = &kids->array_val.items[i];
            if (!pdf_obj_is_reference(kid_ref)) continue;
            PdfObj kid = PDF_OBJ_INIT;
            pdf_xref_resolve_object(data, len, table, kid_ref->ref_val.num, kid_ref->ref_val.gen, &kid);
            bool found = pdf_obj_is_dict(&kid) && find_named_dest_rec(data, len, table, &kid, name, depth + 1, out);
            pdf_obj_free(&kid);
            if (found) return true;
        }
        return false;
    }
    const PdfObj *names = pdf_obj_find(node, "Names");
    if (!names || !pdf_obj_is_array(names)) return false;
    const PdfObj *arr = names->array_val.items;
    for (size_t i = 0; i + 1 < names->array_val.len; i += 2) {
        if (!pdf_obj_is_string(&arr[i]) || !sv_eq(str_view(&arr[i].str_val), name)) continue;
        deref(data, len, table, &arr[i + 1], out);
        return true;
    }
    return false;
}

// Resolves a named destination (spec 7.9.6) -- the string naming it is
// looked up in /Root/Names/Dests's name tree, whose matching leaf value
// is either a destination array directly or a dict wrapping one in its
// own /D key. Returns false if there's no Dests tree at all, or `name`
// isn't in it.
static bool resolve_named_destination(const unsigned char *data, size_t len, const PdfXref *table, StrView name,
                                      PdfObj *out) {
    const PdfObj *root_ref = pdf_obj_find(&table->trailer, "Root");
    if (!root_ref || !pdf_obj_is_reference(root_ref)) return false;
    PdfObj catalog = PDF_OBJ_INIT, names_dict = PDF_OBJ_INIT, dests_root = PDF_OBJ_INIT;
    bool found = false;
    pdf_xref_resolve_object(data, len, table, root_ref->ref_val.num, root_ref->ref_val.gen, &catalog);
    if (!pdf_obj_is_dict(&catalog)) goto done;
    const PdfObj *names_ref = pdf_obj_find(&catalog, "Names");
    if (!names_ref) goto done;
    deref(data, len, table, names_ref, &names_dict);
    if (!pdf_obj_is_dict(&names_dict)) goto done;
    const PdfObj *dests_ref = pdf_obj_find(&names_dict, "Dests");
    if (!dests_ref) goto done;
    deref(data, len, table, dests_ref, &dests_root);
    if (!pdf_obj_is_dict(&dests_root)) goto done;
    found = find_named_dest_rec(data, len, table, &dests_root, name, 0, out);
done:
    pdf_obj_free(&catalog);
    pdf_obj_free(&names_dict);
    pdf_obj_free(&dests_root);
    return found;
}

// Resolves a /Dest value (or an /A action dict's own /D) to a 0-based
// page index -- see pdf_outline.h's own doc comment on exactly which
// shapes this handles: a direct destination array (straight off /Dest,
// or an /A GoTo action's own /D, either possibly one more indirect
// reference away), or a named destination (a String naming an entry in
// /Root/Names/Dests) resolved via resolve_named_destination above.
int pdf_outline_resolve_dest_page(const unsigned char *data, size_t len, const PdfXref *table,
                                  const PdfDocument *document, const PdfObj *dest_or_action) {
    PdfObj storage_a = PDF_OBJ_INIT, storage_b = PDF_OBJ_INIT, storage_c = PDF_OBJ_INIT;
    int result = -1;
    const PdfObj *dest = dest_or_action;
    if (pdf_obj_is_reference(dest)) {
        pdf_xref_resolve_object(data, len, table, dest->ref_val.num, dest->ref_val.gen, &storage_a);
        dest = &storage_a;
    }
    if (pdf_obj_is_dict(dest)) {  // an /A action dict -- only /S /GoTo's own /D is meaningful here
        const PdfObj *d = pdf_obj_find(dest, "D");
        if (!d) goto done;
        if (pdf_obj_is_reference(d)) {
            pdf_xref_resolve_object(data, len, table, d->ref_val.num, d->ref_val.gen, &storage_b);
            dest = &storage_b;
        } else {
            dest = d;
        }
    }
    if (pdf_obj_is_string(dest)) {  // named destination (spec 7.9.6)
        if (!resolve_named_destination(data, len, table, str_view(&dest->str_val), &storage_c)) goto done;
        dest = &storage_c;
        if (pdf_obj_is_dict(dest)) {  // name-tree leaf wrapping the array in its own /D, rather than being the array itself
            const PdfObj *d = pdf_obj_find(dest, "D");
            if (!d) goto done;
            dest = d;
        }
    }
    if (!pdf_obj_is_array(dest) || dest->array_val.len == 0) goto done;  // malformed: unresolved
    const PdfObj *page_ref = &dest->array_val.items[0];
    if (!pdf_obj_is_reference(page_ref)) goto done;
    result = pdf_document_page_index_for_object_num(document, page_ref->ref_val.num);
done:
    pdf_obj_free(&storage_a);
    pdf_obj_free(&storage_b);
    pdf_obj_free(&storage_c);
    return result;
}

typedef ARRAY(int) IntArray;

// Walks one sibling chain (starting at `first_ref`) and each one's own
// children, depth-first, appending flattened entries to `out`. `visited`
// guards against a malformed circular /Next or /First chain the same
// way pdf_document.c's own flatten_page_tree does; `depth` is also
// capped (a real outline is rarely more than 5-6 levels deep -- 64 is a
// generous ceiling against a pathological/corrupt file, not a real
// limit) since, unlike the cycle guard, an ever-increasing chain of
// distinct object numbers isn't caught by `visited` alone and could
// otherwise recurse arbitrarily deep.
static void walk_outline(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                         PdfRef first_ref, int depth, IntArray *visited, PdfOutlineList *out) {
    if (depth > 64) return;
    PdfRef ref = first_ref;
    while (ref.num != 0) {
        for (size_t i = 0; i < visited->len; ++i)
            if (visited->items[i] == ref.num) return;
        array_push(visited, ref.num);
        if (visited->len > 100000) return;  // pathological outline size: bail rather than hang

        PdfObj item = PDF_OBJ_INIT;
        pdf_xref_resolve_object(data, len, table, ref.num, ref.gen, &item);
        if (!pdf_obj_is_dict(&item)) {
            pdf_obj_free(&item);
            return;
        }

        PdfOutlineEntry out_item;
        const PdfObj *title = pdf_obj_find(&item, "Title");
        out_item.title = title && pdf_obj_is_string(title) ? decode_title(str_view(&title->str_val))
                                                            : str_from_cstr("(untitled)");
        out_item.page = -1;
        out_item.depth = depth;
        const PdfObj *dest = pdf_obj_find(&item, "Dest");
        const PdfObj *action = dest ? NULL : pdf_obj_find(&item, "A");
        if (dest) {
            out_item.page = pdf_outline_resolve_dest_page(data, len, table, document, dest);
        } else if (action) {
            out_item.page = pdf_outline_resolve_dest_page(data, len, table, document, action);
        }
        array_push(out, out_item);

        const PdfObj *first = pdf_obj_find(&item, "First");
        if (first && pdf_obj_is_reference(first))
            walk_outline(data, len, table, document, first->ref_val, depth + 1, visited, out);

        const PdfObj *next = pdf_obj_find(&item, "Next");
        bool more = next && pdf_obj_is_reference(next);
        if (more) ref = next->ref_val;
        pdf_obj_free(&item);
        if (!more) return;
    }
}

void pdf_outline_list_free(PdfOutlineList *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].title);
    array_free(list);
}

void pdf_outline_read(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                      PdfOutlineList *out) {
    const PdfObj *root_ref = pdf_obj_find(&table->trailer, "Root");
    if (!root_ref || !pdf_obj_is_reference(root_ref)) return;
    PdfObj catalog = PDF_OBJ_INIT, outlines = PDF_OBJ_INIT;
    pdf_xref_resolve_object(data, len, table, root_ref->ref_val.num, root_ref->ref_val.gen, &catalog);
    if (!pdf_obj_is_dict(&catalog)) goto done;

    const PdfObj *outlines_ref = pdf_obj_find(&catalog, "Outlines");
    if (!outlines_ref || !pdf_obj_is_reference(outlines_ref)) goto done;
    pdf_xref_resolve_object(data, len, table, outlines_ref->ref_val.num, outlines_ref->ref_val.gen, &outlines);
    if (!pdf_obj_is_dict(&outlines)) goto done;

    const PdfObj *first = pdf_obj_find(&outlines, "First");
    if (!first || !pdf_obj_is_reference(first)) goto done;

    IntArray visited = ARRAY_INIT;
    walk_outline(data, len, table, document, first->ref_val, 0, &visited, out);
    array_free(&visited);
done:
    pdf_obj_free(&catalog);
    pdf_obj_free(&outlines);
}
