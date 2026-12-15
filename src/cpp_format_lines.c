#include "cpp_format_lines.h"

typedef struct BFrame {
    size_t open;
    int level_at_open;
    int close_level;
    bool is_switch, is_class, is_do, is_enum, case_active;
} BFrame;

typedef struct Builder {
    const CppFmtAnnotatedTokens *tokens;
    CppFmtLineOptions options;
    StrView source;
    CppFmtLines lines;
    ARRAY(BFrame) blocks;
    // Indents owed to brace-less bodies unwind at the end of the statement.
    ARRAY(int) body_stack;
    int level, expr;
    size_t start;
    int cur_level;
    bool pending_close;
} Builder;

static bool is_comment(const CppFmtAnnotatedToken *token) {
    return token->lex.kind == CPP_FMT_LINE_COMMENT || token->lex.kind == CPP_FMT_BLOCK_COMMENT;
}

static void begin(Builder *builder, size_t i, int level) {
    if (builder->start == SV_NPOS) {
        builder->start = i;
        builder->cur_level = level;
    }
}

static void end_line(Builder *builder, size_t i) {
    if (builder->start == SV_NPOS || i <= builder->start) return;
    CppFmtLine line = {
        .lo = builder->start, .hi = i, .level = builder->cur_level,
        .starts_block_close = builder->pending_close,
    };
    array_push(&builder->lines, line);
    builder->start = SV_NPOS;
    builder->pending_close = false;
}

static void unwind(Builder *builder) {
    if (builder->body_stack.len) {
        builder->level = builder->body_stack.items[0];
        builder->body_stack.len = 0;
    }
}

static size_t next_code(const CppFmtAnnotatedTokens *tokens, size_t i) {
    for (size_t j = i + 1; j < tokens->len; j++) {
        if (!is_comment(&tokens->items[j])) return j;
    }
    return SV_NPOS;
}

static int level_for(const Builder *builder, size_t i) {
    const CppFmtAnnotatedToken *tokens = builder->tokens->items;
    const CppFmtAnnotatedToken *tk = &tokens[i];
    if (builder->expr == 0 && builder->blocks.len) {
        const BFrame f = array_last(&builder->blocks);
        if (f.is_switch && tk->lex.kind == CPP_FMT_KEYWORD &&
            (sv_eq_cstr(tk->lex.text, "case") || sv_eq_cstr(tk->lex.text, "default"))) {
            if (!builder->options.indent_case_labels) return builder->level - 1;
            return f.case_active ? builder->level - 1 : builder->level;
        }
        if (f.is_class && tk->lex.kind == CPP_FMT_KEYWORD &&
            (sv_eq_cstr(tk->lex.text, "public") || sv_eq_cstr(tk->lex.text, "private") || sv_eq_cstr(tk->lex.text, "protected"))) {
            size_t nx = next_code(builder->tokens, i);
            if (nx != SV_NPOS && tokens[nx].style.ctx == CPP_FMT_COLON_LABEL) return builder->level - 1;
        }
    }
    if (tk->lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(tk->lex.text, "}") && tk->style.ctx == CPP_FMT_BRACE_BLOCK && builder->blocks.len &&
        array_last(&builder->blocks).open == tk->style.match) {
        return array_last(&builder->blocks).close_level;
    }
    return builder->level;
}

static void build_lines(Builder *builder) {
    const CppFmtAnnotatedToken *tokens = builder->tokens->items;
    const size_t n = builder->tokens->len;
    for (size_t i = 0; i < n; i++) {
        const CppFmtAnnotatedToken *tk = &tokens[i];

        // --- preprocessor directives, always alone on their line ----------
        if (tk->lex.pp_lead) {
            end_line(builder, i);
            size_t j = i;
            while (j + 1 < n && tokens[j + 1].lex.pp && !tokens[j + 1].lex.pp_lead) j++;
            CppFmtLine l = {0};
            l.lo = i;
            l.hi = j + 1;
            l.level = 0;
            l.pp = true;
            size_t from = tk->lex.off;
            size_t to = tokens[j].lex.off + tokens[j].lex.text.len;
            const StrView raw = sv_sub(builder->source, from, to - from);
            if (sv_find_char(raw, '\n', 0) != SV_NPOS) {
                l.verbatim = true;
                l.raw = raw;
            }
            array_push(&builder->lines, l);
            i = j;
            continue;
        }

        if (is_comment(tk)) {
            if (builder->start != SV_NPOS) {
                // A comment on a line of its own, at statement level, after
                // something that already looks finished -- the usual cause is
                // a macro invocation with no semicolon (`G_BEGIN_DECLS`) --
                // is not part of that statement. Inside brackets, or after an
                // operator, it is, and stays.
                size_t pv = i > 0 ? i - 1 : SV_NPOS;
                while (pv != SV_NPOS && pv > builder->start && is_comment(&tokens[pv])) pv--;
                bool finished = pv != SV_NPOS && pv >= builder->start &&
                                (tokens[pv].lex.kind == CPP_FMT_IDENT || sv_eq_cstr(tokens[pv].lex.text, ")") ||
                                 sv_eq_cstr(tokens[pv].lex.text, "]"));
                if (builder->expr == 0 && tk->lex.newlines_before > 0 && finished) {
                    end_line(builder, i);
                } else {
                    continue;  // interior or trailing: part of the line
                }
            }
            if (tk->lex.newlines_before == 0 && builder->lines.len && array_last(&builder->lines).hi == i &&
                !array_last(&builder->lines).pp) {
                array_last(&builder->lines).hi = i + 1;  // trailing comment on the line just closed
                continue;
            }
            size_t nx = next_code(builder->tokens, i);
            bool alone = tk->lex.kind == CPP_FMT_LINE_COMMENT || nx == SV_NPOS ||
                         tokens[nx].lex.line > tk->lex.end_line;
            // A comment lines up with the code that follows it -- except a
            // comment just before a `}`, which belongs to the block it is
            // sitting at the end of rather than to the brace.
            int lvl = builder->level;
            if (nx != SV_NPOS && !(tokens[nx].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(tokens[nx].lex.text, "}") &&
                                 tokens[nx].style.ctx == CPP_FMT_BRACE_BLOCK)) {
                lvl = level_for(builder, nx);
            }
            begin(builder, i, lvl);
            if (alone) end_line(builder, i + 1);
            continue;
        }

        if (tk->lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(tk->lex.text, "}") && tk->style.ctx == CPP_FMT_BRACE_BLOCK &&
            builder->blocks.len && array_last(&builder->blocks).open == tk->style.match) {
            end_line(builder, i);
            BFrame f = array_last(&builder->blocks);
            builder->blocks.len--;
            builder->level = f.level_at_open;
            begin(builder, i, f.close_level);
            builder->pending_close = true;
            size_t nx = next_code(builder->tokens, i);
            bool join = false;
            if (nx != SV_NPOS) {
                const CppFmtAnnotatedToken *x = &tokens[nx];
                const StrView s = x->lex.text;
                if (x->lex.kind == CPP_FMT_PUNCT &&
                    (sv_eq_cstr(s, ";") || sv_eq_cstr(s, ",") || sv_eq_cstr(s, ")") || sv_eq_cstr(s, "]") || sv_eq_cstr(s, "(") || sv_eq_cstr(s, ".") ||
                     sv_eq_cstr(s, "->"))) {
                    join = true;
                } else if (x->lex.kind == CPP_FMT_KEYWORD && (sv_eq_cstr(s, "else") || sv_eq_cstr(s, "catch"))) {
                    join = true;
                } else if (x->lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(s, "while") && f.is_do) {
                    join = true;
                } else if (f.is_class &&
                           (x->lex.kind == CPP_FMT_IDENT || sv_eq_cstr(s, "*") || sv_eq_cstr(s, "&") || sv_eq_cstr(s, "::") ||
                            sv_eq_cstr(s, "["))) {
                    join = true;
                }
            }
            if (!join) {
                end_line(builder, i + 1);
                unwind(builder);
            }
            continue;
        }

        if (tk->lex.kind == CPP_FMT_KEYWORD && (sv_eq_cstr(tk->lex.text, "else") || sv_eq_cstr(tk->lex.text, "do")) &&
            builder->start == SV_NPOS) {
            size_t nx = next_code(builder->tokens, i);
            bool braced = nx != SV_NPOS && sv_eq_cstr(tokens[nx].lex.text, "{") && tokens[nx].style.ctx == CPP_FMT_BRACE_BLOCK;
            bool else_if = sv_eq_cstr(tk->lex.text, "else") && nx != SV_NPOS && tokens[nx].lex.kind == CPP_FMT_KEYWORD &&
                           sv_eq_cstr(tokens[nx].lex.text, "if");
            if (!braced && !else_if && nx != SV_NPOS) {
                begin(builder, i, level_for(builder, i));
                end_line(builder, i + 1);
                array_push(&builder->body_stack, builder->level);
                builder->level++;
                continue;
            }
        }

        int lvl = level_for(builder, i);
        bool is_case = builder->expr == 0 && builder->blocks.len && array_last(&builder->blocks).is_switch &&
                       tk->lex.kind == CPP_FMT_KEYWORD &&
                       (sv_eq_cstr(tk->lex.text, "case") || sv_eq_cstr(tk->lex.text, "default")) && builder->start == SV_NPOS;
        begin(builder, i, lvl);
        if (is_case && builder->options.indent_case_labels && !array_last(&builder->blocks).case_active) {
            array_last(&builder->blocks).case_active = true;
            builder->level++;
        } else if (is_case) {
            array_last(&builder->blocks).case_active = true;
        }

        if (tk->lex.kind == CPP_FMT_PUNCT) {
            const StrView s = tk->lex.text;
            if (sv_eq_cstr(s, "{") && tk->style.ctx == CPP_FMT_BRACE_BLOCK) {
                end_line(builder, i + 1);
                array_last(&builder->lines).opens_block = true;
                BFrame nf = {0};
                nf.open = i;
                nf.level_at_open = builder->level;
                // Contents are one level in from the line the `{` sits on,
                // not from builder->level: a `case 1: {` label has already taken its
                // own step in, and indenting again from there doubles it.
                nf.close_level = array_last(&builder->lines).level;
                nf.is_switch = tk->style.brace_head == 1;
                nf.is_class = tk->style.brace_head == 2 || tk->style.brace_head == 5;
                nf.is_do = tk->style.brace_head == 4;
                nf.is_enum = tk->style.brace_head == 5;
                bool no_indent = tk->style.brace_head == 3 && !builder->options.indent_namespaces;
                array_push(&builder->blocks, nf);
                builder->level = nf.close_level + (no_indent ? 0 : 1);
                continue;
            }
            if (sv_eq_cstr(s, "(") || sv_eq_cstr(s, "[") || (sv_eq_cstr(s, "{") && tk->style.ctx == CPP_FMT_BRACE_INIT) || tk->style.tmpl_open) {
                builder->expr++;
                continue;
            }
            if (sv_eq_cstr(s, ")") || sv_eq_cstr(s, "]") || (sv_eq_cstr(s, "}") && tk->style.ctx == CPP_FMT_BRACE_INIT) || tk->style.tmpl_close) {
                if (builder->expr > 0) builder->expr -= tk->style.tmpl_close && sv_eq_cstr(s, ">>") ? 2 : 1;
                if (builder->expr < 0) builder->expr = 0;
                if (builder->expr == 0 && tk->style.tmpl_close && tk->style.match != SV_NPOS) {
                    size_t kw = tk->style.match > 0 ? tk->style.match - 1 : SV_NPOS;
                    while (kw != SV_NPOS && is_comment(&tokens[kw])) kw = kw > 0 ? kw - 1 : SV_NPOS;
                    if (kw != SV_NPOS && tokens[kw].lex.kind == CPP_FMT_KEYWORD &&
                        sv_eq_cstr(tokens[kw].lex.text, "template")) {
                        // `template <...>` is its own line, at the same indent
                        // as the declaration it introduces. The join pass puts
                        // it back when that is how it was written and it fits.
                        end_line(builder, i + 1);
                    }
                    continue;
                }
                if (builder->expr == 0 && sv_eq_cstr(s, ")") &&
                    (tk->style.ctx == CPP_FMT_PAREN_CONTROL || tk->style.ctx == CPP_FMT_PAREN_CATCH)) {
                    // `if (...)`/`for (...)`/`while (...)` whose body is not a
                    // block: the body is its own line, one level in. The join
                    // pass puts it back on this line when that is how it was
                    // written and it fits. A `;` right here is either a
                    // do-while's tail or an empty body, and neither wants a
                    // line to itself.
                    size_t nx = next_code(builder->tokens, i);
                    if (nx != SV_NPOS && !sv_eq_cstr(tokens[nx].lex.text, ";") &&
                        !(sv_eq_cstr(tokens[nx].lex.text, "{") && tokens[nx].style.ctx == CPP_FMT_BRACE_BLOCK)) {
                        end_line(builder, i + 1);
                        array_push(&builder->body_stack, builder->level);
                        builder->level++;
                    }
                }
                continue;
            }
            if (builder->expr == 0 && sv_eq_cstr(s, ";")) {
                end_line(builder, i + 1);
                unwind(builder);
                continue;
            }
            // In an enum body the commas are what separate the declarations,
            // the way `;` does everywhere else. Without this the whole body
            // is one unwrapped line and the splitter bin-packs the
            // enumerators together, which is not what an enum looks like.
            if (builder->expr == 0 && sv_eq_cstr(s, ",") && builder->blocks.len && array_last(&builder->blocks).is_enum) {
                size_t nx = next_code(builder->tokens, i);
                size_t end = i + 1;
                while (end < n && tokens[end].lex.kind == CPP_FMT_LINE_COMMENT &&
                       tokens[end].lex.newlines_before == 0) {
                    end++;
                }
                if (nx != SV_NPOS) {
                    end_line(builder, end);
                    i = end - 1;
                }
                continue;
            }
            if (builder->expr == 0 && sv_eq_cstr(s, ":") && tk->style.ctx == CPP_FMT_COLON_LABEL) {
                size_t nx = next_code(builder->tokens, i);
                // `case 1: {` keeps the brace where it was written rather
                // than stranding it on a line of its own.
                if (!(nx != SV_NPOS && sv_eq_cstr(tokens[nx].lex.text, "{") && tokens[nx].style.ctx == CPP_FMT_BRACE_BLOCK &&
                      tokens[nx].lex.line == tk->lex.line)) {
                    end_line(builder, i + 1);
                }
                continue;
            }
        }
    }
    end_line(builder, n);

    // Blank lines: at most max_empty_lines between statements, none at the
    // start of a block, before a closing brace, or at the top of the file.
    for (size_t k = 0; k < builder->lines.len; k++) {
        CppFmtLine *l = &builder->lines.items[k];
        int nl = tokens[l->lo].lex.newlines_before - 1;
        if (nl > builder->options.max_empty_lines) nl = builder->options.max_empty_lines;
        if (nl < 0) nl = 0;
        if (k == 0) nl = 0;
        l->blanks = nl;
    }
}


CppFmtLines cpp_fmt_build_lines(const CppFmtAnnotatedTokens *tokens, StrView source, CppFmtLineOptions options) {
    Builder builder = {.tokens = tokens, .options = options, .source = source, .start = SV_NPOS};
    build_lines(&builder);
    array_free(&builder.blocks);
    array_free(&builder.body_stack);
    return builder.lines;
}
