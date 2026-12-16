// Exercise Tcl analysis and the wire representation returned to editors.
#include "tcl_lsp_wire.h"
#include "tcl_lsp_document.h"
#include "tcl_lsp_help.h"
#include "test_workspace.h"
#include <string.h>

static int checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #c, __FILE__, __LINE__);                                    \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)
static const char *sample = "# Greets someone.\n"
                            "proc ::app::greet {name {greeting hello}} {\n"
                            "    set msg \"$greeting, $name\"\n"
                            "    if {[string length $name] > 10} {\n"
                            "        set msg [string range $msg 0 9]\n"
                            "    }\n"
                            "    puts $msg\n"
                            "}\n"
                            "namespace eval app {\n"
                            "    variable count 0\n"
                            "    proc run {} {\n"
                            "        variable count\n"
                            "        incr count\n"
                            "        greet world\n"
                            "    }\n"
                            "}\n"
                            "oo::class create Counter {\n"
                            "    variable n\n"
                            "    method bump {} { incr n }\n"
                            "}\n"
                            "::app::greet bob\n";
static TclLspWireDocument *doc;
static JsonValue response;
static Str error;
static void open_text(const char *path, const char *text) {
    if (doc) tcl_lsp_wire_document_free(doc);
    doc = tcl_lsp_wire_document_new(sv_from_cstr(path), sv_from_cstr(text));
}
static const JsonValue *field(const JsonValue *v, const char *name) {
    static const JsonValue empty = {0};
    const JsonValue *value = json_object_get(v, sv_from_cstr(name));
    return value ? value : &empty;
}
static const char *text(const JsonValue *v, const char *name) {
    return str_cstr(&field(v, name)->string);
}
static int pos(const JsonValue *v, const char *end, const char *coord) {
    return (int)field(field(field(v, "range"), end), coord)->number;
}
static JsonValue *query(TclLspMethod kind, int line, int col, const char *name) {
    json_free(&response);
    response = tcl_lsp_wire_query(doc, kind,
                                  (TclWireQuery){SV_LIT("file:///x.tcl"), sv_from_cstr(name), line, col, true}, &error);
    return &response;
}
static const char *hover(int line, int col) {
    return text(field(query(TCL_LSP_HOVER, line, col, ""), "contents"), "value");
}
static const JsonValue *signature(int line, int col) {
    const JsonValue *a = field(query(TCL_LSP_SIGNATURE, line, col, ""), "signatures");
    if (!a->len) abort();
    return &a->items[0];
}
static size_t diagnostics(const char *src) {
    open_text("", src);
    json_free(&response);
    response = tcl_lsp_wire_diagnostics(doc);
    return response.len;
}
static const JsonValue *one(const char *src) {
    if (!diagnostics(src)) abort();
    return &response.items[0];
}
static bool has_code(const char *code, int line) {
    for (size_t i = 0; i < response.len; i++) {
        const JsonValue *diag = &response.items[i];
        if (!strcmp(text(diag, "code"), code) && pos(diag, "start", "line") == line) return true;
    }
    return false;
}
static void test_diagnostics(void) {
    CHECK(!diagnostics(sample));
    const JsonValue *d = one("set a {x\n");
    CHECK(!strcmp(text(d, "code"), "syntax-error") && !strcmp(text(d, "message"), "missing close-brace") &&
          pos(d, "start", "line") == 0 && pos(d, "start", "character") == 6);
    d = one("puts ok\nset b \"x\"y\n");
    CHECK(!strcmp(text(d, "message"), "extra characters after close-quote") && pos(d, "start", "line") == 1 &&
          pos(d, "start", "character") == 9);
    d = one("set x [foo\n");
    CHECK(!strcmp(text(d, "message"), "missing close-bracket") && pos(d, "start", "character") == 6);
    d = one("puts ${a\n");
    CHECK(!strcmp(text(d, "message"), "missing close-brace for variable name"));
    d = one("proc f {} {\n    expr {1 +}\n}\n");
    CHECK(!strcmp(text(d, "message"), "missing operand at _@_ in expression \"1 +_@_\"") &&
          pos(d, "start", "line") == 1);
    d = one("if {$a eq b} {}\n");
    CHECK(!strncmp(text(d, "message"), "invalid bareword \"b\" in", 23));
    d = one("while {(1} {}\n");
    CHECK(!strcmp(text(d, "message"), "unbalanced open paren in expression \"(1\""));
    d = one("proc f {} {\n  #if {\n}\n");
    CHECK(!strcmp(text(d, "message"), "missing close-brace: possible unbalanced brace in comment"));
    d = one("expr {08 + 1}\n");
    CHECK(strstr(text(d, "message"), "(invalid octal number?)"));
    // A [command] inside an expression inside a proc.
    d = one("proc f {} {\n    if {[llength \"a]} {}\n}\n");
    CHECK(!strcmp(text(d, "message"), "missing \" in expression \"[llength \"a]\"") && pos(d, "start", "line") == 1);
    diagnostics("proc f {items} {\n"
                "    set unused 1\n"
                "    set n [llength items]\n"
                "    expr $n + 1\n"
                "    string length\n"
                "    string lenx $n\n"
                "    regexp {a(b)} $n all sub\n"
                "    return $n\n"
                "}\n");
    CHECK(has_code("unused-variable", 1));
    CHECK(has_code("missing-dollar", 2));
    CHECK(has_code("unbraced-expr", 3));
    CHECK(has_code("wrong-args", 4));
    CHECK(has_code("unknown-subcommand", 5));
    CHECK(!has_code("unused-variable", 6)); // regexp's match variables are placeholders
    for (size_t i = 0; i < response.len; i++) {
        const JsonValue *diag = &response.items[i];
        if (!strcmp(text(diag, "code"), "wrong-args"))
            CHECK(!strcmp(text(diag, "message"), "wrong # args: should be \"string length string\""));
    }
    CHECK(!diagnostics("proc set {a b c} {}\nset 1 2 3\nstring len x\n"));
    CHECK(!diagnostics("proc f {} {\n set x 1\n eval $::cmd\n}\n"));
    CHECK(!diagnostics("if $done {puts y}\nset v [expr $e]\n"));
}
static bool has_item(const JsonValue *items, const char *name) {
    for (size_t i = 0; i < items->len; i++)
        if (!strcmp(text(&items->items[i], "label"), name)) return true;
    return false;
}
static void test_features(void) {
    open_text("", sample);
    CHECK(strstr(hover(3, 11), "string subcommand"));
    CHECK(strstr(hover(3, 17), "string length string"));
    const char *h = hover(13, 9);
    CHECK(strstr(h, "proc ::app::greet {name {greeting hello}}"));
    CHECK(strstr(h, "Greets someone."));
    CHECK(strstr(hover(2, 9), "local variable msg"));
    CHECK(strstr(hover(2, 18), "parameter greeting"));
    open_text("", "expr {sqrt(2)}\n");
    CHECK(strstr(hover(0, 7), "sqrt"));
    open_text("", "proc f {alpha} {\n    set beta 1\n    puts $\n}\n");
    const JsonValue *items = field(query(TCL_LSP_COMPLETION, 2, 10, ""), "items");
    CHECK(has_item(items, "alpha") && has_item(items, "beta") && !has_item(items, "env"));
    open_text("", "str\n");
    items = field(query(TCL_LSP_COMPLETION, 0, 3, ""), "items");
    CHECK(has_item(items, "string") && !has_item(items, "set"));
    const JsonValue *edit = field(&items->items[0], "textEdit");
    CHECK(pos(edit, "start", "character") == 0 && pos(edit, "end", "character") == 3);
    open_text("", "set n [string le\n");
    items = field(query(TCL_LSP_COMPLETION, 0, 16, ""), "items");
    CHECK(has_item(items, "length") && !has_item(items, "range"));
    open_text("", "proc greet {} {}\ngr\n");
    CHECK(has_item(field(query(TCL_LSP_COMPLETION, 1, 2, ""), "items"), "greet"));
    open_text("", "string range $s 0 \nlsort -unique \n");
    const JsonValue *sh = signature(0, 18);
    CHECK(!strcmp(text(sh, "label"), "string range string first last"));
    CHECK(field(sh, "parameters")->len == 3 && field(&response, "activeParameter")->number == 2);
    open_text("", sample);
    CHECK(!strcmp(text(signature(13, 15), "label"), "::app::greet name {greeting hello}"));
    query(TCL_LSP_DEFINITION, 6, 11, "");
    CHECK(response.len == 1 && pos(response.items, "start", "line") == 2 &&
          pos(response.items, "start", "character") == 8);
    CHECK(query(TCL_LSP_REFERENCES, 2, 9, "")->len == 4);
    CHECK(query(TCL_LSP_REFERENCES, 13, 9, "")->len == 3);
    query(TCL_LSP_DEFINITION, 20, 8, "");
    CHECK(response.len == 1 && pos(response.items, "start", "line") == 1);
    CHECK(query(TCL_LSP_REFERENCES, 12, 14, "")->len == 3);
    const JsonValue *edits = field(field(query(TCL_LSP_RENAME, 13, 9, "hello"), "changes"), "file:///x.tcl");
    CHECK(edits->len == 3);
    for (size_t i = 0; i < edits->len; i++) {
        const JsonValue *v = &edits->items[i];
        CHECK(!strcmp(text(v, "newText"), "hello") && pos(v, "end", "character") - pos(v, "start", "character") == 5);
    }
    query(TCL_LSP_PREPARE_RENAME, 20, 10, "");
    CHECK(!strcmp(text(&response, "placeholder"), "greet") && pos(&response, "start", "character") == 7);
    CHECK(!query(TCL_LSP_RENAME, 2, 9, "bad name")->len && error.len);
    const TclLspSymbolRecord *syms = tcl_lsp_records_symbols(doc->records);
    Str got = {0};
    for (size_t i = 0; i < tcl_lsp_records_symbol_count(doc->records); i++)
        str_appendf(&got, "%s/%d ", str_cstr(&syms[i].name), syms[i].parent);
    CHECK(sv_eq_cstr(str_view(&got), "::app::greet/-1 app/-1 count/1 run/1 Counter/-1 n/4 bump/4 "));
    str_free(&got);
    query(TCL_LSP_FOLDS, 0, 0, "");
    bool body = false;
    for (size_t i = 0; i < response.len; i++)
        if (field(&response.items[i], "startLine")->number == 1 && field(&response.items[i], "endLine")->number == 6)
            body = true;
    CHECK(body);
    open_text("", "proc f {} {\nputs x\n}");
    query(TCL_LSP_FORMAT, 0, 0, "");
    CHECK(!error.len && response.len == 1 && strstr(text(response.items, "newText"), "    puts x"));
    open_text("", "proc f {} {\n    puts x\n}\n");
    CHECK(!query(TCL_LSP_FORMAT, 0, 0, "")->len);
    Str report = {0};
    tcl_lsp_wire_parse_report(SV_LIT("if {$a} {puts [b]}\n"), &report);
    CHECK(sv_eq_cstr(str_view(&report), "script 0 19 ok\nexpr 4 6 ok\nscript 9 17 ok\ncmd 15 17 ok\n"));
    str_free(&report);
}
static void test_robustness(void) {
    Str src = str_from_cstr(sample);
    str_append_cstr(&src, "switch -glob -- $x {\n  a* { set y [expr {$x ** 2}] }\n  default -\n  b {}\n}\n"
                          "try { open f } on error {msg opts} { puts $msg } finally { close $f }\n"
                          "dict for {k v} $d { lappend out $k }\nforeach {a b} $l { set c {*}$a }\n"
                          "set s \"a\\\n b $arr(x$y) [list \\{]\"\n");
    for (size_t n = 0; n <= src.len; n += 3) {
        TclLspWireDocument *d = tcl_lsp_wire_document_new(SV_LIT(""), sv_sub(str_view(&src), 0, n));
        tcl_lsp_wire_exercise(d, -1, 0);
        int last = (int)d->lines.len - 1;
        for (int col = 0; col <= (int)d->lines.items[last].len; col++)
            tcl_lsp_wire_exercise(d, last, col);
        tcl_lsp_wire_document_free(d);
    }
    str_clear(&src);
    for (int i = 0; i < 5000; i++)
        str_append_cstr(&src, "if 1 {");
    for (int i = 0; i < 5000; i++)
        str_push(&src, '}');
    diagnostics(str_cstr(&src));
    str_clear(&src);
    for (int i = 0; i < 20000; i++)
        str_push(&src, '[');
    diagnostics(str_cstr(&src));
    str_free(&src);
}

static void test_workspace_help(void) {
    Str root = test_workspace();
    test_write_file(root, "proj/lib/helpers.tcl",
                    "# Adds one to x.\n#\n# Returns x + 1.\nproc add1 {x} {\n    expr {$x + 1}\n}\n");
    test_write_file(root, "pkgs/datamunge/datamunge.tcl",
                    "package provide datamunge 1.0\nnamespace eval datamunge {\n    # Arithmetic mean of a list.\n"
                    "    proc mean {values {weights {}}} {\n        return 0\n    }\n}\n");
    test_write_file(root, "pkgs/datamunge/pkgIndex.tcl", "package ifneeded datamunge 1.0 [list source x]\n");
    Str main_path = path_join(str_view(&root), SV_LIT("proj/main.tcl"));
    Str uri = str_printf("file://%s", str_cstr(&main_path));
    open_text(str_cstr(&uri),
              "source [file join [file dirname [info script]] lib helpers.tcl]\n"
              "lappend auto_path ../pkgs\npackage require datamunge\nset y [add1 2]\nputs [datamunge::mean {1 2 3}]\n");
    TclLspWorkspace *ws = tcl_lsp_workspace_new(tcl_workspace_defs_free);
    StrList files = {0}, dirs = {0};
    tcl_lsp_workspace_search(ws, str_view(&doc->path), doc->lines.items, doc->lines.len, &files);
    Str helper = path_join(str_view(&root), SV_LIT("proj/lib/helpers.tcl"));
    CHECK(files.len && sv_eq(str_view(&files.items[0]), str_view(&helper)));
    const char *h = hover(3, 9);
    CHECK(strstr(h, "proc ::add1 {x}"));
    CHECK(strstr(h, "Adds one to x.") && strstr(h, "helpers.tcl:4"));
    h = hover(4, 10);
    CHECK(strstr(h, "Arithmetic mean of a list."));
    CHECK(strstr(h, "{values {weights {}}}"));
    const JsonValue *sh = signature(3, 13);
    CHECK(!strcmp(text(sh, "label"), "add1 x") && strstr(text(field(sh, "documentation"), "value"), "Adds one"));
    CHECK(strstr(hover(4, 1), "puts"));
    Str tmp = {0};
    CHECK(!tcl_lsp_wire_proc_doc(SV_LIT("nope_nothing"), (StrView){0}, &files, &tmp));
    strlist_free(&files);
    Str bare = path_join(str_view(&root), SV_LIT("elsewhere.tcl"));
    open_text(str_cstr(&bare), "datamunge::mean {1 2}");
    CHECK(!*hover(0, 12));
    Str pkgs = path_join(str_view(&root), SV_LIT("pkgs"));
    strlist_push(&dirs, str_view(&pkgs));
    tcl_lsp_wire_set_paths(&dirs);
    CHECK(strstr(hover(0, 12), "Arithmetic mean"));
    tcl_lsp_wire_set_paths(&(StrList){0});
    tcl_lsp_wire_files(&dirs, &files);
    ARRAY(StrView) paths = {0};
    for (size_t i = 0; i < files.len; i++)
        array_push(&paths, str_view(&files.items[i]));
#define FIND_PROC(name)                                                                                                \
    tcl_workspace_find_proc(ws, tcl_lsp_document_load_defs, paths.items, paths.len, SV_LIT(name), SV_LIT("::"))
    const TclWorkspaceProc *mean = FIND_PROC("mean");
    CHECK(mean && sv_eq_cstr(str_view(&mean->qname), "::datamunge::mean") && mean->line == 3);
    CHECK(FIND_PROC("::datamunge::mean"));
    tcl_lsp_wire_builtin_doc(SV_LIT("lsearch"), &tmp);
    CHECK(strstr(str_cstr(&tmp), "searches the elements"));
    str_clear(&tmp);
    tcl_lsp_wire_builtin_doc(SV_LIT("string map"), &tmp);
    CHECK(strstr(str_cstr(&tmp), "charMap"));
    str_clear(&tmp);
    tcl_lsp_wire_builtin_doc(SV_LIT("string"), &tmp);
    CHECK(strstr(str_cstr(&tmp), "Subcommands:"));
    str_clear(&tmp);
    tcl_lsp_wire_builtin_doc(SV_LIT("nope_nothing"), &tmp);
    CHECK(!tmp.len);
    tcl_lsp_wire_uri_path(SV_LIT("file:///a%20b/c.tcl"), &tmp);
    CHECK(sv_eq_cstr(str_view(&tmp), "/a b/c.tcl"));
    str_free(&tmp);
    array_free(&paths);
    strlist_free(&files);
    test_write_file(root, "pkgs/dm/dm.tcl",
                    "package provide dm 1.0\n"
                    "if {0} {\n"
                    "namespace eval ::dm {\n"
                    "    # Base -- Base of every native class.\n"
                    "    oo::class create Base {\n"
                    "        # alive -- Whether the object is usable.\n"
                    "        method alive {} {}\n"
                    "    }\n"
                    "    # Frame -- A data frame.\n"
                    "    oo::class create Frame {\n"
                    "        superclass ::dm::Base\n"
                    "        # constructor -- An empty frame.\n"
                    "        constructor {args} {}\n"
                    "        # filter -- Keeps the rows where column is true.\n"
                    "        #\n"
                    "        #   usage: $obj filter column\n"
                    "        method filter {column} {}\n"
                    "        # nrows -- The number of rows.\n"
                    "        method nrows {} {}\n"
                    "    }\n"
                    "    # Image -- A raster image.\n"
                    "    oo::class create Image {\n"
                    "        superclass Base\n"
                    "        # filter -- Convolves the image with a kernel.\n"
                    "        method filter {kernel} {}\n"
                    "    }\n"
                    "    # Image.zeros -- A black image.\n"
                    "    oo::objdefine Image method zeros {w h} {}\n"
                    "    # mean -- Arithmetic mean.\n"
                    "    proc mean {values} {}\n"
                    "}\n"
                    "}\n");
    strlist_free(&dirs);
    Str dm = path_join(str_view(&pkgs), SV_LIT("dm"));
    strlist_push(&dirs, str_view(&dm));
    tcl_lsp_wire_files(&dirs, &files);
    for (size_t i = 0; i < files.len; i++)
        array_push(&paths, str_view(&files.items[i]));
#define CLASS(name)                                                                                                    \
    tcl_workspace_find_class(ws, tcl_lsp_document_load_defs, paths.items, paths.len, SV_LIT(name), SV_LIT("::"))
#define METHOD(name, method)                                                                                           \
    tcl_workspace_find_method(ws, tcl_lsp_document_load_defs, paths.items, paths.len, SV_LIT(name), SV_LIT(method),    \
                              SV_LIT("::"))
    const TclWorkspaceClass *c = CLASS("Frame");
    CHECK(c && sv_eq_cstr(str_view(&c->qname), "::dm::Frame") && strstr(str_cstr(&c->doc), "A data frame."));
    CHECK(c->supers.len == 1 && sv_eq_cstr(str_view(&c->supers.items[0]), "::dm::Base") && c->line == 9);
    const TclWorkspaceClass *image = CLASS("Image");
    CHECK(image && image->supers.len == 1 && sv_eq_cstr(str_view(&image->supers.items[0]), "::dm::Base"));
    CHECK(CLASS("dm::Frame") && CLASS("::dm::Frame"));
    CHECK(!CLASS("Nope"));
    const TclWorkspaceProc *m = METHOD("dm::Frame", "filter");
    CHECK(m && m->method && sv_eq_cstr(str_view(&m->qname), "::dm::Frame filter") &&
          sv_eq_cstr(str_view(&m->klass), "::dm::Frame"));
    CHECK(strstr(str_cstr(&m->doc), "Keeps the rows") && sv_eq_cstr(str_view(&m->params_label), "column") &&
          m->line == 16);
    CHECK(strstr(str_cstr(&METHOD("Image", "filter")->doc), "Convolves"));
    CHECK(sv_eq_cstr(str_view(&METHOD("::dm::Frame", "alive")->qname), "::dm::Base alive"));
    CHECK(sv_eq_cstr(str_view(&METHOD("Frame", "new")->written), "constructor"));
    CHECK(strstr(str_cstr(&METHOD("dm::Image", "zeros")->doc), "A black image."));
    CHECK(!METHOD("Frame", "nope"));
    TclWorkspaceMethods methods = {0};
    tcl_workspace_find_methods(ws, tcl_lsp_document_load_defs, paths.items, paths.len, SV_LIT("filter"), &methods);
    CHECK(methods.len == 2);
    array_free(&methods);
    StrList names = {0};
    tcl_workspace_class_methods(ws, tcl_lsp_document_load_defs, paths.items, paths.len, SV_LIT("::dm::Frame"), &names);
    CHECK(names.len == 3 && sv_eq_cstr(str_view(&names.items[1]), "filter"));
    strlist_free(&names);
    CHECK(!FIND_PROC("filter") && FIND_PROC("mean"));
    tcl_lsp_help_proc(m->method, str_view(&m->qname), str_view(&m->params_label), str_view(&m->doc), str_view(&m->path),
                      m->line, &tmp);
    CHECK(sv_starts_with(str_view(&tmp), SV_LIT("```tcl\nmethod ::dm::Frame filter {column}")));
    str_clear(&tmp);
    StrView super = str_view(&c->supers.items[0]);
    tcl_lsp_help_class(str_view(&c->qname), &super, 1, str_view(&c->doc), str_view(&c->path), c->line, &tmp);
    CHECK(strstr(str_cstr(&tmp), "oo::class create ::dm::Frame {superclass ::dm::Base}"));
    str_free(&tmp);
    tcl_lsp_wire_set_paths(&dirs);
    open_text(str_cstr(&bare), "package require dm\n"
                               "set df [dm::Frame new]\n"
                               "$df filter keep\n"
                               "namespace import dm::*\n"
                               "set img [Image new]\n"
                               "$img filter {1 2 1}\n"
                               "set other [$df filter x]\n"
                               "$other filter y\n"
                               "dm::Image zeros 2 2\n"
                               "${df} alive\n"
                               "$df nope\n");
    h = hover(2, 6);
    CHECK(strstr(h, "method ::dm::Frame filter {column}"));
    CHECK(strstr(h, "Keeps the rows") && !strstr(h, "Convolves"));
    CHECK(pos(&response, "start", "line") == 2 && pos(&response, "start", "character") == 4 &&
          pos(&response, "end", "character") == 10);
    h = hover(5, 7);
    CHECK(strstr(h, "Convolves") && !strstr(h, "Keeps"));
    h = hover(7, 9);
    CHECK(strstr(h, "Keeps the rows") && strstr(h, "Convolves"));
    CHECK(strstr(hover(8, 11), "A black image."));
    CHECK(strstr(hover(8, 3), "oo::class create ::dm::Image"));
    CHECK(strstr(hover(1, 18), "An empty frame."));
    CHECK(strstr(hover(9, 7), "::dm::Base alive"));
    CHECK(!*hover(10, 6));
    open_text(str_cstr(&bare), "string length abc\n");
    CHECK(strstr(hover(0, 9), "string length string"));
    tcl_lsp_wire_set_paths(&(StrList){0});
    tcl_lsp_workspace_free(ws);
    str_free(&bare);
    str_free(&main_path);
    str_free(&helper);
    str_free(&uri);
    str_free(&pkgs);
    str_free(&dm);
    array_free(&paths);
    strlist_free(&dirs);
    strlist_free(&files);
    test_workspace_free(&root);
}
int main(void) {
    test_diagnostics();
    test_features();
    test_robustness();
    test_workspace_help();
    tcl_lsp_wire_document_free(doc);
    json_free(&response);
    str_free(&error);
    printf("tcl_lsp_test: %d checks passed\n", checks);
    return 0;
}
