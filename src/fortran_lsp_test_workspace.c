#include "fortran_lsp_test_support.h"

#include "base/fs.h"
#include "base/thread.h"
#include "fortran_lsp_query.h"
#include "fortran_lsp_complete.h"
#include "fortran_lsp_workspace.h"
#include "fortran_parse_tokens.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Str fixture_path(const Str *root, const char *relative) {
    return path_join(str_view(root), sv_from_cstr(relative));
}

static Str fixture_dir(void) {
    Str temp = {0};
    fs_temp_dir(&temp);
    unsigned random;
    if (!os_random_bytes(&random, sizeof random)) abort();
    str_appendf(&temp, "/mep-fortran-test-%u", random);
    if (!fs_mkdir(str_cstr(&temp))) abort();
    return temp;
}

static void fixture_write(const Str *root, const char *relative, StrView content) {
    Str path = fixture_path(root, relative);
    Str parent = str_from(path_dirname(str_view(&path)));
    if (!fs_mkdir_p(str_cstr(&parent)) || !fs_write_file(str_cstr(&path), content)) abort();
    str_free(&parent);
    str_free(&path);
}

static void fixture_env(const char *key, const char *value) {
#ifdef _WIN32
    if (_putenv_s(key, value)) abort();
#else
    if (*value ? setenv(key, value, 1) : unsetenv(key)) abort();
#endif
}

static void fixture_path_env(const Str *path, const char *key, const char *prefix, const char *suffix) {
    Str value = str_from(sv_from_cstr(prefix));
    str_append(&value, str_view(path));
    str_append_cstr(&value, suffix);
    fixture_env(key, str_cstr(&value));
    str_free(&value);
}

static const FortranLspDocument *reanalyze(FortranIndex *index, const StrList *lines, const Str *path,
                                           FortranWorkspaceDocument **handle) {
    fortran_workspace_release(*handle);
    *handle = fortran_workspace_analyze(index, lines, str_view(path));
    return fortran_workspace_document(*handle);
}

static bool hover_matches(const FortranLspDocument *doc, int line, int col, const char *one, const char *two) {
    FortranNativeHover hover = fortran_document_hover(doc, line, col);
    bool matches = hover.text.ptr && strstr(hover.text.ptr, one) && (!two || strstr(hover.text.ptr, two));
    str_free(&hover.text);
    return matches;
}

void fortran_test_search_path(void) {
    Str root = fixture_dir();
    fixture_write(&root, "lib/a/alpha.f90", SV_LIT("module alpha\n  !> From MEP_FORTRAN_PATH.\n  integer, parameter :: one = 1\nend module\n"));
    fixture_write(&root, "lib/b/beta.F90", SV_LIT("module beta\n  !> From FFLAGS.\n  integer, parameter :: two = 2\nend module\n"));
    fixture_write(&root, "lib/c/gamma.f", SV_LIT("      MODULE GAMMA\n!> Fixed form.\n      INTEGER, PARAMETER :: THREE = 3\n      END MODULE\n"));
    StrView text = SV_LIT("program p\n  use alpha\n  use beta\n  use gamma\n  print *, one, two, three\nend\n");
    fixture_write(&root, "app/p.f90", text);
    Str path = fixture_path(&root, "app/p.f90");
    StrList lines = fortran_source_lines(text);
    fixture_env("MEP_FORTRAN_PATH", "");
    fixture_env("FFLAGS", "");
    fixture_env("FCFLAGS", "");
    FortranIndex *index = fortran_workspace_new();
    FortranWorkspaceDocument *handle = NULL;
    const FortranLspDocument *doc = reanalyze(index, &lines, &path, &handle);
    FortranNativeHover missing = fortran_document_hover(doc, 4, 12);
    CHECK(!missing.text.ptr);
    str_free(&missing.text);

    Str a = fixture_path(&root, "lib/a"), b = fixture_path(&root, "lib/b");
    Str c = fixture_path(&root, "lib/c"), app = fixture_path(&root, "app");
    fixture_path_env(&a, "MEP_FORTRAN_PATH", "/nonexistent:", "");
    fixture_path_env(&b, "FFLAGS", "-O2 -I", "");
    fixture_path_env(&c, "FCFLAGS", "-g -I ", " -Wall");
    StrList dirs = fortran_index_search_dirs(index, str_view(&path));
    CHECK(dirs.len == 5 && sv_eq(str_view(&dirs.items[1]), str_view(&a)) &&
          sv_eq(str_view(&dirs.items[2]), str_view(&b)) && sv_eq(str_view(&dirs.items[3]), str_view(&c)) &&
          sv_eq(str_view(&dirs.items[4]), str_view(&app)));
    strlist_free(&dirs);
    str_free(&a);
    str_free(&b);
    str_free(&c);
    str_free(&app);

    doc = reanalyze(index, &lines, &path, &handle);
    CHECK(hover_matches(doc, 4, 12, "From MEP_FORTRAN_PATH.", "alpha.f90:3"));
    CHECK(hover_matches(doc, 4, 17, "From FFLAGS.", NULL));
    CHECK(hover_matches(doc, 4, 22, "Fixed form.", NULL));
    FortranNativeLocation def = fortran_document_definition(doc, 4, 12);
    Str library = fixture_path(&root, "lib/a/alpha.f90");
    CHECK(def.found && sv_eq(def.path, str_view(&library)));
    str_free(&library);

    fixture_write(&root, "ws/alpha.f90", SV_LIT("module alpha\n  !> From the workspace.\n  integer, parameter :: one = 1\nend module\n"));
    Str workspace = fixture_path(&root, "ws");
    fortran_index_set_root(index, str_view(&workspace));
    str_free(&workspace);
    doc = reanalyze(index, &lines, &path, &handle);
    CHECK(hover_matches(doc, 4, 12, "From the workspace.", NULL));
    CHECK(!fortran_index_stale(index, doc));
    fixture_write(&root, "ws/alpha.f90", SV_LIT("module alpha\n  !> Edited.\n  integer, parameter :: one = 11\nend module\n"));
    Str alpha = fixture_path(&root, "ws/alpha.f90");
    fortran_index_refresh(index, str_view(&alpha));
    CHECK(fortran_index_stale(index, doc));
    doc = reanalyze(index, &lines, &path, &handle);
    CHECK(!fortran_index_stale(index, doc));
    CHECK(hover_matches(doc, 4, 12, "Edited.", "one = 11"));

    StrList unsaved = fortran_source_lines(SV_LIT("module alpha\n  !> Unsaved.\n  integer, parameter :: one = 1\nend module\n"));
    FortranWorkspaceDocument *open = fortran_workspace_analyze(index, &unsaved, str_view(&alpha));
    fortran_workspace_open(index, str_view(&alpha), open);
    fortran_workspace_release(open);
    strlist_free(&unsaved);
    str_free(&alpha);
    doc = reanalyze(index, &lines, &path, &handle);
    CHECK(hover_matches(doc, 4, 12, "Unsaved.", NULL));

    fortran_workspace_release(handle);
    fortran_index_free(index);
    strlist_free(&lines);
    str_free(&path);
    fixture_env("MEP_FORTRAN_PATH", "");
    fixture_env("FFLAGS", "");
    fixture_env("FCFLAGS", "");
    if (!fs_remove_all(str_cstr(&root))) abort();
    str_free(&root);
}

static Str large_module(int procedures, int generics) {
    Str text = str_from(SV_LIT("!> A big generated module.\nmodule big\n  use iso_c_binding\n  implicit none\n  private\n"));
    for (int g = 0; g < generics; g++) str_appendf(&text, "  public :: gen%d\n", g);
    for (int i = 0; i < 2000; i++) {
        str_appendf(&text, "  !> Enum value %d.\n  integer(c_int), parameter, public :: k%d = %d\n", i, i, i);
    }
    for (int t = 0; t < 300; t++) {
        str_appendf(&text, "  !> Type %d.\n  type, public", t);
        if (t % 50) str_appendf(&text, ", extends(ty%d)", t - 1);
        str_appendf(&text, " :: ty%d\n    real(c_double) :: v%d !! value\n  contains\n    procedure :: m%d => p%d\n  end type\n",
                    t, t, t, t * 2);
    }
    for (int g = 0; g < generics; g++) {
        str_appendf(&text, "  !> Generic %d.\n  interface gen%d\n    module procedure p%d, p%d, p%d, p%d\n  end interface\n",
                    g, g, g * 4, g * 4 + 1, g * 4 + 2, g * 4 + 3);
    }
    str_append(&text, SV_LIT("contains\n"));
    for (int i = 0; i < procedures; i++) {
        str_appendf(&text, "  !> Procedure %d.\n  !>\n  !> @param a first\n  !> @param b second\n  subroutine p%d"
                    "(self, a, b)\n    class(*), intent(inout) :: self\n    real(c_double), intent(in) :: a(:)\n"
                    "    integer(c_int), intent(in), optional :: b\n    integer :: i\n    do i = 1, size(a)\n"
                    "      if (present(b)) then\n        print *, a(i) + b\n      end if\n    end do\n  end subroutine p%d\n",
                    i, i, i);
    }
    str_append(&text, SV_LIT("end module big\n"));
    return text;
}

static void count_completion(void *data, FortranNativeCompletion item) {
    (void)item;
    ++*(size_t *)data;
}

static FortranSourcePos find_text(const StrList *lines, const char *needle, int offset, int nth) {
    for (size_t i = 0; i < lines->len; i++) {
        const char *base = str_cstr(&lines->items[i]);
        const char *match = strstr(base, needle);
        while (match) {
            if (!nth--) return (FortranSourcePos){(int)i, (int)(match - base) + offset};
            match = strstr(match + 1, needle);
        }
    }
    return (FortranSourcePos){-1, -1};
}

static double monotonic_ms(void) { return (double)time_monotonic_ns() / 1000000.0; }

void fortran_test_large_module(void) {
    Str root = fixture_dir();
    const int procedures = 4000;
    Str module = large_module(procedures, 1000);
    fixture_write(&root, "big.f90", str_view(&module));
    StrList module_lines = fortran_source_lines(str_view(&module));
    str_free(&module);
    StrView text = SV_LIT("program p\n  use big\n  type(ty299) :: o\n  call gen500(o, x, \n  print *, k1999\n  call o%m250(\n"
                           "  call o%\nend\n");
    fixture_write(&root, "p.f90", text);
    Str path = fixture_path(&root, "p.f90");
    StrList lines = fortran_source_lines(text);
    FortranIndex *index = fortran_workspace_new();
    fortran_index_set_root(index, str_view(&root));
    FortranWorkspaceDocument *handle = NULL;
    double t0 = monotonic_ms();
    const FortranLspDocument *doc = reanalyze(index, &lines, &path, &handle);
    double t1 = monotonic_ms();
    CHECK(hover_matches(doc, 3, 9, "interface gen500", "Generic 500."));
    double worst = 0;
    for (int k = 0; k < 5; k++) {
        double begin = monotonic_ms();
        doc = reanalyze(index, &lines, &path, &handle);
        bool found = hover_matches(doc, 4, 12, "Enum value 1999.", NULL);
        double elapsed = monotonic_ms() - begin;
        CHECK(found);
        if (elapsed > worst) worst = elapsed;
    }
    double t2 = monotonic_ms();
    FortranNativeSignatureHelp help = fortran_document_signature(doc, 3, (int)lines.items[3].len);
    CHECK(help.signatures.len == 4 && help.active_param == 2);
    fortran_document_signature_free(&help);
    size_t count = 0;
    fortran_document_complete(doc, 6, 9, count_completion, &count);
    CHECK(count == 100);
    help = fortran_document_signature(doc, 5, (int)lines.items[5].len);
    CHECK(help.signatures.len && sv_eq(str_view(&help.signatures.items[help.active_signature].label), SV_LIT("m250(a, b)")));
    fortran_document_signature_free(&help);
    str_set(&lines.items[6], SV_LIT("  call gen1"));
    doc = reanalyze(index, &lines, &path, &handle);
    count = 0;
    fortran_document_complete(doc, 6, 11, count_completion, &count);
    CHECK(count >= 111);
    double t3 = monotonic_ms();
    FortranWorkspaceDocument *big = fortran_workspace_find(index, SV_LIT("big"), str_view(&path));
    CHECK(big != NULL);
    const FortranLspDocument *library = fortran_workspace_document(big);
    FortranSourcePos inside = find_text(&module_lines, "print *, a(i) + b", 9, procedures - 1);
    double t4 = monotonic_ms();
    bool dummy = hover_matches(library, inside.line, inside.col, "real(c_double), intent(in) :: a(:)", "first");
    FortranSourcePos specific = find_text(&module_lines, "module procedure p2000", 17, 0);
    bool proc = hover_matches(library, specific.line, specific.col, "subroutine p2000(self, a, b)", "Procedure 2000.");
    double t5 = monotonic_ms();
    CHECK(dummy);
    CHECK(proc);
    printf("fortran_lsp_test: %zu-line module: first parse %.0f ms; re-analyse + hover %.1f ms (worst of 5); "
           "signature + 2 completions %.1f ms; 2 hovers inside the module %.1f ms\n",
           module_lines.len, t1 - t0, worst, t3 - t2, t5 - t4);
    CHECK(worst < 1000 && t5 - t4 < 1000);
    fortran_workspace_release(big);
    fortran_workspace_release(handle);
    fortran_index_free(index);
    strlist_free(&lines);
    strlist_free(&module_lines);
    str_free(&path);
    if (!fs_remove_all(str_cstr(&root))) abort();
    str_free(&root);
}

static void fixture_remove(Str *root) {
    if (!fs_remove_all(str_cstr(root))) abort();
    str_free(root);
}

typedef struct CompletionItem {
    Str label, detail, documentation;
    int kind;
} CompletionItem;

typedef ARRAY(CompletionItem) CompletionItems;

static void collect_completion(void *data, FortranNativeCompletion item) {
    CompletionItems *items = data;
    CompletionItem copy = {str_from(item.label), str_from(item.detail), str_from(item.documentation), item.kind};
    array_push(items, copy);
}

static CompletionItems collect_completions(const FortranLspDocument *doc, int line, int col) {
    CompletionItems items = ARRAY_INIT;
    fortran_document_complete(doc, line, col, collect_completion, &items);
    return items;
}

static void free_completions(CompletionItems *items) {
    for (size_t i = 0; i < items->len; i++) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].detail);
        str_free(&items->items[i].documentation);
    }
    array_free(items);
}

static bool has_item(const CompletionItems *items, const char *label, const CompletionItem **out) {
    StrView name = sv_from_cstr(label);
    for (size_t i = 0; i < items->len; i++) {
        if (sv_eq(str_view(&items->items[i].label), name)) {
            if (out) *out = &items->items[i];
            return true;
        }
    }
    return false;
}

static void discard_completion(void *data, FortranNativeCompletion item) {
    (void)data;
    (void)item;
}

static bool contains(Str text, const char *needle) { return strstr(str_cstr(&text), needle) != NULL; }

static const FortranNativeSignature *active_signature(const FortranNativeSignatureHelp *help) {
    return &help->signatures.items[help->active_signature];
}

static bool has_diagnostic(const FortranLspDocument *doc, StrView code) {
    for (size_t i = 0; i < doc->diags.len; i++) {
        if (sv_eq(doc->diags.items[i].diag.code, code)) return true;
    }
    return false;
}

static const char geom_text[] =
    "!> Shapes and fitting for the test suite.\n"
    "!!\n"
    "!! A longer description of the module.\n"
    "module geom\n"
    "  use iso_c_binding, only: c_double, c_int\n"
    "  implicit none\n"
    "  private\n"
    "  public :: shape, circle, fit, color_red, color_green, scale, new_circle\n"
    "\n"
    "  !> Red, as an enum value.\n"
    "  integer(c_int), parameter :: color_red = 0\n"
    "  integer(c_int), parameter :: color_green = 1 !! Green.\n"
    "\n"
    "  !> An abstract shape.\n"
    "  type, abstract :: shape\n"
    "     real(c_double) :: x = 0 !! x position\n"
    "  contains\n"
    "     !> Area of the shape.\n"
    "     procedure(area_iface), deferred :: area\n"
    "     procedure :: move => shape_move\n"
    "  end type shape\n"
    "\n"
    "  !> A circle.\n"
    "  !! Has a radius.\n"
    "  type, extends(shape) :: circle\n"
    "     real(c_double) :: radius !! the radius\n"
    "  contains\n"
    "     procedure :: area => circle_area\n"
    "     procedure :: fit_one => circle_fit1\n"
    "     procedure :: fit_two => circle_fit2\n"
    "     !> Fit the circle.\n"
    "     generic :: fit => fit_one, fit_two\n"
    "  end type circle\n"
    "\n"
    "  abstract interface\n"
    "     function area_iface(self) result(a)\n"
    "       import :: shape, c_double\n"
    "       class(shape), intent(in) :: self\n"
    "       real(c_double) :: a\n"
    "     end function\n"
    "  end interface\n"
    "\n"
    "  !> Fit a model.\n"
    "  interface fit\n"
    "     module procedure fit_1, fit_2\n"
    "  end interface fit\n"
    "\n"
    "  !> Construct a circle.\n"
    "  interface circle\n"
    "     module procedure new_circle\n"
    "  end interface circle\n"
    "\n"
    "contains\n"
    "\n"
    "  !> @brief Fit with one array.\n"
    "  !> @param x the data\n"
    "  !> @param w weights\n"
    "  !> @return the fitted value\n"
    "  function fit_1(x, w) result(r)\n"
    "    real(c_double), intent(in) :: x(:)\n"
    "    real(c_double), intent(in), optional :: w(:)\n"
    "    real(c_double) :: r\n"
    "    r = 0\n"
    "  end function fit_1\n"
    "\n"
    "  !> Fit with a scalar.\n"
    "  subroutine fit_2(x, n, out)\n"
    "    real(c_double), intent(in) :: x !! the scalar\n"
    "    integer, intent(in) :: n !! how many\n"
    "    real(c_double), intent(out) :: out\n"
    "    out = x * n\n"
    "  end subroutine fit_2\n"
    "\n"
    "  !> A circle of radius @p r.\n"
    "  function new_circle(r) result(c)\n"
    "    real(c_double), intent(in) :: r !! radius\n"
    "    type(circle) :: c\n"
    "    c%radius = r\n"
    "  end function\n"
    "\n"
    "  function circle_area(self) result(a)\n"
    "    !! Area of a circle.\n"
    "    class(circle), intent(in) :: self\n"
    "    real(c_double) :: a\n"
    "    a = 3.14159d0 * self%radius**2\n"
    "  end function\n"
    "\n"
    "  subroutine shape_move(self, dx)\n"
    "    !! Move by dx.\n"
    "    class(shape), intent(inout) :: self\n"
    "    real(c_double), intent(in) :: dx\n"
    "    self%x = self%x + dx\n"
    "  end subroutine\n"
    "\n"
    "  !> Fit to an array.\n"
    "  subroutine circle_fit1(self, x)\n"
    "    class(circle), intent(inout) :: self\n"
    "    real(c_double), intent(in) :: x(:)\n"
    "  end subroutine\n"
    "\n"
    "  subroutine circle_fit2(self, x, y)\n"
    "    class(circle), intent(inout) :: self\n"
    "    real(c_double), intent(in) :: x, y\n"
    "  end subroutine\n"
    "\n"
    "  !> Scale things.\n"
    "  subroutine scale(f)\n"
    "    real(c_double), intent(in) :: f\n"
    "  end subroutine\n"
    "\n"
    "  subroutine hidden()\n"
    "  end subroutine\n"
    "end module geom\n";

static void test_cross_file(void) {
    Str root = fixture_dir();
    fixture_write(&root, "src/geom.f90", sv_from_cstr(geom_text));
    fixture_write(&root, "build/geom_copy.f90", SV_LIT("module geom\nend module geom\n"));  // build output: not indexed
    const char *main_text =
        "program main\n"
        "  use geom\n"
        "  use iso_c_binding, only: c_double\n"
        "  implicit none\n"
        "  type(circle) :: c\n"
        "  real(c_double) :: v\n"
        "  c = circle(1.0d0)\n"
        "  v = fit(a, b\n"
        "  call c%move(1.0d0)\n"
        "  v = c%area()\n"
        "  print *, color_red, color_green\n"
        "  call c%fit(\n"
        "  call c%\n"
        "  v = fi\n"
        "  call hidden()\n"
        "end program main\n";
    fixture_write(&root, "app/main.f90", sv_from_cstr(main_text));
    Str main_path = fixture_path(&root, "app/main.f90");
    FortranIndex *index = fortran_workspace_new();
    FortranWorkspaceDocument *handle = NULL;
    fortran_index_set_root(index, str_view(&root));
    CHECK(fortran_index_workspace_files(index) == 2);
    StrList lines = fortran_source_lines(sv_from_cstr(main_text));
    const FortranLspDocument *doc = reanalyze(index, &lines, &main_path, &handle);
    Str geom_path = fixture_path(&root, "src/geom.f90");

    // hover: a generic interface, with every specific and the docs as Markdown
    FortranSourcePos at = find_text(&lines, "fit(a", 1, 0);
    FortranNativeHover h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "interface fit") && contains(h.text, "function fit_1(x, w) result(r)") &&
          contains(h.text, "subroutine fit_2(x, n, out)") && contains(h.text, "Fit a model.") &&
          contains(h.text, "**Specific procedures**") && contains(h.text, "`fit_1(x, w)`: Fit with one array.") &&
          contains(h.text, "from module `geom`, geom.f90:"));
    // a type, extending another, with its constructor generic
    at = find_text(&lines, "type(circle)", 6, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "type, extends(shape) :: circle") && contains(h.text, "real(c_double) :: radius") &&
          contains(h.text, "generic :: fit => fit_one, fit_two") && contains(h.text, "A circle.\nHas a radius.") &&
          contains(h.text, "**Constructors**") && contains(h.text, "`new_circle(r)`: A circle of radius `r`."));
    // parameters: value and the `!>` above / trailing `!!` docs
    at = find_text(&lines, "color_green", 2, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "integer(c_int), parameter :: color_green = 1") && contains(h.text, "Green."));
    at = find_text(&lines, "color_red", 2, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "color_red = 0") && contains(h.text, "Red, as an enum value."));
    // the module named in USE
    at = find_text(&lines, "use geom", 5, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "module geom") && contains(h.text, "Shapes and fitting for the test suite.") &&
          contains(h.text, "A longer description of the module."));
    // a private name is not visible
    at = find_text(&lines, "hidden", 2, 0);
    FortranNativeHover hidden = fortran_document_hover(doc, at.line, at.col);
    CHECK(!hidden.text.ptr);
    str_free(&hidden.text);
    // bindings through obj%: the overriding binding, documented by its procedure
    at = find_text(&lines, "c%area", 3, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "procedure :: area => circle_area") && contains(h.text, "Area of a circle.") &&
          contains(h.text, "type-bound procedure"));
    at = find_text(&lines, "c%move", 3, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);  // inherited from shape
    CHECK(h.text.ptr && contains(h.text, "procedure :: move => shape_move") && contains(h.text, "Move by dx."));

    // completion: names the module exports (not its private ones), with documentation
    at = find_text(&lines, "v = fi", 6, 1);
    CompletionItems items = collect_completions(doc, at.line, at.col);
    const CompletionItem *it = NULL;
    CHECK(has_item(&items, "fit", &it) && contains(it->documentation, "Fit a model.") && it->kind == FORTRAN_COMPLETE_FUNCTION);
    str_set(&lines.items[at.line], SV_LIT("  v = colo"));
    doc = reanalyze(index, &lines, &main_path, &handle);
    free_completions(&items);
    items = collect_completions(doc, at.line, 10);
    CHECK(has_item(&items, "color_red", &it) && it->kind == FORTRAN_COMPLETE_CONSTANT && contains(it->detail, "= 0"));
    CHECK(has_item(&items, "color_green", NULL));
    str_set(&lines.items[at.line], SV_LIT("  call hid"));
    doc = reanalyze(index, &lines, &main_path, &handle);
    free_completions(&items);
    items = collect_completions(doc, at.line, 10);
    CHECK(!has_item(&items, "hidden", NULL));
    // after obj%: components and bindings, inherited ones included
    at = find_text(&lines, "call c%", 7, 1);
    free_completions(&items);
    items = collect_completions(doc, at.line, at.col);
    CHECK(has_item(&items, "radius", NULL) && has_item(&items, "x", NULL) && has_item(&items, "area", NULL) && has_item(&items, "fit", NULL) &&
          has_item(&items, "fit_one", NULL));
    CHECK(has_item(&items, "move", &it) && it->kind == 2 && contains(it->documentation, "Move by dx."));
    CHECK(has_item(&items, "radius", &it) && it->kind == 5 && contains(it->documentation, "the radius"));
    // after use: the workspace's modules
    StrList use_lines = fortran_source_lines(SV_LIT("program q\n  use ge\nend\n"));
    FortranWorkspaceDocument *use_handle = fortran_workspace_analyze(index, &use_lines, str_view(&main_path));
    free_completions(&items);
    items = collect_completions(fortran_workspace_document(use_handle), 1, 8);
    CHECK(has_item(&items, "geom", NULL));
    fortran_workspace_release(use_handle);
    strlist_free(&use_lines);

    // signature help: every specific of a generic, the active one by argument count
    at = find_text(&lines, "fit(a, b", 4, 0);
    FortranNativeSignatureHelp sh = fortran_document_signature(doc, at.line, at.col);
    CHECK(sh.signatures.len && sh.signatures.len == 2 && sv_eq(str_view(&sh.signatures.items[0].label), SV_LIT("fit(x, w)")) &&
          sv_eq(str_view(&sh.signatures.items[1].label), SV_LIT("fit(x, n, out)")) && sh.active_signature == 0 && sh.active_param == 0);
    CHECK(contains(sh.signatures.items[0].documentation, "Fit with one array.") && contains(sh.signatures.items[0].param_docs.items[1], "weights") &&
          contains(sh.signatures.items[0].param_docs.items[1], "optional"));
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, at.col + 3);  // after `a, b`: still fit_1 (2 args)
    CHECK(sh.signatures.len && sh.active_signature == 0 && sh.active_param == 1);
    str_set(&lines.items[at.line], SV_LIT("  v = fit(a, b, "));
    doc = reanalyze(index, &lines, &main_path, &handle);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, (int)lines.items[at.line].len);
    CHECK(sh.signatures.len && sh.active_signature == 1 && sh.active_param == 2 && sv_eq(str_view(&active_signature(&sh)->label), SV_LIT("fit(x, n, out)")));
    str_set(&lines.items[at.line], SV_LIT("  v = fit(a, out="));
    doc = reanalyze(index, &lines, &main_path, &handle);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, (int)lines.items[at.line].len);
    CHECK(sh.signatures.len && sh.active_signature == 1 && sh.active_param == 2);
    // the constructor generic named after the type
    at = find_text(&lines, "circle(1", 7, 0);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, at.col);
    CHECK(sh.signatures.len && sh.signatures.len == 1 && sv_eq(str_view(&active_signature(&sh)->label), SV_LIT("circle(r)")) && contains(active_signature(&sh)->documentation, "new_circle"));
    // a binding drops the passed object; a generic binding offers each of its bindings
    at = find_text(&lines, "c%move(", 7, 0);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, at.col);
    CHECK(sh.signatures.len && sv_eq(str_view(&active_signature(&sh)->label), SV_LIT("move(dx)")) && contains(active_signature(&sh)->documentation, "Move by dx."));
    at = find_text(&lines, "c%fit(", 6, 0);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, at.col);
    CHECK(sh.signatures.len && sh.signatures.len == 2 && sv_eq(str_view(&sh.signatures.items[0].label), SV_LIT("fit(x)")) &&
          sv_eq(str_view(&sh.signatures.items[1].label), SV_LIT("fit(x, y)")) && contains(sh.signatures.items[0].documentation, "Fit the circle."));

    // definition: into the module's file
    at = find_text(&lines, "color_red", 2, 0);
    FortranNativeLocation defs = fortran_document_definition(doc, at.line, at.col);
    CHECK(defs.found && sv_eq(defs.path, str_view(&geom_path)) && defs.span.line == 10);
    at = find_text(&lines, "use geom", 6, 0);
    defs = fortran_document_definition(doc, at.line, at.col);
    CHECK(defs.found && sv_eq(defs.path, str_view(&geom_path)) && defs.span.line == 3);
    at = find_text(&lines, "c%area", 3, 0);
    defs = fortran_document_definition(doc, at.line, at.col);
    CHECK(defs.found && sv_eq(defs.path, str_view(&geom_path)) && defs.span.line == 27);
    at = find_text(&lines, "type(circle)", 6, 0);
    defs = fortran_document_definition(doc, at.line, at.col);
    CHECK(defs.found && sv_eq(defs.path, str_view(&geom_path)) && defs.span.line == 24);
    // local names still resolve locally
    at = find_text(&lines, "c = circle", 0, 0);
    defs = fortran_document_definition(doc, at.line, at.col);
    CHECK(defs.found && defs.path.len == 0 && defs.span.line == 4);
    // the module from another file keeps undeclared quiet, as before
    CHECK(!has_diagnostic(doc, SV_LIT("undeclared")));
    // every query at every position of both files: nothing may crash
    FortranWorkspaceDocument *geom_handle = fortran_workspace_find(index, SV_LIT("geom"), str_view(&main_path));
    CHECK(geom_handle != NULL && !fortran_workspace_document(geom_handle)->diags.len);
    const FortranLspDocument *docs[] = {doc, fortran_workspace_document(geom_handle)};
    for (size_t d = 0; d < sizeof docs / sizeof docs[0]; d++) {
        for (size_t li = 0; li <= docs[d]->lines.len; li++) {
            int n = li < docs[d]->lines.len ? (int)docs[d]->lines.items[li].len + 1 : 2;
            for (int col = 0; col <= n; col++) {
                FortranNativeHover hover = fortran_document_hover(docs[d], (int)li, col);
                str_free(&hover.text);
                FortranNativeSignatureHelp help = fortran_document_signature(docs[d], (int)li, col);
                fortran_document_signature_free(&help);
                fortran_document_definition(docs[d], (int)li, col);
                if (col % 4 == 0) fortran_document_complete(docs[d], (int)li, col, discard_completion, NULL);
            }
        }
    }
    fortran_workspace_release(geom_handle);
    free_completions(&items);
    fortran_document_signature_free(&sh);
    str_free(&h.text);
    fortran_workspace_release(handle);
    fortran_index_free(index);
    strlist_free(&lines);
    str_free(&main_path);
    str_free(&geom_path);
    fixture_remove(&root);
}

static void test_only_and_renames(void) {
    Str root = fixture_dir();
    fixture_write(&root, "geom.f90", sv_from_cstr(geom_text));
    const char *text =
        "subroutine s\n"
        "  use geom, only: f => fit, color_red, circle\n"
        "  use geom, sc => scale\n"
        "  implicit none\n"
        "  call sc(2.0d0)\n"
        "  print *, f(x), colo\n"
        "  call s\n"
        "end subroutine\n";
    fixture_write(&root, "s.f90", sv_from_cstr(text));
    Str path = fixture_path(&root, "s.f90");
    FortranIndex *index = fortran_workspace_new();
    FortranWorkspaceDocument *handle = NULL;
    fortran_index_set_root(index, str_view(&root));
    StrList lines = fortran_source_lines(sv_from_cstr(text));
    const FortranLspDocument *doc = reanalyze(index, &lines, &path, &handle);
    // a renamed name hovers as what it names
    FortranSourcePos at = find_text(&lines, "f(x)", 0, 0);
    FortranNativeHover h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "interface fit") && contains(h.text, "Fit a model."));
    at = find_text(&lines, "f => fit", 0, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "interface fit"));
    at = find_text(&lines, "call sc", 6, 0);
    str_free(&h.text);
    h = fortran_document_hover(doc, at.line, at.col);
    CHECK(h.text.ptr && contains(h.text, "subroutine scale(f)") && contains(h.text, "Scale things."));
    FortranNativeSignatureHelp sh = fortran_document_signature(doc, at.line, at.col + 3);
    CHECK(sh.signatures.len && sh.signatures.len == 1 && sv_eq(str_view(&active_signature(&sh)->label), SV_LIT("sc(f)")));  // called by its local name
    at = find_text(&lines, "f(x", 2, 0);
    fortran_document_signature_free(&sh);
    sh = fortran_document_signature(doc, at.line, at.col);
    CHECK(sh.signatures.len && sh.signatures.len == 2 && sv_eq(str_view(&active_signature(&sh)->label), SV_LIT("f(x, w)")));
    // completion: the renames under their local names, not the module's
    at = find_text(&lines, "colo", 4, 0);
    CompletionItems items = collect_completions(doc, at.line, at.col);
    CHECK(has_item(&items, "color_red", NULL) && has_item(&items, "color_green", NULL));  // the second USE is not ONLY
    str_set(&lines.items[4], SV_LIT("  call s"));
    doc = reanalyze(index, &lines, &path, &handle);
    free_completions(&items);
    items = collect_completions(doc, 4, 8);
    const CompletionItem *scale = NULL;
    CHECK(has_item(&items, "sc", NULL) && has_item(&items, "shape", NULL));
    CHECK(has_item(&items, "scale", &scale) && !contains(scale->detail, "subroutine"));  // only the intrinsic SCALE
    // ONLY alone: just the listed names
    const char *only_text =
        "subroutine t\n"
        "  use geom, only: f => fit, color_red\n"
        "  print *, colo\n"
        "  print *, fi\n"
        "end subroutine\n";
    StrList olines = fortran_source_lines(sv_from_cstr(only_text));
    fixture_write(&root, "t.f90", sv_from_cstr(only_text));
    Str only_path = fixture_path(&root, "t.f90");
    const FortranLspDocument *odoc = reanalyze(index, &olines, &only_path, &handle);
    free_completions(&items);
    items = collect_completions(odoc, 2, 15);
    const CompletionItem *it = NULL;
    CHECK(has_item(&items, "color_red", &it) && contains(it->documentation, "Red") && !has_item(&items, "color_green", NULL));
    free_completions(&items);
    items = collect_completions(odoc, 3, 13);
    CHECK(!has_item(&items, "fit", NULL));
    free_completions(&items);
    items = collect_completions(odoc, 3, 12);  // "f"
    CHECK(has_item(&items, "f", &it) && contains(it->documentation, "Fit a model."));
    // completion inside the ONLY list: what the module exports
    str_set(&olines.items[1], SV_LIT("  use geom, only: f => fit, sc"));
    odoc = reanalyze(index, &olines, &only_path, &handle);
    free_completions(&items);
    items = collect_completions(odoc, 1, (int)olines.items[1].len);
    CHECK(has_item(&items, "scale", NULL) && !has_item(&items, "hidden", NULL));
    free_completions(&items);
    fortran_document_signature_free(&sh);
    str_free(&h.text);
    fortran_workspace_release(handle);
    fortran_index_free(index);
    strlist_free(&lines);
    strlist_free(&olines);
    str_free(&path);
    str_free(&only_path);
    fixture_remove(&root);
}

static void test_ford_forms(void) {
    Str root = fixture_dir();
    fixture_write(&root, "geom.f90", sv_from_cstr(geom_text));
    const char *text = "program p\n  use geom\n  call fit(\n  call scale(1d0)\nend\n";
    fixture_write(&root, "p.f90", sv_from_cstr(text));
    Str path = fixture_path(&root, "p.f90");
    FortranIndex *index = fortran_workspace_new();
    FortranWorkspaceDocument *handle = NULL;
    StrList lines = fortran_source_lines(sv_from_cstr(text));
    const FortranLspDocument *doc = reanalyze(index, &lines, &path, &handle);  // no workspace: the file's own directory
    FortranNativeHover h = fortran_document_hover(doc, 2, 8);
    CHECK(h.text.ptr);
    // a specific with Doxygen tags: @brief dropped, @param/@return gathered as Markdown
    Str root2 = fixture_dir();
    fixture_write(&root2, "m.f90", SV_LIT(
             "module m\n"
             "contains\n"
             "  !> @brief Fit with one array.\n"
             "  !! @details Uses least squares;\n"
             "  !! see `lsq`.\n"
             "  !> @param[in] x the data\n"
             "  !!   continued\n"
             "  !> @param w weights\n"
             "  !> @return the fitted value\n"
             "  !> @note Slow.\n"
             "  function f1(x, w, z) result(r)\n"
             "    real, intent(in) :: x(:)\n"
             "    real, intent(in), optional :: w(:)\n"
             "    real, intent(in) :: z !! trailing doc of z\n"
             "    real :: r\n"
             "    r = 0\n"
             "  end function f1\n"
             "  subroutine below(a)\n"
             "    !! Documented below,\n"
             "    !! on two lines.\n"
             "    integer, intent(in) :: a\n"
             "    !! below a\n"
             "  end subroutine\n"
             "  integer function nodoc()\n"
             "    nodoc = 1\n"
             "  end function\n"
             "end module m\n"));
    const char *ptext = "program p\n  use m\n  x = f1(a)\n  call below(1)\n  i = nodoc()\nend\n";
    StrList plines = fortran_source_lines(sv_from_cstr(ptext));
    fixture_write(&root2, "p.f90", sv_from_cstr(ptext));
    Str program_path = fixture_path(&root2, "p.f90");
    const FortranLspDocument *pdoc = reanalyze(index, &plines, &program_path, &handle);
    str_free(&h.text);
    h = fortran_document_hover(pdoc, 2, 7);
    CHECK(h.text.ptr);
    CHECK(contains(h.text, "```fortran\nfunction f1(x, w, z) result(r)\n    real, intent(in) :: x(:)\n"
                      "    real, intent(in), optional :: w(:)\n    real, intent(in) :: z\n    real :: r\n```"));
    CHECK(contains(h.text, "Fit with one array.\n\nUses least squares;\nsee `lsq`."));
    CHECK(!contains(h.text, "@brief") && !contains(h.text, "@param") && !contains(h.text, "@details"));
    CHECK(contains(h.text, "**Arguments**\n\n- `x`: the data continued\n- `w` *(optional)*: weights\n- `z`: trailing doc of z"));
    CHECK(contains(h.text, "**Returns:** the fitted value"));
    CHECK(contains(h.text, "**Note:** Slow."));
    str_free(&h.text);
    h = fortran_document_hover(pdoc, 3, 8);
    CHECK(h.text.ptr && contains(h.text, "Documented below,\non two lines.") && contains(h.text, "- `a`: below a"));
    str_free(&h.text);
    h = fortran_document_hover(pdoc, 4, 6);
    CHECK(h.text.ptr && contains(h.text, "integer function nodoc()") && contains(h.text, "function from module `m`"));
    // in the same file too
    StrList local_lines = fortran_source_lines(SV_LIT("module q\n  !> The answer.\n  integer, parameter :: answer = 42\nend module\n"
                                     "program p\n  use q\n  print *, answer\nend\n"));
    FortranLspDocument *local = fortran_lsp_analyze(&local_lines, SV_LIT("x.f90"), NULL);
    str_free(&h.text);
    h = fortran_document_hover(local, 6, 12);
    CHECK(h.text.ptr && contains(h.text, "integer, parameter :: answer = 42") && contains(h.text, "The answer.") &&
          contains(h.text, "declared on line 3"));
    str_free(&h.text);
    fortran_lsp_document_free(local);
    strlist_free(&local_lines);
    fortran_workspace_release(handle);
    fortran_index_free(index);
    strlist_free(&lines);
    strlist_free(&plines);
    str_free(&path);
    str_free(&program_path);
    fixture_remove(&root);
    fixture_remove(&root2);
}


int main(void) {
    fortran_test_reader_and_lints();
    fortran_test_format_and_module_scan();
    fortran_test_editor_queries();
    test_cross_file();
    test_only_and_renames();
    test_ford_forms();
    fortran_test_search_path();
    fortran_test_large_module();
    printf("fortran_lsp_test: %d checks passed\n", fortran_test_checks);
    return 0;
}
