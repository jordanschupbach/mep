#include "rust_format_macro_core.h"

#include "rust_lex_text.h"

uint8_t rust_format_macro_delimiter(size_t paren, size_t bracket, size_t brace) {
    if (paren < bracket && paren < brace) return RUST_MACRO_PAREN;
    if (bracket < brace) return RUST_MACRO_BRACKET;
    return RUST_MACRO_BRACE;
}

bool rust_format_macro_force_brackets(StrView name) { return sv_eq_cstr(name, "vec!"); }

bool rust_format_macro_fallback_block(StrView source) {
    if (!source.len) return false;
    StrView last = rust_format_last_content_line(source);
    last = rust_format_trim_end(rust_format_trim_start(last));
    for (size_t i = 0; i < last.len; ++i) {
        char c = last.ptr[i];
        if (c != '}' && c != ')' && c != ']') return false;
    }
    return true;
}

void rust_format_macro_verbatim(Str* out, StrView source, bool item) {
    str_append(out, source);
    if (item) str_push(out, ';');
}

bool rust_format_macro_empty(Str* out, StrView name, uint8_t delimiter, bool item) {
    const char* empty;
    switch (delimiter) {
    case RUST_MACRO_PAREN: empty = "()"; break;
    case RUST_MACRO_BRACKET: empty = "[]"; break;
    case RUST_MACRO_BRACE: empty = " {}"; break;
    default: return false;
    }
    str_append(out, name);
    str_append_cstr(out, empty);
    if (item && delimiter != RUST_MACRO_BRACE) str_push(out, ';');
    return true;
}

StrView rust_format_macro_brace_body(StrView source) {
    size_t start = sv_find_char(source, '{', 0);
    return start == SV_NPOS ? sv_make(NULL, 0) : sv_tail(source, start);
}

void rust_format_macro_spell_brace(Str* out, StrView name, StrView body) {
    str_append(out, name);
    str_push(out, ' ');
    str_append(out, body);
}

bool rust_format_macro_reserved_ident(RustFormatMacroToken t, RustLexEdition e) {
    return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_reserved(t.keyword, e);
}

static bool tok_is_path_segment_keyword(RustFormatMacroToken t) {
    return t.kind == RUST_TOK_Ident && !t.raw && rust_lex_kw_is_path_segment_keyword(t.keyword);
}

static bool tok_is_keyword(RustFormatMacroToken t, RustLexKeyword k) { return t.kind == RUST_TOK_Ident && !t.raw && t.keyword == k; }

// token.rs: ident_can_begin_expr
static bool ident_can_begin_expr(RustFormatMacroToken t, RustLexEdition e) {
    if (!rust_format_macro_reserved_ident(t, e) || tok_is_path_segment_keyword(t)) return true;
    switch (t.keyword) {
    case RUST_KW_Async: case RUST_KW_Do: case RUST_KW_Box: case RUST_KW_Break: case RUST_KW_Const: case RUST_KW_Continue:
    case RUST_KW_False: case RUST_KW_For: case RUST_KW_Gen: case RUST_KW_If: case RUST_KW_Let: case RUST_KW_Loop: case RUST_KW_Match:
    case RUST_KW_Move: case RUST_KW_Return: case RUST_KW_True: case RUST_KW_Try: case RUST_KW_Unsafe: case RUST_KW_While:
    case RUST_KW_Yield: case RUST_KW_Safe: case RUST_KW_Static:
        return true;
    default: return false;
    }
}

// token.rs: ident_can_begin_type
static bool ident_can_begin_type(RustFormatMacroToken t, RustLexEdition e) {
    if (!rust_format_macro_reserved_ident(t, e) || tok_is_path_segment_keyword(t)) return true;
    switch (t.keyword) {
    case RUST_KW_Underscore: case RUST_KW_For: case RUST_KW_Impl: case RUST_KW_Fn: case RUST_KW_Unsafe: case RUST_KW_Extern:
    case RUST_KW_Typeof: case RUST_KW_Dyn:
        return true;
    default: return false;
    }
}

// token.rs: Token::can_begin_expr
static bool can_begin_expr(RustFormatMacroToken t, RustLexEdition e) {
    switch (t.kind) {
    case RUST_TOK_Ident: return ident_can_begin_expr(t, e);
    case RUST_TOK_OpenParen: case RUST_TOK_OpenBrace: case RUST_TOK_OpenBracket: case RUST_TOK_Literal: case RUST_TOK_Bang:
    case RUST_TOK_Minus: case RUST_TOK_Star: case RUST_TOK_Or: case RUST_TOK_OrOr: case RUST_TOK_And: case RUST_TOK_AndAnd:
    case RUST_TOK_DotDot: case RUST_TOK_DotDotDot: case RUST_TOK_DotDotEq: case RUST_TOK_Lt: case RUST_TOK_Shl: case RUST_TOK_PathSep:
    case RUST_TOK_Lifetime: case RUST_TOK_Pound:
        return true;
    default: return false;
    }
}

// token.rs: Token::can_begin_type
static bool can_begin_type(RustFormatMacroToken t, RustLexEdition e) {
    switch (t.kind) {
    case RUST_TOK_Ident: return ident_can_begin_type(t, e);
    case RUST_TOK_OpenParen: case RUST_TOK_OpenBracket: case RUST_TOK_Bang: case RUST_TOK_Star: case RUST_TOK_And: case RUST_TOK_AndAnd:
    case RUST_TOK_Question: case RUST_TOK_Lifetime: case RUST_TOK_Lt: case RUST_TOK_Shl: case RUST_TOK_PathSep:
        return true;
    default: return false;
    }
}

// token.rs: Token::can_begin_pattern(PatParam { inferred: false })
static bool can_begin_pattern_param(RustFormatMacroToken t) {
    switch (t.kind) {
    case RUST_TOK_Ident: case RUST_TOK_OpenParen: case RUST_TOK_OpenBracket: case RUST_TOK_And: case RUST_TOK_Minus:
    case RUST_TOK_AndAnd: case RUST_TOK_Literal: case RUST_TOK_DotDot: case RUST_TOK_DotDotDot: case RUST_TOK_PathSep:
    case RUST_TOK_Lt: case RUST_TOK_Shl:
        return true;
    default: return false;  // `|` only for PatWithOr
    }
}

// Parser::nonterminal_may_begin_with for the kinds parse_macro_arg tries.
bool rust_format_macro_nt_start(uint8_t kind, RustFormatMacroToken t, RustLexEdition e) {
    switch (kind) {
    case RUST_MACRO_NT_EXPR:
        // NonterminalKind::Expr(Expr): `_` allowed, `let` not.
        return (can_begin_expr(t, e) || tok_is_keyword(t, RUST_KW_Underscore)) && !tok_is_keyword(t, RUST_KW_Let);
    case RUST_MACRO_NT_TYPE: return can_begin_type(t, e);
    case RUST_MACRO_NT_PATTERN: return can_begin_pattern_param(t);
    case RUST_MACRO_NT_ITEM: {
        // close_delim().is_none()
        uint8_t k = t.kind;
        return k != RUST_TOK_CloseParen && k != RUST_TOK_CloseBrace && k != RUST_TOK_CloseBracket;
    }
    }
    return false;
}


bool rust_format_macro_parse_args(uint8_t style, bool forced_bracket, const RustFormatMacroArgOps* ops,
                                  void* context, RustFormatMacroArgs* out) {
    *out = (RustFormatMacroArgs){false, false};
    if (style == RUST_MACRO_BRACE) return true;

    size_t count = 0;
    for (;;) {
        bool item;
        if (!ops->argument(context, true, &item)) return false;
        ++count;
        uint8_t token = ops->token(context);
        if (token == RUST_TOK_Eof) return true;
        if (token == RUST_TOK_Semi) {
            if (!forced_bracket) return false;
            ops->bump(context);
            if (ops->token(context) == RUST_TOK_Eof || !ops->argument(context, false, &item)) return false;
            ops->bump(context);
            out->vec_semicolon = ops->token(context) == RUST_TOK_Eof && count == 1;
            return out->vec_semicolon;
        }
        if (token != RUST_TOK_Comma) {
            if (item) continue;
            return false;
        }
        ops->bump(context);
        if (ops->token(context) == RUST_TOK_Eof) {
            out->trailing_comma = true;
            return true;
        }
    }
}

static uint8_t token_delimiter(uint8_t kind) {
    switch (kind) {
    case RUST_TOK_OpenParen: return RUST_MACRO_PAREN;
    case RUST_TOK_OpenBracket: return RUST_MACRO_BRACKET;
    case RUST_TOK_OpenBrace: return RUST_MACRO_BRACE;
    default: return RUST_MACRO_INVISIBLE;
    }
}

void rust_format_macro_trees(uint32_t lo, uint32_t hi, size_t count, bool synthetic,
                             RustFormatMacroDefTokenAt at, RustFormatMacroTreeSink emit, void* context) {
    if (synthetic && lo) {
        RustFormatMacroDefToken params = at(context, lo - 1);
        if (params.kind == RUST_TOK_OpenParen && params.partner != UINT32_MAX && params.partner + 1 < count) {
            RustFormatMacroDefToken body = at(context, params.partner + 1);
            if (body.partner != UINT32_MAX) {
                uint32_t params_end = at(context, params.partner).span.hi;
                uint32_t body_end = at(context, body.partner).span.hi;
                emit(context, (RustFormatMacroTree){{params.span.lo, params_end}, params.kind, true});
                emit(context, (RustFormatMacroTree){{params_end, body.span.lo}, RUST_TOK_FatArrow, false});
                emit(context, (RustFormatMacroTree){{body.span.lo, body_end}, body.kind, true});
                return;
            }
        }
    }
    for (uint32_t i = lo; i < hi;) {
        RustFormatMacroDefToken token = at(context, i);
        bool group = token_delimiter(token.kind) != RUST_MACRO_INVISIBLE && token.partner < hi;
        RustFormatMacroTree tree = {token.span, token.kind, group};
        if (group) {
            tree.span.hi = at(context, token.partner).span.hi;
            i = token.partner + 1;
        } else {
            ++i;
        }
        emit(context, tree);
    }
}

bool rust_format_macro_branches(const RustFormatMacroTree* trees, size_t count,
                                RustFormatMacroBranchSink emit, void* context) {
    for (size_t i = 0; i < count;) {
        if (count - i < 3) return false;
        RustFormatMacroTree args = trees[i++];
        RustFormatMacroTree arrow = trees[i++];
        RustFormatMacroTree body = trees[i++];
        if (!args.delimited || arrow.delimited || arrow.kind != RUST_TOK_FatArrow || !body.delimited)
            return false;
        uint32_t end = body.span.hi;
        if (i < count && !trees[i].delimited && trees[i].kind == RUST_TOK_Semi)
            end = trees[i++].span.hi;
        uint32_t lo = args.span.lo;
        RustFormatMacroSpan entire = lo <= end ? (RustFormatMacroSpan){lo, end} : (RustFormatMacroSpan){end, lo};
        emit(context, (RustFormatMacroBranch){entire, args.span, {body.span.lo + 1, body.span.hi - 1},
                                              body.span, token_delimiter(args.kind)});
    }
    return true;
}

static bool macro_alphanumeric(uint32_t c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    return rust_lex_is_id_continue(c);
}

static void register_macro_name(Str* out, Str* original, Str* masked, StrView name, size_t dollars,
                                RustFormatMacroMask register_name, void* context) {
    str_clear(original);
    str_clear(masked);
    for (size_t i = 0; i < dollars; ++i) str_push(original, '$');
    for (size_t i = 1; i < dollars; ++i) str_push(masked, '$');
    str_push(masked, 'z');
    str_append(original, name);
    str_append(masked, name);
    str_append(out, str_view(masked));
    register_name(context, str_view(original), str_view(masked));
}

uint8_t rust_format_macro_mask(Str* out, StrView body, RustFormatMacroMask register_name, void* context) {
    RustFormatCommentScan scan = {.input = body};
    RustFormatScannedChar ch;
    Str name = STR_INIT;
    Str original = STR_INIT;
    Str masked = STR_INIT;
    size_t dollars = 0;
    uint8_t status;
    while ((status = rust_format_comment_next(&scan, &ch)) == RUST_SCAN_CHAR) {
        StrView text = sv_sub(body, ch.pos, ch.len);
        uint32_t c = ch.codepoint;
        if (ch.kind != RUST_COMMENT_NORMAL) {
            str_append(out, text);
        } else if (c == '$') {
            ++dollars;
        } else if (!dollars) {
            str_append(out, text);
        } else if (!macro_alphanumeric(c) && name.len) {
            register_macro_name(out, &original, &masked, str_view(&name), dollars, register_name, context);
            str_append(out, text);
            dollars = 0;
            str_clear(&name);
        } else if (c == '(' && !name.len) {
            status = RUST_MACRO_MASK_REPEAT;
            break;
        } else if (macro_alphanumeric(c) || c == '_') {
            str_append(&name, text);
        }
    }
    if (status == RUST_SCAN_DONE && name.len)
        register_macro_name(out, &original, &masked, str_view(&name), dollars, register_name, context);
    str_free(&name);
    str_free(&original);
    str_free(&masked);
    return status;
}

bool rust_format_macro_unmask(Str* out, StrView body, StrView original, StrView masked) {
    if (sv_find(body, masked, 0) != SV_NPOS) return false;
    str_replace_all(out, masked, original);
    return true;
}

uint8_t rust_format_macro_indent_body(Str* out, StrView text, StrView indent, const size_t* skipped,
                                      size_t skipped_count, bool format_strings, bool modern) {
    RustFormatCommentScan scan = {.input = rust_format_trim_end(text)};
    StrView line;
    uint8_t kind, status;
    bool need_indent = true;
    size_t line_number = 0;
    while ((status = rust_format_comment_line(&scan, &line, &kind)) == RUST_SCAN_CHAR) {
        ++line_number;
        if (need_indent && rust_format_trim_start(line).len) {
            bool excluded = false;
            for (size_t i = 0; i + 1 < skipped_count; i += 2) {
                if (skipped[i] <= line_number && line_number <= skipped[i + 1]) {
                    excluded = true;
                    break;
                }
            }
            if (!excluded) str_append(out, indent);
        }
        str_append(out, line);
        str_push(out, '\n');
        if (kind == RUST_CODE_STRING || kind == RUST_CODE_STRING_START) {
            need_indent = format_strings && sv_ends_with(line, SV_LIT("\\"));
        } else {
            need_indent = !modern || (kind != RUST_COMMENT_STRING && kind != RUST_COMMENT_STRING_START);
        }
    }
    return status;
}

void rust_format_macro_spell_branch(Str* out, StrView args, StrView body, StrView indent,
                                    bool multiple, bool block_body) {
    str_append(out, args);
    str_append_cstr(out, multiple ? " => {" : " {");
    if (block_body) {
        str_append(out, rust_format_trim_end(rust_format_trim_start(body)));
    } else if (body.len) {
        str_push(out, '\n');
        str_append(out, body);
        str_append(out, indent);
    }
    str_push(out, '}');
}

void rust_format_macro_spell_definition(Str* out, StrView visibility, StrView name, StrView body,
                                        StrView inner, StrView outer, bool rules, bool empty, bool multiple) {
    if (rules) {
        str_append_cstr(out, "macro_rules! ");
    } else {
        str_append(out, visibility);
        str_append_cstr(out, "macro ");
    }
    str_append(out, name);
    if (empty) {
        str_push(out, ' ');
    } else if (multiple) {
        str_append_cstr(out, " {");
        str_append(out, inner);
    }
    str_append(out, body);
    if (!empty && multiple) {
        str_append(out, outer);
        str_push(out, '}');
    }
}
