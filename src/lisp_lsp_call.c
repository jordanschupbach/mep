#include "lisp_lsp_call.h"

#include "base/mem.h"
#include "base/thread.h"
#include "lisp_lsp_lambda.h"

static const LispReaderNode *argument(const LispReaderTree *tree, const LispReaderNode *form, size_t index) {
    return &tree->nodes.items[form->kids.items[index]];
}

bool lisp_lsp_uncertain_arguments(const LispReaderTree *tree, int index) {
    const LispReaderNode *form = &tree->nodes.items[index];
    for (size_t i = 1; i < form->kids.len; ++i) {
        LispReaderNodeKind kind = argument(tree, form, i)->kind;
        if (kind == LISP_READER_FEATURE || kind == LISP_READER_ERROR) return true;
    }
    return false;
}

static Str call_name(StrView name) {
    Str text = str_from(name);
    str_ascii_lower(&text);
    str_insert(&text, 0, SV_LIT("`"));
    str_push(&text, '`');
    return text;
}

static void report_message(LispCallReport report, void *context, LispReaderRange range,
                           LispCallSeverity severity, const char *code, Str *message) {
    report(context, range, severity, code, str_view(message));
    str_free(message);
}

static void report_count(LispCallReport report, void *context, LispReaderRange range, StrView name,
                         const char *verb, const char *bound, int expected, int actual) {
    Str message = call_name(name);
    str_appendf(&message, " %s %s%d argument%s, but this call passes %d.", verb, bound,
                expected, expected == 1 ? "" : "s", actual);
    report_message(report, context, range, LISP_CALL_WARNING, "wrong-arg-count", &message);
}

static bool known_key(LispCallShape shape, StrView name) {
    for (size_t i = 0; i < shape.key_count; ++i)
        if (sv_eq(shape.keys[i], name)) return true;
    return false;
}

static void report_unknown_keys(const LispReaderTree *tree, const LispReaderNode *form, size_t offset,
                                LispCallShape shape, StrView name, LispCallReport report, void *context) {
    LispReaderIndices unknown = {0};
    for (size_t i = offset; i + 1 < form->kids.len; i += 2) {
        const LispReaderNode *key = argument(tree, form, i);
        if (key->kind != LISP_READER_SYMBOL || !sv_eq_cstr(str_view(&key->package), "KEYWORD") ||
            sv_eq_cstr(str_view(&key->name), "ALLOW-OTHER-KEYS")) {
            array_free(&unknown);
            return;
        }
        if (!known_key(shape, str_view(&key->name))) array_push(&unknown, form->kids.items[i]);
    }

    if (unknown.len) {
        Str accepted = {0};
        for (size_t i = 0; i < shape.key_count; ++i) {
            str_append_cstr(&accepted, i ? ", :" : ":");
            str_append(&accepted, shape.keys[i]);
        }
        str_ascii_lower(&accepted);
        for (size_t i = 0; i < unknown.len; ++i) {
            const LispReaderNode *key = &tree->nodes.items[unknown.items[i]];
            Str message = call_name(name);
            str_append_cstr(&message, " does not accept the keyword `");
            str_append(&message, str_view(&key->text));
            str_push(&message, '`');
            if (accepted.len) {
                str_append_cstr(&message, " (it takes ");
                str_append(&message, str_view(&accepted));
                str_push(&message, ')');
            }
            str_push(&message, '.');
            report_message(report, context, key->range, LISP_CALL_WARNING, "unknown-keyword", &message);
        }
        str_free(&accepted);
    }
    array_free(&unknown);
}

void lisp_lsp_check_call(const LispReaderTree *tree, int index, LispCallShape shape, StrView name, bool check_keys,
                         LispCallReport report, void *context) {
    const LispReaderNode *form = &tree->nodes.items[index];
    if (!form->kids.len || form->dotted || lisp_lsp_uncertain_arguments(tree, index)) return;
    int actual = (int)(form->kids.len - 1);
    int positional = shape.required + shape.optional;
    LispReaderRange range = argument(tree, form, 0)->range;
    if (actual < shape.required) {
        const char *bound = shape.optional > 0 || shape.rest || shape.key ? "at least " : "";
        report_count(report, context, range, name, "needs", bound, shape.required, actual);
    } else if (!shape.rest && !shape.key && actual > positional) {
        report_count(report, context, range, name, "takes", shape.optional > 0 ? "at most " : "", positional, actual);
    } else if (shape.key && actual > positional) {
        if ((actual - positional) % 2 != 0) {
            Str message = call_name(name);
            str_append_cstr(&message, " takes keyword arguments in `:name value` pairs, "
                                      "but this call leaves one unpaired.");
            report_message(report, context, range, LISP_CALL_WARNING, "odd-keyword-args", &message);
        } else if (check_keys && !shape.allow_other_keys) {
            report_unknown_keys(tree, form, (size_t)positional + 1, shape, name, report, context);
        }
    }
}

typedef struct StandardShape {
    bool parsed;
    LispCallShape shape;
} StandardShape;

static Once shapes_once = ONCE_INIT;
static Mutex shapes_mutex;
static StandardShape *shapes;

static void init_shapes(void) {
    mutex_init(&shapes_mutex);
    shapes = xcalloc(kLispClDeclCount, sizeof(*shapes));
}

static LispCallShape standard_shape(const LispClDecl *decl) {
    once_run(&shapes_once, init_shapes);
    mutex_lock(&shapes_mutex);
    StandardShape *entry = &shapes[decl - kLispClDecls];
    if (!entry->parsed) {
        LispLspLambdaShape parsed = lisp_lsp_lambda_text(sv_from_cstr(decl->lambda_list));
        entry->shape = (LispCallShape){
            parsed.required, parsed.optional, parsed.rest, parsed.key, parsed.allow_other_keys, NULL, 0,
        };
        strlist_free(&parsed.keys);
        entry->parsed = true;
    }
    LispCallShape shape = entry->shape;
    mutex_unlock(&shapes_mutex);
    return shape;
}

static bool pair_operator(StrView name) {
    return sv_eq_cstr(name, "SETQ") || sv_eq_cstr(name, "SETF") ||
           sv_eq_cstr(name, "PSETQ") || sv_eq_cstr(name, "PSETF");
}

void lisp_lsp_check_cl_call(const LispReaderTree *tree, int form, const LispClDecl *decl, StrView name,
                            LispCallReport report, void *context) {
    if (!lisp_lsp_cl_is_operator(decl)) return;
    if (sv_eq_cstr(name, "IF") || pair_operator(name)) return;
    // Empty lambda-list text is conclusive only for an introspectable function or a special operator.
    if (!decl->lambda_list[0] && !lisp_lsp_cl_has_kind(decl, SV_LIT("special-operator")) &&
        !lisp_lsp_cl_has_kind(decl, SV_LIT("function"))) return;
    lisp_lsp_check_call(tree, form, standard_shape(decl), name, false, report, context);
}

static bool small_integer(StrView text) {
    size_t start = 0;
    while (start < text.len && (text.ptr[start] == '+' || text.ptr[start] == '-')) ++start;
    if (start == text.len || text.len - start > 9) return false;
    for (size_t i = start; i < text.len; ++i)
        if (text.ptr[i] < '0' || text.ptr[i] > '9') return false;
    return true;
}

void lisp_lsp_check_special_call(const LispReaderTree *tree, int index, StrView name,
                                 LispCallReport report, void *context) {
    const LispReaderNode *form = &tree->nodes.items[index];
    if (!form->kids.len) return;
    LispReaderRange head = argument(tree, form, 0)->range;
    size_t count = form->kids.len - 1;
    if (sv_eq_cstr(name, "EQ")) {
        for (size_t i = 1; i < form->kids.len; ++i) {
            const LispReaderNode *arg = argument(tree, form, i);
            if (arg->kind != LISP_READER_NUMBER && arg->kind != LISP_READER_CHARACTER) continue;
            bool small = arg->kind == LISP_READER_CHARACTER || small_integer(str_view(&arg->text));
            report(context, arg->range, small ? LISP_CALL_INFORMATION : LISP_CALL_WARNING, "eq-on-number",
                   SV_LIT("`eq` on a number or character is unreliable: the same value need not be the same "
                          "object. Use `eql` (or `=`, `char=`)."));
        }
    } else if (sv_eq_cstr(name, "IF")) {
        if ((count < 2 || count > 3) && !lisp_lsp_uncertain_arguments(tree, index)) {
            Str message = str_printf("`if` takes a test, a then-form and an optional else-form (%zu given). "
                                     "Wrap several forms in `progn`, or use `when`, `unless` or `cond`.", count);
            report_message(report, context, head, LISP_CALL_ERROR, "if-arity", &message);
        }
    } else if (pair_operator(name) && count % 2 != 0 && !lisp_lsp_uncertain_arguments(tree, index)) {
        Str message = call_name(name);
        str_append_cstr(&message, " takes place/value pairs, but the last place has no value.");
        report_message(report, context, head, LISP_CALL_ERROR, "odd-setf-args", &message);
    }
}

static int min_int(int a, int b) { return a < b ? a : b; }

static int edit_distance(StrView a, StrView b, int cap, int *rows, size_t width) {
    if ((a.len > b.len ? a.len - b.len : b.len - a.len) > (size_t)cap) return cap + 1;
    int *prev = rows, *cur = rows + width;
    for (size_t j = 0; j <= b.len; ++j) prev[j] = (int)j;
    for (size_t i = 1; i <= a.len; ++i) {
        cur[0] = (int)i;
        int row_min = cur[0];
        for (size_t j = 1; j <= b.len; ++j) {
            int replacement = prev[j - 1] + (a.ptr[i - 1] != b.ptr[j - 1]);
            cur[j] = min_int(replacement, min_int(prev[j] + 1, cur[j - 1] + 1));
            row_min = min_int(row_min, cur[j]);
        }
        if (row_min > cap) return cap + 1;
        int *swap = prev;
        prev = cur;
        cur = swap;
    }
    return prev[b.len];
}

typedef struct OperatorSearch {
    StrView name, best;
    int cap, distance;
    int *rows;
    size_t width;
} OperatorSearch;

static void consider_operator(OperatorSearch *search, StrView candidate) {
    int distance = edit_distance(search->name, candidate, search->cap, search->rows, search->width);
    if (distance > 0 && distance < search->distance) {
        search->best = candidate;
        search->distance = distance;
    }
}

StrView lisp_lsp_closest_operator(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at, StrView name) {
    if (name.len < 4) return SV_LIT("");
    int cap = name.len >= 8 ? 2 : 1;
    size_t width = name.len + (size_t)cap + 1;
    int local[128];
    int *rows = width <= sizeof(local) / sizeof(*local) / 2 ? local : xcalloc(width, 2 * sizeof(*rows));
    OperatorSearch search = {name, SV_LIT(""), cap, cap + 1, rows, width};
    for (size_t i = 0; i < kLispClDeclCount; ++i) {
        if (lisp_lsp_cl_is_operator(&kLispClDecls[i])) consider_operator(&search, sv_from_cstr(kLispClDecls[i].name));
    }
    const LispReaderIndices *globals = &index->scopes.items[0].bindings;
    for (size_t i = 0; i < globals->len; ++i) {
        LispBindingName binding = at(bindings, globals->items[i]);
        if (binding.ns == LISP_SCOPE_FUNC) consider_operator(&search, binding.name);
    }
    if (rows != local) free(rows);
    return search.best;
}
