// Parse, print and verify the formatted Nix source.
#include "nix_format.h"

#include "nix_format_parse.h"
#include "nix_format_pretty.h"

enum { MAX_TREE_DEPTH = 1000 };

NixFmtOptions nixfmt_default_options(void) {
    return (NixFmtOptions){.width = 100, .indent = 2, .check = true};
}

void nixfmt_result_free(NixFmtResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (NixFmtResult){0};
}

static NixFmtWhole trim_leading_blank_lines(Arena *arena, NixFmtWhole whole) {
    NixFmtAnnHdr first = *nixfmt_first_expr_token(whole.e);
    size_t skip = 0;
    while (skip < first.pre.count && first.pre.items[skip].kind == NIX_FMT_EMPTY_LINE) ++skip;
    if (skip) {
        first.pre.items += skip;
        first.pre.count -= skip;
        whole.e = nixfmt_replace_first_token(arena, whole.e, first);
    }
    return whole;
}

static StrView verify(Arena *arena, const NixFmtWhole *before, StrView output, bool strict, Str *message) {
    const NixFmtParseResult after = nixfmt_read_file(arena, output, strict);
    if (after.error.len) {
        str_append(message, SV_LIT("formatter bug: the result does not parse ("));
        str_append(message, after.error);
        str_push(message, ')');
        return str_view(message);
    }
    if (nixfmt_syntax_max_depth(&after.file) > MAX_TREE_DEPTH)
        return SV_LIT("nested too deeply to format");
    if (!nixfmt_syntax_equal(before, &after.file))
        return SV_LIT("formatter bug: the result parses differently");
    if (!nixfmt_comment_words_equal(before, &after.file))
        return SV_LIT("formatter bug: a comment would change");
    return (StrView){0};
}

NixFmtResult nixfmt_format(StrView source, NixFmtOptions options) {
    Arena arena;
    arena_init(&arena);
    NixFmtResult result = {0};
    const NixFmtParseResult parsed = nixfmt_read_file(&arena, source, options.strict);
    StrView error = parsed.error;
    if (error.len) result.error_line = parsed.error_line;
    else if (nixfmt_syntax_max_depth(&parsed.file) > MAX_TREE_DEPTH)
        error = SV_LIT("nested too deeply to format");

    Str message = STR_INIT;
    if (!error.len) {
        // Blank lines at the start are dropped from the output. Remove them
        // before building the document so they cannot influence its layout.
        const NixFmtWhole whole = trim_leading_blank_lines(&arena, parsed.file);
        const NixLayoutDoc doc = nix_layout_fixup(&arena, nixfmt_pretty_file(&arena, &whole));
        if (options.dump_ir) {
            result.text = nix_layout_dump(doc);
        } else {
            const int width = options.width < 1 ? 1 : options.width;
            const int indent = options.indent < 0 ? 0 : options.indent;
            result.text = nix_layout_render(doc, width, indent);
            str_set(&result.text, nixfmt_strip_space(str_view(&result.text)));
            str_push(&result.text, '\n');
            if (options.check)
                error = verify(&arena, &parsed.file, str_view(&result.text), options.strict, &message);
        }
    }

    result.ok = error.len == 0;
    if (!result.ok) {
        str_set(&result.error, error);
        str_set(&result.text, source);
    }
    str_free(&message);
    arena_free(&arena);
    return result;
}
