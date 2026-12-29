#include "pdf_struct.h"

#include <limits.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// (int)v as x86-64 computes it: INT_MIN for a value out of int's range
// (or NaN), where C leaves the conversion undefined.
static int to_int(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return INT_MIN;
    return (int)v;
}

static uint64_t int_key(int v) { return (uint64_t)(int64_t)v; }

// How deep /A attribute arrays may nest (through references) before the
// rest is ignored: a reference cycle would otherwise recurse forever.
#define MAX_ATTRIBUTE_DEPTH 256

typedef struct Reader {
    const unsigned char *data;
    size_t len;
    const PdfXref *table;
    const PdfDocument *document;
    PdfStructTree *tree;
    PdfObj role_map;
    IntMap seen;        // object numbers of the elements read (a set): a tree that loops is cut
    IntMap element_of;  // object number -> index into tree->elements (int)
    size_t budget;      // elements + kids: a bound on what a hostile file can make us build
} Reader;

// `o`, followed through up to 16 references, into `*out`.
static void reader_deref(const Reader *r, const PdfObj *o, PdfObj *out) {
    pdf_obj_copy(out, o);
    for (int hops = 0; pdf_obj_is_reference(out) && hops < 16; ++hops) {
        PdfRef ref = out->ref_val;
        pdf_xref_resolve_object(r->data, r->len, r->table, ref.num, ref.gen, out);
    }
}

// `dict[key]` as a text string, replacing `*out` ("" if absent or not a string).
static void reader_text(const Reader *r, const PdfObj *dict, const char *key, bool *has, Str *out) {
    str_clear(out);
    const PdfObj *v = pdf_obj_find(dict, key);
    if (!v) return;
    PdfObj o = PDF_OBJ_INIT;
    reader_deref(r, v, &o);
    if (pdf_obj_is_string(&o)) {
        if (has) *has = true;
        pdf_text_string_to_utf8(str_view(&o.str_val), out);
    }
    pdf_obj_free(&o);
}

// The name/string `o` dereferences to, replacing `*out` ("" otherwise).
static void reader_name(const Reader *r, const PdfObj *o, Str *out) {
    PdfObj v = PDF_OBJ_INIT;
    reader_deref(r, o, &v);
    str_set(out, pdf_obj_as_sv(&v, SV_LIT("")));
    pdf_obj_free(&v);
}

static int reader_page_of(const Reader *r, const PdfObj *ref) {
    if (!ref || !pdf_obj_is_reference(ref)) return -1;
    return pdf_document_page_index_for_object_num(r->document, ref->ref_val.num);
}

static void reader_role(const Reader *r, StrView type, Str *out) {
    str_set(out, type);
    Str next = STR_INIT;
    // (A map may chain: a -> b -> a standard type.)
    for (int hops = 0; hops < 8 && pdf_obj_is_dict(&r->role_map); ++hops) {
        const PdfObj *to = pdf_obj_find_sv(&r->role_map, str_view(out));
        if (!to) break;
        reader_name(r, to, &next);
        if (next.len == 0 || sv_eq(str_view(&next), str_view(out))) break;
        str_set(out, str_view(&next));
    }
    str_free(&next);
}

// /A: one attribute object or an array of them (revision numbers
// between); each a dict (or a stream's) with an /O owner.
static void reader_attributes(const Reader *r, const PdfObj *a, PdfStructElement *e, int depth) {
    if (depth > MAX_ATTRIBUTE_DEPTH) return;
    PdfObj o = PDF_OBJ_INIT;
    reader_deref(r, a, &o);
    if (pdf_obj_is_array(&o)) {
        for (size_t i = 0; i < o.array_val.len; ++i) reader_attributes(r, &o.array_val.items[i], e, depth + 1);
    } else if (pdf_obj_is_dict(&o)) {
        const PdfObj *v = pdf_obj_find(&o, "Summary");
        if (v) {
            PdfObj s = PDF_OBJ_INIT;
            reader_deref(r, v, &s);
            if (pdf_obj_is_string(&s)) {
                str_clear(&e->summary);
                pdf_text_string_to_utf8(str_view(&s.str_val), &e->summary);
            }
            pdf_obj_free(&s);
        }
        v = pdf_obj_find(&o, "Scope");
        if (v) reader_name(r, v, &e->scope);
        v = pdf_obj_find(&o, "ListNumbering");
        if (v) reader_name(r, v, &e->list_numbering);
    }
    pdf_obj_free(&o);
}

static void push_kid(PdfStructTree *tree, int parent, PdfStructKid kid) {
    array_push(&tree->elements.items[parent].kids, kid);
}

static void reader_add_kids(Reader *r, const PdfObj *k, int parent, int depth);

// One entry of a /K: an element, a marked-content reference, an
// object reference, or a bare MCID on the element's own page.
static void reader_add_kid(Reader *r, const PdfObj *k, int parent, int depth) {
    if (r->budget == 0) return;
    --r->budget;
    PdfStructTree *tree = r->tree;
    if (pdf_obj_is_number(k)) {
        PdfStructKid kid = {PDF_STRUCT_KID_CONTENT, -1, -1, -1};
        kid.mcid = to_int(pdf_obj_as_double(k, 0.0));
        kid.page = parent >= 0 ? tree->elements.items[parent].page : -1;
        if (parent >= 0) push_kid(tree, parent, kid);
        return;
    }
    const int obj_num = pdf_obj_is_reference(k) ? k->ref_val.num : -1;
    PdfObj o = PDF_OBJ_INIT;
    Str type = STR_INIT;
    reader_deref(r, k, &o);
    if (!pdf_obj_is_dict(&o)) goto done;
    const PdfObj *type_obj = pdf_obj_find(&o, "Type");
    if (type_obj) reader_name(r, type_obj, &type);
    if (sv_eq_cstr(str_view(&type), "MCR") || sv_eq_cstr(str_view(&type), "OBJR")) {
        PdfStructKid kid = {PDF_STRUCT_KID_ELEMENT, -1, -1, -1};
        kid.kind = sv_eq_cstr(str_view(&type), "MCR") ? PDF_STRUCT_KID_CONTENT : PDF_STRUCT_KID_OBJECT;
        kid.page = reader_page_of(r, pdf_obj_find(&o, "Pg"));
        if (kid.page < 0 && parent >= 0) kid.page = tree->elements.items[parent].page;
        const PdfObj *id = pdf_obj_find(&o, "MCID");
        if (id) {
            PdfObj v = PDF_OBJ_INIT;
            reader_deref(r, id, &v);
            kid.mcid = to_int(pdf_obj_as_double(&v, -1));
            pdf_obj_free(&v);
        }
        if (parent >= 0) push_kid(tree, parent, kid);
        goto done;
    }
    // A structure element (its /Type is optional).
    const PdfObj *s = pdf_obj_find(&o, "S");
    if (!s || depth > 200) goto done;
    if (obj_num >= 0) {
        bool added = false;
        intmap_put(&r->seen, int_key(obj_num), &added);
        if (!added) goto done;
    }
    PdfStructElement e;
    memset(&e, 0, sizeof e);
    reader_name(r, s, &e.type);
    reader_role(r, str_view(&e.type), &e.role);
    reader_text(r, &o, "Alt", &e.has_alt, &e.alt);
    reader_text(r, &o, "ActualText", NULL, &e.actual_text);
    reader_text(r, &o, "T", NULL, &e.title);
    reader_text(r, &o, "Lang", NULL, &e.lang);
    reader_text(r, &o, "E", NULL, &e.expansion);
    reader_text(r, &o, "ID", NULL, &e.id);
    e.page = reader_page_of(r, pdf_obj_find(&o, "Pg"));
    if (e.page < 0 && parent >= 0) e.page = tree->elements.items[parent].page;
    e.parent = parent;
    const PdfObj *a = pdf_obj_find(&o, "A");
    if (a) reader_attributes(r, a, &e, 0);
    const int index = (int)tree->elements.len;
    array_push(&tree->elements, e);
    if (obj_num >= 0) *(int *)intmap_put(&r->element_of, int_key(obj_num), NULL) = index;
    if (parent >= 0) {
        PdfStructKid kid = {PDF_STRUCT_KID_ELEMENT, index, -1, -1};
        push_kid(tree, parent, kid);
    } else {
        array_push(&tree->roots, index);
    }
    const PdfObj *kids = pdf_obj_find(&o, "K");
    if (kids) reader_add_kids(r, kids, index, depth + 1);
done:
    str_free(&type);
    pdf_obj_free(&o);
}

static void reader_add_kids(Reader *r, const PdfObj *k, int parent, int depth) {
    // (An array is looked through here: its entries may be references
    // to elements, which reader_add_kid must see as references.)
    PdfObj o = PDF_OBJ_INIT;
    if (pdf_obj_is_reference(k))
        reader_deref(r, k, &o);
    else
        pdf_obj_copy(&o, k);
    if (pdf_obj_is_array(&o)) {
        for (size_t i = 0; i < o.array_val.len; ++i) reader_add_kid(r, &o.array_val.items[i], parent, depth);
    } else {
        reader_add_kid(r, k, parent, depth);
    }
    pdf_obj_free(&o);
}

// A boolean entry `key` of the dict `dict_ref` dereferences to.
static bool reader_flag(const Reader *r, const PdfObj *dict_ref, const char *key) {
    PdfObj info = PDF_OBJ_INIT, v = PDF_OBJ_INIT;
    bool out = false;
    reader_deref(r, dict_ref, &info);
    const PdfObj *m = pdf_obj_is_dict(&info) ? pdf_obj_find(&info, key) : NULL;
    if (m) {
        reader_deref(r, m, &v);
        out = v.type == PDF_BOOL && v.bool_val;
    }
    pdf_obj_free(&info);
    pdf_obj_free(&v);
    return out;
}

typedef struct ParentTreeWalk {
    const Reader *r;
    IntMap entries;  // key -> PdfObj
    int budget;
} ParentTreeWalk;

static void parent_tree_walk(ParentTreeWalk *w, const PdfObj *node_ref, int depth) {
    PdfObj node = PDF_OBJ_INIT, arr = PDF_OBJ_INIT;
    reader_deref(w->r, node_ref, &node);
    if (!pdf_obj_is_dict(&node) || depth > 32 || --w->budget < 0) goto done;
    const PdfObj *nums = pdf_obj_find(&node, "Nums");
    if (nums) {
        reader_deref(w->r, nums, &arr);
        if (pdf_obj_is_array(&arr))
            for (size_t i = 0; i + 1 < arr.array_val.len; i += 2)
                if (pdf_obj_is_number(&arr.array_val.items[i])) {
                    int key = to_int(pdf_obj_as_double(&arr.array_val.items[i], 0.0));
                    bool added = false;
                    PdfObj *slot = (PdfObj *)intmap_put(&w->entries, int_key(key), &added);
                    if (added) pdf_obj_init(slot);
                    pdf_obj_copy(slot, &arr.array_val.items[i + 1]);
                }
    }
    const PdfObj *kids = pdf_obj_find(&node, "Kids");
    if (kids) {
        reader_deref(w->r, kids, &arr);
        if (pdf_obj_is_array(&arr))
            for (size_t i = 0; i < arr.array_val.len; ++i) parent_tree_walk(w, &arr.array_val.items[i], depth + 1);
    }
done:
    pdf_obj_free(&node);
    pdf_obj_free(&arr);
}

static void read_parent_tree(Reader *r, const PdfObj *pt) {
    PdfStructTree *tree = r->tree;
    ParentTreeWalk w;
    w.r = r;
    intmap_init(&w.entries, sizeof(PdfObj));
    w.budget = 100000;
    parent_tree_walk(&w, pt, 0);
    const int page_count = pdf_document_page_count(r->document);
    (void)array_push_zeroed(&tree->page_parents, (size_t)page_count);
    PdfObj key_v = PDF_OBJ_INIT, arr = PDF_OBJ_INIT;
    for (int p = 0; p < page_count; ++p) {
        const PdfPage *page = pdf_document_page(r->document, p);
        const PdfObj *key = page ? pdf_obj_find(&page->dict, "StructParents") : NULL;
        if (!key) continue;
        reader_deref(r, key, &key_v);
        if (!pdf_obj_is_number(&key_v)) continue;
        const PdfObj *entry = (const PdfObj *)intmap_get(&w.entries, int_key(to_int(pdf_obj_as_double(&key_v, 0.0))));
        if (!entry) continue;
        reader_deref(r, entry, &arr);
        if (!pdf_obj_is_array(&arr)) continue;
        for (size_t i = 0; i < arr.array_val.len; ++i) {
            const PdfObj *e = &arr.array_val.items[i];
            const int *found = pdf_obj_is_reference(e) ? (const int *)intmap_get(&r->element_of, int_key(e->ref_val.num)) : NULL;
            array_push(&tree->page_parents.items[p], found ? *found : -1);
        }
    }
    pdf_obj_free(&key_v);
    pdf_obj_free(&arr);
    for (size_t i = 0; i < intmap_len(&w.entries); ++i) pdf_obj_free((PdfObj *)intmap_value_at(&w.entries, i));
    intmap_free(&w.entries);
}

void pdf_struct_tree_init(PdfStructTree *tree) { memset(tree, 0, sizeof *tree); }

void pdf_struct_tree_free(PdfStructTree *tree) {
    str_free(&tree->lang);
    str_free(&tree->title);
    for (size_t i = 0; i < tree->elements.len; ++i) {
        PdfStructElement *e = &tree->elements.items[i];
        Str *strs[] = {&e->type, &e->role, &e->alt, &e->actual_text, &e->title, &e->lang,
                       &e->expansion, &e->id, &e->summary, &e->scope, &e->list_numbering};
        for (size_t k = 0; k < sizeof strs / sizeof strs[0]; ++k) str_free(strs[k]);
        array_free(&e->kids);
    }
    array_free(&tree->elements);
    array_free(&tree->roots);
    for (size_t i = 0; i < tree->page_parents.len; ++i) array_free(&tree->page_parents.items[i]);
    array_free(&tree->page_parents);
    pdf_struct_tree_init(tree);
}

void pdf_struct_read(const unsigned char *data, size_t len, const PdfXref *table, const PdfDocument *document,
                     PdfStructTree *tree) {
    Reader r;
    r.data = data;
    r.len = len;
    r.table = table;
    r.document = document;
    r.tree = tree;
    pdf_obj_init(&r.role_map);
    intmap_init(&r.seen, 1);
    intmap_init(&r.element_of, sizeof(int));
    r.budget = 2000000;
    PdfObj info = PDF_OBJ_INIT, catalog = PDF_OBJ_INIT, root = PDF_OBJ_INIT;

    const PdfObj *info_ref = pdf_obj_find(&table->trailer, "Info");
    if (info_ref) {
        reader_deref(&r, info_ref, &info);
        if (pdf_obj_is_dict(&info)) reader_text(&r, &info, "Title", NULL, &tree->title);
    }
    const PdfObj *root_ref = pdf_obj_find(&table->trailer, "Root");
    if (!root_ref) goto done;
    reader_deref(&r, root_ref, &catalog);
    if (!pdf_obj_is_dict(&catalog)) goto done;
    reader_text(&r, &catalog, "Lang", NULL, &tree->lang);
    const PdfObj *mi = pdf_obj_find(&catalog, "MarkInfo");
    if (mi) tree->marked = reader_flag(&r, mi, "Marked");
    const PdfObj *vp = pdf_obj_find(&catalog, "ViewerPreferences");
    if (vp) tree->display_title = reader_flag(&r, vp, "DisplayDocTitle");
    const PdfObj *str_ref = pdf_obj_find(&catalog, "StructTreeRoot");
    if (!str_ref) goto done;
    reader_deref(&r, str_ref, &root);
    if (!pdf_obj_is_dict(&root)) goto done;
    tree->present = true;
    tree->parent_tree = pdf_obj_find(&root, "ParentTree") != NULL;
    const PdfObj *rm = pdf_obj_find(&root, "RoleMap");
    if (rm) reader_deref(&r, rm, &r.role_map);
    const PdfObj *kids = pdf_obj_find(&root, "K");
    if (kids) reader_add_kids(&r, kids, -1, 0);
    // The parent tree: a number tree (spec 7.9.7) from each page's
    // /StructParents to the array of its marked content's elements.
    const PdfObj *pt = pdf_obj_find(&root, "ParentTree");
    if (pt) read_parent_tree(&r, pt);
done:
    pdf_obj_free(&info);
    pdf_obj_free(&catalog);
    pdf_obj_free(&root);
    pdf_obj_free(&r.role_map);
    intmap_free(&r.seen);
    intmap_free(&r.element_of);
}

bool pdf_struct_tree_parents_consistent(const PdfStructTree *tree) {
    for (size_t e = 0; e < tree->elements.len; ++e)
        for (size_t i = 0; i < tree->elements.items[e].kids.len; ++i) {
            const PdfStructKid *k = &tree->elements.items[e].kids.items[i];
            if (k->kind != PDF_STRUCT_KID_CONTENT) continue;
            if (k->page < 0 || k->page >= (int)tree->page_parents.len || k->mcid < 0) return false;
            const PdfIntList *page = &tree->page_parents.items[k->page];
            if (k->mcid >= (int)page->len || page->items[k->mcid] != (int)e) return false;
        }
    return true;
}
