#include "python_format.h"

#include "base/mem.h"
#include "python_format_emit.h"
#include "python_format_text.h"
#include "python_format_verify.h"

static bool is_comment(const PythonFormatLine *line) {
    return line->tokens.len == 1 && line->tokens.items[0].kind == PY_FORMAT_COMMENT;
}

static bool is_decorator(const PythonFormatLine *line) {
    return line->tokens.len && line->tokens.items[0].kind == PY_FORMAT_OP &&
           sv_eq_cstr(line->tokens.items[0].text, "@");
}

static bool is_def_or_class(const PythonFormatLine *line) {
    if (!line->tokens.len || line->tokens.items[0].kind != PY_FORMAT_KEYWORD) return false;
    StrView keyword = line->tokens.items[0].text;
    if (sv_eq_cstr(keyword, "def") || sv_eq_cstr(keyword, "class")) return true;
    return sv_eq_cstr(keyword, "async") && line->tokens.len > 1 && sv_eq_cstr(line->tokens.items[1].text, "def");
}

// Comments do not affect lexical indentation. Use neighbouring statements
// for their block, consulting the original column only across a dedent.
static void assign_comment_indents(PythonFormatLines *lines, int width) {
    for (size_t i = 0; i < lines->len; ++i) {
        PythonFormatLine *line = &lines->items[i];
        if (!is_comment(line)) continue;
        bool have_prev = false, have_next = false;
        int prev = 0, next = 0;
        for (size_t j = i; j-- > 0;) {
            if (!is_comment(&lines->items[j])) {
                prev = lines->items[j].indent;
                have_prev = true;
                break;
            }
        }
        for (size_t j = i + 1; j < lines->len; ++j) {
            if (!is_comment(&lines->items[j])) {
                next = lines->items[j].indent;
                have_next = true;
                break;
            }
        }
        if (!have_next) {
            line->indent = prev;
        } else if (!have_prev || next >= prev) {
            line->indent = next;
        } else {
            int level = (line->comment_col + width / 2) / width;
            if (level > prev) level = prev;
            if (level < next) level = next;
            line->indent = level;
        }
    }
}

static PythonFormatProof proof_of(const PythonFormatLines *lines) {
    PythonFormatProof proof = {0};
    for (size_t i = 0; i < lines->len; ++i) {
        const PythonFormatTokens *tokens = &lines->items[i].tokens;
        python_format_proof_append(&proof, tokens->items, tokens->len);
    }
    return proof;
}

static PythonFormatEmission emit(const PythonFormatLine *line, PythonFormatOptions opts) {
    const size_t count = line->tokens.len;
    PythonFormatToken *tokens = xcalloc(count, sizeof(*tokens));
    PythonFormatLayout *layout = xcalloc(count, sizeof(*layout));
    Str *normalized = xcalloc(count, sizeof(*normalized));
    for (size_t i = 0; i < count; ++i) {
        tokens[i] = line->tokens.items[i];
        if (tokens[i].kind == PY_FORMAT_STRING && opts.normalize_strings) {
            normalized[i] = python_format_normalize_string(tokens[i].text);
        } else if (tokens[i].kind == PY_FORMAT_NUMBER && opts.normalize_numbers) {
            normalized[i] = python_format_normalize_number(tokens[i].text);
        } else if (tokens[i].kind == PY_FORMAT_COMMENT) {
            normalized[i] = python_format_normalize_comment(tokens[i].text);
        } else {
            continue;
        }
        tokens[i].text = str_view(&normalized[i]);
    }
    python_format_analyze(tokens, count, layout);
    PythonFormatEmission result = python_format_emit(tokens, layout, count, line->indent, opts.line_length,
                                                    opts.indent_width);
    for (size_t i = 0; i < count; ++i) str_free(&normalized[i]);
    free(normalized);
    free(layout);
    free(tokens);
    return result;
}

static void assign_definition_gaps(const PythonFormatLines *lines, bool *blank_before) {
    for (size_t i = 0; i < lines->len; ++i) {
        const PythonFormatLine *line = &lines->items[i];
        if (!is_def_or_class(line) && !is_decorator(line)) continue;
        size_t previous = i;
        bool follows_decorator = false;
        while (previous-- > 0) {
            if (is_comment(&lines->items[previous])) continue;
            follows_decorator = is_decorator(&lines->items[previous]);
            break;
        }
        if (follows_decorator) continue;
        // Keep a definition with its preceding comment block.
        size_t first = i;
        while (first > 0 && is_comment(&lines->items[first - 1]) &&
               lines->items[first - 1].indent == line->indent) --first;
        blank_before[first] = true;
    }
}

static Str render_file(const PythonFormatLines *lines, PythonFormatOptions opts) {
    bool *definition_gap = xcalloc(lines->len, sizeof(*definition_gap));
    assign_definition_gaps(lines, definition_gap);
    Str out = STR_INIT;
    ARRAY(int) def_depths = {0};
    bool prev_block_opener = false, prev_decorator = false;
    int prev_indent = 0;
    for (size_t i = 0; i < lines->len; ++i) {
        const PythonFormatLine *line = &lines->items[i];
        int cap = line->indent > 0 ? 1 : 2;
        int before = line->blank_before < cap ? line->blank_before : cap;
        if (!i || prev_decorator || (prev_block_opener && line->indent > prev_indent)) {
            before = 0;
        } else {
            while (def_depths.len && def_depths.items[def_depths.len - 1] >= line->indent) {
                int depth = def_depths.items[--def_depths.len];
                int gap = depth == 0 ? 2 : 1;
                if (before < gap) before = gap;
            }
            if (definition_gap[i] && before < cap) before = cap;
        }
        for (int j = 0; j < before; ++j) str_push(&out, '\n');
        if (is_comment(line)) {
            for (int n = 0; n < line->indent * opts.indent_width; ++n) str_push(&out, ' ');
            Str comment = python_format_normalize_comment(line->tokens.items[0].text);
            str_append(&out, str_view(&comment));
            str_free(&comment);
            str_push(&out, '\n');
            prev_block_opener = false;
        } else {
            PythonFormatEmission emission = emit(line, opts);
            for (size_t j = 0; j < emission.lines.len; ++j) {
                str_append(&out, str_view(&emission.lines.items[j]));
                str_push(&out, '\n');
            }
            strlist_free(&emission.lines);
            prev_block_opener = emission.opens_block;
            prev_decorator = is_decorator(line);
            if (is_def_or_class(line)) array_push(&def_depths, line->indent);
        }
        prev_indent = line->indent;
    }
    array_free(&def_depths);
    free(definition_gap);
    return out;
}

static StrView split_bom(StrView *source) {
    StrView bom = SV_LIT("\xef\xbb\xbf");
    if (!sv_starts_with(*source, bom)) return (StrView){0};
    *source = sv_tail(*source, bom.len);
    return bom;
}

static Str enclosed_error(const char *prefix, StrView reason) {
    Str message = str_from_cstr(prefix);
    str_append(&message, reason);
    str_push(&message, ')');
    return message;
}

static bool verify_text(PythonFormatResult *result, PythonFormatLines *before, StrView text,
                        PythonFormatOptions opts, bool indent_only) {
    PythonFormatLexResult after = python_format_lex(text);
    bool ok = false;
    if (after.error.len) {
        const char *prefix = indent_only ? "internal error: re-indented output does not tokenize (" :
                                          "internal error: formatted output does not tokenize (";
        result->error = enclosed_error(prefix, str_view(&after.error));
        goto done;
    }
    if (indent_only) {
        assign_comment_indents(&after.lines, opts.indent_width);
        if (after.lines.len != before->len) {
            result->error = str_from_cstr("internal error: re-indenting changed the statement structure");
            goto done;
        }
        for (size_t i = 0; i < before->len; ++i) {
            const PythonFormatLine *a = &after.lines.items[i], *b = &before->items[i];
            if (a->indent == b->indent && a->first_line == b->first_line) continue;
            result->error = str_from_cstr("internal error: re-indenting would change the nesting");
            result->error_line = b->first_line;
            goto done;
        }
    }

    PythonFormatProof original = proof_of(before), rewritten = proof_of(&after.lines);
    Str why = STR_INIT;
    ok = python_format_verify(&original, &rewritten, &why);
    if (!ok) {
        const char *prefix = indent_only ? "internal error: re-indenting would change this code (" :
                                          "internal error: formatting would change this code (";
        result->error = enclosed_error(prefix, str_view(&why));
    }
    str_free(&why);
    python_format_proof_free(&rewritten);
    python_format_proof_free(&original);

done:
    python_format_lex_free(&after);
    return ok;
}

static Str realign_text(StrView source, const PythonFormatLines *lines, int width) {
    PythonFormatIndent *indents = xcalloc(lines->len, sizeof(*indents));
    for (size_t i = 0; i < lines->len; ++i) {
        const PythonFormatLine *line = &lines->items[i];
        indents[i] = (PythonFormatIndent){line->first_line, line->indent};
    }
    Str out = python_format_reindent_text(source, indents, lines->len, width);
    free(indents);
    return out;
}

static PythonFormatResult run(StrView source, PythonFormatOptions opts, bool indent_only) {
    PythonFormatResult result = {0};
    if (opts.indent_width <= 0) opts.indent_width = 4;
    StrView bom = split_bom(&source);
    if (indent_only && python_format_has_lone_cr(source)) {
        result.error = str_from_cstr("carriage return that is not part of a CRLF line ending");
        return result;
    }
    PythonFormatLexResult lex = python_format_lex(source);
    if (lex.error.len) {
        result.error = lex.error;
        lex.error = (Str){0};
        result.error_line = lex.error_line;
        python_format_lex_free(&lex);
        return result;
    }
    if (!lex.lines.len) {
        result.ok = true;
        result.text = str_from(bom);
        if (indent_only) str_append(&result.text, source);
        python_format_lex_free(&lex);
        return result;
    }
    assign_comment_indents(&lex.lines, opts.indent_width);
    Str text = indent_only ? realign_text(source, &lex.lines, opts.indent_width) : render_file(&lex.lines, opts);
    if (!opts.verify || verify_text(&result, &lex.lines, str_view(&text), opts, indent_only)) {
        result.ok = true;
        result.text = str_from(bom);
        str_append(&result.text, str_view(&text));
    }
    str_free(&text);
    python_format_lex_free(&lex);
    return result;
}

PythonFormatOptions python_format_defaults(void) {
    return (PythonFormatOptions){88, 4, true, true, true};
}

PythonFormatResult python_format(StrView source, PythonFormatOptions opts) {
    return run(source, opts, false);
}

PythonFormatResult python_format_realign(StrView source, PythonFormatOptions opts) {
    return run(source, opts, true);
}

void python_format_result_free(PythonFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (PythonFormatResult){0};
}
