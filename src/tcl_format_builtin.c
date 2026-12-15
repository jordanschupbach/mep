#include "tcl_format_internal.h"

typedef struct Group {
    const char *name;
    const char *const *subcommands;
    size_t count;
    bool has_default;
} Group;

static const char *const leaves[] = {
    "append", "apply", "break", "catch", "cd", "clock", "close", "concat",
    "continue", "coroutine", "eof", "error", "eval", "exec", "exit", "expr",
    "fblocked", "fconfigure", "fcopy", "file", "fileevent", "flush", "for", "foreach",
    "format", "gets", "glob", "global", "history", "if", "incr", "info",
    "join", "lappend", "lassign", "lindex", "linsert", "list", "llength", "lrepeat",
    "lreplace", "lreverse", "lset", "lsort", "lmap", "load", "lrange", "lsearch",
    "open", "pid", "pkg::create", "pkg_mkIndex", "proc", "puts", "pwd", "read",
    "regexp", "regsub", "rename", "return", "safe", "scan", "seek", "set",
    "socket", "source", "split", "string", "subst", "switch", "tailcall", "tell",
    "throw", "time", "timerate", "tcl::tm::roots", "trace", "try", "unload", "unset",
    "update", "uplevel", "upvar", "variable", "vwait", "while", "yield", "yieldto",
    "zlib",
};

static const char *const after[] = {
    "cancel", "idle", "info",
};
static const char *const array[] = {
    "anymore", "donesearch", "exists", "get", "names", "nextelement", "set", "size",
    "startsearch", "statistics", "unset",
};
static const char *const binary[] = {
    "decode", "encode", "format", "scan",
};
static const char *const chan[] = {
    "blocked", "close", "configure", "copy", "create", "eof", "event", "flush",
    "gets", "names", "pending", "pipe", "pop", "postevent", "push", "puts",
    "read", "seek", "tell", "truncate",
};
static const char *const dict[] = {
    "append", "create", "exists", "filter", "for", "get", "incr", "info",
    "keys", "lappend", "map", "merge", "remove", "replace", "set", "size",
    "unset", "update", "values", "with",
};
static const char *const encoding[] = {
    "convertfrom", "convertto", "dirs", "names", "system",
};
static const char *const interp[] = {
    "eval",
};
static const char *const memory[] = {
    "active", "break_on_malloc", "info", "init", "objs", "onexit", "tag", "trace",
    "trace_on_at_malloc", "validate",
};
static const char *const namespace_subcommands[] = {
    "children", "code", "current", "delete", "eval", "exists", "export", "forget",
    "import", "inscope", "origin", "parent", "path", "qualifiers", "tail", "unknown",
    "upvar", "which", "ensemble",
};
static const char *const namespace_ensemble[] = {
    "create", "configure", "exists",
};
static const char *const package[] = {
    "forget", "ifneeded", "names", "present", "provide", "require", "unknown", "vcompare",
    "versions", "vsatisfies", "prefer",
};
static const char *const tcl_prefix[] = {
    "all", "longest", "match",
};
static const char *const tcl_tm_path[] = {
    "add", "remove", "list",
};

static const Group groups[] = {
    {"after", after, sizeof(after) / sizeof(after[0]), true},
    {"array", array, sizeof(array) / sizeof(array[0]), false},
    {"binary", binary, sizeof(binary) / sizeof(binary[0]), false},
    {"chan", chan, sizeof(chan) / sizeof(chan[0]), false},
    {"dict", dict, sizeof(dict) / sizeof(dict[0]), false},
    {"encoding", encoding, sizeof(encoding) / sizeof(encoding[0]), false},
    {"interp", interp, sizeof(interp) / sizeof(interp[0]), true},
    {"memory", memory, sizeof(memory) / sizeof(memory[0]), false},
    {"namespace", namespace_subcommands, sizeof(namespace_subcommands) / sizeof(namespace_subcommands[0]), false},
    {"namespace ensemble", namespace_ensemble, sizeof(namespace_ensemble) / sizeof(namespace_ensemble[0]), false},
    {"package", package, sizeof(package) / sizeof(package[0]), false},
    {"tcl::prefix", tcl_prefix, sizeof(tcl_prefix) / sizeof(tcl_prefix[0]), false},
    {"tcl::tm::path", tcl_tm_path, sizeof(tcl_tm_path) / sizeof(tcl_tm_path[0]), false},
};

static TclFormatBuiltin leaf(StrView name, bool top) {
    static const struct {
        const char *name;
        TclFormatBuiltin kind;
    } rules[] = {
        {"after", TCL_FMT_BUILTIN_AFTER},
        {"after idle", TCL_FMT_BUILTIN_EVAL},
        {"apply", TCL_FMT_BUILTIN_APPLY},
        {"catch", TCL_FMT_BUILTIN_CATCH},
        {"dict filter", TCL_FMT_BUILTIN_DICT_FILTER},
        {"dict for", TCL_FMT_BUILTIN_DICT_FOR},
        {"dict map", TCL_FMT_BUILTIN_DICT_FOR},
        {"dict update", TCL_FMT_BUILTIN_DICT_UPDATE},
        {"dict with", TCL_FMT_BUILTIN_DICT_WITH},
        {"eval", TCL_FMT_BUILTIN_EVAL},
        {"expr", TCL_FMT_BUILTIN_EXPR},
        {"for", TCL_FMT_BUILTIN_FOR},
        {"foreach", TCL_FMT_BUILTIN_FOREACH},
        {"if", TCL_FMT_BUILTIN_IF},
        {"interp eval", TCL_FMT_BUILTIN_NESTED_EVAL},
        {"namespace eval", TCL_FMT_BUILTIN_NESTED_EVAL},
        {"lmap", TCL_FMT_BUILTIN_LMAP},
        {"namespace code", TCL_FMT_BUILTIN_NS_CODE},
        {"namespace unknown", TCL_FMT_BUILTIN_NS_UNKNOWN},
        {"proc", TCL_FMT_BUILTIN_PROC},
        {"switch", TCL_FMT_BUILTIN_SWITCH},
        {"time", TCL_FMT_BUILTIN_TIME},
        {"timerate", TCL_FMT_BUILTIN_TIMERATE},
        {"try", TCL_FMT_BUILTIN_TRY},
        {"while", TCL_FMT_BUILTIN_WHILE},
        {"clock", TCL_FMT_BUILTIN_NONE},
        {"glob", TCL_FMT_BUILTIN_NONE},
        {"global", TCL_FMT_BUILTIN_NONE},
        {"history", TCL_FMT_BUILTIN_NONE},
        {"unset", TCL_FMT_BUILTIN_NONE},
        {"tcl::tm::roots", TCL_FMT_BUILTIN_NONE},
        {"return", TCL_FMT_BUILTIN_NONE},
        {"after cancel", TCL_FMT_BUILTIN_NONE},
        {"dict create", TCL_FMT_BUILTIN_NONE},
        {"dict merge", TCL_FMT_BUILTIN_NONE},
        {"namespace delete", TCL_FMT_BUILTIN_NONE},
        {"namespace export", TCL_FMT_BUILTIN_NONE},
        {"namespace forget", TCL_FMT_BUILTIN_NONE},
        {"namespace import", TCL_FMT_BUILTIN_NONE},
        {"namespace ensemble create", TCL_FMT_BUILTIN_NONE},
        {"package forget", TCL_FMT_BUILTIN_NONE},
        {"tcl::tm::path add", TCL_FMT_BUILTIN_NONE},
        {"tcl::tm::path remove", TCL_FMT_BUILTIN_NONE},
        {"fileevent", TCL_FMT_BUILTIN_INVALID},
        {"namespace inscope", TCL_FMT_BUILTIN_INVALID},
        {"package ifneeded", TCL_FMT_BUILTIN_INVALID},
    };
    if (top) {
        size_t i = 0;
        while (i < sizeof(leaves) / sizeof(leaves[0]) && !sv_eq_cstr(name, leaves[i])) ++i;
        if (i == sizeof(leaves) / sizeof(leaves[0])) return TCL_FMT_BUILTIN_NONE;
    }
    for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); ++i) {
        if (sv_eq_cstr(name, rules[i].name)) return rules[i].kind;
    }
    return TCL_FMT_BUILTIN_COUNT;
}

static TclFormatBuiltin lookup(StrView name, TclFormatNode *const *args, size_t count, size_t *prefix, bool top) {
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const Group *group = &groups[i];
        if (!sv_eq_cstr(name, group->name)) continue;
        const Str *subcommand = count ? tcl_format_node_contents(args[0]) : NULL;
        if (subcommand) {
            for (size_t j = 0; j < group->count; ++j) {
                if (!sv_eq_cstr(str_view(subcommand), group->subcommands[j])) continue;
                Str full = str_from(name);
                str_push(&full, ' ');
                str_append(&full, str_view(subcommand));
                ++*prefix;
                const TclFormatBuiltin kind = lookup(str_view(&full), args + 1, count - 1, prefix, false);
                str_free(&full);
                return kind;
            }
        }
        return group->has_default ? leaf(name, false) : TCL_FMT_BUILTIN_INVALID;
    }
    return leaf(name, top);
}

TclFormatBuiltin tcl_format_builtin(StrView name, TclFormatNode *const *args, size_t count, size_t *prefix) {
    *prefix = 0;
    return lookup(name, args, count, prefix, true);
}

bool tcl_format_builtin_arity(TclFormatBuiltin kind, size_t count) {
    switch (kind) {
    case TCL_FMT_BUILTIN_CATCH: return count >= 1 && count <= 3;
    case TCL_FMT_BUILTIN_TIME: return count >= 1 && count <= 2;
    case TCL_FMT_BUILTIN_DICT_FOR: return count == 3;
    case TCL_FMT_BUILTIN_DICT_UPDATE: return count >= 4 && count % 2 == 0;
    case TCL_FMT_BUILTIN_DICT_WITH:
    case TCL_FMT_BUILTIN_NESTED_EVAL: return count >= 2;
    case TCL_FMT_BUILTIN_FOR: return count == 4;
    case TCL_FMT_BUILTIN_LMAP: return count >= 3;
    case TCL_FMT_BUILTIN_NS_CODE: return count == 1;
    case TCL_FMT_BUILTIN_NS_UNKNOWN: return count <= 1;
    case TCL_FMT_BUILTIN_WHILE: return count == 2;
    default: return true;
    }
}

bool tcl_format_builtin_positional(TclFormatBuiltin kind) {
    switch (kind) {
    case TCL_FMT_BUILTIN_CATCH:
    case TCL_FMT_BUILTIN_DICT_FOR:
    case TCL_FMT_BUILTIN_DICT_UPDATE:
    case TCL_FMT_BUILTIN_DICT_WITH:
    case TCL_FMT_BUILTIN_FOR:
    case TCL_FMT_BUILTIN_FOREACH:
    case TCL_FMT_BUILTIN_LMAP:
    case TCL_FMT_BUILTIN_NS_CODE:
    case TCL_FMT_BUILTIN_NS_UNKNOWN:
    case TCL_FMT_BUILTIN_TIME:
    case TCL_FMT_BUILTIN_WHILE:
        return true;
    default:
        return false;
    }
}

TclFormatArgumentKind tcl_format_builtin_argument(TclFormatBuiltin kind, size_t index, size_t count) {
    switch (kind) {
    case TCL_FMT_BUILTIN_CATCH:
    case TCL_FMT_BUILTIN_NS_CODE:
    case TCL_FMT_BUILTIN_NS_UNKNOWN:
    case TCL_FMT_BUILTIN_TIME:
        return index == 0 ? TCL_FMT_ARGUMENT_SCRIPT : TCL_FMT_ARGUMENT_KEEP;
    case TCL_FMT_BUILTIN_DICT_FOR:
    case TCL_FMT_BUILTIN_DICT_UPDATE:
    case TCL_FMT_BUILTIN_DICT_WITH:
    case TCL_FMT_BUILTIN_FOREACH:
    case TCL_FMT_BUILTIN_LMAP:
        return index + 1 == count ? TCL_FMT_ARGUMENT_SCRIPT : TCL_FMT_ARGUMENT_KEEP;
    case TCL_FMT_BUILTIN_FOR:
        return index == 1 ? TCL_FMT_ARGUMENT_EXPRESSION : TCL_FMT_ARGUMENT_SCRIPT;
    case TCL_FMT_BUILTIN_WHILE:
        return index == 0 ? TCL_FMT_ARGUMENT_EXPRESSION : TCL_FMT_ARGUMENT_SCRIPT;
    default:
        return TCL_FMT_ARGUMENT_KEEP;
    }
}

bool tcl_format_builtin_time_argument(const TclFormatNode *argument) {
    const Str *contents = tcl_format_node_contents(argument);
    return !contents || tcl_format_python_int(str_view(contents));
}

void tcl_format_argument_count(TclFormatParserState *state, TclFormatNode *const *args, size_t count,
                               int depth_limit, TclFormatArgCount *result, TclFormatWordError *error) {
    *result = (TclFormatArgCount){0};
    for (size_t i = 0; i < count; ++i) {
        TclFormatNode *arg = args[i];
        if (arg->kind != TCL_FORMAT_ARG_EXPANSION) {
            ++result->count;
        } else if (!tcl_format_node_contents(arg)) {
            result->expansion = true;
        } else {
            TclFormatNode *list = tcl_format_list(state, arg, depth_limit, error);
            if (!list) return;
            result->count += list->kids.len;
        }
    }
}

static void eval_spaces(Str *script, int from, int to) {
    for (int column = from; column < to; ++column) str_push(script, ' ');
}

bool tcl_format_eval_text(TclFormatNode *const *args, size_t count, Str *script) {
    if (!count) return false;
    if (count > 1) {
        for (size_t i = 0; i < count; ++i) {
            if (args[i]->kind == TCL_FORMAT_QUOTED_WORD || args[i]->kind == TCL_FORMAT_BRACED_WORD) return false;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const TclFormatNode *arg = args[i];
        const Str *contents = tcl_format_node_contents(arg);
        if (!contents) return false;
        if (i) {
            const TclFormatPos end = args[i - 1]->end;
            if (end.line != arg->pos.line) {
                for (int line = end.line; line < arg->pos.line; ++line) {
                    str_push(script, '\\');
                    str_push(script, '\n');
                }
                eval_spaces(script, 1, arg->pos.col);
            } else {
                eval_spaces(script, end.col, arg->pos.col);
            }
        }
        str_append(script, str_view(contents));
    }
    return true;
}

typedef struct ControlArgs {
    TclFormatNode *const *args;
    size_t count, next;
    TclFormatRewriteArgFn rewrite;
    void *context;
    TclFormatChildren *out;
} ControlArgs;

static bool word_is(const TclFormatNode *node, const char *word) {
    const Str *text = tcl_format_node_contents(node);
    return text && sv_eq_cstr(str_view(text), word);
}

static bool tcl_format_switch_start(TclFormatNode *const *args, size_t count, size_t *start) {
    for (size_t i = 0; i < count; ++i) {
        if (word_is(args[i], "--")) {
            *start = i + 2;
            return true;
        }
    }
    size_t i = 0;
    while (i < count) {
        const TclFormatNode *arg = args[i];
        if (word_is(arg, "-exact") || word_is(arg, "-glob") || word_is(arg, "-regexp") ||
            word_is(arg, "-nocase")) {
            ++i;
        } else if (word_is(arg, "-matchvar") || word_is(arg, "-indexvar")) {
            i += 2;
        } else {
            *start = i + 1;
            return true;
        }
    }
    return false;
}

static bool tcl_format_timerate_body(TclFormatNode *const *args, size_t count, size_t *body) {
    for (size_t i = 0; i < count; ++i) {
        const TclFormatNode *arg = args[i];
        if (word_is(arg, "-direct") || word_is(arg, "-calibrate")) continue;
        if (word_is(arg, "-overhead")) {
            if (++i == count) return false;
            const Str *value = tcl_format_node_contents(args[i]);
            if (value && !tcl_format_python_float(str_view(value))) return false;
        } else {
            *body = i;
            return true;
        }
    }
    return false;
}

static bool tcl_format_timerate_counts(TclFormatNode *const *args, size_t count) {
    if (count > 2) return false;
    for (size_t i = 0; i < count; ++i) {
        const Str *value = tcl_format_node_contents(args[i]);
        if (!value || !tcl_format_python_int(str_view(value))) return false;
    }
    return true;
}

static bool take_arg(ControlArgs *args, TclFormatArgumentKind kind) {
    if (args->next == args->count) return false;
    TclFormatNode *node = args->args[args->next++];
    if (kind != TCL_FMT_ARGUMENT_KEEP) node = args->rewrite(args->context, node, kind);
    if (!node) return false;
    tcl_format_children_append(args->out, &node, 1);
    return true;
}

static bool take_keyword(ControlArgs *args, const char *keyword) {
    return args->next < args->count && word_is(args->args[args->next], keyword) &&
           take_arg(args, TCL_FMT_ARGUMENT_KEEP);
}

static bool rewrite_if(ControlArgs *args) {
    do {
        if (!take_arg(args, TCL_FMT_ARGUMENT_EXPRESSION)) return false;
        take_keyword(args, "then");
        if (!take_arg(args, TCL_FMT_ARGUMENT_SCRIPT)) return false;
    } while (take_keyword(args, "elseif"));
    if (args->next == args->count) return true;
    take_keyword(args, "else");
    return take_arg(args, TCL_FMT_ARGUMENT_SCRIPT) && args->next == args->count;
}

static bool valid_return_code(const TclFormatNode *node) {
    const Str *text = tcl_format_node_contents(node);
    if (!text) return true;
    const StrView value = str_view(text);
    return tcl_format_python_int(value) || sv_eq_cstr(value, "ok") || sv_eq_cstr(value, "error") ||
           sv_eq_cstr(value, "return") || sv_eq_cstr(value, "break") || sv_eq_cstr(value, "continue");
}

static bool rewrite_try(ControlArgs *args) {
    for (;;) {
        if (!take_arg(args, TCL_FMT_ARGUMENT_SCRIPT)) return false;
        if (args->next == args->count) return true;
        const TclFormatNode *clause = args->args[args->next];
        take_arg(args, TCL_FMT_ARGUMENT_KEEP);
        if (word_is(clause, "on")) {
            if (args->next == args->count || !valid_return_code(args->args[args->next])) return false;
        } else if (!word_is(clause, "trap")) {
            if (word_is(clause, "finally")) continue;
            return false;
        }
        if (!take_arg(args, TCL_FMT_ARGUMENT_KEEP) || !take_arg(args, TCL_FMT_ARGUMENT_KEEP)) return false;
    }
}

static bool rewrite_switch(TclFormatParserState *state, ControlArgs *args) {
    size_t start;
    if (!tcl_format_switch_start(args->args, args->count, &start)) return false;
    const size_t prefix = start < args->count ? start : args->count;
    tcl_format_children_append(args->out, args->args, prefix);
    if (start >= args->count) return true;
    const bool as_list = start == args->count - 1;
    TclFormatNode *list = NULL;
    TclFormatNode *const *pairs = args->args + start;
    size_t count = args->count - start;
    TclFormatChildren *out = args->out;
    if (as_list) {
        TclFormatNode *parsed = args->rewrite(args->context, pairs[0], TCL_FMT_ARGUMENT_LIST);
        if (!parsed) return false;
        list = tcl_format_node_new(&state->arena, TCL_FORMAT_LIST);
        list->pos = parsed->pos;
        list->end = parsed->end;
        pairs = parsed->kids.items;
        count = parsed->kids.len;
        out = &list->kids;
    }
    if (count % 2) return false;
    for (size_t i = 0; i < count; i += 2) {
        TclFormatNode *body = pairs[i + 1];
        if (!word_is(body, "-")) body = args->rewrite(args->context, body, TCL_FMT_ARGUMENT_SCRIPT);
        if (!body) return false;
        tcl_format_children_append(out, &pairs[i], 1);
        tcl_format_children_append(out, &body, 1);
    }
    if (as_list) tcl_format_children_append(args->out, &list, 1);
    return true;
}

static bool rewrite_timerate(ControlArgs *args) {
    size_t body;
    if (!tcl_format_timerate_body(args->args, args->count, &body)) return false;
    TclFormatNode *script = args->rewrite(args->context, args->args[body], TCL_FMT_ARGUMENT_SCRIPT);
    if (!script) return false;
    const size_t tail = args->count - body - 1;
    if (!tcl_format_timerate_counts(args->args + body + 1, tail)) return false;
    tcl_format_children_append(args->out, args->args, body);
    tcl_format_children_append(args->out, &script, 1);
    tcl_format_children_append(args->out, args->args + body + 1, tail);
    return true;
}

static TclFormatNode *copy_list(TclFormatParserState *state, const TclFormatNode *list) {
    TclFormatNode *copy = tcl_format_node_new(&state->arena, TCL_FORMAT_LIST);
    copy->pos = list->pos;
    copy->end = list->end;
    tcl_format_children_append(&copy->kids, list->kids.items, list->kids.len);
    return copy;
}

static bool rewrite_apply(TclFormatParserState *state, ControlArgs *args) {
    if (!args->count) return false;
    TclFormatNode *function = args->rewrite(args->context, args->args[0], TCL_FMT_ARGUMENT_LIST);
    if (!function || function->kids.len < 2 || function->kids.len > 3) return false;
    TclFormatNode *copy = copy_list(state, function);
    TclFormatNode *body = args->rewrite(args->context, function->kids.items[1], TCL_FMT_ARGUMENT_SCRIPT);
    if (!body) return false;
    copy->kids.items[1] = body;
    tcl_format_children_append(args->out, &copy, 1);
    tcl_format_children_append(args->out, args->args + 1, args->count - 1);
    return true;
}

static bool rewrite_proc(TclFormatParserState *state, ControlArgs *args) {
    if (args->count != 3) return false;
    TclFormatNode *list = args->rewrite(args->context, args->args[1], TCL_FMT_ARGUMENT_LIST);
    if (!list) return false;
    TclFormatNode *copy = copy_list(state, list);
    for (size_t i = 0; i < copy->kids.len; ++i) {
        TclFormatNode *arg = copy->kids.items[i];
        if (arg->kind == TCL_FORMAT_BARE_WORD) continue;
        TclFormatNode *spec = args->rewrite(args->context, arg, TCL_FMT_ARGUMENT_LIST);
        if (!spec || (spec->kids.len != 1 && spec->kids.len != 2)) return false;
        if (spec->kids.len == 2) copy->kids.items[i] = spec;
    }
    TclFormatNode *body = args->rewrite(args->context, args->args[2], TCL_FMT_ARGUMENT_SCRIPT);
    if (!body) return false;
    TclFormatNode *const rewritten[] = {args->args[0], copy, body};
    tcl_format_children_append(args->out, rewritten, sizeof(rewritten) / sizeof(rewritten[0]));
    return true;
}

static bool rewrite_dict_filter(ControlArgs *args) {
    if (args->count < 2) return false;
    if (word_is(args->args[1], "key") || word_is(args->args[1], "value")) {
        tcl_format_children_append(args->out, args->args, args->count);
        return true;
    }
    if (!word_is(args->args[1], "script") || args->count != 4) return false;
    TclFormatNode *list = args->rewrite(args->context, args->args[2], TCL_FMT_ARGUMENT_LIST);
    if (!list || list->kids.len != 2) return false;
    TclFormatNode *body = args->rewrite(args->context, args->args[3], TCL_FMT_ARGUMENT_SCRIPT);
    if (!body) return false;
    TclFormatNode *const rewritten[] = {args->args[0], args->args[1], list, body};
    tcl_format_children_append(args->out, rewritten, sizeof(rewritten) / sizeof(rewritten[0]));
    return true;
}

bool tcl_format_rewrite_control(TclFormatParserState *state, TclFormatBuiltin kind,
                                 TclFormatNode *const *args, size_t count, TclFormatRewriteArgFn rewrite,
                                 void *context, TclFormatChildren *out) {
    ControlArgs control = {args, count, 0, rewrite, context, out};
    switch (kind) {
    case TCL_FMT_BUILTIN_IF: return rewrite_if(&control);
    case TCL_FMT_BUILTIN_TRY: return rewrite_try(&control);
    case TCL_FMT_BUILTIN_SWITCH: return rewrite_switch(state, &control);
    case TCL_FMT_BUILTIN_TIMERATE: return rewrite_timerate(&control);
    case TCL_FMT_BUILTIN_APPLY: return rewrite_apply(state, &control);
    case TCL_FMT_BUILTIN_PROC: return rewrite_proc(state, &control);
    case TCL_FMT_BUILTIN_DICT_FILTER: return rewrite_dict_filter(&control);
    default: return false;
    }
}


static bool rewrite_eval(TclFormatParserState *state, ControlArgs *args, size_t prefix, bool optional) {
    const size_t preserved = prefix < args->count ? prefix : args->count;
    tcl_format_children_append(args->out, args->args, preserved);
    if (prefix >= args->count) return optional;
    Str source = STR_INIT;
    if (!tcl_format_eval_text(args->args + prefix, args->count - prefix, &source)) {
        str_free(&source);
        return false;
    }
    TclFormatNode *word = tcl_format_node_new(&state->arena, TCL_FORMAT_BARE_WORD);
    word->pos = args->args[prefix]->pos;
    word->end = args->args[args->count - 1]->end;
    word->value = source;
    TclFormatNode *body = args->rewrite(args->context, word, TCL_FMT_ARGUMENT_SCRIPT);
    if (!body) return false;
    tcl_format_children_append(args->out, &body, 1);
    return true;
}

static bool rewrite_expr(TclFormatParserState *state, ControlArgs *args) {
    if (!args->count) return false;
    if (args->count == 1 && tcl_format_node_contents(args->args[0]))
        return take_arg(args, TCL_FMT_ARGUMENT_EXPRESSION);
    Str source = STR_INIT;
    TclFormatPos last = args->args[0]->pos;
    for (size_t i = 0; i < args->count; ++i) {
        const TclFormatNode *word = args->args[i];
        if (word->kind != TCL_FORMAT_BARE_WORD) {
            str_free(&source);
            return false;
        }
        if (word->pos.line != last.line) {
            for (int line = last.line; line < word->pos.line; ++line) str_push(&source, '\n');
            eval_spaces(&source, 1, word->pos.col);
        } else {
            eval_spaces(&source, last.col, word->pos.col);
        }
        str_append(&source, str_view(&word->value));
        last = word->end;
    }
    TclFormatNode *word = tcl_format_node_new(&state->arena, TCL_FORMAT_BARE_WORD);
    word->pos = args->args[0]->pos;
    word->end = args->args[args->count - 1]->end;
    word->value = source;
    TclFormatNode *expr = args->rewrite(args->context, word, TCL_FMT_ARGUMENT_EXPRESSION);
    if (!expr) return false;
    tcl_format_children_append(args->out, &expr, 1);
    return true;
}

static bool rewrite_builtin(TclFormatParserState *state, TclFormatBuiltin kind, ControlArgs *args, int limit,
                            TclFormatWordError *error) {
    if (!tcl_format_builtin_arity(kind, args->count)) return false;
    if (kind == TCL_FMT_BUILTIN_COUNT || kind == TCL_FMT_BUILTIN_FOREACH) {
        TclFormatArgCount count;
        tcl_format_argument_count(state, args->args, args->count, limit, &count, error);
        if (error->status != TCL_FMT_EXPR_OK || kind == TCL_FMT_BUILTIN_COUNT) return false;
        if ((!count.expansion && count.count < 3) || (count.expansion && !args->count)) return false;
    }
    if (tcl_format_builtin_positional(kind)) {
        if (kind == TCL_FMT_BUILTIN_TIME && args->count == 2 && !tcl_format_builtin_time_argument(args->args[1]))
            return false;
        while (args->next < args->count) {
            if (!take_arg(args, tcl_format_builtin_argument(kind, args->next, args->count))) return false;
        }
        return true;
    }
    switch (kind) {
    case TCL_FMT_BUILTIN_AFTER: return rewrite_eval(state, args, 1, true);
    case TCL_FMT_BUILTIN_EVAL: return rewrite_eval(state, args, 0, false);
    case TCL_FMT_BUILTIN_NESTED_EVAL: return rewrite_eval(state, args, 1, false);
    case TCL_FMT_BUILTIN_EXPR: return rewrite_expr(state, args);
    default:
        return tcl_format_rewrite_control(state, kind, args->args, args->count, args->rewrite, args->context, args->out);
    }
}

bool tcl_format_rewrite_builtin(TclFormatParserState *state, StrView name, TclFormatChildren *args,
                                  int limit, TclFormatRewriteArgFn rewrite, void *context,
                                  TclFormatWordError *error) {
    size_t prefix;
    const TclFormatBuiltin kind = tcl_format_builtin(name, args->items, args->len, &prefix);
    if (kind == TCL_FMT_BUILTIN_NONE || kind == TCL_FMT_BUILTIN_INVALID) return true;
    TclFormatChildren rewritten = {0};
    tcl_format_children_append(&rewritten, args->items, prefix);
    TclFormatNode *const *tail = prefix ? args->items + prefix : args->items;
    ControlArgs control = {tail, args->len - prefix, 0, rewrite, context, &rewritten};
    if (rewrite_builtin(state, kind, &control, limit, error)) {
        array_free(args);
        *args = rewritten;
    } else {
        array_free(&rewritten);
    }
    return error->status == TCL_FMT_EXPR_OK;
}
