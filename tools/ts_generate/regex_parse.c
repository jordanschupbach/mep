// Pattern parser from regex-syntax 0.8.5, ast/parse.rs.
#include "regex_parse.h"

#include "regex_input.h"
#include "regex_translate.h"

typedef struct Group {
    TsRegexAst node;
    TsRegexAsts concat, alternatives;
    bool ignore_whitespace;
} Group;

typedef struct ClassFrame {
    TsRegexClassItems items;
    TsRegexClassSet *left;
    TsRegexClassOp op;
    bool negated;
} ClassFrame;

typedef struct NameSpan { size_t start, end; } NameSpan;

typedef struct Parser {
    TsRegexInput input;
    bool ignore_whitespace;
    uint32_t capture_index;
    ARRAY(Group) groups;
    ARRAY(ClassFrame) classes;
    ARRAY(NameSpan) capture_names;
    const char *error;
} Parser;

static const char incomplete_escape[] = "incomplete escape sequence, reached end of pattern prematurely";
static const char unclosed_class[] = "unclosed character class";
static const char unclosed_repeat[] = "unclosed counted repetition";
static const char missing_expression[] = "repetition operator missing expression";
static const char expected_decimal[] = "repetition quantifier expects a valid decimal";
static const char invalid_decimal[] = "repetition count is not a valid decimal";
static const char invalid_hex[] = "hexadecimal literal is not a Unicode scalar value";

static bool fail(Parser *p, const char *message) {
    p->error = message;
    return false;
}

static bool at_end(const Parser *p) { return p->input.pos == p->input.codepoints.len; }
static uint32_t current(const Parser *p) { return at_end(p) ? 0 : p->input.codepoints.items[p->input.pos]; }
static bool bump(Parser *p) { return ts_regex_input_bump(&p->input); }
static bool bump_if(Parser *p, const char *prefix) { return ts_regex_input_bump_if(&p->input, prefix); }

static void skip_space(Parser *p) {
    if (p->ignore_whitespace) ts_regex_input_skip_space(&p->input);
}

static bool bump_space(Parser *p) {
    if (!bump(p)) return false;
    skip_space(p);
    return !at_end(p);
}

static void append_utf8(Str *str, uint32_t c) {
    char bytes[4];
    const size_t len = ts_regex_utf8_encode(c, bytes);
    str_append_n(str, bytes, len);
}

static TsRegexAst join_ast(TsRegexAsts *nodes, TsRegexAstKind kind) {
    TsRegexAst ast = {0};
    if (nodes->len == 1) {
        ast = nodes->items[0];
        array_free(nodes);
    } else if (nodes->len) {
        ast.kind = kind;
        ast.asts = *nodes;
        *nodes = (TsRegexAsts)ARRAY_INIT;
    }
    return ast;
}

static TsRegexClassItem join_items(TsRegexClassItems *items) {
    TsRegexClassItem item = {0};
    if (items->len == 1) {
        item = items->items[0];
        array_free(items);
    } else if (items->len) {
        item.kind = TS_ITEM_UNION;
        item.items = *items;
        *items = (TsRegexClassItems)ARRAY_INIT;
    }
    return item;
}

static void free_asts(TsRegexAsts *nodes) {
    for (size_t i = 0; i < nodes->len; ++i) ts_regex_ast_free(&nodes->items[i]);
    array_free(nodes);
}

static void parser_free(Parser *p) {
    for (size_t i = 0; i < p->groups.len; ++i) {
        Group *g = &p->groups.items[i];
        ts_regex_ast_free(&g->node);
        free_asts(&g->concat);
        free_asts(&g->alternatives);
    }
    array_free(&p->groups);
    for (size_t i = 0; i < p->classes.len; ++i) {
        ClassFrame *frame = &p->classes.items[i];
        for (size_t j = 0; j < frame->items.len; ++j) ts_regex_class_item_free(&frame->items.items[j]);
        array_free(&frame->items);
        ts_regex_class_set_free(frame->left);
    }
    array_free(&p->classes);
    array_free(&p->capture_names);
    ts_regex_input_free(&p->input);
}

static bool parse_capture_name(Parser *p, Str *out) {
    if (at_end(p)) return fail(p, "unexpected end of group name");
    const size_t start = p->input.pos;
    while (current(p) != '>') {
        const uint32_t c = current(p);
        const bool first = p->input.pos == start;
        const bool ok = first ? (c == '_' || ts_regex_is_alphabetic(c))
                              : (c == '_' || c == '.' || c == '[' || c == ']' || ts_regex_is_alphanumeric(c));
        if (!ok) return fail(p, "invalid capture group character");
        if (!bump(p)) break;
    }
    const size_t end = p->input.pos;
    if (at_end(p)) return fail(p, "unexpected end of group name");
    bump(p);
    if (start == end) return fail(p, "empty capture group name");
    const uint32_t *codepoints = p->input.codepoints.items;
    for (size_t i = 0; i < p->capture_names.len; ++i) {
        const NameSpan span = p->capture_names.items[i];
        if (span.end - span.start == end - start &&
            !memcmp(codepoints + span.start, codepoints + start, (end - start) * sizeof(*codepoints)))
            return fail(p, "duplicate capture group name");
    }
    array_push(&p->capture_names, ((NameSpan){start, end}));
    for (size_t i = start; i < end; ++i) append_utf8(out, codepoints[i]);
    return true;
}

static bool decode_flag(uint32_t codepoint, TsRegexFlag *flag) {
    switch (codepoint) {
        case '-': *flag = TS_FLAG_NEGATION; return true;
        case 'i': *flag = TS_FLAG_CASE_INSENSITIVE; return true;
        case 'm': *flag = TS_FLAG_MULTI_LINE; return true;
        case 's': *flag = TS_FLAG_DOT_MATCHES_NEW_LINE; return true;
        case 'U': *flag = TS_FLAG_SWAP_GREED; return true;
        case 'u': *flag = TS_FLAG_UNICODE; return true;
        case 'R': *flag = TS_FLAG_CRLF; return true;
        case 'x': *flag = TS_FLAG_IGNORE_WHITESPACE; return true;
        default: return false;
    }
}

static bool parse_flags(Parser *p, TsRegexAst *ast) {
    TsRegexFlag flags[8];
    size_t count = 0;
    bool negated = false;
    while (current(p) != ':' && current(p) != ')') {
        TsRegexFlag flag;
        if (!decode_flag(current(p), &flag)) return fail(p, "unrecognized flag");
        for (size_t i = 0; i < count; ++i)
            if (flags[i] == flag)
                return fail(p, flag == TS_FLAG_NEGATION ? "repeated negation" : "duplicate flag");
        flags[count++] = flag;
        if (!bump(p)) return fail(p, "expected flag but got end of regex");
    }
    if (count && flags[count - 1] == TS_FLAG_NEGATION) return fail(p, "flag negation operator missing flag");
    const uint32_t delim = current(p);
    bump(p);
    if (delim == ')') {
        if (!count) return fail(p, missing_expression);
        ast->kind = TS_AST_FLAGS;
    } else {
        ast->group_kind = TS_GROUP_NON_CAPTURING;
    }
    for (size_t i = 0; i < count; ++i) {
        if (flags[i] == TS_FLAG_NEGATION) negated = true;
        else if (flags[i] == TS_FLAG_IGNORE_WHITESPACE) p->ignore_whitespace = !negated;
    }
    ts_regex_ast_set_flags(ast, flags, count);
    return true;
}

static bool push_group(Parser *p) {
    bump(p);
    skip_space(p);
    if (bump_if(p, "?=") || bump_if(p, "?!") || bump_if(p, "?<=") || bump_if(p, "?<!"))
        return fail(p, "look-around, including look-ahead and look-behind, is not supported");
    Group group = {.ignore_whitespace = p->ignore_whitespace};
    if (bump_if(p, "?P<") || bump_if(p, "?<")) {
        group.node.group_kind = TS_GROUP_CAPTURE_NAME;
        group.node.capture_index = ++p->capture_index;
        if (!parse_capture_name(p, &group.node.capture_name)) return false;
    } else if (bump_if(p, "?")) {
        if (at_end(p)) return fail(p, "unclosed group");
        if (!parse_flags(p, &group.node)) return false;
        if (group.node.kind == TS_AST_FLAGS) {
            array_push(&array_last(&p->groups).concat, group.node);
            return true;
        }
    } else {
        group.node.group_kind = TS_GROUP_CAPTURE_INDEX;
        group.node.capture_index = ++p->capture_index;
    }
    array_push(&p->groups, group);
    return true;
}

static TsRegexAst join_group(Group *group) {
    TsRegexAst concat = join_ast(&group->concat, TS_AST_CONCAT);
    if (!group->alternatives.len) return concat;
    array_push(&group->alternatives, concat);
    return join_ast(&group->alternatives, TS_AST_ALTERNATION);
}

static bool pop_group(Parser *p) {
    if (p->groups.len == 1) return fail(p, "unopened group");
    Group group = array_pop(&p->groups);
    p->ignore_whitespace = group.ignore_whitespace;
    bump(p);
    group.node.kind = TS_AST_GROUP;
    ts_regex_ast_push(&group.node, join_group(&group));
    array_push(&array_last(&p->groups).concat, group.node);
    return true;
}

static void push_alternate(Parser *p) {
    Group *group = &array_last(&p->groups);
    array_push(&group->alternatives, join_ast(&group->concat, TS_AST_CONCAT));
    bump(p);
}

static bool parse_decimal(Parser *p, bool *present, uint32_t *out) {
    uint64_t value = 0;
    size_t digits = 0;
    while (!at_end(p) && ts_regex_is_whitespace(current(p))) bump(p);
    while (!at_end(p) && current(p) >= '0' && current(p) <= '9') {
        if (digits < 10) value = value * 10 + current(p) - '0';
        ++digits;
        bump_space(p);
    }
    while (!at_end(p) && ts_regex_is_whitespace(current(p))) bump_space(p);
    if (digits > 10 || value > UINT32_MAX) return fail(p, invalid_decimal);
    *present = digits != 0;
    *out = (uint32_t)value;
    return true;
}

static bool parse_repetition(Parser *p, TsRegexAsts *concat, uint32_t op) {
    if (!concat->len || array_last(concat).kind == TS_AST_EMPTY || array_last(concat).kind == TS_AST_FLAGS)
        return fail(p, missing_expression);
    TsRegexAst rep = {.kind = TS_AST_REPETITION, .greedy = true};
    bool next;
    if (op == '{') {
        if (!bump_space(p)) return fail(p, unclosed_repeat);
        bool present;
        if (!parse_decimal(p, &present, &rep.min)) return false;
        if (at_end(p)) return fail(p, unclosed_repeat);
        if (current(p) == ',') {
            if (!bump_space(p)) return fail(p, unclosed_repeat);
            if (!present) return fail(p, expected_decimal);
            if (current(p) != '}') {
                if (!parse_decimal(p, &rep.has_max, &rep.max)) return false;
                if (!rep.has_max) return fail(p, expected_decimal);
            }
        } else {
            if (!present) return fail(p, expected_decimal);
            rep.max = rep.min;
            rep.has_max = true;
        }
        if (at_end(p) || current(p) != '}') return fail(p, unclosed_repeat);
        next = bump_space(p);
    } else {
        rep.min = op == '+' ? 1u : 0u;
        rep.has_max = op == '?';
        rep.max = rep.has_max ? 1u : 0u;
        next = bump(p);
    }
    if (next && current(p) == '?') {
        rep.greedy = false;
        bump(p);
    }
    if (rep.has_max && rep.min > rep.max) return fail(p, "invalid repetition count range");
    ts_regex_ast_push(&rep, array_pop(concat));
    array_push(concat, rep);
    return true;
}

static bool is_boundary_char(uint32_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-';
}

static bool parse_word_boundary(Parser *p) {
    const size_t start = p->input.pos;
    if (!bump_space(p)) return fail(p, "unexpected end of special word boundary or repetition");
    if (!is_boundary_char(current(p))) {
        p->input.pos = start;
        return true;
    }
    char name[sizeof("start-half")];
    size_t len = 0;
    while (!at_end(p) && is_boundary_char(current(p))) {
        if (len < sizeof(name)) name[len] = (char)current(p);
        ++len;
        bump_space(p);
    }
    if (at_end(p) || current(p) != '}')
        return fail(p, "special word boundary assertion is unclosed or has an invalid character");
    bump(p);
    if (len < sizeof(name)) {
        const StrView text = sv_make(name, len);
        if (sv_eq_cstr(text, "start") || sv_eq_cstr(text, "end") ||
            sv_eq_cstr(text, "start-half") || sv_eq_cstr(text, "end-half")) return true;
    }
    return fail(p, "special word boundary assertion is unrecognized");
}

static uint32_t hex_digit(uint32_t c) {
    if (c >= 'a') return c - 'a' + 10;
    if (c >= 'A') return c - 'A' + 10;
    return c - '0';
}

static bool parse_hex(Parser *p, uint32_t *out) {
    const uint32_t kind = current(p);
    const unsigned width = kind == 'x' ? 2u : kind == 'u' ? 4u : 8u;
    if (!bump_space(p)) return fail(p, incomplete_escape);
    uint32_t value = 0;
    size_t count = 0;
    if (current(p) == '{') {
        while (bump_space(p) && current(p) != '}') {
            if (!ts_regex_is_hex(current(p))) return fail(p, invalid_hex);
            if (count < 8) value = value * 16 + hex_digit(current(p));
            ++count;
        }
        if (at_end(p)) return fail(p, incomplete_escape);
        bump_space(p);
        if (!count) return fail(p, "hexadecimal literal empty");
    } else {
        for (unsigned i = 0; i < width; ++i) {
            if (i && !bump_space(p)) return fail(p, incomplete_escape);
            if (!ts_regex_is_hex(current(p))) return fail(p, invalid_hex);
            value = value * 16 + hex_digit(current(p));
        }
        bump_space(p);
    }
    if (count > 8 || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return fail(p, invalid_hex);
    *out = value;
    return true;
}

static bool parse_unicode(Parser *p, TsRegexQuery *query) {
    query->negated = current(p) == 'P';
    if (!bump_space(p)) return fail(p, incomplete_escape);
    if (current(p) == '{') {
        Str name = STR_INIT;
        while (bump_space(p) && current(p) != '}') append_utf8(&name, current(p));
        if (at_end(p)) {
            str_free(&name);
            return fail(p, incomplete_escape);
        }
        bump(p);
        ts_regex_query_parse(query, str_view(&name));
        str_free(&name);
    } else {
        const uint32_t c = current(p);
        if (c == '\\') return fail(p, "invalid Unicode character class");
        bump_space(p);
        append_utf8(&query->name, c);
    }
    return true;
}

static bool parse_escape(Parser *p, TsRegexAst *out) {
    if (!bump(p)) return fail(p, incomplete_escape);
    const uint32_t c = current(p);
    if (c >= '0' && c <= '9') return fail(p, "backreferences are not supported");
    if (c == 'x' || c == 'u' || c == 'U') {
        out->kind = TS_AST_LITERAL;
        return parse_hex(p, &out->c);
    }
    if (c == 'p' || c == 'P') {
        out->kind = TS_AST_CLASS_UNICODE;
        return parse_unicode(p, &out->unicode);
    }
    bump(p);
    out->kind = TS_AST_LITERAL;
    if (ts_regex_is_escapable(c)) {
        out->c = c;
        return true;
    }
    switch (c) {
        case 'd': case 's': case 'w': case 'D': case 'S': case 'W':
            out->kind = TS_AST_CLASS_PERL;
            out->negated = c == 'D' || c == 'S' || c == 'W';
            out->perl = c == 'd' || c == 'D' ? TS_REGEX_DIGIT : c == 's' || c == 'S' ? TS_REGEX_SPACE : TS_REGEX_WORD;
            return true;
        case 'a': out->c = 0x07; return true;
        case 'f': out->c = 0x0C; return true;
        case 't': out->c = '\t'; return true;
        case 'n': out->c = '\n'; return true;
        case 'r': out->c = '\r'; return true;
        case 'v': out->c = 0x0B; return true;
        case 'A': case 'z': case 'B': case '<': case '>':
            out->kind = TS_AST_ASSERTION;
            return true;
        case 'b':
            out->kind = TS_AST_ASSERTION;
            return current(p) != '{' || parse_word_boundary(p);
        default:
            return fail(p, "unrecognized escape sequence");
    }
}

static bool parse_primitive(Parser *p, bool in_class, TsRegexAst *out) {
    const uint32_t c = current(p);
    if (c == '\\') return parse_escape(p, out);
    bump(p);
    if (!in_class && c == '.') out->kind = TS_AST_DOT;
    else if (!in_class && (c == '^' || c == '$')) out->kind = TS_AST_ASSERTION;
    else {
        out->kind = TS_AST_LITERAL;
        out->c = c;
    }
    return true;
}

static bool into_class_item(Parser *p, TsRegexAst *ast, TsRegexClassItem *out) {
    switch (ast->kind) {
        case TS_AST_LITERAL:
            out->kind = TS_ITEM_LITERAL;
            out->c = ast->c;
            return true;
        case TS_AST_CLASS_PERL:
            out->kind = TS_ITEM_PERL;
            out->perl = ast->perl;
            out->negated = ast->negated;
            return true;
        case TS_AST_CLASS_UNICODE:
            out->kind = TS_ITEM_UNICODE;
            out->unicode = ast->unicode;
            ast->unicode = (TsRegexQuery){0};
            return true;
        default:
            return fail(p, "invalid escape sequence found in character class");
    }
}

static bool parse_class_range(Parser *p, TsRegexClassItem *out) {
    TsRegexAst first = {0}, last = {0};
    bool ok = false;
    if (!parse_primitive(p, true, &first)) goto done;
    skip_space(p);
    if (at_end(p)) {
        fail(p, unclosed_class);
        goto done;
    }
    uint32_t next;
    if (current(p) != '-' ||
        (ts_regex_input_peek(&p->input, p->ignore_whitespace, &next) && (next == ']' || next == '-'))) {
        ok = into_class_item(p, &first, out);
        goto done;
    }
    if (!bump_space(p)) {
        fail(p, unclosed_class);
        goto done;
    }
    if (!parse_primitive(p, true, &last)) goto done;
    if (first.kind != TS_AST_LITERAL || last.kind != TS_AST_LITERAL) {
        fail(p, "invalid range boundary, must be a literal");
        goto done;
    }
    if (first.c > last.c) {
        fail(p, "invalid character class range, the start must be <= the end");
        goto done;
    }
    out->kind = TS_ITEM_RANGE;
    out->c = first.c;
    out->end = last.c;
    ok = true;
done:
    ts_regex_ast_free(&first);
    ts_regex_ast_free(&last);
    return ok;
}

static bool try_ascii_class(Parser *p, TsRegexClassItem *out) {
    const size_t start = p->input.pos;
    if (!bump(p) || current(p) != ':' || !bump(p)) goto no_match;
    const bool negated = current(p) == '^';
    if (negated && !bump(p)) goto no_match;
    const size_t name_start = p->input.pos;
    while (current(p) != ':' && bump(p)) {}
    if (at_end(p)) goto no_match;
    const size_t len = p->input.pos - name_start;
    if (!bump_if(p, ":]")) goto no_match;
    const TsRegexAsciiClass *ascii = ts_regex_ascii_class(p->input.codepoints.items + name_start, len);
    if (!ascii) goto no_match;
    *out = (TsRegexClassItem){.kind = TS_ITEM_ASCII, .ascii = ascii, .negated = negated};
    return true;
no_match:
    p->input.pos = start;
    return false;
}

static bool open_class(Parser *p) {
    if (!bump_space(p)) return fail(p, unclosed_class);
    const bool negated = current(p) == '^';
    if (negated && !bump_space(p)) return fail(p, unclosed_class);
    array_push(&p->classes, ((ClassFrame){.negated = negated}));
    ClassFrame *frame = &array_last(&p->classes);
    while (current(p) == '-') {
        array_push(&frame->items, ((TsRegexClassItem){.kind = TS_ITEM_LITERAL, .c = '-'}));
        if (!bump_space(p)) return fail(p, unclosed_class);
    }
    if (!frame->items.len && current(p) == ']') {
        array_push(&frame->items, ((TsRegexClassItem){.kind = TS_ITEM_LITERAL, .c = ']'}));
        if (!bump_space(p)) return fail(p, unclosed_class);
    }
    return true;
}

static TsRegexClassSet *finish_class_op(ClassFrame *frame) {
    TsRegexClassSet *right = ts_regex_class_set_item(join_items(&frame->items));
    if (!frame->left) return right;
    TsRegexClassSet *op = ts_regex_class_set_binary(frame->op, frame->left, right);
    frame->left = NULL;
    return op;
}

static bool parse_class(Parser *p, TsRegexAst *out) {
    if (!open_class(p)) return false;
    for (;;) {
        skip_space(p);
        if (at_end(p)) return fail(p, unclosed_class);
        const uint32_t c = current(p);
        ClassFrame *frame = &array_last(&p->classes);
        if (c == '[') {
            TsRegexClassItem item;
            if (try_ascii_class(p, &item)) array_push(&frame->items, item);
            else if (!open_class(p)) return false;
            continue;
        }
        if (c == ']') {
            TsRegexClassSet *set = finish_class_op(frame);
            const bool negated = frame->negated;
            array_free(&frame->items);
            --p->classes.len;
            bump(p);
            if (!p->classes.len) {
                out->kind = TS_AST_CLASS_BRACKETED;
                out->negated = negated;
                out->set = set;
                return true;
            }
            TsRegexClassItem item = {.kind = TS_ITEM_BRACKETED, .negated = negated, .bracketed = set};
            array_push(&array_last(&p->classes).items, item);
            continue;
        }
        if ((c == '&' || c == '-' || c == '~') && p->input.pos + 1 < p->input.codepoints.len &&
            p->input.codepoints.items[p->input.pos + 1] == c) {
            p->input.pos += 2;
            frame->left = finish_class_op(frame);
            frame->op = c == '&' ? TS_CLASS_INTERSECTION : c == '-' ? TS_CLASS_DIFFERENCE : TS_CLASS_SYMMETRIC_DIFFERENCE;
            continue;
        }
        TsRegexClassItem item = {0};
        if (!parse_class_range(p, &item)) return false;
        array_push(&frame->items, item);
    }
}

static bool parse(Parser *p, TsRegexAst *out) {
    array_push(&p->groups, ((Group){0}));
    for (;;) {
        skip_space(p);
        if (at_end(p)) break;
        const uint32_t c = current(p);
        TsRegexAsts *concat = &array_last(&p->groups).concat;
        switch (c) {
            case '(':
                if (!push_group(p)) return false;
                break;
            case ')':
                if (!pop_group(p)) return false;
                break;
            case '|':
                push_alternate(p);
                break;
            case '?': case '*': case '+': case '{':
                if (!parse_repetition(p, concat, c)) return false;
                break;
            default: {
                TsRegexAst node = {0};
                const bool ok = c == '[' ? parse_class(p, &node) : parse_primitive(p, false, &node);
                if (!ok) {
                    ts_regex_ast_free(&node);
                    return false;
                }
                array_push(concat, node);
                break;
            }
        }
    }
    if (p->groups.len != 1) return fail(p, "unclosed group");
    *out = join_group(&p->groups.items[0]);
    return true;
}

bool ts_regex_parse(StrView pattern, bool case_insensitive, TsRegexHir *out, Str *error) {
    Parser parser = {0};
    TsRegexAst ast = {0};
    ts_regex_input_decode(&parser.input, pattern.ptr, pattern.len);
    const char *message = parse(&parser, &ast) ? ts_regex_translate(&ast, case_insensitive, out) : parser.error;
    ts_regex_ast_free(&ast);
    parser_free(&parser);
    if (!message) return true;
    str_clear(error);
    str_append(error, SV_LIT("regex parse error:\n    "));
    str_append(error, pattern);
    str_append(error, SV_LIT("\nerror: "));
    str_append(error, sv_from_cstr(message));
    return false;
}
