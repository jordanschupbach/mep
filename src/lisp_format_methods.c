// Common Lisp indentation rule parsing and lookup.
#include "lisp_format_methods.h"

#include <ctype.h>
#include <limits.h>

#include "base/mem.h"
#include "base/thread.h"
#include "lisp_format_lex.h"

void lisp_format_method_free(LispFormatMethod *method) {
    str_free(&method->name);
    for (size_t i = 0; i < method->items.len; ++i) lisp_format_method_free(&method->items.items[i]);
    array_free(&method->items);
    method->kind = LISP_FMT_METHOD_NIL;
    method->indent = 0;
}

static void skip_whitespace(StrView input, size_t *pos) {
    while (*pos < input.len && lisp_format_is_whitespace(input.ptr[*pos])) ++*pos;
}

static bool parse_method(StrView input, size_t *pos, LispFormatMethod *method) {
    skip_whitespace(input, pos);
    if (*pos == input.len || input.ptr[*pos] == ')') return false;
    if (input.ptr[*pos] == '(') {
        ++*pos;
        method->kind = LISP_FMT_METHOD_LIST;
        skip_whitespace(input, pos);
        while (*pos < input.len && input.ptr[*pos] != ')') {
            LispFormatMethod child = {0};
            if (!parse_method(input, pos, &child)) {
                lisp_format_method_free(&child);
                return false;
            }
            array_push(&method->items, child);
            skip_whitespace(input, pos);
        }
        if (*pos == input.len) return false;
        ++*pos;
        return true;
    }

    size_t start = *pos;
    while (*pos < input.len && !lisp_format_is_whitespace(input.ptr[*pos]) &&
           input.ptr[*pos] != '(' && input.ptr[*pos] != ')') ++*pos;
    StrView word = sv_sub(input, start, *pos - start);
    if (sv_eq_cstr(word, "nil")) return true;

    size_t digits = 0;
    while (digits < word.len && lisp_format_is_digit(word.ptr[digits])) ++digits;
    if (digits == word.len) {
        int value = 0;
        for (size_t i = 0; i < word.len; ++i) {
            int digit = word.ptr[i] - '0';
            if (value > (INT_MAX - digit) / 10) return false;
            value = value * 10 + digit;
        }
        method->kind = LISP_FMT_METHOD_INT;
        method->indent = value;
    } else {
        method->kind = LISP_FMT_METHOD_SYMBOL;
        method->name = str_from(word);
    }
    return true;
}

bool lisp_format_method_parse(StrView input, LispFormatMethod *method) {
    size_t pos = 0;
    if (parse_method(input, &pos, method)) {
        skip_whitespace(input, &pos);
        if (pos == input.len) return true;
    }
    lisp_format_method_free(method);
    return false;
}

// The `common-lisp-indent-function' properties cl-indent.el sets, and the
// `lisp-indent-function' ones Emacs's own macros declare: cl-indent falls
// back on those for a name it has no spec for, so an Emacs user's CL code
// gets them too (`when-let', `if-let', `save-excursion'...). Dumped from
// `emacs -Q' 30.2 with lisp-mode loaded; `defun' is spelled out.
typedef struct GroupSpec {
    const char *spec;
    const char *const *names;
} GroupSpec;

static const GroupSpec groups[] = {
    {"0",
     (const char *const[]){"atomic-change-group", "benchmark-progn", "combine-after-change-calls", "delay-mode-hooks", "dont-compile",
      "eval-and-compile", "eval-when-compile", "ignore-errors", "progn", "replace--push-stack", "return",
      "save-current-buffer", "save-excursion", "save-mark-and-excursion", "save-match-data", "save-restriction",
      "save-selected-window", "save-window-excursion", "track-mouse", "while-no-input",
      "with-auto-compression-mode", "with-existing-directory", "with-local-quit",
      "with-minibuffer-completions-window", "with-minibuffer-selected-window", "with-no-warnings",
      "with-silent-modifications", "with-temp-buffer", "with-undo-amalgamate", "without-remote-files",
      "without-restriction", NULL}},
    {"1",
     (const char *const[]){"and-let*", "benchmark-run", "benchmark-run-compiled", "block", "catch", "cl-generic-define-generalizer",
      "def-edebug-elem-spec", "def-edebug-spec", "define-generic-mode", "define-ibuffer-sorter", "deftheme",
      "defvar-keymap", "dlet", "easy-mmode-defmap", "easy-mmode-defsyntax", "ert-font-lock-deftest",
      "ert-font-lock-deftest-file", "eval-after-load", "eval-when", "gv-define-expander", "ignore-error",
      "let-alist", "let-when-compile", "letrec", "locally", "macroexp--accumulate",
      "macroexp--with-extended-form-stack", "minibuffer-with-setup-hook", "multiple-value-prog1",
      "oclosure-define", "pcase", "pcase-dolist", "pcase-exhaustive", "pcase-let", "pcase-let*", "prog1",
      "rx-let", "rx-let-eval", "seq-doseq", "throw", "unless", "wallpaper-setter-create", "when", "when-let",
      "when-let*", "while", "while-let", "with-case-table", "with-category-table", "with-coding-priority",
      "with-connection-local-application-variables", "with-current-buffer", "with-delayed-message",
      "with-demoted-errors", "with-environment-variables", "with-eval-after-load", "with-file-modes",
      "with-help-window", "with-locale-environment", "with-memoization", "with-mutex",
      "with-output-to-temp-buffer", "with-selected-frame", "with-selected-window", "with-suppressed-warnings",
      "with-syntax-table", "with-temp-file", "with-temp-message", "with-timeout", "with-window-non-dedicated", NULL}},
    {"2",
     (const char *const[]){"bindings--define-key", "cl--define-built-in-type", "cl-defgeneric", "combine-change-calls",
      "comment-with-narrowing", "condition-case", "condition-case-unless-debug", "defadvice", "define-advice",
      "define-ibuffer-filter", "define-ibuffer-op", "defvar-local", "dolist-with-progress-reporter",
      "dotimes-with-progress-reporter", "eldoc--documentation-strategy-defcustom", "ert-deftest",
      "gv-define-setter", "gv-letplace", "if-let", "if-let*", "macroexp-let2*", "named-let", "oclosure-lambda",
      "pcase-defmacro", "prog2", "seq-let", "static-if", "with-restriction", "with-wrapper-hook", NULL}},
    {"3",
     (const char *const[]){"macroexp-let2", "oclosure--lambda", "with-current-buffer-window", "with-displayed-buffer-window",
      "with-temp-buffer-window", NULL}},
    {"(4 &lambda &body)",
     (const char *const[]){"autoload", "cl-defmethod", "cl-generic-define-context-rewriter", "defalias", "defface", "defgeneric",
      "defgroup", "defimage", "define-abbrev", "define-abbrev-table", "define-alternatives", "define-auto-insert",
      "define-button-type", "define-category", "define-ccl-program", "define-char-code-property",
      "define-charset", "define-charset-internal", "define-coding-system", "define-derived-mode",
      "define-fringe-bitmap", "define-globalized-minor-mode", "define-ibuffer-column", "define-inline",
      "define-iso-single-byte-charset", "define-key-after", "define-keymap", "define-mail-user-agent",
      "define-minor-mode", "define-modify-macro", "define-multisession-variable",
      "define-obsolete-function-alias", "define-obsolete-variable-alias", "define-setf-expander",
      "define-setf-method", "define-short-documentation-group", "define-skeleton",
      "define-translation-hash-table", "define-translation-table", "define-widget", "define-widget-keywords",
      "defmacro", "defmath", "defsubst", "deftype", "defun", "defvaralias", "easy-menu-define",
      "isearch-define-mode-toggle", "keymap-set-after", "pcase-lambda", "rx-define", "transient-append-suffix",
      "transient-insert-suffix", "transient-remove-suffix", "transient-replace-suffix", "use-package",
      "which-key-add-keymap-based-replacements", "which-key-add-major-mode-key-based-replacements", NULL}},
};

typedef struct SingleSpec {
    const char *name;
    const char *spec;
} SingleSpec;

static const SingleSpec singles[] = {
    {":method", "(&lambda &body)"},
    {"case", "(4 &rest (&whole 2 &rest 1))"},
    {"ccase", "(4 &rest (&whole 2 &rest 1))"},
    {"compiler-let", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"cond", "(&rest (&whole 2 &rest 1))"},
    {"ctypecase", "(4 &rest (&whole 2 &rest 1))"},
    {"defclass", "(6 4 (&whole 2 &rest 1) (&whole 2 &rest 1))"},
    {"defconst", "(4 2 2 2)"},
    {"defconstant", "(4 2 2)"},
    {"defcustom", "(4 2 2 2)"},
    {"define-condition", "(6 4 (&whole 2 &rest 1) (&whole 2 &rest 1))"},
    {"defmethod", "lisp-indent-defmethod"},
    {"defpackage", "(4 2)"},
    {"defparameter", "(4 2 2)"},
    {"defsetf", "(4 &lambda 4 &body)"},
    {"defstruct", "((&whole 4 &rest (&whole 2 &rest 1)) &rest (&whole 2 &rest 1))"},
    {"defvar", "(4 2 2)"},
    {"destructuring-bind", "((&whole 6 &rest 1) 4 &body)"},
    {"do", "lisp-indent-do"},
    {"do*", "lisp-indent-do"},
    {"dolist", "((&whole 4 2 1) &body)"},
    {"dotimes", "((&whole 4 2 1) &body)"},
    {"ecase", "(4 &rest (&whole 2 &rest 1))"},
    {"etypecase", "(4 &rest (&whole 2 &rest 1))"},
    {"flet", "((&whole 4 &rest (&whole 1 &lambda &body)) &body)"},
    {"generic-flet", "((&whole 4 &rest (&whole 1 &lambda &body)) &body)"},
    {"generic-labels", "((&whole 4 &rest (&whole 1 &lambda &body)) &body)"},
    {"handler-bind", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"handler-case", "(4 &rest (&whole 2 &lambda &body))"},
    {"if", "(&rest nil)"},
    {"labels", "((&whole 4 &rest (&whole 1 &lambda &body)) &body)"},
    {"lambda", "(&lambda &rest lisp-indent-function-lambda-hack)"},
    {"let", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"let*", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"macrolet", "((&whole 4 &rest (&whole 1 &lambda &body)) &body)"},
    {"multiple-value-bind", "((&whole 6 &rest 1) 4 &body)"},
    {"multiple-value-call", "(4 &body)"},
    {"multiple-value-setf", "(4 2)"},
    {"multiple-value-setq", "(4 2)"},
    {"pprint-logical-block", "(4 2)"},
    {"print-unreadable-object", "((&whole 4 1 &rest 1) &body)"},
    {"prog", "(&lambda &rest lisp-indent-tagbody)"},
    {"prog*", "(&lambda &rest lisp-indent-tagbody)"},
    {"progv", "(4 4 &body)"},
    {"restart-bind", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"restart-case", "(4 &rest (&whole 2 &lambda &body))"},
    {"return-from", "(nil &body)"},
    {"symbol-macrolet", "((&whole 4 &rest (&whole 1 1 2)) &body)"},
    {"tagbody", "lisp-indent-tagbody"},
    {"typecase", "(4 &rest (&whole 2 &rest 1))"},
    {"unwind-protect", "(5 &body)"},
    {"with-accessors", "((&whole 6 &rest 1) 4 &body)"},
    {"with-compilation-unit", "(&lambda &body)"},
    {"with-condition-restarts", "((&whole 6 &rest 1) 4 &body)"},
    {"with-output-to-string", "(4 2)"},
    {"with-slots", "((&whole 6 &rest 1) 4 &body)"},
    {"with-standard-io-syntax", "(2)"},
};

typedef struct MethodOverride {
    const LispFormatMethod *method;
    LispFormatMethod *owned;
} MethodOverride;

static Once methods_once = ONCE_INIT;
static StrMap base_methods;
static LispFormatMethod group_methods[sizeof groups / sizeof groups[0]];
static LispFormatMethod single_methods[sizeof singles / sizeof singles[0]];
static LispFormatMethod defun_method;

static void parse_builtin(const char *spec, LispFormatMethod *method) {
    if (!lisp_format_method_parse(sv_from_cstr(spec), method)) abort();
}

static void add_builtin(const char *name, const LispFormatMethod *method) {
    const LispFormatMethod **slot = strmap_put(&base_methods, sv_from_cstr(name), NULL);
    *slot = method;
}

static void init_builtin_methods(void) {
    strmap_init(&base_methods, sizeof(const LispFormatMethod *));
    for (size_t i = 0; i < sizeof groups / sizeof groups[0]; ++i) {
        parse_builtin(groups[i].spec, &group_methods[i]);
        for (size_t j = 0; groups[i].names[j]; ++j) add_builtin(groups[i].names[j], &group_methods[i]);
    }
    for (size_t i = 0; i < sizeof singles / sizeof singles[0]; ++i) {
        parse_builtin(singles[i].spec, &single_methods[i]);
        add_builtin(singles[i].name, &single_methods[i]);
    }
    parse_builtin("(4 &lambda &body)", &defun_method);
}

const LispFormatMethod *lisp_format_defun_method(void) {
    once_run(&methods_once, init_builtin_methods);
    return &defun_method;
}

static const LispFormatMethod *find_builtin(StrView name) {
    once_run(&methods_once, init_builtin_methods);
    const LispFormatMethod *const *slot = strmap_get(&base_methods, name);
    return slot ? *slot : NULL;
}

void lisp_format_methods_init(LispFormatMethods *methods) {
    strmap_init(&methods->overrides, sizeof(MethodOverride));
}

static void free_override(MethodOverride *entry) {
    if (!entry->owned) return;
    lisp_format_method_free(entry->owned);
    free(entry->owned);
}

void lisp_format_methods_free(LispFormatMethods *methods) {
    for (size_t i = 0; i < strmap_len(&methods->overrides); ++i)
        free_override(strmap_value_at(&methods->overrides, i));
    strmap_free(&methods->overrides);
}

void lisp_format_methods_set(LispFormatMethods *methods, StrView name, StrView spec) {
    MethodOverride entry = {0};
    if (sv_eq_cstr(spec, "defun")) {
        entry.method = lisp_format_defun_method();
    } else if (spec.len) {
        LispFormatMethod parsed = {0};
        if (!lisp_format_method_parse(spec, &parsed)) return;
        StrView symbol = str_view(&parsed.name);
        if (parsed.kind == LISP_FMT_METHOD_SYMBOL && !sv_starts_with(symbol, SV_LIT("lisp-indent-"))) {
            entry.method = find_builtin(symbol);
            lisp_format_method_free(&parsed);
            if (!entry.method) return;
        } else {
            entry.owned = xmalloc(sizeof(*entry.owned));
            *entry.owned = parsed;
            entry.method = entry.owned;
        }
    }

    Str lowercase = str_from(name);
    for (size_t i = 0; i < lowercase.len; ++i)
        lowercase.ptr[i] = (char)tolower((unsigned char)lowercase.ptr[i]);
    MethodOverride *slot = strmap_put(&methods->overrides, str_view(&lowercase), NULL);
    str_free(&lowercase);
    free_override(slot);
    *slot = entry;
}

const LispFormatMethod *lisp_format_methods_find(const LispFormatMethods *methods, StrView name) {
    const MethodOverride *entry = strmap_get(&methods->overrides, name);
    return entry ? entry->method : find_builtin(name);
}
