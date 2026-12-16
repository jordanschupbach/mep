// Windowless analysis checks against the Mini fixture and, when available,
// GNAT and the datamunge Ada binding (MEP_ADA_DATAMUNGE).
#include "indexed_lsp_test.h"
#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/ada"
#define EXAMPLE FIXTURES "/example.adb"
#define SPEC FIXTURES "/mini.ads"
#define BODY FIXTURES "/mini.adb"

static IndexedCompletions complete_after(const char *text) {
    StrView src = read_fixture(EXAMPLE);
    size_t end = sv_find(src, SV_LIT("end Example;"), 0);
    StrView inserted =
        indexed_concat(&arena, sv_sub(src, 0, end), SV_LIT("   "), sv_from_cstr(text), SV_LIT("\n"), sv_tail(src, end));
    IndexedDocument *doc = analyze(inserted, EXAMPLE);
    Position p = find_position(src, "end Example;", 0, 0);
    return indexed_completions(query(doc, p.line, p.col + 3 + (int)strlen(text)));
}
static void test_diagnostics(void) {
    test_env("MEP_ADA_LINT", "0");
    const char *paths[] = {EXAMPLE, SPEC, BODY};
    for (size_t i = 0; i < 3; i++) {
        const char *f = paths[i];
        IndexedDocument *doc = analyze(read_fixture(f), f);
        IndexedDiagnostics diags = indexed_diagnostics(query(doc, 0, 0));

        CHECK((!diags.len));
    }
    IndexedDocument *bad = analyze(SV_LIT("procedure Main is\n   X : Integer := ;\nbegin\n   null\nend Main;\n"), "");
    IndexedDiagnostics diags = indexed_diagnostics(query(bad, 0, 0));
    CHECK(diags.len);
    CHECK(diags.items[0].severity == 1);
    CHECK(diags.items[0].range.line == 1);
    CHECK(has(keep(indexed_format_diagnostic("x.adb", diags.items[0])), "x.adb:2:"));
    CHECK(indexed_diagnostic_fails(diags.items[0]));
    // Ada 2022 aggregates, attributes on names, character literals next to ticks.
    CHECK((!indexed_diagnostics(
                query(analyze(SV_LIT("procedure P is\n   A : constant array (1 .. 2) of Integer := [1, 2];\n"
                                     "   C : Character := 'x';\n   S : String := A (1)'Image & C'Image;\n"
                                     "begin\n   null;\nend P;\n"),
                              ""),
                      0, 0))
                .len));
    // MEP_ADA_LINT=0: no GNAT.
    bool ran = true;
    CHECK((!indexed_lint(&arena, SV_LIT("procedure P is begin null end P;"), sv_from_cstr("p.adb"), &ran).len));
    CHECK(!ran);
    test_env("MEP_ADA_LINT", NULL);
    ran = false;
    IndexedDiagnostics gnat =
        indexed_lint(&arena, SV_LIT("procedure P is\nbegin\n   null\nend P;\n"), sv_from_cstr("p.adb"), &ran);
    if (ran) {
        printf("ada_lsp_test: GNAT found, syntax check: %zu diagnostic(s)\n", gnat.len);
        CHECK(gnat.len && sv_eq_cstr(gnat.items[0].code, "gnat") && gnat.items[0].range.line == 2);
        bool ok_ran = false;
        CHECK((!indexed_lint(&arena, read_fixture(SPEC), sv_from_cstr(SPEC), &ok_ran).len) && ok_ran);
        CHECK((!indexed_lint(&arena, read_fixture(EXAMPLE), sv_from_cstr(EXAMPLE), &ok_ran).len) && ok_ran);
    } else {
        printf("ada_lsp_test: no GNAT toolchain, syntax check skipped\n");
    }
}

static void test_symbols_and_folds(void) {
    IndexedDocument *doc = analyze(read_fixture(SPEC), SPEC);
    IndexedSymbols syms = indexed_symbols(query(doc, 0, 0));

    CHECK(find_symbol(syms, "Mini") && find_symbol(syms, "Mini")->kind == 4 && find_symbol(syms, "Mini")->parent < 0);
    CHECK(find_symbol(syms, "Point") && find_symbol(syms, "Point")->kind == 23);
    CHECK(find_symbol(syms, "X") && find_symbol(syms, "X")->kind == 8 &&
          sv_eq_cstr(syms.items[(size_t)(find_symbol(syms, "X")->parent)].name, "Point"));
    CHECK(find_symbol(syms, "Color") && find_symbol(syms, "Color")->kind == 10);
    CHECK(find_symbol(syms, "Green") && find_symbol(syms, "Green")->kind == 22 &&
          sv_eq_cstr(syms.items[(size_t)(find_symbol(syms, "Green")->parent)].name, "Color"));
    CHECK(find_symbol(syms, "Nrows") && find_symbol(syms, "Nrows")->kind == 12 &&
          sv_eq_cstr(syms.items[(size_t)(find_symbol(syms, "Nrows")->parent)].name, "Mini"));
    CHECK(find_symbol(syms, "Iris") &&
          sv_eq_cstr(syms.items[(size_t)(find_symbol(syms, "Iris")->parent)].name, "Data"));
    CHECK(find_symbol(syms, "Missing_Column") && find_symbol(syms, "Missing_Column")->kind == 24);
    CHECK(find_symbol(syms, "Max_Columns") && find_symbol(syms, "Max_Columns")->kind == 14);
    CHECK(find_symbol(syms, "Long_Float_Vectors") && find_symbol(syms, "Long_Float_Vectors")->kind == 4);
    // The outline (the UI mode's Members panel).
    IndexedOutline rows = indexed_outline(query(doc, 0, 0));
    bool saw_record = false, saw_nrows = false;
    for (size_t i = 0; i < rows.len; i++) {
        IndexedOutlineRow r = rows.items[i];
        if (sv_eq_cstr(r.name, "Point"))
            saw_record = sv_eq_cstr(r.kind, "record") && sv_eq_cstr(r.summary, "A point in the plane.");
        if (sv_eq_cstr(r.name, "Nrows"))
            saw_nrows = sv_eq_cstr(r.qualified, "Mini.Nrows") && r.depth == 1 && sv_eq_cstr(r.kind, "function");
    }
    CHECK(saw_record && saw_nrows);
    // Folds: the package, the record, the nested package, comment runs.
    IndexedFolds folds = indexed_folds(query(doc, 0, 0));
    StrView lines = read_fixture(SPEC);
    bool pkg = false, rec = false, data = false;
    for (size_t i = 0; i < folds.len; i++) {
        IndexedFold f = folds.items[i];
        if (f.start_line == find_position(lines, "package Mini is", 0, 0).line) pkg = true;
        if (f.start_line == find_position(lines, "type Point is record", 0, 0).line) rec = true;
        if (f.start_line == find_position(lines, "package Data is", 0, 0).line) data = true;
    }
    CHECK(pkg && rec && data);
    // The body: subprogram bodies fold, and their outline nests in the package body.
    IndexedDocument *body = analyze(read_fixture(BODY), BODY);
    IndexedSymbols bsyms = indexed_symbols(query(body, 0, 0));
    bool nested = false;
    for (size_t i = 0; i < bsyms.len; i++) {
        IndexedSymbol s = bsyms.items[i];
        if (sv_eq_cstr(s.name, "Iris") && s.parent >= 0 && sv_eq_cstr(bsyms.items[(size_t)(s.parent)].name, "Data"))
            nested = true;
    }
    CHECK(nested);
    CHECK(indexed_folds(query(body, 0, 0)).len >= 6);
}

static void test_docs(void) {
    set_workspace(FIXTURES);
    CHECK(indexed_index_size(workspace) > 20);
    StrView nrows = documentation("Frame_Record.Nrows", NULL);
    CHECK(has(nrows, "function Nrows (Self : Frame_Record) return Natural"));
    CHECK(has(nrows, "The number of rows."));
    // Case-insensitive, and a package's members through its nested package.
    CHECK(has(documentation("mini.data.iris", NULL), "Edgar Anderson"));
    CHECK(has(documentation("FRAME_RECORD.nrows", NULL), "The number of rows."));
    // GNATdoc tags and an indented code example.
    StrView add = documentation("Add_Column", NULL);
    CHECK(has(add, "**Parameters**") && has(add, "- `Name` — The column's name.") && has(add, "**Raises**"));
    StrView col = documentation("Column", NULL);
    CHECK(has(col, "```\nV : Long_Float_Vector := F.Column (\"x\");\n```"));
    CHECK(has(documentation("New_Frame", NULL), "**Returns** The frame (free it with Free)."));
    // A package's comment follows its `is`; its members are listed.
    StrView mini = documentation("Mini", NULL);
    CHECK(has(mini, "Tiny data frames") && has(mini, "**Members**") && has(mini, "function New_Frame return Frame"));
    // A type lists its components and primitive operations.
    StrView fr = documentation("Frame_Record", NULL);
    CHECK(has(fr, "A table of named numeric columns.") && has(fr, "Add_Column"));
    // Predefined names.
    CHECK(has(documentation("Ada.Text_IO.Put_Line", NULL), "Writes Item and a line terminator"));
    CHECK((!documentation("No_Such_Thing", NULL).len));
    // A record component.
    CHECK(has(documentation("Point.Y", NULL), "The vertical position."));
}

static void test_completion(void) {
    set_workspace(FIXTURES);
    // Primitive operations of the tagged type, through the access type.
    IndexedCompletions items = complete_after("F.");
    CHECK(has_label(items, "Add_Column") && has_label(items, "Nrows") && has_label(items, "Column"));
    CHECK(!has_label(items, "New_Frame") && !has_label(items, "Rows")); // not a primitive; private component
    // A prefix filters case-insensitively.
    items = complete_after("F.add");
    CHECK(has_label(items, "Add_Column") && !has_label(items, "Nrows"));
    // Record components.
    items = complete_after("P.");
    CHECK(has_label(items, "X") && has_label(items, "Y") && items.len == 2);
    // A package's declarations, and its nested package.
    items = complete_after("Mini.");
    CHECK(has_label(items, "New_Frame") && has_label(items, "Data") && has_label(items, "Point") &&
          has_label(items, "Red"));
    items = complete_after("Mini.Data.");
    CHECK(has_label(items, "Iris"));
    // A generic instance's operations (Ada.Containers.Vectors).
    items = complete_after("F.Column (\"x\").");
    CHECK(has_label(items, "Length") && has_label(items, "Append"));
    items = complete_after("Long_Float_Vectors.");
    CHECK(has_label(items, "Empty_Vector") && has_label(items, "Vector"));
    // Predefined packages.
    items = complete_after("Ada.Text_IO.");
    CHECK(has_label(items, "Put_Line") && has_label(items, "New_Line"));
    // Attributes after a tick.
    items = complete_after("X := Natural'");
    CHECK(has_label(items, "Image") && has_label(items, "Last"));
    // A bare prefix: locals, the binding, Standard, keywords.
    items = complete_after("Tot");
    CHECK(has_label(items, "Total"));
    items = complete_after("New_F");
    CHECK(has_label(items, "New_Frame"));
    items = complete_after("Long_Long");
    CHECK(has_label(items, "Long_Long_Integer"));
    items = complete_after("retu");
    CHECK(has_label(items, "return"));
    // Nothing inside a string or comment.
    CHECK((!complete_after("Put_Line (\"F.").len));
    CHECK((!complete_after("--  F.").len));
}

static void test_hover(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    Position pos = find_position(lines, "F.Add_Column", 0, 3);
    IndexedHover h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "procedure Add_Column") && has(h.text, "Adds a numeric column."));
    // Overloads (Column (Name) and Column (Index) take one argument each).
    pos = find_position(lines, "F.Column", 0, 3);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "function Column") && has(h.text, "more overload"));
    // A local, a parameter-less function, a record component.
    pos = find_position(lines, "Total := Total", 0, 1);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "Total : Long_Float"));
    pos = find_position(lines, "Data.Iris", 0, 6);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "Edgar Anderson"));
    pos = find_position(lines, "P.X :=", 0, 2);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "The horizontal position."));
    // Case-insensitive.
    IndexedDocument *lower = analyze(SV_LIT("with Mini; use Mini;\nprocedure Q is\n   f : frame := new_frame;\nbegin\n"
                                            "   f.add_column (\"x\", long_float_vectors.empty_vector);\nend Q;\n"),
                                     FIXTURES "/q.adb");
    h = indexed_hover(query(lower, 4, 6));
    CHECK(h.found && has(h.text, "Adds a numeric column."));
    h = indexed_hover(query(lower, 2, 9));
    CHECK(h.found && has(h.text, "A handle to a frame."));
    // Predefined.
    pos = find_position(lines, "Put_Line (\"rows\"", 0, 0);
    h = indexed_hover(query(doc, pos.line, pos.col + 1));
    CHECK(h.found && has(h.text, "Writes Item and a line terminator"));
    // An attribute.
    pos = find_position(lines, "Natural'Image", 0, 9);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "as a String"));
    // A body's declaration shows its spec's doc.
    StrView blines = read_fixture(BODY);
    IndexedDocument *body = analyze(blines, BODY);
    pos = find_position(blines, "function Nrows", 0, 9);
    h = indexed_hover(query(body, pos.line, pos.col));
    CHECK(h.found && has(h.text, "The number of rows."));
}

static void test_signature_help(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    // `F.Add_Column (` drops Self.
    Position pos = find_position(lines, "F.Add_Column (\"x\", ", 0, 19);
    IndexedSignature sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found && sv_eq_cstr(sh.label, "Add_Column (Name : String; Values : Long_Float_Vector)"));
    CHECK(sh.active_param == 1 && sh.params.len == 2);
    // A plain call keeps every parameter.
    IndexedDocument *plain = analyze(
        SV_LIT("with Mini; use Mini;\nprocedure Q is\n   F : Frame;\nbegin\n   Free (\nend Q;\n"), FIXTURES "/q.adb");
    sh = indexed_signature(query(plain, 4, 9));
    CHECK(sh.found && has(sh.label, "Free (Self : in out Frame)") && sh.active_param == 0);
    // Named association.
    IndexedDocument *named = analyze(
        SV_LIT("with Mini; use Mini;\nprocedure Q is\n   F : Frame;\nbegin\n   F.Add_Column (Values => \nend Q;\n"),
        FIXTURES "/q.adb");
    sh = indexed_signature(query(named, 4, 28));
    CHECK(sh.found && sh.active_param == 1);
}

static void test_definition_references_rename(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    // A call goes to the spec.
    Position pos = find_position(lines, "F.Add_Column", 0, 3);
    IndexedLocations defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len && has(defs.items[0].path, "mini.ads"));
    // A local.
    pos = find_position(lines, "Total := Total", 0, 10);
    defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len == 1 && (!defs.items[0].path.len) &&
          defs.items[0].range.line == find_position(lines, "Total : Long_Float", 0, 0).line);
    // Spec <-> body.
    StrView slines = read_fixture(SPEC);
    IndexedDocument *spec = analyze(slines, SPEC);
    pos = find_position(slines, "function Nrows", 0, 10);
    defs = indexed_definition(query(spec, pos.line, pos.col));
    CHECK(defs.len == 1 && has(defs.items[0].path, "mini.adb"));
    StrView blines = read_fixture(BODY);
    CHECK(defs.items[0].range.line == find_position(blines, "function Nrows", 0, 0).line);
    IndexedDocument *body = analyze(blines, BODY);
    pos = find_position(blines, "function Nrows", 0, 10);
    defs = indexed_definition(query(body, pos.line, pos.col));
    CHECK(defs.len == 1 && has(defs.items[0].path, "mini.ads") &&
          defs.items[0].range.line == find_position(slines, "function Nrows", 0, 0).line);
    // Overloaded spec <-> body pairs by parameter profile.
    pos = find_position(slines, "function Column (Self : Frame_Record; Index", 0, 10);
    defs = indexed_definition(query(spec, pos.line, pos.col));
    CHECK(defs.len == 1 &&
          defs.items[0].range.line == find_position(blines, "function Column (Self : Frame_Record; Index", 0, 0).line);
    // A package spec <-> body.
    pos = find_position(slines, "package Mini", 0, 9);
    defs = indexed_definition(query(spec, pos.line, pos.col));
    CHECK(defs.len == 1 && has(defs.items[0].path, "mini.adb"));
    // References: the local Total (case-insensitive).
    IndexedDocument *src =
        analyze(SV_LIT("procedure Q is\n   Total : Integer := 0;\nbegin\n   TOTAL := total + 1;\nend Q;\n"), "");
    IndexedReferences refs = indexed_references(query(src, 1, 4));
    CHECK(refs.len == 3 && refs.items[0].is_definition && !refs.items[1].is_definition);
    // Rename: the local everywhere, with the new spelling.
    Str error = {0};
    IndexedEdits edits = indexed_rename(query(src, 3, 4), SV_LIT("Sum"), &error);
    CHECK((!error.len) && edits.len == 3 && sv_eq_cstr(edits.items[1].new_text, "Sum"));
    edits = indexed_rename(query(src, 3, 4), SV_LIT("begin"), &error);
    CHECK(error.len && (!edits.len));
    edits = indexed_rename(query(src, 3, 4), SV_LIT("Bad__Name"), &error);
    CHECK(error.len);
    // A name declared in the binding is not renamed from a client.
    pos = find_position(lines, "F.Add_Column", 0, 3);
    CHECK(!indexed_prepare_rename(query(doc, pos.line, pos.col)).found);
    pos = find_position(lines, "Total := Total", 0, 1);
    CHECK(indexed_prepare_rename(query(doc, pos.line, pos.col)).found);
    // Same-named locals in different subprograms stay apart.
    IndexedDocument *two = analyze(
        SV_LIT("package body P is\n   procedure A is\n      N : Integer := 1;\n   begin\n      N := N + 1;\n"
               "   end A;\n   procedure B is\n      N : Integer := 2;\n   begin\n      N := 0;\n   end B;\nend P;\n"),
        "");
    refs = indexed_references(query(two, 4, 6));
    CHECK(refs.len == 3);
    for (size_t i = 0; i < refs.len; i++) {
        IndexedReference r = refs.items[i];
        CHECK(r.range.line >= 2 && r.range.line <= 4);
    }
    str_free(&error);
}

static long long elapsed_ms(int64_t start) {
    return (long long)((time_monotonic_ns() - start) / 1000000);
}
static void test_large_file(void) {
    Str src = str_from_cstr("package Big is\n");
    for (int i = 0; i < 3000; i++)
        str_appendf(&src,
                    "   type T%d is tagged record\n      F : Integer;\n   end record;\n   --  Type %d.\n   function "
                    "Op%d (Self : T%d; A : Integer) return Integer;\n   --  Op.\n",
                    i, i, i, i);
    str_append_cstr(&src, "end Big;\n");
    int64_t start = time_monotonic_ns();
    IndexedDocument *doc = analyze(str_view(&src), "");
    long long ms = elapsed_ms(start);
    printf("ada_lsp_test: analysed 18003 lines in %lld ms\n", ms);
    CHECK(indexed_symbols(query(doc, 0, 0)).len == 9001);
    CHECK(ms < 3000);
    str_free(&src);
}
static void test_dataframe(IndexedDocument *doc, StrView text) {
    Position pos = find_position(text, "Sales.Add_String_Column", 0, 6);
    IndexedQuery q = query(doc, pos.line, pos.col);
    IndexedHover h = indexed_hover(q);
    CHECK(h.found && has(h.text, "procedure Add_String_Column"));
    IndexedCompletions items = indexed_completions(query(doc, pos.line, pos.col + 4));
    CHECK(has_label(items, "Add_String_Column") && has_label(items, "Add_Numeric_Column") &&
          !has_label(items, "Nrows"));
    IndexedCompletions all = indexed_completions(q);
    CHECK(has_label(all, "Nrows") && has_label(all, "Select_Kw") && all.len > 50);
    IndexedSignature sh = indexed_signature(query(doc, pos.line, pos.col + 19));
    CHECK(sh.found && has(sh.label, "Add_String_Column (") && !has(sh.label, "Self"));
    IndexedLocations defs = indexed_definition(q);
    CHECK(defs.len && has(defs.items[0].path, "datamunge.ads"));
    Position shape = find_position(text, "Cleaned.Shape", 0, 8);
    CHECK(has(indexed_hover(query(doc, shape.line, shape.col)).text, "Shape"));
}
static void test_datamunge(void) {
    const char *env = getenv("MEP_ADA_DATAMUNGE"), *home = getenv("HOME");
    Str dir = env ? str_from_cstr(env) : str_printf("%s/projects/datamunge/src/datamungeada/ada", home ? home : "");
    Str spec = path_join(str_view(&dir), SV_LIT("datamunge.ads"));
    bool available = fs_exists(str_cstr(&spec));
    str_free(&spec);
    if (!available) {
        printf("ada_lsp_test: binding unavailable in %s, skipped\n", str_cstr(&dir));
        str_free(&dir);
        return;
    }
    test_env("MEP_ADA_LINT", "0");
    test_env("MEP_ADA_PATH", str_cstr(&dir));
    int64_t start = time_monotonic_ns();
    set_workspace(NULL);
    long long ms = elapsed_ms(start);
    printf("ada_lsp_test: indexed %zu declarations in %lld ms\n", indexed_index_size(workspace), ms);
    CHECK(indexed_index_size(workspace) > 4000);
    CHECK(ms < 3000);
    StrView nrows = documentation("Data_Frame_Record.Nrows", NULL);
    CHECK(has(nrows, "function Nrows (Self : Data_Frame_Record) return Long_Long_Integer"));
    CHECK(has(nrows, "datamunge::DataFrame::nrows"));
    StrView iris = documentation("Datamunge.Data.Iris", NULL);
    CHECK(has(iris, "function Iris return Data_Frame") && has(iris, "Edgar Anderson"));
    CHECK(has(documentation("data_frame_record.add_string_column", NULL), "Add_String_Column"));
    for (int i = 0; i < 2; i++) {
        Str file = path_join(str_view(&dir), i ? SV_LIT("datamunge.adb") : SV_LIT("datamunge.ads"));
        IndexedDocument *doc = analyze(read_fixture(str_cstr(&file)), str_cstr(&file));
        CHECK(!indexed_diagnostics(query(doc, 0, 0)).len);
        str_free(&file);
        reset_documents();
    }
    Str examples = path_join(path_dirname(path_dirname(path_dirname(str_view(&dir)))), SV_LIT("examples/ada"));
    set_workspace(str_cstr(&examples));
    StrList entries = {0};
    fs_list_dir(str_cstr(&examples), &entries);
    int files = 0;
    for (size_t i = 0; i < entries.len; i++) {
        StrView name = str_view(&entries.items[i]), ext = path_extension(name);
        if (!sv_eq_cstr(ext, "ads") && !sv_eq_cstr(ext, "adb")) continue;
        Str file = path_join(str_view(&examples), name);
        StrView text = read_fixture(str_cstr(&file));
        IndexedDocument *doc = analyze(text, str_cstr(&file));
        CHECK(!indexed_diagnostics(query(doc, 0, 0)).len);
        files++;
        if (sv_eq_cstr(name, "dataframe_ex.adb")) test_dataframe(doc, text);
        str_free(&file);
        reset_documents();
    }
    printf("ada_lsp_test: %d datamunge examples parse clean\n", files);
    CHECK(files > 20);
    strlist_free(&entries);
    str_free(&examples);
    str_free(&dir);
    test_env("MEP_ADA_PATH", NULL);
    test_env("MEP_ADA_LINT", NULL);
}
static void test_robustness(void) {
    static const char *const samples[] = {
        "",
        "package",
        "package P",
        "package P is",
        "package body",
        "package P is new",
        "procedure",
        "procedure P (",
        "procedure P (X :",
        "function F return",
        "function F (X : Integer) return Integer is (X",
        "type",
        "type T is",
        "type T is (",
        "type T is record",
        "type T is new",
        "type T (D : Integer) is record case D is when 1 => X :",
        "subtype S is",
        "task type T is entry E (",
        "protected type P is",
        "generic",
        "generic type T is private;",
        "separate (P)",
        "with",
        "with Ada.",
        "X.",
        "X'",
        "X'(",
        "'a",
        "\"abc",
        "--",
        "for X in",
        "declare",
        "begin end;",
        "end",
        "end;",
        "is",
        "F (A => ",
        "A := [",
        "A := (others =>",
        "return R : T do",
        "exception when E : others =>",
        "for X use record",
        "pragma",
        "entry E when",
        "accept E do",
        "select",
        "x.y.z.",
        "type A is access",
        "type A is access procedure (",
        "overriding procedure P",
        "private",
        "package P is private type T is null record; end P;",
        "procedure P is begin null; end P; procedure Q",
    };
    set_workspace(FIXTURES);
    for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++) {
        StrView s = sv_from_cstr(samples[i]);
        IndexedDocument *doc = analyze(s, "");
        IndexedQuery q = query(doc, 0, 0);
        indexed_diagnostics(q);
        indexed_symbols(q);
        indexed_folds(q);
        indexed_outline(q);
        for (size_t c = 0; c <= s.len + 1; c++) {
            q.col = (int)c;
            indexed_completions(q);
            indexed_hover(q);
            indexed_signature(q);
            indexed_definition(q);
            indexed_references(q);
            indexed_prepare_rename(q);
        }
        documentation(samples[i], doc);
        reset_documents();
    }
    CHECK(true);
}
int main(void) {
    workspace = indexed_workspace_new();
    void (*const tests[])(void) = {test_diagnostics,
                                   test_symbols_and_folds,
                                   test_docs,
                                   test_completion,
                                   test_hover,
                                   test_signature_help,
                                   test_definition_references_rename,
                                   test_large_file,
                                   test_datamunge,
                                   test_robustness};
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        tests[i]();
        reset_documents();
    }
    indexed_workspace_free(workspace);
    printf("ada_lsp_test: %d checks passed\n", checks);
    return 0;
}
