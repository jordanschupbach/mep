#include "tcl_format_internal.h"

#include <limits.h>

static void split_script(StrView text, StrList *lines) {
    size_t start = 0;
    for (;;) {
        const size_t newline = sv_find_char(text, '\n', start);
        const size_t end = newline == SV_NPOS ? text.len : newline;
        strlist_push(lines, sv_sub(text, start, end - start));
        if (newline == SV_NPOS) return;
        start = newline + 1;
    }
}

typedef struct ScriptLayout {
    StrList *output;
    long long last_line, gap_limit;
    bool have_last, swallowed;
} ScriptLayout;

static bool directive_space(char c) {
    return c == ' ' || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F);
}

static StrView directive_text(StrView text) {
    size_t start = 0, end = text.len;
    while (start < end && directive_space(text.ptr[start])) ++start;
    while (end > start && directive_space(text.ptr[end - 1])) --end;
    return sv_sub(text, start, end - start);
}

static void script_separator(ScriptLayout *layout, const TclFormatNode *node) {
    const long long line = node->pos.line;
    if (layout->have_last) {
        if (layout->last_line == line) {
            str_append_cstr(&array_last(layout->output), node->kind == TCL_FORMAT_COMMENT ? " ;" : "; ");
        } else {
            long long gap = line - layout->last_line;
            if (gap > layout->gap_limit) gap = layout->gap_limit;
            if (layout->swallowed && gap < 2) gap = 2;
            for (long long i = 0; i < gap; ++i) strlist_push_cstr(layout->output, "");
        }
    }
    layout->have_last = true;
    layout->last_line = node->end.line;
    layout->swallowed = false;
    if (node->kind == TCL_FORMAT_COMMENT) {
        long long text_end = line;
        for (size_t i = 0; i < node->value.len; ++i) {
            if (node->value.ptr[i] == '\n') ++text_end;
        }
        if (text_end < layout->last_line) {
            layout->last_line = text_end;
            layout->swallowed = true;
        }
    }
}

static void join_lines(StrList *output, const StrList *lines) {
    if (!lines->len) return;
    str_append(&array_last(output), str_view(&lines->items[0]));
    for (size_t i = 1; i < lines->len; ++i) strlist_push(output, str_view(&lines->items[i]));
}

static void literal_block(ScriptLayout *layout, const StrList *source, int start, size_t end, TclFormatPos position) {
    size_t first = start > 0 ? (size_t)start : 0;
    if (first > source->len) first = source->len;
    if (end > source->len) end = source->len;
    const TclFormatNode block = {
        .kind = TCL_FORMAT_LITERAL_BLOCK, .pos = {start < INT_MAX ? start + 1 : start, 1}, .end = position,
    };
    script_separator(layout, &block);
    if (first < end) {
        const StrList view = {source->items + first, end - first, 0};
        join_lines(layout->output, &view);
    }
}

typedef struct Printer {
    const TclFormatOptions *options;
    Str indent;
    StrList script;
} Printer;

static StrList render(const Printer *printer, const TclFormatNode *node);

static StrList script_contents(const Printer *printer, const TclFormatNode *script) {
    StrList output = STRLIST_INIT;
    strlist_push_cstr(&output, "");
    ScriptLayout layout = {.output = &output, .gap_limit = (long long)printer->options->max_blank_lines + 1};
    const StrList *source = &printer->script;
    int skip = 0;
    for (size_t i = 0; i < script->kids.len; ++i) {
        const TclFormatNode *child = script->kids.items[i];
        if (!skip) {
            script_separator(&layout, child);
            StrList lines = render(printer, child);
            join_lines(&output, &lines);
            strlist_free(&lines);
        }
        if (child->kind != TCL_FORMAT_COMMENT) continue;
        const StrView directive = directive_text(str_view(&child->value));
        if (sv_eq_cstr(directive, "tclfmt-disable") && !skip) {
            skip = child->pos.line;
        } else if (sv_eq_cstr(directive, "tclfmt-enable") && skip) {
            const int line = child->pos.line;
            literal_block(&layout, source, skip, line > 0 ? (size_t)line : 0, (TclFormatPos){line, 1});
            skip = 0;
        }
    }
    if (skip) literal_block(&layout, source, skip, source->len, script->end);
    return output;
}

static StrList single(StrView text) {
    StrList lines = STRLIST_INIT;
    strlist_push(&lines, text);
    return lines;
}

static void append_lines(const Printer *printer, StrList *out, const StrList *lines, size_t from, bool indent) {
    for (size_t i = from; i < lines->len; ++i) {
        const StrView text = str_view(&lines->items[i]);
        if (indent && text.len) {
            Str line = str_from(str_view(&printer->indent));
            str_append(&line, text);
            array_push(out, line);
        } else {
            strlist_push(out, text);
        }
    }
}

static StrList wrap_braces(const Printer *printer, StrList lines) {
    const bool spaces = printer->options->spaces_in_braces;
    if (!lines.len || (lines.len == 1 && !lines.items[0].len)) {
        strlist_free(&lines);
        return single(spaces ? SV_LIT("{ }") : SV_LIT("{}"));
    }
    str_insert(&lines.items[0], 0, spaces ? SV_LIT("{ ") : SV_LIT("{"));
    str_append(&array_last(&lines), spaces ? SV_LIT(" }") : SV_LIT("}"));
    return lines;
}

static StrList block(const Printer *printer, StrList lines) {
    StrList out = single(SV_LIT("{"));
    append_lines(printer, &out, &lines, 0, true);
    strlist_push_cstr(&out, "}");
    strlist_free(&lines);
    return out;
}

static StrList render_script(const Printer *printer, const TclFormatNode *node, bool indent) {
    StrList lines = script_contents(printer, node);
    if (node->pos.line == node->end.line) return wrap_braces(printer, lines);
    StrList out = single(SV_LIT("{"));
    size_t from = 0;
    if (node->kids.len && node->kids.items[0]->kind == TCL_FORMAT_COMMENT &&
        node->pos.line == node->kids.items[0]->pos.line) {
        str_push(&out.items[0], ' ');
        str_append(&out.items[0], str_view(&lines.items[0]));
        from = 1;
    }
    append_lines(printer, &out, &lines, from, indent);
    strlist_push_cstr(&out, "}");
    strlist_free(&lines);
    return out;
}

static void continuation(StrList *out) {
    str_push(&array_last(out), ' ');
    str_push(&array_last(out), '\\');
}

static StrList render_command(const Printer *printer, const TclFormatNode *node) {
    const TclFormatNode *routine = node->kids.items[0];
    const Str *name = tcl_format_node_contents(routine);
    const Str *arg = node->kids.len > 1 ? tcl_format_node_contents(node->kids.items[1]) : NULL;
    const bool namespace_eval = name && sv_eq_cstr(str_view(name), "namespace") && arg &&
                                sv_eq_cstr(str_view(arg), "eval");
    const bool indent = !namespace_eval || printer->options->indent_namespace_eval;
    StrList out = render(printer, routine);
    bool hanging = false;
    int last_line = routine->end.line;
    for (size_t i = 1; i < node->kids.len; ++i) {
        const TclFormatNode *child = node->kids.items[i];
        StrList lines = child->kind == TCL_FORMAT_SCRIPT ? render_script(printer, child, indent)
                                                         : render(printer, child);
        if (last_line == child->pos.line) {
            str_push(&array_last(&out), ' ');
        } else {
            continuation(&out);
            strlist_push(&out, str_view(&printer->indent));
            hanging = true;
        }
        str_append(&array_last(&out), str_view(&lines.items[0]));
        append_lines(printer, &out, &lines, 1, hanging);
        strlist_free(&lines);
        last_line = child->end.line;
    }
    return out;
}

static StrList render_command_sub(const Printer *printer, const TclFormatNode *node) {
    if (!node->kids.len) return single(SV_LIT("[]"));
    StrList lines = script_contents(printer, node);
    if (node->kids.len > 1 && lines.len > 1) {
        StrList out = single(SV_LIT("["));
        append_lines(printer, &out, &lines, 0, true);
        strlist_push_cstr(&out, "]");
        strlist_free(&lines);
        return out;
    }
    str_insert(&lines.items[0], 0, SV_LIT("["));
    str_push(&array_last(&lines), ']');
    return lines;
}

static void render_children(const Printer *printer, const TclFormatNode *node, StrList *out) {
    for (size_t i = 0; i < node->kids.len; ++i) {
        StrList lines = render(printer, node->kids.items[i]);
        join_lines(out, &lines);
        strlist_free(&lines);
    }
}

static StrList render_quoted(const Printer *printer, const TclFormatNode *node) {
    StrList out = single(SV_LIT("\""));
    const Str *literal = tcl_format_node_contents(node);
    if (literal) {
        str_append(&out.items[0], str_view(literal));
    } else {
        for (size_t i = 0; i < node->kids.len; ++i) {
            StrList lines = render(printer, node->kids.items[i]);
            for (size_t j = 0; j < lines.len; ++j) {
                if (j) str_push(&out.items[0], '\n');
                str_append(&out.items[0], str_view(&lines.items[j]));
            }
            strlist_free(&lines);
        }
    }
    str_push(&out.items[0], '"');
    return out;
}

static StrList render_variable(const Printer *printer, const TclFormatNode *node) {
    StrList out = single(SV_LIT("$"));
    if (node->braced) str_push(&out.items[0], '{');
    str_append(&out.items[0], str_view(&node->value));
    if (node->braced) str_push(&out.items[0], '}');
    if (node->kids.len || node->paren) {
        str_push(&out.items[0], '(');
        render_children(printer, node, &out);
        str_push(&array_last(&out), ')');
    }
    return out;
}

static StrList render_list(const Printer *printer, const TclFormatNode *node) {
    StrList out = single(SV_LIT(""));
    int last_line = 0;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const TclFormatNode *child = node->kids.items[i];
        if (i) {
            if (last_line == child->pos.line) {
                str_push(&array_last(&out), ' ');
            } else {
                const long long gap = (long long)child->pos.line - last_line;
                for (int k = 0; k < gap && k < 3; ++k) strlist_push_cstr(&out, "");
            }
        }
        StrList lines = render(printer, child);
        join_lines(&out, &lines);
        strlist_free(&lines);
        last_line = child->end.line;
    }
    return node->pos.line == node->end.line ? wrap_braces(printer, out) : block(printer, out);
}

static StrList render_expression(const Printer *printer, const TclFormatNode *node) {
    StrList out = single(SV_LIT(""));
    for (size_t i = 0; i < node->kids.len; ++i) {
        StrList lines = render(printer, node->kids.items[i]);
        str_append(&array_last(&out), str_view(&lines.items[0]));
        for (size_t j = 1; j < lines.len; ++j) {
            continuation(&out);
            const StrList line = {&lines.items[j], 1, 0};
            append_lines(printer, &out, &line, 0, true);
        }
        strlist_free(&lines);
    }
    if (node->kids.len && node->pos.col != node->kids.items[0]->pos.col) {
        str_insert(&out.items[0], 0, SV_LIT("\""));
        str_push(&array_last(&out), '"');
    }
    return out;
}

static StrList close_paren(const Printer *printer, StrList lines, bool separate) {
    StrList out = single(str_view(&lines.items[0]));
    append_lines(printer, &out, &lines, 1, true);
    if (separate) strlist_push_cstr(&out, ")");
    else str_push(&array_last(&out), ')');
    strlist_free(&lines);
    return out;
}

static StrList render_paren(const Printer *printer, const TclFormatNode *node) {
    const TclFormatNode *body = node->kids.items[0];
    StrList out = single(SV_LIT("("));
    StrList lines = render(printer, body);
    if (node->pos.line != body->pos.line) append_lines(printer, &out, &lines, 0, false);
    else join_lines(&out, &lines);
    strlist_free(&lines);
    return close_paren(printer, out, node->end.line != body->end.line);
}

static StrList render_operator(const Printer *printer, const TclFormatNode *node) {
    const TclFormatNode *last = node->kids.items[0];
    StrList out = render(printer, last);
    for (size_t i = 1; i < node->kids.len; ++i) {
        const TclFormatNode *child = node->kids.items[i];
        StrList lines = render(printer, child);
        if (last->end.line != child->pos.line) append_lines(printer, &out, &lines, 0, false);
        else {
            str_push(&array_last(&out), ' ');
            join_lines(&out, &lines);
        }
        strlist_free(&lines);
        last = child;
    }
    return out;
}

static StrList render_function(const Printer *printer, const TclFormatNode *node) {
    const TclFormatNode *last = node->kids.items[0];
    StrList name = render(printer, last);
    StrList out = single(str_view(&name.items[0]));
    strlist_free(&name);
    str_push(&out.items[0], '(');
    for (size_t i = 1; i < node->kids.len; ++i) {
        const TclFormatNode *child = node->kids.items[i];
        if (i > 1) str_push(&array_last(&out), ',');
        StrList lines = render(printer, child);
        if (last->end.line != child->pos.line) append_lines(printer, &out, &lines, 0, false);
        else {
            if (i > 1) str_push(&array_last(&out), ' ');
            join_lines(&out, &lines);
        }
        strlist_free(&lines);
        last = child;
    }
    return close_paren(printer, out, last->end.line != node->end.line);
}

static StrList render(const Printer *printer, const TclFormatNode *node) {
    switch (node->kind) {
    case TCL_FORMAT_SCRIPT: return render_script(printer, node, true);
    case TCL_FORMAT_COMMAND: return render_command(printer, node);
    case TCL_FORMAT_COMMAND_SUB: return render_command_sub(printer, node);
    case TCL_FORMAT_BARE_WORD: return single(str_view(&node->value));
    case TCL_FORMAT_QUOTED_WORD: return render_quoted(printer, node);
    case TCL_FORMAT_COMMENT:
    case TCL_FORMAT_BRACED_WORD: {
        const bool braced = node->kind == TCL_FORMAT_BRACED_WORD;
        StrList out = single(braced ? SV_LIT("{") : SV_LIT("#"));
        str_append(&out.items[0], str_view(&node->value));
        if (braced) str_push(&out.items[0], '}');
        return out;
    }
    case TCL_FORMAT_COMPOUND:
    case TCL_FORMAT_BRACED_EXPRESSION: {
        StrList out = single(SV_LIT(""));
        render_children(printer, node, &out);
        if (node->kind == TCL_FORMAT_COMPOUND) return out;
        return node->pos.line == node->end.line ? wrap_braces(printer, out) : block(printer, out);
    }
    case TCL_FORMAT_VAR_SUB: return render_variable(printer, node);
    case TCL_FORMAT_ARG_EXPANSION: {
        StrList out = render(printer, node->kids.items[0]);
        str_insert(&out.items[0], 0, SV_LIT("{*}"));
        return out;
    }
    case TCL_FORMAT_LIST: return render_list(printer, node);
    case TCL_FORMAT_EXPRESSION: return render_expression(printer, node);
    case TCL_FORMAT_PAREN_EXPRESSION: return render_paren(printer, node);
    case TCL_FORMAT_UNARY_OP: {
        StrList op = render(printer, node->kids.items[0]);
        StrList lines = render(printer, node->kids.items[1]);
        str_insert(&lines.items[0], 0, str_view(&op.items[0]));
        strlist_free(&op);
        return lines;
    }
    case TCL_FORMAT_BINARY_OP:
    case TCL_FORMAT_TERNARY_OP: return render_operator(printer, node);
    case TCL_FORMAT_FUNCTION: return render_function(printer, node);
    case TCL_FORMAT_LITERAL_BLOCK: {
        if (!node->block.len) return single(SV_LIT(""));
        StrList out = STRLIST_INIT;
        append_lines(printer, &out, &node->block, 0, false);
        return out;
    }
    }
    return single(SV_LIT(""));
}

void tcl_format_print(const TclFormatOptions *options, StrView source, const TclFormatNode *tree, Str *out) {
    Printer printer = {.options = options};
    if (options->tabs) str_push(&printer.indent, '\t');
    else {
        for (int i = 0; i < options->indent; ++i) str_push(&printer.indent, ' ');
    }
    split_script(source, &printer.script);
    StrList lines = script_contents(&printer, tree);
    for (size_t i = 0; i < lines.len; ++i) {
        str_append(out, str_view(&lines.items[i]));
        str_push(out, '\n');
    }
    strlist_free(&lines);
    strlist_free(&printer.script);
    str_free(&printer.indent);
}
