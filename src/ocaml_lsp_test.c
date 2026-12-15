// Windowless tests for the OCaml C analysis API. Fixtures use a temporary directory.
#include "ocaml_lsp_analysis.h"
#include "ocaml_lsp_cache.h"
#include "ocaml_lsp_odoc.h"
#include "ocaml_lsp_type.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/fs.h"
#include "base/mem.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

// A test owns the results it inspects, including repeated queries on one document.
typedef struct Cleanup {
    void *value;
    void (*free_value)(void *);
} Cleanup;

static ARRAY(Cleanup) cleanups;

static void track(void *value, void (*release)(void *)) {
    if (!value) return;
    const Cleanup cleanup = {value, release};
    array_push(&cleanups, cleanup);
}

static void clean_to(size_t mark) {
    while (cleanups.len > mark) {
        const Cleanup entry = cleanups.items[--cleanups.len];
        entry.free_value(entry.value);
    }
}

static const char *owned_text(Str value) {
    track(value.ptr, free);
    return str_cstr(&value);
}

static bool eq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool Has(const char *hay, const char *needle) { return strstr(hay, needle) != NULL; }
static const char *joined(const char *a, const char *b) { return owned_text(path_join(sv_from_cstr(a), sv_from_cstr(b))); }

static void Write(const char *path, const char *text) {
    Str parent = str_from(path_dirname(sv_from_cstr(path)));
    if (parent.len && !fs_mkdir_p(str_cstr(&parent))) abort();
    str_free(&parent);
    if (!fs_write_file(path, sv_from_cstr(text))) abort();
}

static const char *ReadAll(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) abort();
    return owned_text(text);
}

typedef struct Pos { int line, col; } Pos;

// Position of the nth occurrence of needle, advanced by delta columns.
static Pos At(const char *source, const char *needle, int delta, int nth) {
    const char *match = source;
    for (int i = 0; i < nth; ++i) {
        match = strstr(match, needle);
        if (!match) return (Pos){-1, -1};
        if (i + 1 < nth) ++match;
    }
    Pos result = {0, 0};
    for (const char *p = source; p < match; ++p) {
        if (*p == '\n') {
            ++result.line;
            result.col = 0;
        } else {
            ++result.col;
        }
    }
    result.col += delta;
    return result;
}

static void close_document(void *pointer) { ocaml_analysis_close(pointer); }

static OcamlDocument *analyze(StrView source, const char *path) {
    OcamlDocument *document = ocaml_analysis_open_text(source, sv_from_cstr(path));
    track(document, close_document);
    return document;
}

static const char *HoverText(const OcamlDocument *doc, const char *source, const char *needle, int delta, int nth) {
    const Pos p = At(source, needle, delta, nth);
    return owned_text(ocaml_analysis_hover(doc, p.line, p.col).text);
}

static const char *odoc_markdown(const char *text) { return owned_text(ocaml_odoc_markdown(sv_from_cstr(text))); }
static const char *doc_text(const char *text) { return owned_text(ocaml_lsp_doc_comment(sv_from_cstr(text))); }

static OcamlLocation locate(const OcamlDocument *doc, int line, int col, bool declaration) {
    OcamlLocation location = ocaml_analysis_locate(doc, line, col, declaration);
    track(location.path.ptr, free);
    return location;
}

#define TRACK_RESULT(Type, release) \
    static void track_##Type##_free(void *pointer) { release(pointer); free(pointer); } \
    static Type track_##Type(Type result) { \
        Type *copy = xmalloc(sizeof *copy); \
        *copy = result; \
        track(copy, track_##Type##_free); \
        return result; \
    }

TRACK_RESULT(OcamlDiagnostics, ocaml_lsp_diagnostics_free)
TRACK_RESULT(OcamlCompletions, ocaml_lsp_completions_free)
TRACK_RESULT(OcamlEdits, ocaml_lsp_edits_free)
TRACK_RESULT(OcamlValueSignature, ocaml_lsp_value_signature_free)
#undef TRACK_RESULT

static OcamlSignatureHelp signature(const OcamlDocument *doc, int line, int col) {
    OcamlSignatureHelp result = ocaml_analysis_signature(doc, line, col);
    track_OcamlValueSignature(result.signature);
    return result;
}

static OcamlReferences references(const OcamlDocument *doc, int line, int col) {
    OcamlReferences result = ocaml_analysis_references(doc, line, col);
    track(result.items, free);
    return result;
}

static OcamlSymbols symbols(const OcamlDocument *doc) {
    OcamlSymbols result = ocaml_analysis_symbols(doc);
    track(result.items, free);
    return result;
}

static OcamlSyntaxFolds folds(const OcamlDocument *doc) {
    OcamlSyntaxFolds result = ocaml_analysis_folds(doc);
    track(result.items, free);
    return result;
}

static const OcamlSymbol *find_symbol(OcamlSymbols symbols_result, const char *name) {
    for (size_t i = 0; i < symbols_result.len; ++i)
        if (sv_eq_cstr(symbols_result.items[i].name, name)) return &symbols_result.items[i];
    return NULL;
}

static OcamlEdits format_text(const char *source, int first, int last) {
    StrList lines = STRLIST_INIT;
    strlist_split(&lines, sv_from_cstr(source), '\n');
    ARRAY(StrView) views = {0};
    array_reserve(&views, lines.len);
    for (size_t i = 0; i < lines.len; ++i) array_push(&views, str_view(&lines.items[i]));
    OcamlEdits edits = first < 0 ? ocaml_lsp_format_edits(views.items, views.len, 80) :
        ocaml_lsp_format_range_edits(views.items, views.len, first, last, 80);
    array_free(&views);
    strlist_free(&lines);
    return track_OcamlEdits(edits);
}

static void UseFallbackStdlib(void) {
    setenv("MEP_OCAML_STDLIB", "", 1);
    setenv("MEP_OCAML_NO_FINDLIB", "1", 1);
    unsetenv("OCAMLPATH");
    unsetenv("OPAM_SWITCH_PREFIX");
    unsetenv("MEP_OCAML_PATH");
    unsetenv("OCAMLLIB");
    ocaml_module_cache_reset();
}

static const char *item_doc(const OcamlIndexedModule *module, const char *name) {
    for (size_t i = 0; i < module->items.len; ++i) {
        const OcamlIndexedItem *item = &module->items.items[i];
        if (sv_eq_cstr(str_view(&item->name), name)) return str_cstr(&item->doc);
    }
    return "<none>";
}

static bool single_name(const OcamlIndexedModule *module, const char *name) {
    return module && module->items.len == 1 && sv_eq_cstr(str_view(&module->items.items[0].name), name);
}

static void TestOdoc(void) {
    CHECK(eq(odoc_markdown("Return [x] plus {b one}."), "Return `x` plus **one**."));
    CHECK(eq(odoc_markdown("{i a} and {e b}"), "*a* and *b*"));
    CHECK(Has(odoc_markdown("See {!List.map} and {!val-iter}."), "`List.map` and `iter`"));
    CHECK(Has(odoc_markdown("{{!List.map} the map}"), "the map"));
    CHECK(Has(odoc_markdown("{{:https://ocaml.org} OCaml}"), "[OCaml](https://ocaml.org)"));
    const char *code = odoc_markdown("Example:\n{[\n  let x = 1\n  in x\n]}\nDone.");
    CHECK(Has(code, "```ocaml\nlet x = 1\nin x\n```"));
    CHECK(Has(code, "Done."));
    const char *ul = odoc_markdown("Items:\n{ul {li first [a]} {li second}}");
    CHECK(Has(ul, "- first `a`\n- second"));
    CHECK(Has(odoc_markdown("{ol {li one} {li two}}"), "1. one\n2. two"));
    CHECK(Has(odoc_markdown("{1 Title}\nbody"), "## Title"));
    CHECK(Has(odoc_markdown("{v raw [x] v}"), "```\nraw [x]\n```"));
    const char *tags = odoc_markdown(
        "Divides.\n@param x the dividend\n@param y the divisor,\n  never zero\n@return the quotient\n"
        "@raise Division_by_zero if [y = 0]\n@see <https://x.org> the spec\n@since 4.08\n@deprecated use [div2]");
    CHECK(Has(tags, "Divides."));
    CHECK(Has(tags, "**Parameters**\n- `x`: the dividend\n- `y`: the divisor,"));
    CHECK(Has(tags, "**Returns:** the quotient"));
    CHECK(Has(tags, "**Raises**\n- `Division_by_zero`: if `y = 0`"));
    CHECK(Has(tags, "**See also:**\n- <https://x.org> the spec"));
    CHECK(Has(tags, "**Since:** 4.08"));
    CHECK(Has(tags, "**Deprecated.** use `div2`"));
    CHECK(eq(odoc_markdown("a \\{ b \\}"), "a { b }"));
    Str summary = ocaml_odoc_summary(SV_LIT("First line\ncontinues.\n\nSecond paragraph."));
    CHECK(eq(owned_text(summary), "First line continues."));
    const StrView labels[] = {SV_LIT("named"), SV_LIT(""), SV_LIT(""), SV_LIT("absent")};
    const StrView raw = SV_LIT("@param named first\n@param x positional\n  continued\n"
                               "@param named last [value]\n@return stop\n  ignored\n"
                               "@param y second positional");
    StrList doc = ocaml_odoc_parameter_docs(raw, labels, 4);
    CHECK(doc.len == 4 && sv_eq_cstr(str_view(&doc.items[0]), "`named`: last `value`") &&
          sv_eq_cstr(str_view(&doc.items[1]), "`x`: positional continued") &&
          sv_eq_cstr(str_view(&doc.items[2]), "`y`: second positional") && !doc.items[3].len);
    strlist_free(&doc);
    CHECK(eq(doc_text("(** doc *)"), "doc"));
    CHECK(!doc_text("(* not doc *)")[0]);
    CHECK(!doc_text("(*** banner *)")[0]);
    CHECK(!doc_text("(**/**)")[0]);
}

static void TestArrows(void) {
    OcamlArrows arrows = ocaml_split_arrows(SV_LIT("('a -> 'b) -> 'a list -> 'b list"));
    OcamlArrowParam *ps = arrows.parameters.items;
    CHECK(arrows.valid && arrows.parameters.len == 2 && sv_eq_cstr(str_view(&ps[0].text), "('a -> 'b)") &&
          sv_eq_cstr(str_view(&ps[1].text), "'a list") && sv_eq_cstr(str_view(&arrows.result), "'b list"));
    ocaml_arrows_free(&arrows);

    arrows = ocaml_split_arrows(SV_LIT("?sep:string -> f:(int -> unit) -> int -> unit"));
    ps = arrows.parameters.items;
    CHECK(arrows.valid && arrows.parameters.len == 3);
    CHECK(arrows.parameters.len == 3 && sv_eq_cstr(ps[0].label, "sep") && ps[0].optional &&
          sv_eq_cstr(ps[1].label, "f") && !ps[1].optional && !ps[2].label.len);
    ocaml_arrows_free(&arrows);

    arrows = ocaml_split_arrows(SV_LIT("'a. 'a -> 'a"));
    CHECK(arrows.valid && arrows.parameters.len == 1 && sv_eq_cstr(str_view(&arrows.parameters.items[0].text), "'a") &&
          sv_eq_cstr(str_view(&arrows.result), "'a"));
    ocaml_arrows_free(&arrows);

    arrows = ocaml_split_arrows(SV_LIT("int"));
    CHECK(arrows.valid && !arrows.parameters.len && sv_eq_cstr(str_view(&arrows.result), "int"));
    ocaml_arrows_free(&arrows);
}

// --- the index: odoc attachment -------------------------------------------------------------

static void TestDocAttachment(void) {
    const char *mli =
        "(** The module preamble. *)\n"
        "\n"
        "(** Before [a]. *)\n"
        "val a : int\n"
        "\n"
        "val b : int -> int\n"
        "(** After [b]. *)\n"
        "\n"
        "val c : string (** Same line as [c]. *)\n"
        "\n"
        "type color =\n"
        "  | Red  (** The red one. *)\n"
        "  | Green\n"
        "      (** The green one. *)\n"
        "  | Blue (** The blue one. *)\n"
        "\n"
        "type point = {\n"
        "  x : float;  (** Abscissa. *)\n"
        "  y : float;  (** Ordinate. *)\n"
        "}\n"
        "\n"
        "(** A floating comment. *)\n"
        "\n"
        "val d : unit -> unit\n"
        "val e : int [@@ocaml.deprecated \"use d\"]\n";
    const StrView source = sv_from_cstr(mli);
    TSTree *tree = ocaml_lsp_parse_tree(source, true);
    OcamlIndexedModule *mod = ocaml_index_node(ts_tree_root_node(tree), source, true);
    ts_tree_delete(tree);
    CHECK(sv_eq_cstr(str_view(&mod->doc), "The module preamble."));
    CHECK(eq(item_doc(mod, "a"), "Before [a]."));
    CHECK(eq(item_doc(mod, "b"), "After [b]."));
    CHECK(eq(item_doc(mod, "c"), "Same line as [c]."));
    CHECK(eq(item_doc(mod, "Red"), "The red one."));
    CHECK(eq(item_doc(mod, "Green"), "The green one."));
    CHECK(eq(item_doc(mod, "Blue"), "The blue one."));
    CHECK(!item_doc(mod, "color")[0]);
    CHECK(eq(item_doc(mod, "x"), "Abscissa."));
    CHECK(eq(item_doc(mod, "y"), "Ordinate."));
    CHECK(!item_doc(mod, "d")[0]);
    for (size_t i = 0; i < mod->items.len; ++i) {
        const OcamlIndexedItem item = mod->items.items[i];
        const char *name = str_cstr(&item.name);
        if (eq(name, "e")) CHECK(item.is_deprecated && sv_eq_cstr(str_view(&item.deprecated), "use d"));
        if (eq(name, "b")) CHECK(sv_eq_cstr(str_view(&item.type), "int -> int") && sv_eq_cstr(str_view(&item.signature), "val b : int -> int"));
        if (eq(name, "color")) {
            const char *signature = str_cstr(&item.signature);
            CHECK(Has(signature, "type color =") && !Has(signature, "red one"));
        }
    }
    ocaml_index_free(mod);
}

// --- locals ------------------------------------------------------------------------------------

static void TestLocals(void) {
    const char *src =
        "let total xs =\n"
        "  let sum = List.fold_left ( + ) 0 xs in\n"
        "  let unused = 3 in\n"
        "  let _ignored = 4 in\n"
        "  sum\n"
        "\n"
        "let classify n =\n"
        "  match n with\n"
        "  | Some v when v > 0 -> v\n"
        "  | Some v -> -v\n"
        "  | None -> 0\n"
        "\n"
        "let shadow x =\n"
        "  let x = x + 1 in\n"
        "  x * 2\n"
        "\n"
        "let labelled ~width ?(height = 2) () = width * height\n"
        "let call width = labelled ~width ()\n"
        "let () = for i = 1 to 3 do print_int i done\n";
    OcamlDocument * doc = analyze(sv_from_cstr(src), "");

    CHECK(Has(HoverText(doc, src, "sum\n", 0, 1), "let sum"));
    CHECK(Has(HoverText(doc, src, "xs in", 0, 1), "(parameter) xs"));
    CHECK(Has(HoverText(doc, src, "v > 0", 0, 1), "(pattern) v"));
    CHECK(Has(HoverText(doc, src, "print_int i", 10, 1), "(for) i"));

    Pos p = At(src, "sum\n", 0, 1);
    OcamlLocation defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && !defs.path.len && defs.range.line == 1 && defs.range.column == 6);
    // Match-case variables are per case.
    p = At(src, "-v", 0, 1);
    defs = locate(doc, p.line, p.col + 1, false);
    CHECK(defs.found && defs.range.line == 9 && defs.range.column == 9);
    // Shadowing: `x + 1` is the parameter, the body's `x` the inner let.
    p = At(src, "x + 1", 0, 1);
    defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && defs.range.line == 12 && defs.range.column == 11);
    p = At(src, "x * 2", 0, 1);
    defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && defs.range.line == 13 && defs.range.column == 6);

    // References and rename.
    p = At(src, "let sum", 4, 1);
    OcamlReferences refs = references(doc, p.line, p.col);
    CHECK(refs.len == 2 && refs.items[0].definition && !refs.items[1].definition && refs.items[1].range.line == 4);
    OcamlEdits edits = track_OcamlEdits(ocaml_analysis_rename(doc, p.line, p.col, SV_LIT("acc")));
    CHECK(!edits.error.len && edits.edits.len == 2 && sv_eq_cstr(str_view(&edits.edits.items[0].text), "acc"));
    edits = track_OcamlEdits(ocaml_analysis_rename(doc, p.line, p.col, SV_LIT("Bad")));
    CHECK(edits.error.len && !edits.edits.len);
    edits = track_OcamlEdits(ocaml_analysis_rename(doc, p.line, p.col, SV_LIT("let")));
    CHECK(edits.error.len);
    // `~width` punned argument: renaming the variable keeps the label.
    p = At(src, "let call width", 9, 1);
    edits = track_OcamlEdits(ocaml_analysis_rename(doc, p.line, p.col, SV_LIT("w")));
    CHECK(!edits.error.len && edits.edits.len == 2 && sv_eq_cstr(str_view(&edits.edits.items[1].text), "width:w"));
    // A labelled parameter cannot be renamed.
    p = At(src, "~width ?", 1, 1);
    CHECK(!ocaml_analysis_prepare_rename(doc, p.line, p.col).found);
    p = At(src, "let sum", 4, 1);
    const OcamlRenameTarget rt = ocaml_analysis_prepare_rename(doc, p.line, p.col);
    CHECK(rt.found && sv_eq_cstr(rt.placeholder, "sum"));

    // Diagnostics: one unused let-in variable, `_ignored` exempt.
    int unused = 0;
    OcamlDiagnostics diagnostics = track_OcamlDiagnostics(ocaml_analysis_diagnostics(doc));
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OcamlDiagnostic d = diagnostics.items[i];
        if (eq(d.code, "unused-variable")) {
            unused++;
            CHECK((int)d.start.row == 2 && d.unnecessary);
        }
        CHECK(!eq(d.code, "syntax-error"));
    }
    CHECK(unused == 1);

    // Completion: locals in scope.
    const char *src2 = "let f alpha beta =\n  let gamma = alpha + beta in\n  ga";
    OcamlDocument * doc2 = analyze(sv_from_cstr(src2), "");
    OcamlCompletions items = track_OcamlCompletions(ocaml_analysis_completions(doc2, 2, 4));
    CHECK(items.items.len && sv_eq_cstr(str_view(&items.items.items[0].label), "gamma") && items.start == 2 && items.end == 4);
    items = track_OcamlCompletions(ocaml_analysis_completions(doc2, 2, 2));
    bool alpha = false;
    for (size_t i = 0; i < items.items.len; ++i)
        alpha = alpha || sv_eq_cstr(str_view(&items.items.items[i].label), "alpha");
    CHECK(alpha);
    // Nothing inside comments and strings.
    OcamlDocument * doc3 = analyze(sv_from_cstr("(* al *) let s = \"al\""), "");
    CHECK(!track_OcamlCompletions(ocaml_analysis_completions(doc3, 0, 5)).items.len);
    CHECK(!track_OcamlCompletions(ocaml_analysis_completions(doc3, 0, 20)).items.len);
}

// --- stdlib (compiled-in fallback) ----------------------------------------------------------------

static void TestFallbackStdlib(const char *path) {
    UseFallbackStdlib();
    const char *src =
        "let () = print_endline \"hi\"\n"
        "let xs = List.map succ [1; 2]\n"
        "let n = List.length xs\n"
        "let s = String.concat \", \" []\n"
        "let o = Option.value ~default:0 None\n"
        "let () = List.\n";
    OcamlDocument * doc = analyze(sv_from_cstr(src), path);
    const char *h = HoverText(doc, src, "print_endline", 0, 1);
    CHECK(Has(h, "val print_endline : string -> unit") && Has(h, "followed by a newline"));
    h = HoverText(doc, src, "map succ", 1, 1);
    CHECK(Has(h, "val map : ('a -> 'b) -> 'a list -> 'b list") && Has(h, "applies function"));
    h = HoverText(doc, src, "List.map", 0, 1);
    CHECK(Has(h, "module List") && Has(h, "List operations"));
    const Pos p = At(src, "List.\n", 5, 1);
    OcamlCompletions items = track_OcamlCompletions(ocaml_analysis_completions(doc, p.line, p.col));
    bool map = false, fold = false;
    for (size_t i = 0; i < items.items.len; ++i) {
        const OcamlCompletion it = items.items.items[i];
        map = map || (sv_eq_cstr(str_view(&it.label), "map") && it.kind == 3 && Has(str_cstr(&it.documentation), "applies"));
        fold = fold || sv_eq_cstr(str_view(&it.label), "fold_left");
    }
    CHECK(map && fold);
    // Signature help.
    const char *line = "let ys = List.map (fun x -> x) ";
    OcamlDocument * d2 = analyze(sv_from_cstr(line), path);
    OcamlSignatureHelp sh = signature(d2, 0, (int)strlen(line));
    CHECK(sh.signature.found && sv_eq_cstr(str_view(&sh.signature.label), "List.map : ('a -> 'b) -> 'a list -> 'b list") && sh.active_parameter == 1);
    CHECK(sh.signature.parameters.len == 2 && sv_eq_cstr(str_view(&sh.signature.parameters.items[1]), "'a list"));
    line = "let ys = List.map ";
    d2 = analyze(sv_from_cstr(line), path);
    sh = signature(d2, 0, (int)strlen(line));
    CHECK(sh.signature.found && sh.active_parameter == 0);
    line = "let v = Option.value None ~default:";
    d2 = analyze(sv_from_cstr(line), path);
    sh = signature(d2, 0, (int)strlen(line));
    CHECK(sh.signature.found && sh.signature.parameters.len == 2 && sh.active_parameter == 1 && sv_eq_cstr(str_view(&sh.signature.parameters.items[1]), "default:'a"));
    // A local function.
    line = "let add x y = x + y\nlet z = add 1 ";
    d2 = analyze(sv_from_cstr(line), path);
    sh = signature(d2, 1, 14);
    CHECK(sh.signature.found && sv_eq_cstr(str_view(&sh.signature.label), "add x y") && sh.active_parameter == 1);
    // Unqualified, via open.
    const char *src3 = "open List\nlet n = length [1]\n";
    OcamlDocument * d3 = analyze(sv_from_cstr(src3), path);
    CHECK(Has(HoverText(d3, src3, "length", 0, 1), "val length : 'a list -> int"));
    // No unbound-value complaints against the partial compiled-in stdlib.
    OcamlDocument * d4 = analyze(sv_from_cstr("let x = List.not_in_fallback 1\n"), path);
    OcamlDiagnostics fallback_diagnostics = track_OcamlDiagnostics(ocaml_analysis_diagnostics(d4));
    for (size_t i = 0; i < fallback_diagnostics.len; ++i)
        CHECK(!eq(fallback_diagnostics.items[i].code, "unbound-value"));
    // --doc.
    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("List.map"))), "val map"));
    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("print_endline"))), "val print_endline"));
    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("List"))), "**Values:**"));
    CHECK(!owned_text(ocaml_analysis_documentation(doc, SV_LIT("No_such_thing_anywhere")))[0]);
}

// --- the installed stdlib -----------------------------------------------------------------------------

static void TestInstalledStdlib(const char *path) {
    unsetenv("MEP_OCAML_STDLIB");
    unsetenv("MEP_OCAML_NO_FINDLIB");
    ocaml_module_cache_reset();
    Str stdlib = ocaml_loadpath_stdlib();
    const char *dir = owned_text(stdlib);
    if (!*dir || !fs_exists(joined(dir, "list.mli"))) {
        printf("ocaml_lsp_test: no installed OCaml stdlib, skipping installed-stdlib tests\n");
        UseFallbackStdlib();
        return;
    }
    const char *src =
        "let xs = List.filter_map (fun x -> Some x) [1]\n"
        "let h = Hashtbl.create 16\n"
        "let () = Printf.printf \"%d\" 1\n"
        "let bad = List.no_such_function\n"
        "let ok = Stdlib.List.length []\n";
    OcamlDocument * doc = analyze(sv_from_cstr(src), path);
    const char *h = HoverText(doc, src, "filter_map", 0, 1);
    CHECK(Has(h, "val filter_map : ('a -> 'b option) -> 'a list -> 'b list"));
    CHECK(Has(h, "**Since:**"));
    CHECK(Has(HoverText(doc, src, "create", 0, 1), "Hashtbl.create"));
    CHECK(Has(HoverText(doc, src, "printf \"", 0, 1), "val printf"));
    CHECK(Has(HoverText(doc, src, "length []", 0, 1), "val length"));
    const Pos p = At(src, "filter_map", 0, 1);
    OcamlLocation defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && Has(str_cstr(&defs.path), "list.ml"));
    OcamlLocation decl = locate(doc, p.line, p.col, true);
    CHECK(decl.found && Has(str_cstr(&decl.path), "list.mli"));
    bool unbound = false;
    OcamlDiagnostics diagnostics = track_OcamlDiagnostics(ocaml_analysis_diagnostics(doc));
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OcamlDiagnostic d = diagnostics.items[i];
        if (eq(d.code, "unbound-value")) {
            unbound = true;
            CHECK((int)d.start.row == 3 && Has(str_cstr(&d.message), "List.no_such_function"));
        }
        CHECK((int)d.start.row == 3);  // nothing else is flagged
    }
    CHECK(unbound);
    OcamlDocument * d2 = analyze(sv_from_cstr("let x = Hasht"), path);
    bool hashtbl = false;
    OcamlCompletions more = track_OcamlCompletions(ocaml_analysis_completions(d2, 0, 13));
    for (size_t i = 0; i < more.items.len; ++i)
        hashtbl = hashtbl || sv_eq_cstr(str_view(&more.items.items[i].label), "Hashtbl");
    CHECK(hashtbl);
    // Every installed stdlib interface indexes, and the deprecated ones are marked.
    int files = 0, deprecated = 0;
    StrList entries = STRLIST_INIT;
    fs_list_dir(dir, &entries);
    for (size_t i = 0; i < entries.len; ++i) {
        const StrView filename = str_view(&entries.items[i]);
        if (!sv_eq_cstr(path_extension(filename), "mli")) continue;
        const OcamlIndexedModule *m = ocaml_module_cache_file(sv_from_cstr(joined(dir, str_cstr(&entries.items[i]))));
        CHECK(m != NULL);
        files++;
        for (size_t j = 0; j < m->items.len; ++j) deprecated += m->items.items[j].is_deprecated ? 1 : 0;
    }
    strlist_free(&entries);
    CHECK(files > 30);
    printf("ocaml_lsp_test: installed stdlib: %d interfaces indexed, %d deprecated items\n", files, deprecated);
    UseFallbackStdlib();
}

// --- workspace modules -----------------------------------------------------------------------------

static void TestWorkspace(const char *root) {
    UseFallbackStdlib();
    Write(joined(root, "dune-project"), "(lang dune 3.0)\n");
    Write(joined(joined(root, "lib"), "geometry.mli"),
          "(** Plane geometry. *)\n"
          "\n"
          "type point = { x : float; y : float }\n"
          "\n"
          "(** [distance a b] is the Euclidean distance.\n"
          "    @param a the first point\n"
          "    @param b the second point\n"
          "    @return a non-negative float *)\n"
          "val distance : point -> point -> float\n"
          "\n"
          "val origin : point\n"
          "(** The point [(0, 0)]. *)\n"
          "\n"
          "val scale : ?factor:float -> point -> point\n"
          "(** Scales a point. *)\n"
          "\n"
          "val old_dist : point -> point -> float\n"
          "[@@ocaml.deprecated \"use distance\"]\n"
          "\n"
          "module Shape : sig\n"
          "  type t = Circle of float | Square of float\n"
          "\n"
          "  val area : t -> float\n"
          "  (** The area of a shape. *)\n"
          "end\n");
    Write(joined(joined(root, "lib"), "geometry.ml"),
          "type point = { x : float; y : float }\n"
          "let distance a b = sqrt (((a.x -. b.x) ** 2.) +. ((a.y -. b.y) ** 2.))\n"
          "let origin = { x = 0.; y = 0. }\n"
          "let scale ?(factor = 2.) p = { x = p.x *. factor; y = p.y *. factor }\n"
          "let old_dist = distance\n"
          "module Shape = struct\n"
          "  type t = Circle of float | Square of float\n"
          "  let area = function Circle r -> 3.14 *. r *. r | Square s -> s *. s\n"
          "end\n");
    const char *main_src =
        "let d = Geometry.distance Geometry.origin Geometry.origin\n"
        "module G = Geometry\n"
        "let a = G.Shape.area (G.Shape.Circle 1.)\n"
        "open Geometry\n"
        "let p = scale ~factor:3. origin\n"
        "let q = Geometry.old_dist origin origin\n"
        "let r = Geometry.nope\n"
        "let s = Geometry.\n";
    const char *main_path = joined(joined(root, "bin"), "main.ml");
    Write(main_path, main_src);
    ocaml_loadpath_set_workspace(sv_from_cstr(root));
    OcamlDocument * doc = analyze(sv_from_cstr(main_src), main_path);

    const char *h = HoverText(doc, main_src, "distance", 0, 1);
    CHECK(Has(h, "val distance : point -> point -> float") && Has(h, "Euclidean distance"));
    CHECK(Has(h, "**Parameters**\n- `a`: the first point") && Has(h, "**Returns:** a non-negative float"));
    CHECK(Has(HoverText(doc, main_src, "origin", 0, 1), "The point `(0, 0)`."));
    h = HoverText(doc, main_src, "area", 0, 1);
    CHECK(Has(h, "val area : t -> float") && Has(h, "The area of a shape."));
    CHECK(Has(HoverText(doc, main_src, "Circle", 0, 1), "Circle of float"));
    CHECK(Has(HoverText(doc, main_src, "scale ~", 0, 1), "Scales a point."));
    CHECK(Has(HoverText(doc, main_src, "Geometry", 0, 1), "Plane geometry."));

    // Definition: the implementation; declaration: the interface.
    Pos p = At(main_src, "distance", 0, 1);
    OcamlLocation defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && Has(str_cstr(&defs.path), "geometry.ml") && !Has(str_cstr(&defs.path), ".mli") &&
          defs.range.line == 1 && defs.range.column == 4);
    OcamlLocation decl = locate(doc, p.line, p.col, true);
    CHECK(decl.found && Has(str_cstr(&decl.path), "geometry.mli") && decl.range.line == 8);
    p = At(main_src, "Geometry", 0, 1);
    defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && Has(str_cstr(&defs.path), "geometry.ml") && !Has(str_cstr(&defs.path), ".mli"));
    p = At(main_src, "area", 0, 1);
    defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && Has(str_cstr(&defs.path), "geometry.ml") && defs.range.line == 7);

    // Completion after `Geometry.`.
    p = At(main_src, "Geometry.\n", 9, 1);
    OcamlCompletions items = track_OcamlCompletions(ocaml_analysis_completions(doc, p.line, p.col));
    bool dist = false, shape = false;
    for (size_t i = 0; i < items.items.len; ++i) {
        const OcamlCompletion it = items.items.items[i];
        dist = dist || (sv_eq_cstr(str_view(&it.label), "distance") && sv_eq_cstr(str_view(&it.detail), "point -> point -> float"));
        shape = shape || (sv_eq_cstr(str_view(&it.label), "Shape") && it.kind == 9);
    }
    CHECK(dist && shape);
    OcamlDocument * d2 = analyze(sv_from_cstr("let x = Geo"), main_path);
    bool geo = false;
    OcamlCompletions more = track_OcamlCompletions(ocaml_analysis_completions(d2, 0, 11));
    for (size_t i = 0; i < more.items.len; ++i)
        geo = geo || sv_eq_cstr(str_view(&more.items.items[i].label), "Geometry");
    CHECK(geo);

    // Signature help with @param docs and a labelled optional parameter.
    const char *line = "let z = Geometry.distance Geometry.origin ";
    OcamlDocument * d3 = analyze(sv_from_cstr(line), main_path);
    OcamlSignatureHelp sh = signature(d3, 0, (int)strlen(line));
    CHECK(sh.signature.found && sh.active_parameter == 1 && sh.signature.parameter_docs.len == 2 && Has(str_cstr(&sh.signature.parameter_docs.items[1]), "the second point"));
    line = "let z = Geometry.scale ~factor:";
    d3 = analyze(sv_from_cstr(line), main_path);
    sh = signature(d3, 0, (int)strlen(line));
    CHECK(sh.signature.found && sh.active_parameter == 0 && sv_eq_cstr(str_view(&sh.signature.parameters.items[0]), "?factor:float"));

    // Diagnostics: deprecated, unbound.
    bool deprecated = false, unbound = false;
    OcamlDiagnostics diagnostics = track_OcamlDiagnostics(ocaml_analysis_diagnostics(doc));
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const OcamlDiagnostic d = diagnostics.items[i];
        if (eq(d.code, "deprecated")) {
            deprecated = true;
            CHECK((int)d.start.row == 5 && d.deprecated && Has(str_cstr(&d.message), "use distance"));
        }
        if (eq(d.code, "unbound-value")) {
            unbound = true;
            CHECK((int)d.start.row == 6 && d.severity == OCAML_DIAGNOSTIC_ERROR);
        }
    }
    CHECK(deprecated && unbound);

    // The implementation, with its interface beside it: hovers show the interface's docs.
    const char *impl_path = joined(joined(root, "lib"), "geometry.ml");
    const char *impl = ReadAll(impl_path);
    OcamlDocument * di = analyze(sv_from_cstr(impl), impl_path);
    h = HoverText(di, impl, "distance", 0, 1);
    CHECK(Has(h, "val distance : point -> point -> float") && Has(h, "Euclidean"));
    p = At(impl, "distance", 0, 1);
    decl = locate(di, p.line, p.col, true);
    CHECK(decl.found && Has(str_cstr(&decl.path), "geometry.mli"));

    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("Geometry.distance"))), "Euclidean"));
    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("Geometry.Shape.area"))), "The area"));
    CHECK(Has(owned_text(ocaml_analysis_documentation(doc, SV_LIT("Geometry"))), "Plane geometry"));
    ocaml_loadpath_set_workspace(SV_LIT(""));
}

static void TestModuleCache(const char *path) {
    Write(path, "val first : int\n");
    OcamlIndexedModule *first = ocaml_module_cache_file(sv_from_cstr(path));
    ocaml_index_retain(first);
    CHECK(single_name(first, "first"));
    CHECK(ocaml_module_cache_file(sv_from_cstr(path)) == first);
    Str implementation = str_from_cstr(path);
    str_truncate(&implementation, implementation.len - 1);
    const OcamlDocument *doc = analyze(SV_LIT("let first = 1"), str_cstr(&implementation));
    str_free(&implementation);

    // Changing the size invalidates the cache even when mtime has not moved.
    Write(path, "val replacement : string\n");
    OcamlIndexedModule *replacement = ocaml_module_cache_file(sv_from_cstr(path));
    ocaml_index_retain(replacement);
    CHECK(replacement != first && single_name(replacement, "replacement"));
    ocaml_module_cache_reset();
    const OcamlIndexedModule *after_reset = ocaml_module_cache_file(sv_from_cstr(path));
    CHECK(after_reset != replacement && single_name(after_reset, "replacement"));
    CHECK(single_name(first, "first"));
    CHECK(single_name(replacement, "replacement"));
    OcamlLocation declaration = locate(doc, 0, 4, true);
    CHECK(declaration.found && eq(str_cstr(&declaration.path), path));
    ocaml_index_free(first);
    ocaml_index_free(replacement);

}

// --- a library on MEP_OCAML_PATH: the Rosetta binding style -----------------------------------------

static void TestLibraryPath(const char *root) {
    UseFallbackStdlib();
    Write(joined(joined(joined(root, "lib"), "datamunge"), "datamunge.mli"),
          "(** Bindings to the datamunge statistics library. *)\n"
          "\n"
          "(** Descriptive statistics. *)\n"
          "module Stats : sig\n"
          "  (** [mean xs] is the arithmetic mean of [xs].\n"
          "      @param xs the samples (non-empty)\n"
          "      @raise Invalid_argument if [xs] is empty *)\n"
          "  val mean : float array -> float\n"
          "\n"
          "  (** [quantile ~p xs] is the [p]-quantile of [xs]. *)\n"
          "  val quantile : p:float -> float array -> float\n"
          "end\n"
          "\n"
          "(** A running counter. *)\n"
          "module Counter : sig\n"
          "  type t\n"
          "  (** The counter. *)\n"
          "\n"
          "  val create : int -> t\n"
          "  (** [create n] starts at [n]. *)\n"
          "\n"
          "  val add : t -> int -> int\n"
          "  (** [add c k] adds [k] and returns the new value. *)\n"
          "end\n");
    setenv("MEP_OCAML_PATH", joined(root, "lib"), 1);
    ocaml_module_cache_reset();
    const char *src =
        "let m = Datamunge.Stats.mean [| 1.; 2. |]\n"
        "let c = Datamunge.Counter.create 20\n"
        "open Datamunge\n"
        "let v = Counter.add c 22\n"
        "let q = Stats.quantile ~p:0.5 [||]\n";
    const char *path = joined(joined(root, "scratch"), "use.ml");
    OcamlDocument * doc = analyze(sv_from_cstr(src), path);
    const char *h = HoverText(doc, src, "mean", 0, 1);
    CHECK(Has(h, "val mean : float array -> float") && Has(h, "arithmetic mean"));
    CHECK(Has(h, "- `xs`: the samples (non-empty)") && Has(h, "- `Invalid_argument`: if `xs` is empty"));
    CHECK(Has(HoverText(doc, src, "create", 0, 1), "starts at `n`"));
    CHECK(Has(HoverText(doc, src, "add c", 0, 1), "adds `k`"));
    CHECK(Has(HoverText(doc, src, "Counter", 0, 1), "A running counter."));
    CHECK(Has(HoverText(doc, src, "Datamunge", 0, 1), "Bindings to the datamunge"));
    const Pos p = At(src, "mean", 0, 1);
    OcamlLocation defs = locate(doc, p.line, p.col, false);
    CHECK(defs.found && Has(str_cstr(&defs.path), "datamunge.mli") && defs.range.line == 7);
    const char *line = "let q = Datamunge.Stats.quantile ~p:";
    OcamlDocument * d2 = analyze(sv_from_cstr(line), path);
    OcamlSignatureHelp sh = signature(d2, 0, (int)strlen(line));
    CHECK(sh.signature.found && sv_eq_cstr(str_view(&sh.signature.label), "Datamunge.Stats.quantile : p:float -> float array -> float") && sh.active_parameter == 0);
    // The .mli opened directly: its own symbols, docs on hover.
    const char *mli_path = joined(joined(joined(root, "lib"), "datamunge"), "datamunge.mli");
    const char *mli = ReadAll(mli_path);
    OcamlDocument * dm = analyze(sv_from_cstr(mli), mli_path);
    CHECK(Has(HoverText(dm, mli, "mean :", 0, 1), "arithmetic mean"));
    OcamlSymbols syms = symbols(dm);
    bool stats = false, mean_child = false;
    for (size_t i = 0; i < syms.len; ++i) {
        const OcamlSymbol s = syms.items[i];
        if (sv_eq_cstr(s.name, "Stats") && s.kind == 2) stats = true;
        if (sv_eq_cstr(s.name, "mean") && s.parent >= 0 && sv_eq_cstr(syms.items[(size_t)s.parent].name, "Stats")) mean_child = true;
    }
    CHECK(stats && mean_child);
    OcamlDiagnostics interface_diagnostics = track_OcamlDiagnostics(ocaml_analysis_diagnostics(dm));
    for (size_t i = 0; i < interface_diagnostics.len; ++i) CHECK(!eq(interface_diagnostics.items[i].code, "syntax-error"));
    unsetenv("MEP_OCAML_PATH");
    ocaml_module_cache_reset();
}

// --- outline, folding, syntax errors, formatting ------------------------------------------------------

static void TestOutline(void) {
    const char *src =
        "(** Doc. *)\n"
        "type shape =\n"
        "  | Circle of float\n"
        "  | Rect of float * float\n"
        "\n"
        "exception Bad of string\n"
        "external c_sin : float -> float = \"sin\"\n"
        "\n"
        "module type S = sig\n"
        "  val name : string\n"
        "end\n"
        "\n"
        "module Impl : S = struct\n"
        "  let name = \"impl\"\n"
        "end\n"
        "\n"
        "class counter = object\n"
        "  val mutable n = 0\n"
        "  method incr = n <- n + 1\n"
        "end\n"
        "\n"
        "let area = function\n"
        "  | Circle r -> 3.14 *. r *. r\n"
        "  | Rect (w, h) -> w *. h\n";
    OcamlDocument * doc = analyze(sv_from_cstr(src), "/tmp/outline.ml");
    OcamlSymbols syms = symbols(doc);
    CHECK(find_symbol(syms, "shape") && find_symbol(syms, "shape")->kind == 10);
    CHECK(find_symbol(syms, "Circle") && find_symbol(syms, "Circle")->parent >= 0 &&
          sv_eq_cstr(syms.items[(size_t)find_symbol(syms, "Circle")->parent].name, "shape"));
    CHECK(find_symbol(syms, "Bad") && find_symbol(syms, "Bad")->kind == 24);
    CHECK(find_symbol(syms, "c_sin") && find_symbol(syms, "c_sin")->kind == 12);
    CHECK(find_symbol(syms, "S") && find_symbol(syms, "S")->kind == 11);
    CHECK(find_symbol(syms, "Impl") && find_symbol(syms, "Impl")->kind == 2);
    CHECK(find_symbol(syms, "counter") && find_symbol(syms, "counter")->kind == 5);
    CHECK(find_symbol(syms, "incr") && find_symbol(syms, "incr")->kind == 6);
    CHECK(find_symbol(syms, "area") && find_symbol(syms, "area")->range.line == 21);
    CHECK(Has(HoverText(doc, src, "Circle r", 0, 1), "Constructor of type `shape`"));
    OcamlSyntaxFolds folded = folds(doc);
    bool type_fold = false, module_fold = false, fn_fold = false;
    for (size_t i = 0; i < folded.len; ++i) {
        const OcamlSyntaxFold f = folded.items[i];
        type_fold = type_fold || (f.start_line == 1 && f.end_line == 3);
        module_fold = module_fold || (f.start_line == 12 && f.end_line == 14);
        fn_fold = fn_fold || (f.start_line == 21 && f.end_line == 23);
    }
    CHECK(type_fold && module_fold && fn_fold);

    OcamlDocument * bad = analyze(sv_from_cstr("let x = (1 + \nlet y = 2\n"), "");
    OcamlDiagnostics diags = track_OcamlDiagnostics(ocaml_analysis_diagnostics(bad));
    CHECK(diags.len && eq(diags.items[0].code, "syntax-error") && diags.items[0].severity == OCAML_DIAGNOSTIC_ERROR);
    CHECK(ocaml_lsp_diagnostic_fails(diags.items[0].severity));
    const OcamlDiagnostic d = diags.items[0];
    Str formatted = ocaml_lsp_format_diagnostic(SV_LIT("a.ml"), (int)d.start.row, (int)d.start.column,
                                               d.severity, str_view(&d.message), sv_from_cstr(d.code));
    CHECK(Has(owned_text(formatted), "a.ml:"));
    OcamlDocument * mli = analyze(sv_from_cstr("val f : int -> int\nmodule M : sig type t end\n"), "/tmp/x.mli");
    CHECK(!track_OcamlDiagnostics(ocaml_analysis_diagnostics(mli)).len);
}

static void TestFormatting(void) {
    OcamlEdits edits = format_text("let f x =\nx + 1\n\nlet g = 2\n", -1, 0);
    CHECK(!edits.error.len && edits.edits.len == 1);
    CHECK(edits.edits.items[0].line == 1 && edits.edits.items[0].end_line == 2 &&
          sv_eq_cstr(str_view(&edits.edits.items[0].text), "  x + 1\n"));
    edits = format_text("let f x =\n  x + 1\n", -1, 0);
    CHECK(!edits.edits.len && !edits.error.len);
    edits = format_text("let s = \"unterminated\n", -1, 0);
    CHECK(!edits.edits.len && edits.error.len);
    edits = format_text("let f x =\nx + 1\nlet g y =\ny\n", 3, 3);
    CHECK(!edits.error.len && edits.edits.len == 1 && edits.edits.items[0].line == 3 &&
          sv_eq_cstr(str_view(&edits.edits.items[0].text), "  y"));
}

static void TestRobustness(void) {
    // Every query on every prefix of a file must not crash.
    const char *src =
        "(** Doc *)\n"
        "module M = struct\n"
        "  type t = A | B of { x : int }\n"
        "  let rec f ?(k = 1) ~l = function A -> k | B { x } -> x + l\n"
        "end\n"
        "open M\n"
        "let () = List.iter (fun s -> print_endline s) [\"a\"; {|q|}]\n"
        "let x = M.f ~l:2 (B { x = 1 }) |> string_of_int\n";
    for (size_t n = 0; n <= strlen(src); ++n) {
        const size_t mark = cleanups.len;
        const OcamlDocument *doc = analyze(sv_make(src, n), "");
        const int last = (int)doc->lines.len - 1;
        const int col = (int)doc->lines.items[last].len;
        track_OcamlDiagnostics(ocaml_analysis_diagnostics(doc));
        track_OcamlCompletions(ocaml_analysis_completions(doc, last, col));
        owned_text(ocaml_analysis_hover(doc, last, col).text);
        signature(doc, last, col);
        locate(doc, last, col, false);
        references(doc, last, col);
        symbols(doc);
        folds(doc);
        for (int c = 0; c <= col; c += 3) owned_text(ocaml_analysis_hover(doc, last, c).text);
        clean_to(mark);
    }
    CHECK(true);
}

static void run_test(void (*test)(void)) {
    const size_t mark = cleanups.len;
    test();
    clean_to(mark);
}

int main(void) {
    Str directory = STR_INIT;
    fs_temp_dir(&directory);
    Str leaf = STR_INIT;
    str_appendf(&leaf, "mep-ocaml-lsp-test-%ld", (long)getpid());
    Str tmp = path_join(str_view(&directory), str_view(&leaf));
    str_free(&leaf);
    str_free(&directory);
    fs_remove_all(str_cstr(&tmp));
    if (!fs_mkdir_p(str_cstr(&tmp))) return 1;

    UseFallbackStdlib();
    run_test(TestOdoc);
    run_test(TestArrows);
    run_test(TestDocAttachment);
    run_test(TestLocals);
    // Use a document outside the checkout so project lookup cannot find
    // the embedded stdlib source files as ordinary project interfaces.
    TestFallbackStdlib(joined(str_cstr(&tmp), "fallback.ml"));
    clean_to(0);
    TestWorkspace(joined(str_cstr(&tmp), "ws"));
    clean_to(0);
    TestLibraryPath(joined(str_cstr(&tmp), "libs"));
    clean_to(0);
    TestModuleCache(joined(str_cstr(&tmp), "cached.mli"));
    clean_to(0);
    run_test(TestOutline);
    run_test(TestFormatting);
    run_test(TestRobustness);
    TestInstalledStdlib(joined(str_cstr(&tmp), "installed.ml"));
    clean_to(0);
    ocaml_module_cache_reset();
    fs_remove_all(str_cstr(&tmp));
    str_free(&tmp);
    array_free(&cleanups);
    printf("ocaml_lsp_test: %d checks passed\n", checks);
    return 0;
}
