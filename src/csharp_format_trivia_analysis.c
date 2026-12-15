#include "csharp_format_trivia_analysis.h"

#include "csharp_format_text.h"

bool cs_format_comment_trivia(CsSyntaxKind kind) {
    switch (kind) {
    case CS_SYNTAX_KIND_MultiLineCommentTrivia:
    case CS_SYNTAX_KIND_SingleLineCommentTrivia:
    case CS_SYNTAX_KIND_ShebangDirectiveTrivia:
    case CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia:
    case CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia:
        return true;
    default:
        return false;
    }
}

void cs_format_analyze_trivia(CsFormatTriviaAnalysis* state, CsSyntaxKind kind, const char16_t* text, size_t length) {
    switch (kind) {
    case CS_SYNTAX_KIND_WhitespaceTrivia: {
        int spaces = 0;
        for (size_t i = 0; i < length; ++i) {
            if (text[i] == u' ') {
                ++spaces;
            } else if (text[i] == u'\t') {
                state->has_tab_after_space |= state->space > 0;
                ++state->tab;
            } else {
                state->has_unknown_whitespace = true;
            }
        }
        state->space += spaces;
        break;
    }
    case CS_SYNTAX_KIND_EndOfLineTrivia:
        state->has_trailing_space |= state->space > 0 || state->tab > 0;
        ++state->line_breaks;
        state->has_tab_after_space = false;
        state->space = 0;
        state->tab = 0;
        break;
    case CS_SYNTAX_KIND_SkippedTokensTrivia:
        state->has_skipped_tokens = true;
        break;
    case CS_SYNTAX_KIND_DisabledTextTrivia:
    case CS_SYNTAX_KIND_PreprocessingMessageTrivia:
        state->has_skipped_or_disabled_text = true;
        break;
    case CS_SYNTAX_KIND_ConflictMarkerTrivia:
        state->has_conflict_marker = true;
        break;
    default:
        if (cs_format_comment_trivia(kind)) state->has_comments = true;
        else state->has_preprocessor = true;
        break;
    }
}

CsFormatWhitespacePlan cs_format_whitespace_plan(const CsFormatTriviaAnalysis* state, int tab_size, bool use_tabs) {
    if (state->has_comments || state->has_preprocessor || state->has_skipped_tokens ||
        state->has_skipped_or_disabled_text || state->has_conflict_marker) {
        return (CsFormatWhitespacePlan){.kind = CS_FORMAT_TRIVIA_COMPLEX};
    }
    bool unusual = state->has_trailing_space || state->has_unknown_whitespace;
    if (!unusual && state->line_breaks == 0 && state->tab == 0) {
        return (CsFormatWhitespacePlan){.kind = CS_FORMAT_TRIVIA_SPACES, .columns = state->space};
    }
    if (state->line_breaks == 0 && state->tab > 0) {
        return (CsFormatWhitespacePlan){.kind = CS_FORMAT_TRIVIA_EXPAND_TABS};
    }
    int indentation = state->tab * tab_size + state->space;
    if (state->has_unknown_whitespace && state->line_breaks == 0 && indentation == 0) indentation = 1;
    bool as_is = !unusual && (use_tabs ? !state->has_tab_after_space && state->space < tab_size : state->tab <= 0);
    return (CsFormatWhitespacePlan){.kind = CS_FORMAT_TRIVIA_INDENT, .columns = indentation, .as_is = as_is};
}

static bool contains_tab(CsFormatTriviaView view) {
    for (size_t i = 0; i < view.length; ++i) {
        if (view.text[i] == u'\t') return true;
    }
    return false;
}

static bool single_line_needs_format(const void* context, const CsFormatShapeOps* ops, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        CsFormatTriviaView view = ops->view(context, i);
        if (view.kind == CS_SYNTAX_KIND_WhitespaceTrivia && contains_tab(view)) return true;
        if (cs_format_comment_trivia(view.kind) || cs_fact_is_preprocessor_directive(view.kind)) return false;
    }
    return true;
}

bool cs_format_trivia_needs_format(const void* context, const CsFormatShapeOps* ops, size_t count,
                                  bool multiline, bool first_trivia_in_tree, int tab_size) {
    if (!multiline) return single_line_needs_format(context, ops, count);
    bool use_indent = first_trivia_in_tree;
    bool touched_noisy = false;
    bool has_trailing_space = false;
    int indentation = 0;

    for (size_t i = 0; i < count; ++i) {
        CsFormatTriviaView view = ops->view(context, i);
        if (view.kind == CS_SYNTAX_KIND_WhitespaceTrivia) {
            if (!use_indent || touched_noisy) {
                has_trailing_space = true;
            } else {
                if (contains_tab(view)) return true;
                indentation += cs_format_expand_tabs(view.text, tab_size, indentation, (int)view.length);
            }
            continue;
        }
        if (view.kind == CS_SYNTAX_KIND_EndOfLineTrivia) {
            if (has_trailing_space || (indentation > 0 && !touched_noisy)) return true;
        } else {
            touched_noisy = true;
            has_trailing_space = false;
            if (cs_format_comment_trivia(view.kind)) {
                if (use_indent && indentation != ops->base_indentation(context, view.trivia)) return true;
                if (view.kind == CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia &&
                    ops->doc_needs_indent(context, view.trivia, indentation)) return true;
            }
            if (view.kind == CS_SYNTAX_KIND_RegionDirectiveTrivia || view.kind == CS_SYNTAX_KIND_EndRegionDirectiveTrivia) {
                if (!use_indent || indentation != ops->base_indentation(context, view.trivia)) return true;
            } else if (cs_fact_is_preprocessor_directive(view.kind)) {
                if (!use_indent || indentation != 0) return true;
            } else if (view.kind != CS_SYNTAX_KIND_DisabledTextTrivia || !view.length ||
                       !cs_fact_is_new_line(view.text[view.length - 1])) {
                continue;
            }
        }
        use_indent = true;
        touched_noisy = false;
        has_trailing_space = false;
        indentation = 0;
    }
    return false;
}

void cs_format_measure_trivia(const char16_t* text, size_t length, const char16_t* previous, size_t previous_length,
                              int initial, int tab_size, int* lines, int* spaces) {
    *lines = cs_format_count_line_breaks(text, length);
    if (*lines > 0) {
        size_t line = cs_format_last_line(text, length);
        *spaces = cs_format_expand_tabs(text + line, tab_size, 0, (int)(length - line));
    } else {
        int column = cs_format_text_column(previous, previous_length, tab_size, initial);
        *spaces = cs_format_expand_tabs(text, tab_size, column, (int)length);
    }
}

bool cs_format_doc_exterior_aligned(const char16_t* text, size_t length, int tab_size, int indentation) {
    int prefix = length > 3 ? (int)(length - 3) : 0;
    return cs_format_expand_tabs(text, tab_size, 0, prefix) == indentation;
}

CsFormatLineDelta cs_format_apply_trivia_rule(CsFormatLineColumn before, CsFormatLineColumn after_first,
                                             CsFormatLineDelta existing, CsFormatTriviaRule rule,
                                             bool missing_at_boundary, int given_indentation, int right_position,
                                             int (*base_indentation)(const void*, int), const void* context) {
    if (missing_at_boundary) return existing;
    int adjusted = rule.lines - (after_first.column == 0 && after_first.line > 0);
    if (adjusted < 0) adjusted = 0;
    int lines = !rule.force_lines && existing.lines > adjusted ? existing.lines : adjusted;
    int spaces = 0;

    if (rule.lines > 0 || cs_format_apply_line_delta(after_first, existing).whitespace_only) {
        switch (rule.indent) {
        case CS_FORMAT_TRIVIA_ABSOLUTE:
            spaces = rule.indentation > 0 ? rule.indentation : 0;
            break;
        case CS_FORMAT_TRIVIA_DEFAULT:
            spaces = base_indentation(context, right_position);
            break;
        case CS_FORMAT_TRIVIA_GIVEN:
            spaces = given_indentation;
            break;
        case CS_FORMAT_TRIVIA_FOLLOW:
            spaces = before.column > 0 ? before.column : 0;
            break;
        case CS_FORMAT_TRIVIA_PRESERVE:
            spaces = existing.spaces;
            break;
        }
    } else {
        int minimum = rule.force_spaces ? 0 : existing.spaces;
        spaces = rule.spaces > minimum ? rule.spaces : minimum;
    }
    return (CsFormatLineDelta){lines, spaces, true, existing.force_update};
}

bool cs_format_trivia_overlay_lines(CsFormatTriviaRule* rule, const CsFormatLines* op, int existing_lines, bool same_line) {
    if (!op->valid) return existing_lines == 0;
    if (op->option == CS_FORMAT_PRESERVE_LINES && existing_lines != 0) {
        rule->lines = op->line;
        rule->force_lines = false;
        return false;
    }
    if (op->option == CS_FORMAT_FORCE_LINES || (op->option == CS_FORMAT_FORCE_LINES_IF_SINGLE && same_line)) {
        rule->lines = op->line;
        rule->force_lines = true;
        return false;
    }
    return true;
}

void cs_format_trivia_overlay_spaces(CsFormatTriviaRule* rule, const CsFormatSpaces* op) {
    if (op->valid && (op->option != CS_FORMAT_DEFAULT_SPACES_IF_SINGLE || op->space != 1)) {
        rule->spaces = op->space;
    }
}

void cs_format_emit_trivia_whitespace(int column, int lines, int spaces, bool use_tabs, int tab_size, void* context,
                                      void (*line)(void*), void (*indent)(void*, int, int)) {
    for (int i = 0; i < lines; ++i) line(context);
    if (spaces == 0) return;
    int tabs = 0;
    if (lines > 0 || column == 0) cs_format_indentation(spaces, use_tabs, tab_size, &tabs, &spaces);
    indent(context, tabs, spaces);
}

static CsFormatTriviaRule preserve_rule(CsFormatTriviaIndent indent, int lines, int spaces, int indentation) {
    return (CsFormatTriviaRule){.indent = indent, .lines = lines, .spaces = spaces, .indentation = indentation};
}

static bool region_is_active(int start, const CsFormatTriviaRuleOps* ops, const void* context) {
    CsFormatDirectiveTrivia previous;
    while (start != 0 && ops->find_directive_trivia(context, start - 1, &previous)) {
        if (previous.kind == CS_SYNTAX_KIND_DisabledTextTrivia) return false;
        if (previous.kind == CS_SYNTAX_KIND_EndIfDirectiveTrivia) break;
        if (previous.branching) return previous.branch_taken;
        start = previous.start;
    }
    return true;
}

static bool multiline_comment(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_MultiLineCommentTrivia || kind == CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia;
}

CsFormatTriviaRule cs_format_trivia_base_rule(CsSyntaxKind left, CsSyntaxKind right,
                                             bool file_boundary, bool has_left_token, int right_start,
                                             CsFormatLineDelta existing, bool implicit_line_break, int target_spaces,
                                             bool* succeeded, const CsFormatTriviaRuleOps* ops, const void* context) {
    const CsFormatTriviaRule preserve = preserve_rule(CS_FORMAT_TRIVIA_PRESERVE, 0, 0, 0);
    if (file_boundary) return preserve_rule(CS_FORMAT_TRIVIA_ABSOLUTE, 0, 0, 0);
    if (right == CS_SYNTAX_KIND_None) {
        if (multiline_comment(left)) {
            return preserve_rule(CS_FORMAT_TRIVIA_GIVEN, ops->has_newline_rule(context) ? 1 : 0, 0, 0);
        }
        if (existing.spaces != target_spaces) return preserve_rule(CS_FORMAT_TRIVIA_GIVEN, 0, target_spaces, 0);
        return preserve;
    }
    if (cs_fact_is_preprocessor_directive(right)) {
        if (right == CS_SYNTAX_KIND_BadDirectiveTrivia && existing.lines == 0 && !implicit_line_break) {
            *succeeded = false;
            return preserve;
        }
        int lines = left != CS_SYNTAX_KIND_None || has_left_token;
        if (right == CS_SYNTAX_KIND_RegionDirectiveTrivia || right == CS_SYNTAX_KIND_EndRegionDirectiveTrivia) {
            if (!region_is_active(right_start, ops, context)) return preserve;
            int indentation;
            if (right == CS_SYNTAX_KIND_EndRegionDirectiveTrivia && ops->region_indentation(context, &indentation)) {
                return preserve_rule(CS_FORMAT_TRIVIA_ABSOLUTE, lines, 0, indentation);
            }
            return preserve_rule(CS_FORMAT_TRIVIA_DEFAULT, lines, 0, 0);
        }
        return preserve_rule(CS_FORMAT_TRIVIA_ABSOLUTE, lines, 0, 0);
    }
    if (cs_format_comment_trivia(right)) {
        if (left != right || multiline_comment(right) || existing.lines > 1) {
            return preserve_rule(ops->has_newline_rule(context) ? CS_FORMAT_TRIVIA_DEFAULT : CS_FORMAT_TRIVIA_GIVEN,
                                 0, 0, 0);
        }
        if (existing.lines == 0) return preserve_rule(CS_FORMAT_TRIVIA_GIVEN, 0, 0, 0);
        return preserve_rule(CS_FORMAT_TRIVIA_FOLLOW, -1, 0, 0);
    }
    if (right == CS_SYNTAX_KIND_SkippedTokensTrivia) *succeeded = false;
    return preserve;
}

CsFormatLineColumn cs_format_rewrite_trivia(void* context, const CsFormatTriviaRewriteOps* ops, size_t count,
                                            CsFormatLineColumn initial, int tab_size) {
    const CsFormatLineDelta empty = {.whitespace_only = true};
    CsFormatLineColumn column = initial;
    CsFormatLineDelta existing = empty;
    const void* previous = NULL;
    bool implicit_break = false;

    for (size_t i = 0; i < count; ++i) {
        CsFormatTriviaView view = ops->view(context, i);
        if (view.kind == CS_SYNTAX_KIND_EndOfLineTrivia) {
            existing = cs_format_combine_line_delta(existing, (CsFormatLineDelta){1, 0, true, false});
            implicit_break = false;
        } else if (view.kind == CS_SYNTAX_KIND_WhitespaceTrivia) {
            int start = cs_format_apply_line_delta(column, existing).column;
            int spaces = cs_format_expand_tabs(view.text, tab_size, start, (int)view.length);
            existing = cs_format_combine_line_delta(existing, (CsFormatLineDelta){0, spaces, true, false});
        } else {
            column = ops->format_pair(context, column, previous, existing, view.trivia, implicit_break);
            implicit_break = implicit_break || ops->implicit_break(view.trivia);
            existing = empty;
            previous = view.trivia;
        }
    }
    return ops->format_pair(context, column, previous, existing, NULL, implicit_break);
}

CsFormatLineDelta cs_format_trivia_delta(const char16_t* text, size_t length, int initial_column, int tab_size) {
    const size_t line = cs_format_last_line(text, length);
    if (line) {
        return (CsFormatLineDelta){cs_format_count_line_breaks(text, length),
            cs_format_expand_tabs(text + line, tab_size, 0, (int)(length - line)), line == length, false};
    }
    // Roslyn's whitespace test only accepts an empty string here.
    return (CsFormatLineDelta){0, cs_format_expand_tabs(text, tab_size, initial_column, (int)length), length == 0, false};
}

bool cs_format_trivia_first_line_blank(const char16_t* text, size_t length) {
    size_t end = 0;
    while (end < length && !cs_fact_is_new_line(text[end])) ++end;
    if (end == length) return length == 0;
    for (size_t i = 0; i < end; ++i) {
        if (!cs_fact_is_whitespace(text[i])) return false;
    }
    return true;
}

int cs_format_trivia_indentation(const char16_t* text, size_t length, int initial_column, int tab_size, int spaces) {
    if (!length) return spaces;
    const size_t line = cs_format_last_line(text, length);
    const char16_t* last = text + line;
    const int initial = line ? 0 : initial_column;
    int index = cs_format_first_nonindent(last, length - line);
    if (index < 0) return spaces;
    int position = cs_format_expand_tabs(last, tab_size, initial, index);
    int token_position = cs_format_expand_tabs(last, tab_size, initial, (int)(length - line));
    return spaces - (token_position - position);
}

static void append_indentation(int indentation, const CsFormatCommentOptions* options,
                               CsFormatCommentSink append, void* output) {
    int tabs;
    int spaces;
    cs_format_indentation(indentation, options->use_tabs, options->tab_size, &tabs, &spaces);
    const char16_t tab_block[] = u"\t\t\t\t\t\t\t\t";
    const char16_t space_block[] = u"                ";
    while (tabs > 0) {
        int count = tabs < 8 ? tabs : 8;
        append(output, tab_block, (size_t)count);
        tabs -= count;
    }
    while (spaces > 0) {
        int count = spaces < 16 ? spaces : 16;
        append(output, space_block, (size_t)count);
        spaces -= count;
    }
}

void cs_format_reindent_comment(const char16_t* text, size_t length, int delta,
                                const CsFormatCommentOptions* options, CsFormatCommentSink append, void* output) {
    size_t start = 0;
    while (start < length) {
        size_t next = start;
        while (next < length && text[next] != u'\n') ++next;
        size_t end = next;
        while (end > start && text[end - 1] == u'\r') --end;
        if (start == 0) {
            size_t first = 0;
            while (first < end && text[first] == u'\r') ++first;
            if (first < end) append(output, text + first, end - first);
        } else {
            int prefix = cs_format_first_nonindent(text + start, end - start);
            if (prefix >= 0) {
                int indentation = cs_format_expand_tabs(text + start, options->tab_size, 0, prefix) + delta;
                append_indentation(indentation > 0 ? indentation : 0, options, append, output);
                size_t content = start + (size_t)prefix;
                append(output, text + content, end - content);
            }
        }
        if (next == length) break;
        if (options->new_line_length) append(output, options->new_line, options->new_line_length);
        start = next + 1;
    }
}

void cs_format_reindent_doc_exterior(const char16_t* text, size_t length, bool force, int indentation, int delta,
                                     const CsFormatCommentOptions* options, CsFormatCommentSink append, void* output) {
    int first = cs_format_first_nonindent(text, length);
    size_t prefix = first < 0 ? length : (size_t)first;
    if (!force) {
        indentation = cs_format_expand_tabs(text, options->tab_size, 0, (int)prefix) + delta;
        if (indentation < 0) indentation = 0;
    }
    append_indentation(indentation, options, append, output);
    if (prefix < length) append(output, text + prefix, length - prefix);
}

bool cs_format_doc_has_multiple_lines(const char16_t* text, size_t length) {
    while (length && cs_format_dotnet_whitespace(text[length - 1])) --length;
    return cs_format_has_line_break(text, length);
}

size_t cs_format_extra_line_position(bool first_line_blank, size_t count, const void* context,
                                     CsFormatTriviaView (*view)(const void*, size_t)) {
    if (first_line_blank) return 0;
    for (size_t i = count; i > 0; --i) {
        if (view(context, i - 1).kind == CS_SYNTAX_KIND_EndOfLineTrivia) return i;
    }
    for (size_t i = count; i > 0; --i) {
        CsFormatTriviaView trivia = view(context, i - 1);
        if (cs_format_has_line_break(trivia.text, trivia.length)) return i;
    }
    return 0;
}

void cs_format_rewrite_doc_exteriors(const char16_t* text, size_t length, int start,
                                     CsTextSpan doc_span, const CsTextSpan* exteriors, size_t count,
                                     bool force, int indentation, int delta, const CsFormatCommentOptions* options,
                                     CsFormatCommentSink append, void* output) {
    size_t position = 0;
    for (size_t i = 0; i < count; ++i) {
        CsTextSpan span = exteriors[i];
        if (span.end == doc_span.start || span.end == doc_span.end) continue;
        if (span.start < start || span.end < span.start) continue;
        size_t from = (size_t)(span.start - start);
        size_t to = (size_t)(span.end - start);
        if (from < position || to > length) continue;
        if (from > position) append(output, text + position, from - position);
        cs_format_reindent_doc_exterior(text + from, to - from, force, indentation, delta, options, append, output);
        position = to;
    }
    if (position < length) append(output, text + position, length - position);
}

CsFormatTriviaChange cs_format_whitespace_change(const CsFormatTriviaState* trivia, const CsFormatTriviaState* original,
                                                 int lines, int spaces, int original_lines) {
    if (original && original->line_breaks == original_lines && original->spaces == spaces) {
        return CS_FORMAT_TRIVIA_REUSE_ORIGINAL;
    }
    if (trivia->line_breaks == lines && trivia->spaces == spaces) return CS_FORMAT_TRIVIA_KEEP;
    return CS_FORMAT_TRIVIA_REPLACE;
}

CsFormatTriviaChange cs_format_complex_line_change(const CsFormatTriviaState* trivia, int lines) {
    if (trivia->line_breaks <= 0 || trivia->line_breaks < lines) return CS_FORMAT_TRIVIA_REPLACE;
    if (trivia->line_breaks == lines) return CS_FORMAT_TRIVIA_REINDENT;
    return CS_FORMAT_TRIVIA_KEEP;
}

bool cs_format_complex_reindent(const CsFormatTriviaState* trivia, int indentation) {
    return trivia->line_breaks > 0 && trivia->spaces != indentation;
}
