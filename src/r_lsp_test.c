// Exercise the R reader and language services without R or an RPC client.
#include "r_lsp.h"
#include "r_lsp_vocab.h"
#include "test_lines.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #expr, __FILE__, __LINE__);                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

// Each test may inspect several results at once. Keep their storage until it returns.
typedef struct Case Case;
struct Case {
    Case *next;
    StrView *src;
    RLspDocument doc;
    RDiagnostics diagnostics;
    RLexResult lex;
    RCompletions completions;
    RHover hover;
    RSignature signature;
    RDefinition definition;
    RReferences references;
    ROutlineSymbols symbols;
    ROutlineFolds folds;
};
static Case *cases;
static Case *source(Lines lines) {
    Case *c = calloc(1, sizeof(*c));
    CHECK(c);
    c->next = cases;
    cases = c;
    c->src = test_line_views(lines);
    return c;
}
static Case *document(Lines lines) {
    Case *c = source(lines);
    r_lsp_document_init(&c->doc, c->src, lines.len, SV_LIT(""), false);
    return c;
}
static void clear_cases(void) {
    while (cases) {
        Case *c = cases;
        cases = c->next;
        r_lsp_diagnostics_free(&c->diagnostics);
        r_lsp_lex_free(&c->lex);
        r_lsp_completions_free(&c->completions);
        r_lsp_hover_free(&c->hover);
        r_lsp_signature_free(&c->signature);
        str_free(&c->definition.path);
        r_lsp_references_free(&c->references);
        r_lsp_symbols_free(&c->symbols);
        r_lsp_folds_free(&c->folds);
        r_lsp_document_free(&c->doc);
        free(c->src);
        free(c);
    }
}
static RLexResult tokenize(Lines lines) {
    Case *c = source(lines);
    c->lex = r_lsp_tokenize(c->src, lines.len, true);
    return c->lex;
}
static RAst parse(Lines lines) {
    Case *c = source(lines);
    c->doc.ast = r_lsp_parse(c->src, lines.len);
    return c->doc.ast;
}
static RDiagnostics lint(Lines lines) {
    Case *c = document(lines);
    c->diagnostics = r_lsp_document_diagnostics(&c->doc);
    return c->diagnostics;
}
static size_t count_code(RDiagnostics ds, const char *code) {
    size_t n = 0;
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) n++;
    return n;
}
static RDiagnostic find_code(RDiagnostics ds, const char *code) {
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) return ds.items[i];
    fprintf(stderr, "Missing diagnostic %s\n", code);
    abort();
}
static bool eq(Str text, const char *value) {
    return sv_eq_cstr(str_view(&text), value);
}
static bool contains(Str text, const char *value) {
    return strstr(str_cstr(&text), value) != NULL;
}
static bool packages_equal(StrList names, Lines lines) {
    if (names.len != lines.len) return false;
    for (size_t i = 0; i < names.len; i++)
        if (!eq(names.items[i], lines.items[i])) return false;
    return true;
}
static RCompletions completions(Lines lines, int line, int col) {
    Case *c = source(lines);
    c->completions = r_lsp_completions(c->src, lines.len, line, col, SV_LIT(""), false);
    return c->completions;
}
static bool offers(RCompletions items, const char *name) {
    for (size_t i = 0; i < items.len; i++)
        if (eq(items.items[i].label, name)) return true;
    return false;
}
static RCompletion offered(RCompletions items, const char *name) {
    for (size_t i = 0; i < items.len; i++)
        if (eq(items.items[i].label, name)) return items.items[i];
    fprintf(stderr, "Missing completion %s\n", name);
    abort();
}
static RHover hover(Lines lines, int line, int col) {
    Case *c = source(lines);
    c->hover = r_lsp_hover(c->src, lines.len, line, col);
    return c->hover;
}
static RSignature signature(Lines lines, int line, int col) {
    Case *c = source(lines);
    c->signature = r_lsp_signature(c->src, lines.len, line, col);
    return c->signature;
}
static RDefinition definition(Lines lines, int line, int col) {
    Case *c = document(lines);
    c->definition = r_lsp_definition(&c->doc.ast, &c->doc.scopes, line, col, SV_LIT(""));
    return c->definition;
}
static RReferences references(Lines lines, int line, int col) {
    Case *c = document(lines);
    c->references = r_lsp_references(&c->doc.scopes, line, col);
    return c->references;
}
static ROutlineSymbols symbols(Lines lines) {
    Case *c = source(lines);
    c->doc.ast = r_lsp_parse(c->src, lines.len);
    c->symbols = r_lsp_symbols(&c->doc.ast, c->src, lines.len);
    return c->symbols;
}
static ROutlineFolds folds_for(Lines lines) {
    Case *c = source(lines);
    c->doc.ast = r_lsp_parse(c->src, lines.len);
    c->folds = r_lsp_folds(&c->doc.ast, c->src, lines.len);
    return c->folds;
}

static RAstNode node(RAst ast, int idx) {
    CHECK(idx >= 0 && (size_t)idx < ast.nodes.len);
    return ast.nodes.items[idx];
}
static void Tokens(void) {
    const Lines lines = LINES("x <- 'a b' # note", "y = r\"(raw \\ string)\"", "`odd name` <- 1L");
    RLexResult lex = tokenize(lines);
    RLexComments comments = lex.comments;
    RLexTokens toks = lex.tokens;

    CHECK(comments.len == 1);
    CHECK(eq(comments.items[0].text, "# note"));
    CHECK(!comments.items[0].roxygen);

    size_t strings = 0;
    bool saw_backtick = false;
    bool saw_raw = false;
    for (size_t j = 0; j < toks.len; j++) {
        const RLexToken tok = toks.items[j];
        if (tok.kind == R_TOKEN_STR) {
            strings++;
            if (eq(tok.text, "raw \\ string")) saw_raw = true;
        }
        if (tok.kind == R_TOKEN_IDENT && tok.backticked && eq(tok.text, "odd name")) saw_backtick = true;
        CHECK(!tok.unterminated);
    }
    CHECK(strings == 2);
    CHECK(saw_raw);
    CHECK(saw_backtick);

    const Lines roxygen = LINES("#' @param x a value");
    RLexComments doc_comments = tokenize(roxygen).comments;

    CHECK(doc_comments.len == 1);
    CHECK(doc_comments.items[0].roxygen);
}

/** @brief Checks that operator precedence and associativity match R's own. */
static void Precedence(void) {
    const Lines lines = LINES("a <- 1 + 2 * 3", "b <- -x^2", "d <- !a == b", "e <- 1:n - 1");
    const RAst ast = parse(lines);
    CHECK((!ast.errors.len));
    CHECK(ast.roots.len == 4);

    // 1 + 2 * 3 parses as 1 + (2 * 3).
    const RAstNode plus = node(ast, node(ast, ast.roots.items[0]).kids.items[1]);
    CHECK(plus.kind == R_AST_BINARY);
    CHECK(eq(plus.text, "+"));
    CHECK(eq(node(ast, plus.kids.items[1]).text, "*"));

    // -x^2 is -(x^2): `^` binds tighter than unary minus.
    const RAstNode neg = node(ast, node(ast, ast.roots.items[1]).kids.items[1]);
    CHECK(neg.kind == R_AST_UNARY);
    CHECK(eq(node(ast, neg.kids.items[0]).text, "^"));

    // !a == b is !(a == b): `!` binds looser than comparison.
    const RAstNode bang = node(ast, node(ast, ast.roots.items[2]).kids.items[1]);
    CHECK(bang.kind == R_AST_UNARY);
    CHECK(eq(bang.text, "!"));
    CHECK(eq(node(ast, bang.kids.items[0]).text, "=="));

    // 1:n - 1 is (1:n) - 1: `:` binds tighter than arithmetic.
    const RAstNode minus = node(ast, node(ast, ast.roots.items[3]).kids.items[1]);
    CHECK(eq(minus.text, "-"));
    CHECK(eq(node(ast, minus.kids.items[0]).text, ":"));

    // `**` is R's own deprecated spelling of `^`, and its parser still
    // takes it -- found against RcppArmadillo's test suite, which uses
    // it. A form feed is whitespace, which Matrix's test-tools-1.R
    // relies on.
    const Lines old_spellings = LINES("x <- 2 ** 3 ** 2", "\fy <- 1");
    const RAst old_ast = parse(old_spellings);
    CHECK((!old_ast.errors.len));
    CHECK(old_ast.roots.len == 2);
    const RAstNode power = node(old_ast, node(old_ast, old_ast.roots.items[0]).kids.items[1]);
    CHECK(eq(power.text, "**"));
    CHECK(eq(node(old_ast, power.kids.items[1]).text, "**")); // right-associative, like ^
}

/** @brief Checks the constructs a line-based reader would get wrong. */
static void Constructs(void) {
    const Lines lines = LINES("f <- function(x, y = 2, ...) {", "  z <- x[[1]]$name", "  m[, 1] <- stats::median(y,",
                              "                          na.rm = TRUE)", "  g <- \\(v) v %in% c(1, 2)",
                              "  y ~ x + I(x^2)", "  x |> sum()", "}");
    const RAst ast = parse(lines);
    CHECK((!ast.errors.len));
    CHECK(ast.roots.len == 1); // a call split across lines is still one statement

    const RAstNode fn = node(ast, node(ast, ast.roots.items[0]).kids.items[1]);
    CHECK(fn.kind == R_AST_FUNCTION);
    CHECK(fn.args.len == 3);
    CHECK(eq(fn.args.items[1].name, "y"));
    CHECK(fn.args.items[1].value >= 0); // the default is parsed
    CHECK(eq(fn.args.items[2].name, "..."));

    const RAstNode body = node(ast, fn.kids.items[0]);
    CHECK(body.kind == R_AST_BLOCK);
    CHECK(body.kids.len == 5);

    // `x[[1]]$name`: a `[[` subscript closed by two `]`, then a field.
    const RAstNode dollar = node(ast, node(ast, body.kids.items[0]).kids.items[1]);
    CHECK(eq(dollar.text, "$"));
    CHECK(node(ast, dollar.kids.items[0]).kind == R_AST_INDEX);
    CHECK(eq(node(ast, dollar.kids.items[0]).text, "[["));

    // `m[, 1] <- ...`: the empty first subscript is a real argument slot.
    const RAstNode index = node(ast, node(ast, body.kids.items[1]).kids.items[0]);
    CHECK(index.kind == R_AST_INDEX);
    CHECK(index.args.len == 2);
    CHECK(index.args.items[0].value < 0);

    // The named argument of the call split over two lines.
    const RAstNode call = node(ast, node(ast, body.kids.items[1]).kids.items[1]);
    CHECK(call.kind == R_AST_CALL);
    CHECK(call.args.len == 2);
    CHECK(eq(call.args.items[1].name, "na.rm"));

    CHECK(node(ast, node(ast, body.kids.items[2]).kids.items[1]).kind == R_AST_FUNCTION); // the \(v) lambda
    CHECK(eq(node(ast, body.kids.items[3]).text, "~"));
    CHECK(eq(node(ast, body.kids.items[4]).text, "|>"));
}

/** @brief Checks that a newline ends a statement exactly where R says it does. */
static void Newlines(void) {
    const Lines split = LINES("x <-", "  1");
    CHECK(parse(split).roots.len == 1); // a trailing operator continues the line

    const Lines separate = LINES("x", "-1");
    CHECK(parse(separate).roots.len == 2); // a complete expression ends at the newline

    const Lines inside_call = LINES("f(a,", "  b)");
    CHECK(parse(inside_call).roots.len == 1);

    const Lines block = LINES("f({", "  a", "  b", "})");
    const RAst ast = parse(block);
    CHECK((!ast.errors.len));
    CHECK(ast.roots.len == 1);
    // Inside the braces newlines separate statements again, however deep
    // in a call the braces are.
    const RAstNode braced = node(ast, node(ast, ast.roots.items[0]).args.items[0].value);
    CHECK(braced.kind == R_AST_BLOCK);
    CHECK(braced.kids.len == 2);
}

/** @brief Checks that a syntax error costs one statement, not the rest of the file. */
static void Recovery(void) {
    const Lines lines = LINES("f(1", "ok <- 2", "g <- function(y) y + 1");
    const RAst ast = parse(lines);
    CHECK(!(!ast.errors.len));
    // The definition after the broken line is still found, which is what
    // keeps symbols and completion working while a file is half-typed.
    CHECK(symbols(lines).len >= 1);
    bool saw_g = false;
    ROutlineSymbols syms = symbols(lines);
    for (size_t j = 0; j < syms.len; j++) {
        const ROutlineSymbol sym = syms.items[j];
        if (eq(sym.name, "g")) saw_g = true;
    }
    CHECK(saw_g);

    const Lines unclosed = LINES("f <- function(x) {", "  x + 1");
    CHECK(count_code(lint(unclosed), "unclosed-brace"));

    const Lines unterminated = LINES("x <- \"abc");
    CHECK(count_code(lint(unterminated), "unterminated-string"));

    const Lines dangling = LINES("if (a) 1", "else 2");
    CHECK(count_code(lint(dangling), "else-at-top-level"));

    const Lines nested_else = LINES("f <- function(a) {", "  if (a) 1", "  else 2", "}");
    CHECK(!count_code(lint(nested_else), "else-at-top-level")); // legal inside braces
}

// --- Diagnostics ------------------------------------------------------

/** @brief Checks the scope-based checks: unknown names, unused locals, and what they deliberately ignore. */
static void ScopeDiagnostics(void) {
    const Lines undefined = LINES("f <- function() {", "  totl <- 1", "  total + 1", "}");
    const RDiagnostics diags = lint(undefined);
    CHECK(count_code(diags, "undefined-variable"));
    CHECK(find_code(diags, "undefined-variable").range.line == 2);
    CHECK(count_code(diags, "unused-variable"));

    // A function may call one defined further down the file, and a
    // parameter is never "undefined".
    const Lines forward = LINES("a <- function(x) b(x)", "b <- function(y) y + 1");
    CHECK(lint(forward).len == 0);

    // A top-level value is a script's output, not an unused variable.
    const Lines top_level = LINES("result <- 42");
    CHECK(!count_code(lint(top_level), "unused-variable"));

    // Anything that attaches an invisible environment switches the
    // unknown-name check off rather than guessing.
    const Lines library_call = LINES("library(ggplot2)", "p <- ggplot(df, aes(x = a)) + geom_point()");
    CHECK(!count_code(lint(library_call), "undefined-variable"));
    CHECK(!count_code(lint(library_call), "undefined-function"));

    // ... but a base package does not, because its exports are known.
    const Lines base_library = LINES("library(stats)", "x <- nosuchfunction(1)");
    CHECK(count_code(lint(base_library), "undefined-function"));

    // A handful of unplaceable names are typos; a dozen of them mean
    // the file runs somewhere this server cannot see (a shiny ui.R, a
    // tinytest file, a sourced script), and then it says nothing at all.
    const Lines many_unknown = LINES("shinyUI(fluidPage(", "  titlePanel(\"x\"),",
                                     "  sidebarLayout(sidebarPanel(sliderInput(\"n\", \"n\", 1, 10, 5)),",
                                     "                mainPanel(plotOutput(\"plot\")))))");
    CHECK(!count_code(lint(many_unknown), "undefined-function"));

    // `Rcpp::sourceCpp()` defines R functions from C++, and counts as
    // attaching something invisible just as `source()` does.
    const Lines source_cpp = LINES("Rcpp::sourceCpp(\"thing.cpp\")", "y <- thing_from_cpp(1)");
    CHECK(!count_code(lint(source_cpp), "undefined-function"));

    // A name the curated table has never heard of is still a real name.
    const Lines generated_names = LINES("d <- diff(c(1, 2, 3))", "r <- rle(d)", "plot(iris)");
    CHECK(lint(generated_names).len == 0);

    // `assign()` with a literal name binds it.
    const Lines assigned = LINES("assign(\"later\", 1)", "later + 1");
    CHECK(!count_code(lint(assigned), "undefined-variable"));

    // A `<<-` to a name nothing else binds creates a global.
    const Lines superassign = LINES("f <- function() counter <<- 1", "g <- function() counter + 1");
    CHECK(!count_code(lint(superassign), "undefined-variable"));
}

/** @brief Checks that quoted arguments and formulas are never resolved as variables. */
static void NonStandardEvaluation(void) {
    const Lines formula = LINES("d <- data.frame(y = 1, x = 2)", "m <- lm(y ~ x + z, data = d)");
    CHECK(!count_code(lint(formula), "undefined-variable"));

    const Lines quoted = LINES("e <- quote(anything_at_all)", "s <- substitute(whatever)");
    CHECK(!count_code(lint(quoted), "undefined-variable"));

    const Lines with_data = LINES("d <- data.frame(a = 1)", "with(d, a + b)");
    CHECK(!count_code(lint(with_data), "undefined-variable"));

    // A variable used only inside a formula still counts as used.
    const Lines used_in_formula = LINES("f <- function() {", "  spec <- y ~ x", "  lm(spec)", "}");
    CHECK(!count_code(lint(used_in_formula), "unused-variable"));
}

/** @brief Checks the correctness traps: NA/NULL comparison, vector logic, 1:length(), T/F. */
static void CorrectnessDiagnostics(void) {
    const Lines na_compare = LINES("if (x == NA) 1");
    CHECK(count_code(lint(na_compare), "na-comparison"));

    const Lines null_compare = LINES("if (x == NULL) 1");
    CHECK(count_code(lint(null_compare), "null-comparison"));

    const Lines is_na = LINES("x <- c(1, NA)", "if (any(is.na(x))) 1");
    CHECK(lint(is_na).len == 0);

    const Lines vector_logic = LINES("if (a & b) 1");
    CHECK(count_code(lint(vector_logic), "vector-logic-in-condition"));

    const Lines scalar_logic = LINES("if (a && b) 1");
    CHECK(!count_code(lint(scalar_logic), "vector-logic-in-condition"));

    // Elementwise logic outside a condition is ordinary R.
    const Lines elementwise = LINES("keep <- a & b");
    CHECK(!count_code(lint(elementwise), "vector-logic-in-condition"));

    const Lines seq_length = LINES("for (i in 1:length(xs)) print(i)");
    CHECK(count_code(lint(seq_length), "seq-length"));
    CHECK(contains(find_code(lint(seq_length), "seq-length").message, "seq_along"));

    const Lines seq_along = LINES("for (i in seq_along(xs)) print(i)");
    CHECK(!count_code(lint(seq_along), "seq-length"));

    const Lines nrow_seq = LINES("for (i in 1:nrow(d)) print(i)");
    CHECK(count_code(lint(nrow_seq), "seq-length"));

    // A range that does not start at 1 is just a range.
    const Lines plain_range = LINES("for (i in 2:length(xs)) print(i)");
    CHECK(!count_code(lint(plain_range), "seq-length"));

    const Lines abbreviations = LINES("flag <- T");
    CHECK(count_code(lint(abbreviations), "true-false-abbrev"));

    const Lines spelled_out = LINES("flag <- TRUE");
    CHECK(!count_code(lint(spelled_out), "true-false-abbrev"));

    const Lines condition_assignment = LINES("if (x = 1) 2");
    CHECK(count_code(lint(condition_assignment), "assignment-in-condition"));
    // ... and not also the style hint about `=`, which would be noise.
    CHECK(!count_code(lint(condition_assignment), "equals-assignment"));

    const Lines control_flow = LINES("break");
    CHECK(count_code(lint(control_flow), "break-outside-loop"));

    const Lines in_loop = LINES("for (i in 1:3) if (i > 2) break");
    CHECK(!count_code(lint(in_loop), "break-outside-loop"));

    const Lines unreachable = LINES("f <- function() {", "  return(1)", "  print(\"never\")", "}");
    CHECK(count_code(lint(unreachable), "unreachable-code"));

    const Lines dots = LINES("f <- function(x) g(...)");
    CHECK(count_code(lint(dots), "dots-outside-function"));

    const Lines forwarded = LINES("f <- function(x, ...) g(...)");
    CHECK(!count_code(lint(forwarded), "dots-outside-function"));
}

/** @brief Checks argument matching against the signatures the server knows. */
static void ArgumentDiagnostics(void) {
    const Lines unknown = LINES("n <- nchar(\"hi\", tpe = \"bytes\")");
    const RDiagnostics diags = lint(unknown);
    CHECK(count_code(diags, "unknown-argument"));
    CHECK(contains(find_code(diags, "unknown-argument").message, "type")); // the suggestion

    const Lines known = LINES("n <- nchar(\"hi\", type = \"bytes\")");
    CHECK(!count_code(lint(known), "unknown-argument"));

    // Partial matching is legal R, so a shortened name is not an error.
    const Lines partial = LINES("n <- nchar(\"hi\", ty = \"bytes\")");
    CHECK(!count_code(lint(partial), "unknown-argument"));

    // A function whose formals end in `...` accepts anything.
    const Lines dots_signature = LINES("m <- mean(x, anything = TRUE)");
    CHECK(!count_code(lint(dots_signature), "unknown-argument"));

    const Lines duplicate = LINES("m <- mean(x, na.rm = TRUE, na.rm = FALSE)");
    CHECK(count_code(lint(duplicate), "duplicate-argument"));

    const Lines too_many = LINES("s <- seq_len(1, 2, 3)");
    CHECK(count_code(lint(too_many), "too-many-arguments"));

    const Lines duplicate_formal = LINES("f <- function(x, y, x) x");
    CHECK(count_code(lint(duplicate_formal), "duplicate-parameter"));

    // An empty named slot is idiomatic in switch(); an empty positional
    // one is a stray comma.
    const Lines switch_call = LINES("switch(x, a = , b = 1)");
    CHECK(!count_code(lint(switch_call), "empty-argument"));

    // A trailing comma is a comma someone forgot to delete...
    const Lines stray_comma = LINES("f(a, b, )");
    CHECK(count_code(lint(stray_comma), "empty-argument"));

    // ... while an empty slot in the middle is how R skips an argument.
    const Lines skipped_argument = LINES("cv.tree(fit, , prune.misclass)");
    CHECK(!count_code(lint(skipped_argument), "empty-argument"));

    // A subscript's empty slot means "every row", and is never a stray.
    const Lines subscript = LINES("m[, 1]");
    CHECK(!count_code(lint(subscript), "empty-argument"));
}

/** @brief Checks the style and hygiene checks. */
static void StyleDiagnostics(void) {
    // A `=` among arrows is a slip and is reported...
    const Lines equals = LINES("a <- 1", "b <- 2", "x = 3");
    CHECK(count_code(lint(equals), "equals-assignment"));

    // ... but a file that uses `=` throughout was written that way on
    // purpose, and hinting at every line of it is how a linter gets
    // switched off.
    const Lines all_equals = LINES("a = 1", "b = 2", "x = 3");
    CHECK(!count_code(lint(all_equals), "equals-assignment"));

    const Lines arrow = LINES("x <- 1");
    CHECK(!count_code(lint(arrow), "equals-assignment"));

    // A named argument is not an assignment.
    const Lines named_arg = LINES("m <- mean(x, na.rm = TRUE)");
    CHECK(!count_code(lint(named_arg), "equals-assignment"));

    const Lines semicolon = LINES("x <- 1;", "y <- 2", "z <- 3", "w <- 4", "v <- 5");
    CHECK(count_code(lint(semicolon), "trailing-semicolon"));

    // Every line ending in `;` is a deliberate habit, not a slip.
    const Lines all_semicolons = LINES("x <- 1;", "y <- 2;", "z <- 3;");
    CHECK(!count_code(lint(all_semicolons), "trailing-semicolon"));

    // A `;` that really does separate two statements is left alone.
    const Lines separator = LINES("x <- 1; y <- 2");
    CHECK(!count_code(lint(separator), "trailing-semicolon"));

    const Lines shadow = LINES("c <- 5");
    CHECK(count_code(lint(shadow), "shadow-base"));

    // `df` is a base function too, and is also what every second script
    // calls its data frame. Reporting it was pure noise.
    const Lines data_frame = LINES("df <- data.frame(x = 1)");
    CHECK(!count_code(lint(data_frame), "shadow-base"));

    const Lines library_inside = LINES("f <- function() {", "  library(stats)", "  1", "}");
    CHECK(count_code(lint(library_inside), "library-in-function"));

    const Lines library_top = LINES("library(stats)");
    CHECK(!count_code(lint(library_top), "library-in-function"));

    const Lines attach = LINES("attach(mtcars)");
    CHECK(count_code(lint(attach), "attach-call"));

    const Lines wrong_package = LINES("x <- base::median(1)");
    CHECK(count_code(lint(wrong_package), "wrong-package"));

    const Lines right_package = LINES("x <- stats::median(1)");
    CHECK(!count_code(lint(right_package), "wrong-package"));
}

/** @brief Checks the roxygen2 consistency checks. */
static void RoxygenDiagnostics(void) {
    const Lines mismatch =
        LINES("#' Add numbers", "#' @param x first", "#' @param z second", "add <- function(x, y) x + y");
    CHECK(count_code(lint(mismatch), "roxygen-unknown-param"));
    CHECK(contains(find_code(lint(mismatch), "roxygen-unknown-param").message, "z"));

    const Lines correct =
        LINES("#' Add numbers", "#' @param x first", "#' @param y second", "add <- function(x, y) x + y");
    CHECK(lint(correct).len == 0);

    // One line may document several arguments.
    const Lines shared = LINES("#' @param x,y the two numbers", "add <- function(x, y) x + y");
    CHECK(!count_code(lint(shared), "roxygen-unknown-param"));

    const Lines duplicated = LINES("#' @param x first", "#' @param x again", "add <- function(x) x");
    CHECK(count_code(lint(duplicated), "roxygen-duplicate-param"));

    const Lines unknown_tag = LINES("#' @parm x first", "add <- function(x) x");
    CHECK(count_code(lint(unknown_tag), "roxygen-unknown-tag"));

    // A roxygen block that documents something other than a function is
    // not checked against formals it does not have.
    const Lines data_doc = LINES("#' @param x first", "values <- c(1, 2)");
    CHECK(!count_code(lint(data_doc), "roxygen-unknown-param"));
}

/** @brief Lints a whole realistic script and demands complete silence. */
static void FalsePositives(void) {
    const Lines lines = LINES(
        "# Data preparation ----", "", "load_data <- function(path, n_max = Inf) {", "  stopifnot(file.exists(path))",
        "  raw <- read.csv(path, stringsAsFactors = FALSE)", "  if (is.finite(n_max)) raw <- head(raw, n_max)",
        "  raw$total <- raw$price * raw$qty", "  raw[order(raw$total, decreasing = TRUE), ]", "}", "",
        "normalize <- function(x, na.rm = TRUE) {", "  rng <- range(x, na.rm = na.rm)",
        "  if (diff(rng) == 0) return(rep(0, length(x)))", "  (x - rng[1]) / diff(rng)", "}", "",
        "summarise_groups <- function(d, by) {", "  out <- lapply(split(d, d[[by]]), function(g) {",
        "    data.frame(group = g[[by]][1], total = sum(g$total, na.rm = TRUE), n = nrow(g))", "  })",
        "  do.call(rbind, out)", "}", "", "print.myfit <- function(x, ...) {",
        "  cat(\"R2:\", format(x$r2, digits = 3), \"\\n\")", "  invisible(x)", "}", "", "main <- function() {",
        "  d <- load_data(\"sales.csv\")", "  d$score <- normalize(d$total)",
        "  res <- summarise_groups(d, \"region\")", "  for (i in seq_len(nrow(res))) {",
        "    message(sprintf(\"%s: %.2f\", res$group[i], res$total[i]))", "  }", "  invisible(res)", "}");
    const RDiagnostics diags = lint(lines);
    for (size_t j = 0; j < diags.len; j++) {
        const RDiagnostic d = diags.items[j];
        fprintf(stderr, "unexpected diagnostic %d:%d %s: %s\n", d.range.line, d.range.col, d.code,
                str_cstr(&d.message));
    }
    CHECK(diags.len == 0);
}

// --- Completion -------------------------------------------------------

/** @brief Checks that completion reads its context: locals, arguments, packages, fields, namespaces, roxygen. */
static void Completion(void) {
    const Lines lines = LINES("library(stat)", "normalize <- function(v) v", "res <- norm", "n <- nchar(\"x\", t)",
                              "m <- stats::med", "d <- list(alpha = 1, beta = 2)", "d$al", "#' @par");

    // Inside library(): package names, and nothing else.
    const RCompletions packages = completions(lines, 0, 12);
    CHECK(offers(packages, "stats"));
    CHECK(!offers(packages, "sort"));

    // A name defined in this file, offered with its own signature.
    const RCompletions locals = completions(lines, 2, 11);
    CHECK(offers(locals, "normalize"));
    CHECK(eq(offered(locals, "normalize").detail, "normalize(v)"));
    CHECK(offered(locals, "normalize").replace_start == 7);

    // An argument name of the function being called, inserted with its `=`.
    const RCompletions args = completions(lines, 3, 17);
    CHECK(offers(args, "type"));
    CHECK(eq(offered(args, "type").insert_text, "type = "));

    // `pkg::` offers that package's exports only.
    const RCompletions exports = completions(lines, 4, 15);
    CHECK(offers(exports, "median"));
    CHECK(!offers(exports, "mean")); // base, not stats

    // `$` offers the fields the document shows the object having, and
    // never the half-typed name under the cursor.
    const RCompletions fields = completions(lines, 6, 4);
    CHECK(offers(fields, "alpha"));
    CHECK(!offers(fields, "al"));

    // A roxygen tag after `@`, with the `@` left in place.
    const RCompletions tags = completions(lines, 7, 8);
    CHECK(offers(tags, "param"));
    CHECK(eq(offered(tags, "param").insert_text, "param"));

    // Inside an ordinary comment there is nothing to complete.
    const Lines comment = LINES("# mea");
    CHECK(completions(comment, 0, 5).len == 0);

    // Nor inside a string.
    const Lines str = LINES("x <- \"mea\"");
    CHECK(completions(str, 0, 9).len == 0);

    // The base vocabulary is offered shortest-first, so typing "su" does
    // not bury sub() under suppressPackageStartupMessages().
    const Lines prefix = LINES("su");
    const RCompletions base = completions(prefix, 0, 2);
    CHECK(offers(base, "sub"));
    CHECK(offers(base, "sum"));
    CHECK(base.items[0].label.len <= base.items[base.len - 1].label.len);
}

// --- Hover, signature, definition, references -------------------------

/** @brief Checks hover on each kind of thing a cursor can sit on. */
static void Hover(void) {
    const Lines lines = LINES("#' Scale a vector to [0, 1]", "normalize <- function(x, na.rm = TRUE) {",
                              "  rng <- range(x, na.rm = na.rm)", "  (x - rng[1]) / diff(rng)", "}",
                              "total <- mean(c(1, 2))", "ok <- TRUE %in% c(TRUE)");

    const RHover local_fn = hover(lines, 1, 3);
    CHECK(local_fn.found);
    CHECK(contains(local_fn.text, "normalize(x, na.rm = TRUE)"));
    CHECK(contains(local_fn.text, "line 2"));
    CHECK(contains(local_fn.text, "Scale a vector")); // the roxygen title

    const RHover local_var = hover(lines, 3, 8);
    CHECK(local_var.found);
    CHECK(contains(local_var.text, "rng"));
    CHECK(contains(local_var.text, "line 3"));

    const RHover parameter = hover(lines, 2, 15);
    CHECK(parameter.found);
    CHECK(contains(parameter.text, "argument"));

    const RHover base_fn = hover(lines, 5, 10);
    CHECK(base_fn.found);
    CHECK(contains(base_fn.text, "mean(x, ...)"));
    CHECK(contains(base_fn.text, "base"));

    const RHover op = hover(lines, 6, 12);
    CHECK(op.found);
    CHECK(contains(op.text, "%in%"));

    const RHover tag = hover(lines, 0, 4);
    CHECK(!tag.found); // roxygen prose, not a tag

    const Lines tagged = LINES("#' @param x a value");
    const RHover param_tag = hover(tagged, 0, 5);
    CHECK(param_tag.found);
    CHECK(contains(param_tag.text, "formal argument"));

    const Lines keyword = LINES("repeat break");
    const RHover repeat_kw = hover(keyword, 0, 2);
    CHECK(repeat_kw.found);
    CHECK(contains(repeat_kw.text, "repeat"));
}

/** @brief Installed-help targets keep R names intact and respect source bindings and qualifiers. */
static void InstalledHelpTargets(void) {
    const Lines example = LINES("library(splines)", "xmat <- spline.des(k, x, deg, outer.ok = TRUE)$design");
    const int begin = (int)(strstr(example.items[1], "spline.des") - example.items[1]);
    for (int col = begin; col < begin + 10; col++) {
        const RHover info = hover(example, 1, col);
        CHECK(!info.found);
        CHECK(eq(info.help_topic, "spline.des"));
        CHECK(packages_equal(info.help_packages, LINES("splines")));
        CHECK(info.range.col == begin && info.range.end_col == begin + 10);
    }
    const RHover namespaced = hover(LINES("splines::spline.des(k, x)"), 0, 17);
    CHECK(eq(namespaced.help_topic, "spline.des"));
    CHECK(eq(namespaced.help_package, "splines"));
    const RHover internal = hover(LINES("splines:::spline.des(k, x)"), 0, 18);
    CHECK(eq(internal.help_package, "splines"));
    const RHover qualified = hover(LINES("otherPackage::mean(x)"), 0, 15);
    CHECK(!qualified.found);
    CHECK(eq(qualified.help_topic, "mean") && eq(qualified.help_package, "otherPackage"));
    CHECK(hover(LINES("base::mean(x)"), 0, 7).found);

    const Lines packages = LINES("library(first)", "require(\"second\")", "base::library(package='third')",
                                 "library(first)", "library(computed, character.only=TRUE)", "unknown.fn(x)");
    const RHover imports = hover(packages, 5, 4);
    CHECK((packages_equal(imports.help_packages, LINES("first", "third", "second"))));
    const RHover local = hover(LINES("spline.des <- function(x) x", "spline.des(1)"), 1, 4);
    CHECK(local.found && local.help_topic.len == 0);
    CHECK(hover(LINES("obj$spline.des"), 0, 8).help_topic.len == 0);
    // With a library() package, `x$name` looks `name` (then `x`) up there only.
    const RHover member = hover(LINES("library(datamungerNN)", "y <- nn$AlexNet(p)"), 1, 10);
    CHECK(!member.found && member.help_member && eq(member.help_topic, "AlexNet"));
    CHECK(eq(member.help_fallback_topic, "nn"));
    CHECK((packages_equal(member.help_packages, LINES("datamungerNN"))));
    const RHover generator = hover(LINES("library(datamunger)", "c <- Circle$new(2)"), 1, 14);
    CHECK(eq(generator.help_topic, "new") && eq(generator.help_fallback_topic, "Circle"));
    CHECK(hover(LINES("library(datamunger)", "x <- obj@slot"), 1, 11).help_topic.len == 0);
    // A variable built by Cls$new() shows Cls's page for its methods; other receivers have no fallback.
    const RHover method = hover(LINES("library(datamunger)", "x0 <- Dual$new(2, 1)", "f <- x0$multiply(x0)"), 2, 10);
    CHECK(eq(method.help_topic, "multiply") && eq(method.help_fallback_topic, "Dual"));
    CHECK(hover(LINES("library(datamunger)", "x0 <- 1", "x0 <- Dual$new(2)", "x0$value()"), 3, 4)
              .help_fallback_topic.len == 0);
    CHECK(hover(LINES("library(datamunger)", "f <- function(x0) x0$value()"), 1, 23).help_fallback_topic.len == 0);
    CHECK(hover(LINES("obj@spline.des"), 0, 8).help_topic.len == 0);
    CHECK(hover(LINES("# spline.des"), 0, 5).help_topic.len == 0);
    CHECK(hover(LINES("\"spline.des\""), 0, 5).help_topic.len == 0);
    CHECK(hover(LINES("splines::spline.des"), 0, 3).help_topic.len == 0);
}

/** @brief Checks signature help, for both a known function and one defined in the document. */
static void SignatureHelp(void) {
    const Lines lines = LINES("n <- nchar(\"hi\", type = \"bytes\")", "scale2 <- function(x, factor = 2) x * factor",
                              "y <- scale2(1, 3)");

    const RSignature first = signature(lines, 0, 12);
    CHECK(first.label.len);
    CHECK(contains(first.label, "nchar(x,"));
    CHECK(first.active_param == 0);

    const RSignature second = signature(lines, 0, 18);
    CHECK(second.label.len);
    CHECK(second.active_param == 1);
    CHECK(second.params.len == 4);

    const RSignature local = signature(lines, 2, 15);
    CHECK(local.label.len);
    CHECK(eq(local.label, "scale2(x, factor = 2)"));
    CHECK(local.active_param == 1);

    // Outside any call there is no signature to show.
    CHECK(!signature(lines, 1, 0).label.len);
}

/** @brief Checks go-to-definition and find-references, both driven by the same scope resolution. */
static void DefinitionAndReferences(void) {
    const Lines lines = LINES("helper <- function(x) x + 1", "main <- function() {", "  total <- helper(1)",
                              "  total <- total + helper(2)", "  total", "}");

    const RDefinition def = definition(lines, 2, 12);
    CHECK(def.found);
    CHECK(def.path.len == 0); // this document
    CHECK(def.range.line == 0);
    CHECK(def.range.col == 0);

    // A local shadows nothing outside its own function.
    const RDefinition local = definition(lines, 4, 3);
    CHECK(local.found);
    CHECK(local.range.line == 2);

    const RReferences refs = references(lines, 4, 3);
    CHECK(refs.len == 4); // two writes and two reads
    size_t writes = 0;
    size_t definitions = 0;
    for (size_t j = 0; j < refs.len; j++) {
        const RReference ref = refs.items[j];
        if (ref.write) writes++;
        if (ref.definition) definitions++;
    }
    CHECK(writes == 2);
    CHECK(definitions == 1);

    // A parameter's declaration counts as its first reference.
    const RReferences param_refs = references(lines, 0, 22);
    CHECK(param_refs.len == 2);
    CHECK(param_refs.items[0].definition);

    // Nothing to resolve where the cursor is not on a name.
    CHECK(references(lines, 5, 0).len == 0);
    CHECK(!definition(lines, 5, 0).found);
}

// --- Symbols and folding ----------------------------------------------

/** @brief Checks the outline: sections, definitions, nesting and S4 declarations. */
static void Symbols(void) {
    const Lines lines = LINES("# Loading ----", "read_all <- function(dir) {", "  one <- function(f) readLines(f)",
                              "  lapply(dir, one)", "}", "## Constants ----", "LIMIT <- 10", "# Classes ----",
                              "setClass(\"Point\", representation(x = \"numeric\"))",
                              "setGeneric(\"area\", function(shape) standardGeneric(\"area\"))",
                              "setMethod(\"area\", \"Point\", function(shape) 0)");
    const ROutlineSymbols syms = symbols(lines);

    CHECK(syms.len == 9);
    CHECK(eq(syms.items[0].name, "Loading"));
    CHECK(syms.items[0].kind == 3);
    CHECK(syms.items[0].range.end_line == 6); // ends where the next level-1 section starts

    CHECK(eq(syms.items[1].name, "read_all"));
    CHECK(syms.items[1].kind == 12);
    CHECK(eq(syms.items[1].detail, "(dir)"));
    CHECK(syms.items[1].parent == 0);

    CHECK(eq(syms.items[2].name, "one")); // nested inside read_all, not under the section
    CHECK(syms.items[2].parent == 1);

    CHECK(eq(syms.items[3].name, "Constants"));
    CHECK(syms.items[3].parent == 0); // a `##` section nests inside the `#` one
    CHECK(eq(syms.items[4].name, "LIMIT"));
    CHECK(syms.items[4].kind == 13);
    CHECK(syms.items[4].parent == 3);

    CHECK(eq(syms.items[5].name, "Classes"));
    CHECK(syms.items[5].parent == -1);
    CHECK(eq(syms.items[6].name, "Point"));
    CHECK(syms.items[6].kind == 5);
    CHECK(eq(syms.items[7].name, "area"));
    CHECK(syms.items[7].kind == 12);
    CHECK(eq(syms.items[8].name, "area,Point"));
    CHECK(syms.items[8].kind == 6);

    // A comment that is not a header is not a symbol.
    const Lines plain = LINES("# just a remark", "x <- 1");
    CHECK(symbols(plain).len == 1);
}

/** @brief Checks folding of bodies, comment runs and section regions. */
static void Folding(void) {
    const Lines lines = LINES("# Section ----", "# a comment", "# continued", "f <- function(x) {", "  if (x) {",
                              "    1", "  }", "}", "g <- 1");
    const ROutlineFolds folds = folds_for(lines);

    bool section = false;
    bool comment_run = false;
    bool body = false;
    bool inner = false;
    for (size_t j = 0; j < folds.len; j++) {
        const ROutlineFold fold = folds.items[j];
        if (fold.start_line == 0 && fold.end_line == 8 && (!fold.kind || !*fold.kind)) section = true;
        if (fold.start_line == 1 && fold.end_line == 2 && (fold.kind && !strcmp(fold.kind, "comment")))
            comment_run = true;
        if (fold.start_line == 3 && fold.end_line == 6) body = true;
        if (fold.start_line == 4 && fold.end_line == 5) inner = true;
    }
    CHECK(section);
    CHECK(comment_run);
    CHECK(body);
    CHECK(inner);

    // Nothing one line long is foldable.
    const Lines flat = LINES("f <- function(x) x");
    CHECK(folds_for(flat).len == 0);
}

// --- Vocabulary -------------------------------------------------------

/** @brief Checks the vocabulary tables and the generated base-name index. */
static void Vocabulary(void) {
    CHECK(r_lsp_find_function(sv_from_cstr("mean")) != NULL);
    CHECK(!strcmp(r_lsp_find_function(sv_from_cstr("mean"))->package, "base"));
    CHECK(r_lsp_find_function(sv_from_cstr("median")) != NULL);
    CHECK(!strcmp(r_lsp_find_function(sv_from_cstr("median"))->package, "stats"));
    CHECK(r_lsp_find_function(sv_from_cstr("definitely_not_a_function")) == NULL);

    // Every curated entry is reachable by name, and its formals parse.
    size_t count;
    const RLspFunctionEntry *entries = r_lsp_function_vocab(&count);
    for (size_t i = 0; i < count; i++) {
        RLspFunctionEntry entry = entries[i];
        CHECK(r_lsp_find_function(sv_from_cstr(entry.name)) != NULL);
        CHECK(entry.doc[0]);
        StrList params = r_lsp_split_params(sv_from_cstr(entry.params));
        for (size_t j = 0; j < params.len; j++)
            CHECK(params.items[j].len);
        strlist_free(&params);

        // Anything the curated table knows, the generated list knows too.
        CHECK(r_lsp_is_base_name(sv_from_cstr(entry.name)));
    }

    // The generated list is binary-searched, so an out-of-order entry
    // would silently lose names: sample across the alphabet.
    CHECK(r_lsp_is_base_name(sv_from_cstr("abs")));
    CHECK(r_lsp_is_base_name(sv_from_cstr("diff")));
    CHECK(r_lsp_is_base_name(sv_from_cstr("Recall")));
    CHECK(r_lsp_is_base_name(sv_from_cstr("iris")));
    CHECK(r_lsp_is_base_name(sv_from_cstr("nchar")));
    CHECK(r_lsp_is_base_name(sv_from_cstr("zip")));
    CHECK(!r_lsp_is_base_name(sv_from_cstr("dplyr_verb")));
    CHECK(!r_lsp_is_base_name(sv_from_cstr("")));
    const char *const *names = r_lsp_base_names(&count);
    CHECK(count > 1000);
    for (size_t i = 0; i < count; i++)
        CHECK(r_lsp_is_base_name(sv_from_cstr(names[i])));

    CHECK(r_lsp_is_base_package(sv_from_cstr("stats")));
    CHECK(!r_lsp_is_base_package(sv_from_cstr("ggplot2")));

    // Splitting formals respects nesting and quoting.
    StrList nested = r_lsp_split_params(sv_from_cstr("x, y = c(1, 2), sep = \", \", ..."));
    CHECK(nested.len == 4);
    CHECK(eq(nested.items[1], "y = c(1, 2)"));
    CHECK(eq(nested.items[2], "sep = \", \""));
    CHECK(eq(nested.items[3], "..."));
    strlist_free(&nested);
    StrList blank = r_lsp_split_params(SV_LIT(""));
    CHECK(!blank.len);
    strlist_free(&blank);
}

/** @brief Checks that degenerate documents answer rather than crash. */
static void EdgeCases(void) {
    const Lines empty = LINES("");
    CHECK(lint(empty).len == 0);
    CHECK(symbols(empty).len == 0);
    CHECK(folds_for(empty).len == 0);
    CHECK(!hover(empty, 0, 0).found);
    CHECK(!definition(empty, 0, 0).found);
    CHECK(references(empty, 0, 0).len == 0);
    CHECK(!signature(empty, 0, 0).label.len);

    // A position past the end of the document is not a crash.
    const Lines one = LINES("x <- 1");
    CHECK(!hover(one, 99, 99).found);
    (void)completions(one, 99, 99); // must simply return

    // Something that is not R at all reports syntax errors and stops
    // rather than running away with them.
    const Lines not_r = LINES("<html>", "<body>}}}]]]", "</body>");
    const RDiagnostics diags = lint(not_r);
    CHECK(diags.len != 0);
    CHECK(diags.len <= 40);
}

int main(void) {
    Tokens();
    clear_cases();
    Precedence();
    clear_cases();
    Constructs();
    clear_cases();
    Newlines();
    clear_cases();
    Recovery();
    clear_cases();
    ScopeDiagnostics();
    clear_cases();
    NonStandardEvaluation();
    clear_cases();
    CorrectnessDiagnostics();
    clear_cases();
    ArgumentDiagnostics();
    clear_cases();
    StyleDiagnostics();
    clear_cases();
    RoxygenDiagnostics();
    clear_cases();
    FalsePositives();
    clear_cases();
    Completion();
    clear_cases();
    Hover();
    clear_cases();
    InstalledHelpTargets();
    clear_cases();
    SignatureHelp();
    clear_cases();
    DefinitionAndReferences();
    clear_cases();
    Symbols();
    clear_cases();
    Folding();
    clear_cases();
    Vocabulary();
    clear_cases();
    EdgeCases();
    clear_cases();
    printf("mep-r-lsp-test: all checks passed\n");
    return 0;
}