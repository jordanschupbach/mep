#include "lisp_lsp_definition_index.h"

#include "lisp_lsp_cl_names.h"
#include "lisp_lsp_document.h"
#include "lisp_lsp_features.h"

typedef struct Collector {
    const LispReaderTree *tree;
    const StrView *lines;
    size_t line_count;
    LispGlobalDefinitions result;
    StrMap struct_slots;
    StrView package;
} Collector;

static const LispReaderNode *at(const LispReaderTree *tree, int index) {
    static const LispReaderNode empty;
    return index >= 0 && (size_t)index < tree->nodes.len ? &tree->nodes.items[index] : &empty;
}

static int kid(const LispReaderNode *node, size_t position) {
    return position < node->kids.len ? node->kids.items[position] : -1;
}

static LispAnalysisNode analysis_node_at(const void *tree, int index) {
    const LispReaderNode *node = at(tree, index);
    return (LispAnalysisNode){node->kind, str_view(&node->name), node->kids.items, node->kids.len, node->dotted};
}

static bool symbol(const Collector *c, int node) { return at(c->tree, node)->kind == LISP_READER_SYMBOL; }
static bool list(const Collector *c, int node) { return at(c->tree, node)->kind == LISP_READER_LIST; }
static StrView name_at(const Collector *c, int node) { return str_view(&at(c->tree, node)->name); }

static StrView cl_name(const LispReaderNode *node) {
    if (node->kind != LISP_READER_SYMBOL || node->uninterned) return SV_LIT("");
    StrView package = str_view(&node->package);
    if (package.len && !sv_eq_cstr(package, "CL") && !sv_eq_cstr(package, "COMMON-LISP")) return SV_LIT("");
    return str_view(&node->name);
}

static bool keyword(const LispReaderNode *node) {
    return node->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&node->package), "KEYWORD");
}

static bool nil(const Collector *c, int node) { return sv_eq_cstr(cl_name(at(c->tree, node)), "NIL"); }

static Str lower(StrView name) {
    Str text = str_from(name);
    str_ascii_lower(&text);
    return text;
}

static Str cat(StrView left, StrView right) {
    Str result = str_from(left);
    str_append(&result, right);
    return result;
}

static Str setf_name(StrView name) {
    Str result = cat(SV_LIT("(SETF "), name);
    str_push(&result, ')');
    return result;
}

static void remember_form(Collector *c, int form, int binding) {
    bool added;
    int *slot = intmap_put(&c->result.forms, (uint64_t)form, &added);
    if (added) *slot = binding;
}

static LispGlobalDefinition *add_global(Collector *c, int node, int form, LispScopeNamespace ns,
                                        LispGlobalKind kind, Str origin, bool conditional) {
    LispGlobalDefinition def = {
        .node = node, .count = 1, .ns = ns, .kind = kind, .conditional = conditional, .origin = origin,
        .name = str_from(name_at(c, node)), .package = c->package, .range = at(c->tree, node)->range,
        .form_range = at(c->tree, form)->range,
    };
    if (symbol(c, node)) def.range.col = at(c->tree, node)->name_col;
    remember_form(c, form, (int)c->result.bindings.len);
    array_push(&c->result.bindings, def);
    return &array_last(&c->result.bindings);
}

static int find_function(const Collector *c, StrView name) {
    for (size_t i = 0; i < c->result.bindings.len; ++i) {
        const LispGlobalDefinition *def = &c->result.bindings.items[i];
        if (def->ns == LISP_SCOPE_FUNC && sv_eq(str_view(&def->name), name)) return (int)i;
    }
    return -1;
}

static Str source_text(const Collector *c, int node) {
    return lisp_lsp_source_text(c->lines, c->line_count, at(c->tree, node)->range);
}

static void set_shape(const Collector *c, LispGlobalDefinition *def, int node, bool check_keys) {
    def->has_shape = list(c, node) || nil(c, node);
    def->shape = lisp_lsp_lambda_node(c->tree, analysis_node_at, node);
    def->lambda_text = list(c, node) ? source_text(c, node) : str_from_cstr("()");
    def->check_keys = check_keys;
}

static StrView doc_at(const Collector *c, const LispReaderNode *form, size_t start, bool needs_following) {
    for (size_t i = start; i < form->kids.len; ++i) {
        const LispReaderNode *node = at(c->tree, kid(form, i));
        if (node->kind == LISP_READER_STRING)
            return !needs_following || i + 1 < form->kids.len ? str_view(&node->name) : SV_LIT("");
        if (node->kind != LISP_READER_LIST || !sv_eq_cstr(cl_name(at(c->tree, kid(node, 0))), "DECLARE")) break;
    }
    return SV_LIT("");
}

static bool expands_into_definition(const Collector *c, const LispReaderNode *form) {
    LispReaderIndices stack = {0};
    for (size_t i = 0; i < form->kids.len; ++i) array_push(&stack, kid(form, i));
    bool found = false;
    while (stack.len && !found) {
        const LispReaderNode *node = at(c->tree, array_pop(&stack));
        int head = kid(node, 0);
        if (node->kind == LISP_READER_LIST && symbol(c, head) && sv_starts_with(name_at(c, head), SV_LIT("DEF"))) {
            for (int parent = node->parent; parent >= 0; parent = at(c->tree, parent)->parent) {
                if (at(c->tree, parent)->kind == LISP_READER_BACKQUOTE) {
                    found = true;
                    break;
                }
            }
        }
        for (size_t i = 0; i < node->kids.len; ++i) array_push(&stack, kid(node, i));
    }
    array_free(&stack);
    return found;
}

static int setf_target(const Collector *c, int node) {
    const LispReaderNode *name = at(c->tree, node);
    return name->kind == LISP_READER_LIST && name->kids.len == 2 &&
           sv_eq_cstr(cl_name(at(c->tree, kid(name, 0))), "SETF") && symbol(c, kid(name, 1)) ? kid(name, 1) : -1;
}

static void collect_function(Collector *c, int form, const LispReaderNode *n, StrView op, bool conditional) {
    int name = kid(n, 1);
    if (symbol(c, name)) {
        bool macro = sv_eq_cstr(op, "DEFMACRO"), generic = sv_eq_cstr(op, "DEFGENERIC");
        LispGlobalKind kind = macro ? LISP_GLOBAL_MACRO : generic ? LISP_GLOBAL_GENERIC : LISP_GLOBAL_FUNCTION;
        LispGlobalDefinition *def = add_global(c, name, form, LISP_SCOPE_FUNC, kind, lower(op), conditional);
        set_shape(c, def, kid(n, 2), sv_eq_cstr(op, "DEFUN"));
        if (generic) {
            for (size_t i = 3; i < n->kids.len; ++i) {
                const LispReaderNode *opt = at(c->tree, kid(n, i));
                const LispReaderNode *head = at(c->tree, kid(opt, 0));
                const LispReaderNode *doc = at(c->tree, kid(opt, 1));
                if (opt->kind == LISP_READER_LIST && keyword(head) &&
                    sv_eq_cstr(str_view(&head->name), "DOCUMENTATION") && doc->kind == LISP_READER_STRING)
                    def->doc = str_view(&doc->name);
            }
        } else {
            def->doc = doc_at(c, n, 3, true);
        }
        if (macro && expands_into_definition(c, n)) c->result.dynamic = true;
    } else {
        int target = setf_target(c, name);
        if (target < 0) return;
        LispGlobalDefinition *def = add_global(c, target, form, LISP_SCOPE_FUNC, LISP_GLOBAL_SETF, lower(op), conditional);
        str_free(&def->name);
        def->name = setf_name(name_at(c, target));
        set_shape(c, def, kid(n, 2), false);
    }
}

static void collect_method(Collector *c, int form, const LispReaderNode *n, bool conditional) {
    int name = kid(n, 1);
    bool setter = !symbol(c, name);
    int target = setter ? setf_target(c, name) : name;
    if (target < 0) return;
    Str full = setter ? setf_name(name_at(c, target)) : str_from(name_at(c, target));
    size_t i = 2;
    while (i < n->kids.len && !list(c, kid(n, i)) && !nil(c, kid(n, i))) ++i;
    int ll = kid(n, i);
    int existing = find_function(c, str_view(&full));
    if (existing >= 0) {
        remember_form(c, form, existing);
        LispGlobalDefinition *saved = &c->result.bindings.items[existing];
        if (saved->kind == LISP_GLOBAL_GENERIC && !saved->lambda_text.len && saved->has_shape) {
            LispLspLambdaShape shape = lisp_lsp_lambda_node(c->tree, analysis_node_at, ll);
            if (shape.required != saved->shape.required) saved->has_shape = false;
            strlist_free(&shape.keys);
        }
        str_free(&full);
        return;
    }

    LispGlobalDefinition *def = add_global(c, target, form, LISP_SCOPE_FUNC, LISP_GLOBAL_GENERIC,
                                            str_from_cstr("defmethod"), conditional);
    str_free(&def->name);
    def->name = full;
    // Congruence fixes required arity, but methods can accept additional keywords.
    def->has_shape = list(c, ll);
    def->shape = lisp_lsp_lambda_node(c->tree, analysis_node_at, ll);
    if (def->shape.key || def->shape.optional > 0) {
        def->shape.allow_other_keys = true;
        def->shape.rest = def->shape.rest || def->shape.key;
    }
}

static void collect_accessors(Collector *c, int form, const LispReaderNode *n, bool conditional) {
    const LispReaderNode *slots = at(c->tree, kid(n, 3));
    if (slots->kind != LISP_READER_LIST) return;
    for (size_t i = 0; i < slots->kids.len; ++i) {
        const LispReaderNode *slot = at(c->tree, kid(slots, i));
        if (slot->kind != LISP_READER_LIST) continue;
        for (size_t j = 1; j + 1 < slot->kids.len; j += 2) {
            const LispReaderNode *key = at(c->tree, kid(slot, j));
            int value = kid(slot, j + 1);
            if (!keyword(key) || !symbol(c, value)) continue;
            StrView option = str_view(&key->name);
            bool writer = sv_eq_cstr(option, "WRITER");
            if (!writer && !sv_eq_cstr(option, "ACCESSOR") && !sv_eq_cstr(option, "READER")) continue;
            if (find_function(c, name_at(c, value)) >= 0) continue;
            LispGlobalDefinition *def = add_global(c, value, form, LISP_SCOPE_FUNC, LISP_GLOBAL_ACCESSOR,
                str_from_cstr(writer ? "slot writer" : "slot accessor"), conditional);
            def->has_shape = true;
            def->shape.required = writer ? 2 : 1;
            def->lambda_text = str_from_cstr(writer ? "(new-value object)" : "(object)");
        }
    }
}

typedef struct Constructor { StrView name; int lambda_node; } Constructor;

static void copy_slots(StrList *out, const StrList *slots) {
    for (size_t i = 0; i < slots->len; ++i) strlist_push(out, str_view(&slots->items[i]));
}

static LispGlobalDefinition *add_struct_function(Collector *c, int name, int form, StrView function,
                                                  const char *origin, bool conditional) {
    LispGlobalDefinition *def = add_global(c, name, form, LISP_SCOPE_FUNC, LISP_GLOBAL_STRUCT_FUNCTION,
                                           str_from_cstr(origin), conditional);
    str_set(&def->name, function);
    return def;
}

static void add_struct_reader(Collector *c, int name, int form, StrView function, const char *origin, bool conditional) {
    if (!function.len) return;
    LispGlobalDefinition *def = add_struct_function(c, name, form, function, origin, conditional);
    def->has_shape = true;
    def->shape.required = 1;
    def->lambda_text = str_from_cstr("(object)");
}

static void collect_struct(Collector *c, int form, const LispReaderNode *n, bool conditional) {
    int head = kid(n, 1);
    const LispReaderNode *options = at(c->tree, head);
    int name = options->kind == LISP_READER_LIST ? kid(options, 0) : head;
    if (!symbol(c, name)) return;
    StrView structure = name_at(c, name);
    add_global(c, name, form, LISP_SCOPE_TYPE, LISP_GLOBAL_TYPE, str_from_cstr("defstruct"), conditional);
    Str prefix = cat(structure, SV_LIT("-"));
    Str copier = cat(SV_LIT("COPY-"), structure), predicate = cat(structure, SV_LIT("-P"));
    Str default_name = {0};
    ARRAY(Constructor) constructors = {0};
    bool default_constructor = true, included_unknown = false;
    StrList slots = {0};

    if (options->kind == LISP_READER_LIST) {
        for (size_t i = 1; i < options->kids.len; ++i) {
            const LispReaderNode *opt = at(c->tree, kid(options, i));
            bool bare = keyword(opt);
            const LispReaderNode *option_name = bare ? opt : at(c->tree, kid(opt, 0));
            if ((!bare && opt->kind != LISP_READER_LIST) || !keyword(option_name)) continue;
            StrView option = str_view(&option_name->name);
            int arg = bare ? -1 : kid(opt, 1);
            if (sv_eq_cstr(option, "CONC-NAME")) {
                if (arg < 0 || nil(c, arg)) str_clear(&prefix);
                else if (symbol(c, arg)) str_set(&prefix, name_at(c, arg));
                else if (at(c->tree, arg)->kind == LISP_READER_STRING) {
                    str_set(&prefix, name_at(c, arg));
                    str_ascii_upper(&prefix);
                }
            } else if (sv_eq_cstr(option, "CONSTRUCTOR") && symbol(c, arg)) {
                default_constructor = false;
                if (!nil(c, arg)) {
                    Constructor entry = {name_at(c, arg), kid(opt, 2)};
                    array_push(&constructors, entry);
                }
            } else if (sv_eq_cstr(option, "COPIER") || sv_eq_cstr(option, "PREDICATE")) {
                Str *function = sv_eq_cstr(option, "COPIER") ? &copier : &predicate;
                str_set(function, symbol(c, arg) && !nil(c, arg) ? name_at(c, arg) : SV_LIT(""));
            } else if (sv_eq_cstr(option, "INCLUDE") && symbol(c, arg)) {
                const StrList *included = strmap_get(&c->struct_slots, name_at(c, arg));
                if (!included) included_unknown = true;
                else {
                    strlist_free(&slots);
                    copy_slots(&slots, included);
                }
            }
        }
    }
    for (size_t i = 2; i < n->kids.len; ++i) {
        int slot = kid(n, i);
        if (list(c, slot)) slot = kid(at(c->tree, slot), 0);
        if (symbol(c, slot)) strlist_push(&slots, name_at(c, slot));
    }
    StrList *remembered_slots = strmap_put(&c->struct_slots, structure, NULL);
    strlist_free(remembered_slots);
    *remembered_slots = slots;

    if (default_constructor) {
        default_name = cat(SV_LIT("MAKE-"), structure);
        Constructor entry = {str_view(&default_name), -1};
        array_push(&constructors, entry);
    }
    for (size_t i = 0; i < constructors.len; ++i) {
        Constructor constructor = constructors.items[i];
        LispGlobalDefinition *def = add_struct_function(c, name, form, constructor.name, "defstruct constructor",
                                                        conditional);
        if (constructor.lambda_node >= 0) {
            def->has_shape = list(c, constructor.lambda_node);
            def->shape = lisp_lsp_lambda_node(c->tree, analysis_node_at, constructor.lambda_node);
            def->lambda_text = source_text(c, constructor.lambda_node);
        } else {
            def->has_shape = def->shape.key = true;
            copy_slots(&def->shape.keys, &slots);
            def->shape.allow_other_keys = included_unknown;
            def->lambda_text = str_from_cstr("(&key");
            for (size_t j = 0; j < slots.len; ++j) {
                Str text = lower(str_view(&slots.items[j]));
                str_push(&def->lambda_text, ' ');
                str_append(&def->lambda_text, str_view(&text));
                str_free(&text);
            }
            str_push(&def->lambda_text, ')');
            def->check_keys = !included_unknown;
        }
    }
    add_struct_reader(c, name, form, str_view(&copier), "defstruct copier", conditional);
    add_struct_reader(c, name, form, str_view(&predicate), "defstruct predicate", conditional);
    for (size_t i = 0; i < slots.len; ++i) {
        Str reader = cat(str_view(&prefix), str_view(&slots.items[i]));
        add_struct_reader(c, name, form, str_view(&reader), "defstruct accessor", conditional);
        str_free(&reader);
    }
    array_free(&constructors);
    str_free(&prefix);
    str_free(&copier);
    str_free(&predicate);
    str_free(&default_name);
}

static bool unknown_definer(StrView name) {
    return sv_starts_with(name, SV_LIT("DEF")) || sv_find(name, SV_LIT("DEFINE"), 0) != SV_NPOS;
}

static size_t body_start(StrView op) {
    if (sv_eq_cstr(op, "PROGN") || sv_eq_cstr(op, "LOCALLY")) return 1;
    if (sv_eq_cstr(op, "EVAL-WHEN") || sv_eq_cstr(op, "LET") || sv_eq_cstr(op, "LET*") ||
        sv_eq_cstr(op, "FLET") || sv_eq_cstr(op, "LABELS") || sv_eq_cstr(op, "MACROLET") ||
        sv_eq_cstr(op, "SYMBOL-MACROLET")) return 2;
    return 0;
}

static void collect_specials(Collector *c, int form, const LispReaderNode *n, bool conditional) {
    for (size_t i = 1; i < n->kids.len; ++i) {
        const LispReaderNode *spec = at(c->tree, kid(n, i));
        if (spec->kind == LISP_READER_QUOTE && spec->kids.len) spec = at(c->tree, kid(spec, 0));
        if (spec->kind != LISP_READER_LIST || !sv_eq_cstr(cl_name(at(c->tree, kid(spec, 0))), "SPECIAL")) continue;
        for (size_t j = 1; j < spec->kids.len; ++j) {
            int node = kid(spec, j);
            if (symbol(c, node))
                add_global(c, node, form, LISP_SCOPE_VAR, LISP_GLOBAL_VARIABLE, str_from_cstr("declaim special"),
                           conditional);
        }
    }
}

static void collect_definitions(Collector *c, int form, bool conditional) {
    const LispReaderNode *n = at(c->tree, form);
    if (n->kind == LISP_READER_FEATURE) {
        if (n->kids.len < 2) return;
        LispFeatureState state = lisp_lsp_feature_state(c->tree, analysis_node_at, kid(n, 0),
                                                       sv_eq_cstr(str_view(&n->text), "#-"));
        if (state != LISP_FEATURE_DEAD) collect_definitions(c, kid(n, 1), conditional || state == LISP_FEATURE_OTHER);
        return;
    }
    if (n->kind != LISP_READER_LIST || !n->kids.len) return;
    const LispReaderNode *head = at(c->tree, kid(n, 0));
    StrView op = cl_name(head);
    if (!op.len) {
        StrView spelling = str_view(&head->name);
        if (head->kind == LISP_READER_SYMBOL && unknown_definer(spelling) && !lisp_lsp_find_cl(str_cstr(&head->name)))
            c->result.dynamic = true;
        return;
    }
    int name = kid(n, 1);
    size_t body = body_start(op);
    if (body) {
        for (size_t i = body; i < n->kids.len; ++i) collect_definitions(c, kid(n, i), conditional);
    } else if (sv_eq_cstr(op, "IN-PACKAGE")) {
        if (name >= 0) {
            c->package = name_at(c, name);
            strmap_put(&c->result.packages, c->package, NULL);
        }
    } else if (sv_eq_cstr(op, "DEFUN") || sv_eq_cstr(op, "DEFMACRO") || sv_eq_cstr(op, "DEFGENERIC")) {
        collect_function(c, form, n, op, conditional);
    } else if (sv_eq_cstr(op, "DEFMETHOD")) {
        collect_method(c, form, n, conditional);
    } else if (sv_eq_cstr(op, "DEFVAR") || sv_eq_cstr(op, "DEFPARAMETER") ||
               sv_eq_cstr(op, "DEFCONSTANT") || sv_eq_cstr(op, "DEFINE-SYMBOL-MACRO")) {
        if (!symbol(c, name)) return;
        bool macro = sv_eq_cstr(op, "DEFINE-SYMBOL-MACRO");
        LispGlobalKind kind = macro ? LISP_GLOBAL_SYMBOL_MACRO :
                              sv_eq_cstr(op, "DEFCONSTANT") ? LISP_GLOBAL_CONSTANT : LISP_GLOBAL_VARIABLE;
        LispGlobalDefinition *def = add_global(c, name, form, LISP_SCOPE_VAR, kind, lower(op), conditional);
        if (!macro) def->doc = doc_at(c, n, 3, false);
    } else if (sv_eq_cstr(op, "DECLAIM") || sv_eq_cstr(op, "PROCLAIM")) {
        collect_specials(c, form, n, conditional);
    } else if (sv_eq_cstr(op, "DEFCLASS") || sv_eq_cstr(op, "DEFINE-CONDITION") || sv_eq_cstr(op, "DEFTYPE")) {
        if (!symbol(c, name)) return;
        add_global(c, name, form, LISP_SCOPE_TYPE, LISP_GLOBAL_TYPE, lower(op), conditional);
        if (!sv_eq_cstr(op, "DEFTYPE")) collect_accessors(c, form, n, conditional);
    } else if (sv_eq_cstr(op, "DEFSTRUCT")) {
        collect_struct(c, form, n, conditional);
    } else if (sv_eq_cstr(op, "DEFINE-MODIFY-MACRO")) {
        if (!symbol(c, name)) return;
        LispGlobalDefinition *def = add_global(c, name, form, LISP_SCOPE_FUNC, LISP_GLOBAL_MACRO, lower(op), conditional);
        int ll = kid(n, 2);
        def->shape = lisp_lsp_lambda_node(c->tree, analysis_node_at, ll);
        ++def->shape.required;
        def->has_shape = list(c, ll);
        if (ll >= 0) {
            Str text = source_text(c, ll);
            if (text.len) def->lambda_text = cat(SV_LIT("(place "), sv_tail(str_view(&text), 1));
            str_free(&text);
        }
    } else if (sv_eq_cstr(op, "DEFSETF") || sv_eq_cstr(op, "DEFINE-SETF-EXPANDER")) {
        if (!symbol(c, name)) return;
        LispGlobalDefinition *def = add_global(c, name, form, LISP_SCOPE_FUNC, LISP_GLOBAL_SETF, lower(op), conditional);
        str_free(&def->name);
        def->name = setf_name(name_at(c, name));
    } else if (!sv_eq_cstr(op, "DEFINE-COMPILER-MACRO") && unknown_definer(op) &&
               !lisp_lsp_find_cl(str_cstr(&head->name)) && find_function(c, op) < 0) {
        c->result.dynamic = true;
    }
}

static void count_method_forms(const Collector *c, StrMap *methods) {
    for (size_t i = 0; i < intmap_len(&c->result.forms); ++i) {
        int form = (int)intmap_key_at(&c->result.forms, i);
        int binding = *(const int *)intmap_value_at(&c->result.forms, i);
        if (sv_eq_cstr(cl_name(at(c->tree, kid(at(c->tree, form), 0))), "DEFMETHOD")) {
            int *count = strmap_put(methods, str_view(&c->result.bindings.items[binding].name), NULL);
            ++*count;
        }
    }
}

static void collect_redefinitions(Collector *c, const LispReaderIndices *ids) {
    StrMap packages;
    strmap_init(&packages, sizeof(LispReaderIndices));
    for (size_t i = 0; i < ids->len; ++i) {
        int id = ids->items[i];
        const LispGlobalDefinition *def = &c->result.bindings.items[id];
        if (def->conditional || (def->kind != LISP_GLOBAL_FUNCTION && def->kind != LISP_GLOBAL_MACRO &&
            (def->kind != LISP_GLOBAL_GENERIC || !sv_eq_cstr(str_view(&def->origin), "defgeneric")))) continue;
        LispReaderIndices *same_package = strmap_put(&packages, def->package, NULL);
        array_push(same_package, id);
    }
    size_t *order = strmap_sorted_order(&packages);
    for (size_t i = 0; i < strmap_len(&packages); ++i) {
        LispReaderIndices *group = strmap_value_at(&packages, order[i]);
        for (size_t j = 1; j < group->len; ++j) {
            LispGlobalRedefinition diag = {group->items[0], group->items[j]};
            array_push(&c->result.redefinitions, diag);
        }
        array_free(group);
    }
    free(order);
    strmap_free(&packages);
}

static void count_definitions(Collector *c) {
    StrMap methods, groups[LISP_SCOPE_DATA + 1];
    strmap_init(&methods, sizeof(int));
    for (size_t ns = 0; ns < sizeof(groups) / sizeof(*groups); ++ns) strmap_init(&groups[ns], sizeof(LispReaderIndices));
    count_method_forms(c, &methods);
    for (size_t i = 0; i < c->result.bindings.len; ++i) {
        const LispGlobalDefinition *def = &c->result.bindings.items[i];
        LispReaderIndices *ids = strmap_put(&groups[def->ns], str_view(&def->name), NULL);
        array_push(ids, (int)i);
    }
    for (size_t ns = 0; ns < sizeof(groups) / sizeof(*groups); ++ns) {
        StrMap *group = &groups[ns];
        size_t *order = strmap_sorted_order(group);
        for (size_t i = 0; i < strmap_len(group); ++i) {
            LispReaderIndices *ids = strmap_value_at(group, order[i]);
            for (size_t j = 0; j < ids->len; ++j) {
                LispGlobalDefinition *def = &c->result.bindings.items[ids->items[j]];
                def->count = (int)ids->len;
                const int *methods_count = strmap_get(&methods, str_view(&def->name));
                if (def->kind == LISP_GLOBAL_FUNCTION && methods_count) def->count += *methods_count;
            }
            if (ns == LISP_SCOPE_FUNC) collect_redefinitions(c, ids);
            array_free(ids);
        }
        free(order);
        strmap_free(group);
    }
    strmap_free(&methods);
}

LispGlobalDefinitions lisp_lsp_collect_definitions(const LispReaderTree *tree, const StrView *lines, size_t count) {
    Collector c = {.tree = tree, .lines = lines, .line_count = count, .package = SV_LIT("")};
    intmap_init(&c.result.forms, sizeof(int));
    strmap_init(&c.result.packages, 1);
    strmap_init(&c.struct_slots, sizeof(StrList));
    for (size_t i = 0; i < tree->top.len; ++i) collect_definitions(&c, tree->top.items[i], false);
    if (!strmap_len(&c.result.packages)) {
        strmap_put(&c.result.packages, SV_LIT("CL-USER"), NULL);
        strmap_put(&c.result.packages, SV_LIT("COMMON-LISP-USER"), NULL);
    }
    count_definitions(&c);
    for (size_t i = 0; i < strmap_len(&c.struct_slots); ++i) strlist_free(strmap_value_at(&c.struct_slots, i));
    strmap_free(&c.struct_slots);
    return c.result;
}

void lisp_lsp_definitions_free(LispGlobalDefinitions *definitions) {
    for (size_t i = 0; i < definitions->bindings.len; ++i) {
        LispGlobalDefinition *def = &definitions->bindings.items[i];
        str_free(&def->name);
        str_free(&def->origin);
        str_free(&def->lambda_text);
        strlist_free(&def->shape.keys);
    }
    array_free(&definitions->bindings);
    array_free(&definitions->redefinitions);
    intmap_free(&definitions->forms);
    strmap_free(&definitions->packages);
}
