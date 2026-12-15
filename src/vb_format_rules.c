#include "vb_format_rules.h"

static bool word_kind(VbLexKind kind) {
    return kind == VB_LEX_IDENTIFIER || kind == VB_LEX_KEYWORD;
}

static StrView trim_right(StrView text) {
    while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) --text.len;
    return text;
}

static bool same_token(const VbLexToken *a, const VbLexToken *b) {
    if (word_kind(a->kind) && word_kind(b->kind)) return vb_lex_iequals(a->text, b->text);
    if (a->kind != b->kind) return false;
    const bool trim = a->kind == VB_LEX_COMMENT || a->kind == VB_LEX_CONTINUATION || a->kind == VB_LEX_DIRECTIVE;
    return trim ? sv_eq(trim_right(a->text), trim_right(b->text)) : sv_eq(a->text, b->text);
}

bool vb_format_verify(const VbLexTokens *source, StrView formatted, Str *error, int *line) {
    VbLexTokens b = ARRAY_INIT;
    vb_lex(formatted, &b);
    const size_t count = source->len < b.len ? source->len : b.len;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const VbLexToken *token = &source->items[i];
        if (same_token(token, &b.items[i])) continue;
        str_append_cstr(error, "formatting would change the code near `");
        str_append(error, sv_sub(token->text, 0, 40));
        str_push(error, '`');
        *line = token->line + 1;
        ok = false;
        break;
    }
    if (ok && source->len != b.len) {
        str_append_cstr(error, "formatting would change the number of tokens");
        *line = count < source->len ? source->items[count].line + 1 : 0;
        ok = false;
    }
    array_free(&b);
    return ok;
}

static bool keyword(VbLexToken token, const char *name) {
    return token.kind == VB_LEX_KEYWORD && token.canon && strcmp(token.canon, name) == 0;
}

static bool word(VbLexToken token, const char *name) {
    return word_kind(token.kind) && vb_lex_iequals(token.text, sv_from_cstr(name));
}

static bool op(VbLexToken token, const char *text) {
    return token.kind == VB_LEX_OPERATOR && sv_eq_cstr(token.text, text);
}

static bool member(VbLexToken token) {
    return op(token, ".") || op(token, "?.") || op(token, "!");
}

bool vb_format_operand(const VbLexToken *token) {
    if (!token) return false;
    switch (token->kind) {
    case VB_LEX_IDENTIFIER:
    case VB_LEX_NUMBER:
    case VB_LEX_STRING:
        return true;
    case VB_LEX_KEYWORD: {
        static const char *const names[] = {
            "Me", "MyBase", "MyClass", "Nothing", "True", "False", "Global", "Boolean", "Byte", "Char",
            "Date", "Decimal", "Double", "Integer", "Long", "Object", "SByte", "Short", "Single", "String",
            "UInteger", "ULong", "UShort",
        };
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
            if (keyword(*token, names[i])) return true;
        return false;
    }
    case VB_LEX_OPERATOR:
        return op(*token, ")") || op(*token, "}") || op(*token, "?");
    default:
        return false;
    }
}

static bool call_keyword(VbLexToken token) {
    static const char *const names[] = {
        "CType", "DirectCast", "TryCast", "CBool", "CByte", "CChar", "CDate", "CDbl", "CDec", "CInt",
        "CLng", "CObj", "CSByte", "CShort", "CSng", "CStr", "CUInt", "CULng", "CUShort", "GetType",
        "GetXMLNamespace", "NameOf", "Function", "Sub", "New", "Me", "MyBase", "MyClass", "Get", "Set",
        "AddHandler", "RemoveHandler", "RaiseEvent", "Boolean", "Byte", "Char", "Date", "Decimal",
        "Double", "Integer", "Long", "Object", "SByte", "Short", "Single", "String", "UInteger", "ULong",
        "UShort",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (keyword(token, names[i])) return true;
    return false;
}

int vb_format_space(VbLexToken p, VbLexToken c, const VbLexToken *p2, bool attribute, bool commas_only) {
    if (c.kind == VB_LEX_COMMENT) {
        const int gap = p.line == c.line && p.end_line == p.line ? c.col - p.col - (int)p.text.len : 1;
        return gap > 1 ? gap : 1;
    }
    if (c.kind == VB_LEX_CONTINUATION) return 1;
    if (attribute && (op(p, "<") || op(c, ">") || op(c, ":"))) return 0;
    if (keyword(p, "Of") && (op(c, ")") || op(c, ","))) return 1;
    if (op(p, "(") || op(p, "{") || op(c, ")") || op(c, "}")) return 0;
    if (op(c, ",")) return op(p, ",") && !commas_only;
    if (op(p, ",")) return 1;
    if (op(c, ":=") || op(p, ":=")) return 0;

    if (member(c)) {
        if (p.kind == VB_LEX_KEYWORD && p2 && member(*p2)) return 0;
        if (word(p, "Key") && p2 && (op(*p2, "{") || op(*p2, ","))) return 1;
        return !vb_format_operand(&p) && !op(p, "]");
    }
    if (member(p)) return 0;
    if (op(c, "?")) return !vb_format_operand(&p);
    if (op(p, "?") && (op(c, "(") || op(c, "."))) return 0;
    if (op(c, "(")) {
        if (p2 && keyword(*p2, "Operator")) return 0;
        if (p.kind == VB_LEX_IDENTIFIER)
            return vb_lex_keyword(p.text) && !vb_lex_reserved(p.text) && p.line == c.line &&
                   c.col > p.col + (int)p.text.len;
        if (op(p, ")") || op(p, "?")) return 0;
        if (p.kind == VB_LEX_KEYWORD) {
            if (p2 && member(*p2)) return 0;
            if (keyword(p, "If")) return !p2 || keyword(*p2, "Else") || keyword(*p2, "Then") || op(*p2, ":");
            return !call_keyword(p);
        }
        return 1;
    }
    if ((op(p, "-") || op(p, "+")) && !vb_format_operand(p2) && !(p2 && keyword(*p2, "Operator"))) return 0;
    if (op(c, ":") && !p2 && (p.kind == VB_LEX_IDENTIFIER || p.kind == VB_LEX_NUMBER)) return 0;
    return 1;
}

static void comma_groups(const VbLexTokens *tokens, VbFormatFlags *flags) {
    typedef ARRAY(size_t) Opens;
    Opens opens = ARRAY_INIT;
    array_resize(flags, tokens->len);
    for (size_t i = 0; i < tokens->len; ++i) {
        const VbLexToken token = tokens->items[i];
        if (op(token, "(")) {
            array_push(&opens, i);
        } else if (op(token, ")") && opens.len) {
            const size_t first = array_pop(&opens) + 1;
            size_t j = first;
            for (; j < i; ++j) {
                const VbLexToken other = tokens->items[j];
                if (other.kind != VB_LEX_NEWLINE && other.kind != VB_LEX_CONTINUATION && !op(other, ",")) break;
            }
            if (j == i)
                for (j = first; j < i; ++j) flags->items[j] = true;
        }
    }
    array_free(&opens);
}

void vb_format_index(StrView source, const VbLexTokens *tokens, VbFormatLayout *layout) {
    size_t start = 0;
    for (size_t i = 0; i <= source.len; ++i) {
        if (i < source.len && source.ptr[i] != '\n') continue;
        size_t end = i;
        if (end > start && source.ptr[end - 1] == '\r') {
            --end;
            if (i < source.len) layout->crlf = true;
        }
        const VbFormatLine line = {.raw = sv_sub(source, start, end - start)};
        array_push(&layout->lines, line);
        start = i + 1;
    }
    for (size_t i = 0; i < tokens->len; ++i) {
        const VbLexToken *token = &tokens->items[i];
        if (token->kind == VB_LEX_NEWLINE) continue;
        VbFormatLine *line = &layout->lines.items[token->line];
        if (!line->count) line->first = layout->indices.len;
        ++line->count;
        array_push(&layout->indices, (int)i);
        for (int j = token->line + 1; j <= token->end_line && (size_t)j < layout->lines.len; ++j)
            layout->lines.items[j].inside_token = true;
    }
    comma_groups(tokens, &layout->commas_only);
}

void vb_format_layout_free(VbFormatLayout *layout) {
    array_free(&layout->lines);
    array_free(&layout->indices);
    array_free(&layout->commas_only);
    layout->crlf = false;
}

bool vb_format_attribute_start(const VbLexToken *prev, const VbLexToken *next) {
    if (!next || (next->kind != VB_LEX_IDENTIFIER && !keyword(*next, "Global"))) return false;
    return !prev || op(*prev, "(") || op(*prev, ",") || op(*prev, ">") || keyword(*prev, "As");
}

void vb_format_statement_clear(VbFormatStatement *state) {
    array_free(&state->brackets);
    *state = (VbFormatStatement){0};
}

void vb_format_statement_copy(VbFormatStatement *dst, const VbFormatStatement *src) {
    if (dst == src) return;
    if (src->brackets.len) {
        array_resize(&dst->brackets, src->brackets.len);
        memcpy(dst->brackets.items, src->brackets.items, src->brackets.len * sizeof(int));
    } else {
        array_clear(&dst->brackets);
    }
    dst->base = src->base;
    dst->active = src->active;
    dst->in_query = src->in_query;
}

static bool closer(VbLexToken token) {
    return op(token, ")") || op(token, "}");
}

void vb_format_statement_track(VbFormatStatement *state, VbLexToken token, int line) {
    if (op(token, "(") || op(token, "{")) array_push(&state->brackets, line);
    else if (closer(token) && state->brackets.len) (void)array_pop(&state->brackets);
}

int vb_format_statement_indent(const VbFormatStatement *state, const VbLexTokens *tokens,
                               const int *significant, size_t count, int line, int indent) {
    size_t open = state->brackets.len;
    for (size_t i = 0; i < count && open && closer(tokens->items[significant[i]]); ++i) --open;
    int levels = 0, prior = -1;
    for (size_t i = 0; i < open; ++i) {
        const int bracket_line = state->brackets.items[i];
        if (bracket_line < line && bracket_line != prior) {
            ++levels;
            prior = bracket_line;
        }
    }
    if (!levels && (!count || !closer(tokens->items[significant[0]]))) levels = 1;
    return state->base + levels * indent;
}

static bool significant_kind(VbLexKind kind) {
    return kind != VB_LEX_COMMENT && kind != VB_LEX_CONTINUATION && kind != VB_LEX_DIRECTIVE;
}

static const VbLexToken *next_significant(const VbLexTokens *tokens, const VbFormatLayout *layout,
                                          size_t *index, size_t end) {
    while (*index < end) {
        const VbLexToken *token = &tokens->items[layout->indices.items[(*index)++]];
        if (significant_kind(token->kind)) return token;
    }
    return NULL;
}

static bool continues_after(VbLexToken token) {
    static const char *const ops[] = {
        ",", "(", "{", ":=", ".", "=", "<>", "<", ">", "<=", ">=", "+", "-", "*", "/", "\\", "^", "&",
        "<<", ">>", "+=", "-=", "*=", "/=", "\\=", "^=", "&=", "<<=", ">>=",
    };
    static const char *const words[] = {
        "And", "AndAlso", "Or", "OrElse", "Xor", "Mod", "Like", "Is", "IsNot",
        "Not", "AddressOf", "In", "To", "Step", "Of",
    };
    if (token.kind == VB_LEX_OPERATOR)
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i)
            if (op(token, ops[i])) return true;
    if (token.kind == VB_LEX_KEYWORD)
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
            if (keyword(token, words[i])) return true;
    return false;
}

static bool query_keyword(VbLexToken token) {
    static const char *const words[] = {
        "Where", "Select", "Order", "Group", "Join", "Let", "Take", "Skip",
        "Distinct", "Into", "From", "Aggregate",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        if (word(token, words[i])) return true;
    return false;
}

void vb_format_statement_finish(VbFormatStatement *state, const VbLexTokens *tokens,
                                const VbFormatLayout *layout, int line) {
    if (!state->active) return;
    const VbFormatLine row = layout->lines.items[line];
    const size_t end = row.first + row.count;
    bool cont = state->brackets.len != 0;
    for (size_t i = row.first; i < end; ++i)
        if (tokens->items[layout->indices.items[i]].kind == VB_LEX_CONTINUATION) cont = true;

    size_t i = row.first;
    const VbLexToken *prev = NULL;
    const VbLexToken *token = next_significant(tokens, layout, &i, end);
    bool attribute = false, closed_last = false;
    int parens = 0;
    while (token) {
        const VbLexToken *next = next_significant(tokens, layout, &i, end);
        if (next && next->kind == VB_LEX_IDENTIFIER && (word(*token, "From") || word(*token, "Aggregate")))
            state->in_query = true;
        closed_last = false;
        if (!attribute && op(*token, "<") && vb_format_attribute_start(prev, next)) {
            attribute = true;
            parens = 0;
        } else if (attribute) {
            if (op(*token, "(")) ++parens;
            if (op(*token, ")")) --parens;
            if (op(*token, ">") && parens <= 0) {
                attribute = false;
                closed_last = true;
            }
        }
        prev = token;
        token = next;
    }
    if (!cont && prev && !closed_last) cont = continues_after(*prev);
    if (!cont && state->in_query) {
        for (size_t j = (size_t)line + 1; j < layout->lines.len; ++j) {
            const VbFormatLine next = layout->lines.items[j];
            size_t cursor = next.first;
            const size_t stop = cursor + next.count;
            const VbLexToken *head = next_significant(tokens, layout, &cursor, stop);
            if (!head) continue;
            const VbLexToken *second = next_significant(tokens, layout, &cursor, stop);
            cont = query_keyword(*head) && !(keyword(*head, "Select") && second && keyword(*second, "Case"));
            break;
        }
    }
    if (!cont) vb_format_statement_clear(state);
}

static bool lambda_block(VbFormatBlock kind) {
    return kind == VB_BLOCK_LAMBDASUB || kind == VB_BLOCK_LAMBDAFUNCTION;
}

static void truncate_stack(VbFormatStack *stack, size_t count) {
    while (stack->len > count) vb_format_statement_clear(&stack->items[--stack->len].saved);
}

void vb_format_stack_free(VbFormatStack *stack) {
    truncate_stack(stack, 0);
    array_free(stack);
}

void vb_format_stack_push(VbFormatStack *stack, VbFormatBlock kind, int opener, int indent,
                          const VbFormatStatement *saved) {
    VbFormatFrame frame = {.kind = kind, .opener_indent = opener, .body_indent = opener + indent};
    if (saved) vb_format_statement_copy(&frame.saved, saved);
    array_push(stack, frame);
}

bool vb_format_stack_pop_to(VbFormatStack *stack, const VbFormatBlock *kinds, size_t count,
                           int *opener, VbFormatStatement *statement) {
    for (size_t i = stack->len; i-- > 0;) {
        const VbFormatFrame *frame = &stack->items[i];
        for (size_t j = 0; j < count; ++j) {
            if (frame->kind != kinds[j]) continue;
            *opener = frame->opener_indent;
            if (lambda_block(frame->kind)) vb_format_statement_copy(statement, &frame->saved);
            truncate_stack(stack, i);
            return true;
        }
        if (lambda_block(frame->kind)) return false;
    }
    return false;
}

const VbFormatFrame *vb_format_stack_top(const VbFormatStack *stack) {
    return stack->len ? &stack->items[stack->len - 1] : NULL;
}

bool vb_format_stack_in_interface(const VbFormatStack *stack) {
    for (size_t i = stack->len; i-- > 0;) {
        switch (stack->items[i].kind) {
        case VB_BLOCK_INTERFACE: return true;
        case VB_BLOCK_CLASS:
        case VB_BLOCK_STRUCTURE:
        case VB_BLOCK_MODULE:
        case VB_BLOCK_NAMESPACE: return false;
        default: break;
        }
    }
    return false;
}

int vb_format_stack_case(VbFormatStack *stack, int current, int indent) {
    const VbFormatFrame *top = vb_format_stack_top(stack);
    if (!top) return current;
    if (top->kind == VB_BLOCK_CASE) {
        current = top->opener_indent;
        truncate_stack(stack, stack->len - 1);
    } else if (top->kind == VB_BLOCK_SELECT) {
        current = top->body_indent;
    } else {
        return current;
    }
    vb_format_stack_push(stack, VB_BLOCK_CASE, current, indent, NULL);
    return current;
}

static VbFormatBlock end_block(VbLexToken token) {
    static const struct { const char *name; VbFormatBlock block; } blocks[] = {
        {"Sub", VB_BLOCK_SUB}, {"Function", VB_BLOCK_FUNCTION}, {"Namespace", VB_BLOCK_NAMESPACE},
        {"Module", VB_BLOCK_MODULE}, {"Class", VB_BLOCK_CLASS}, {"Structure", VB_BLOCK_STRUCTURE},
        {"Interface", VB_BLOCK_INTERFACE}, {"Enum", VB_BLOCK_ENUM}, {"Operator", VB_BLOCK_OPERATOR},
        {"Property", VB_BLOCK_PROPERTY}, {"Get", VB_BLOCK_ACCESSOR}, {"Set", VB_BLOCK_ACCESSOR},
        {"AddHandler", VB_BLOCK_ACCESSOR}, {"RemoveHandler", VB_BLOCK_ACCESSOR}, {"RaiseEvent", VB_BLOCK_ACCESSOR},
        {"Event", VB_BLOCK_EVENT}, {"If", VB_BLOCK_IF}, {"Select", VB_BLOCK_SELECT}, {"Try", VB_BLOCK_TRY},
        {"While", VB_BLOCK_WHILE}, {"Using", VB_BLOCK_USING}, {"With", VB_BLOCK_WITH}, {"SyncLock", VB_BLOCK_SYNCLOCK},
    };
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i)
        if (keyword(token, blocks[i].name)) return blocks[i].block;
    return VB_BLOCK_NONE;
}

bool vb_format_block_transition(VbFormatStack *stack, VbFormatStatement *stmt, const VbLexTokens *tokens,
                                const int *sig, size_t count, int indent_width, int *indent, size_t *rest) {
    if (!count) return false;
    const VbLexToken first = tokens->items[sig[0]];
    const VbLexToken *second = count > 1 ? &tokens->items[sig[1]] : NULL;
    const VbFormatFrame *top = vb_format_stack_top(stack);
    int opener;
    if (keyword(first, "End") && second && second->kind == VB_LEX_KEYWORD) {
        VbFormatBlock block = end_block(*second);
        if (top && ((block == VB_BLOCK_SUB && top->kind == VB_BLOCK_LAMBDASUB) ||
                    (block == VB_BLOCK_FUNCTION && top->kind == VB_BLOCK_LAMBDAFUNCTION))) {
            block = top->kind;
            if (vb_format_stack_pop_to(stack, &block, 1, &opener, stmt)) {
                *indent = opener;
                *rest = 2;
                return true;
            }
        }
        if (block != VB_BLOCK_NONE && vb_format_stack_pop_to(stack, &block, 1, &opener, stmt))
            *indent = opener;
    } else if (keyword(first, "Next")) {
        size_t loops = 1;
        for (size_t i = 1; i < count; ++i)
            if (op(tokens->items[sig[i]], ",")) ++loops;
        const VbFormatBlock block = VB_BLOCK_FOR;
        for (size_t i = 0; i < loops; ++i)
            if (vb_format_stack_pop_to(stack, &block, 1, &opener, stmt)) *indent = opener;
    } else if (keyword(first, "Loop") || word(first, "Wend")) {
        const VbFormatBlock block = keyword(first, "Loop") ? VB_BLOCK_DO : VB_BLOCK_WHILE;
        if (vb_format_stack_pop_to(stack, &block, 1, &opener, stmt)) *indent = opener;
    } else if (keyword(first, "Else") || keyword(first, "ElseIf")) {
        if (top && top->kind == VB_BLOCK_IF) *indent = top->opener_indent;
    } else if (keyword(first, "Catch") || keyword(first, "Finally")) {
        if (top && top->kind == VB_BLOCK_TRY) *indent = top->opener_indent;
    } else if (keyword(first, "Case")) {
        *indent = vb_format_stack_case(stack, *indent, indent_width);
    } else if (!(keyword(first, "End") && (!second || op(*second, ":")))) {
        return false;
    }
    vb_format_statement_clear(stmt);
    stmt->active = true;
    stmt->base = *indent;
    return true;
}

bool vb_format_modifier(VbLexToken token) {
    static const char *const names[] = {
        "Public", "Private", "Protected", "Friend", "Shared", "Shadows", "Overloads", "Overrides", "Overridable",
        "NotOverridable", "MustInherit", "NotInheritable", "MustOverride", "Partial", "ReadOnly", "WriteOnly",
        "WithEvents", "Widening", "Narrowing", "Default", "Static",
    };
    if (token.kind != VB_LEX_KEYWORD) return word(token, "Async") || word(token, "Iterator");
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (keyword(token, names[i])) return true;
    return false;
}

static size_t skip_prefix(const VbLexTokens *tokens, const int *sig, size_t count,
                          bool *must_override, bool *modified) {
    size_t i = 0;
    while (i < count && op(tokens->items[sig[i]], "<")) {
        int depth = 0;
        size_t j = i;
        for (; j < count; ++j) {
            const VbLexToken token = tokens->items[sig[j]];
            if (op(token, "(")) ++depth;
            if (op(token, ")")) --depth;
            if (!depth && op(token, ">")) break;
        }
        if (j == count) return i;
        i = j + 1;
    }
    while (i < count && vb_format_modifier(tokens->items[sig[i]])) {
        *modified = true;
        if (keyword(tokens->items[sig[i]], "MustOverride")) *must_override = true;
        ++i;
    }
    return i;
}

static bool accessor_follows(const VbLexTokens *tokens, const VbFormatLayout *layout, int line) {
    VbTokenIndices sig = ARRAY_INIT;
    bool found = false;
    for (size_t i = (size_t)line + 1; i < layout->lines.len; ++i) {
        const VbFormatLine row = layout->lines.items[i];
        if (row.inside_token) continue;
        array_clear(&sig);
        for (size_t j = row.first; j < row.first + row.count; ++j) {
            const int index = layout->indices.items[j];
            if (significant_kind(tokens->items[index].kind)) array_push(&sig, index);
        }
        bool ignored_override = false, ignored_modifier = false;
        const size_t head = skip_prefix(tokens, sig.items, sig.len, &ignored_override, &ignored_modifier);
        if (head == sig.len) continue;
        const VbLexToken token = tokens->items[sig.items[head]];
        found = keyword(token, "Get") || keyword(token, "Set");
        break;
    }
    array_free(&sig);
    return found;
}

static bool block_if(const VbLexTokens *tokens, const int *sig, size_t count) {
    int depth = 0;
    for (size_t i = 1; i < count; ++i) {
        const VbLexToken token = tokens->items[sig[i]];
        if (op(token, "(") || op(token, "{")) ++depth;
        if (closer(token)) --depth;
        if (!depth && keyword(token, "Then")) return i + 1 == count;
    }
    return true;
}

VbFormatBlock vb_format_block_open(const VbFormatStack *stack, const VbLexTokens *tokens,
                                   const VbFormatLayout *layout, const int *sig, size_t count, int line) {
    bool must_override = false, modified = false;
    const size_t i = skip_prefix(tokens, sig, count, &must_override, &modified);
    if (i >= count) return VB_BLOCK_NONE;
    const VbLexToken head = tokens->items[sig[i]];
    const VbFormatBlock block = end_block(head);
    switch (block) {
    case VB_BLOCK_NAMESPACE: case VB_BLOCK_MODULE: case VB_BLOCK_CLASS: case VB_BLOCK_STRUCTURE:
    case VB_BLOCK_INTERFACE: case VB_BLOCK_ENUM: case VB_BLOCK_OPERATOR:
        return block;
    case VB_BLOCK_SUB: case VB_BLOCK_FUNCTION:
        return !must_override && !vb_format_stack_in_interface(stack) ? block : VB_BLOCK_NONE;
    case VB_BLOCK_PROPERTY:
        return !must_override && !vb_format_stack_in_interface(stack) && accessor_follows(tokens, layout, line) ?
               block : VB_BLOCK_NONE;
    default: break;
    }
    if (word(head, "Custom") && i + 1 < count && keyword(tokens->items[sig[i + 1]], "Event"))
        return VB_BLOCK_EVENT;
    const VbFormatFrame *top = vb_format_stack_top(stack);
    if (block == VB_BLOCK_ACCESSOR && top) {
        const bool property = keyword(head, "Get") || keyword(head, "Set");
        if (top->kind == (property ? VB_BLOCK_PROPERTY : VB_BLOCK_EVENT)) return VB_BLOCK_ACCESSOR;
    }
    if (i || modified) return VB_BLOCK_NONE;
    switch (block) {
    case VB_BLOCK_IF: return block_if(tokens, sig, count) ? block : VB_BLOCK_NONE;
    case VB_BLOCK_SELECT: case VB_BLOCK_WHILE: case VB_BLOCK_TRY: case VB_BLOCK_USING:
    case VB_BLOCK_WITH: case VB_BLOCK_SYNCLOCK: return block;
    default: break;
    }
    if (keyword(head, "For")) return VB_BLOCK_FOR;
    if (keyword(head, "Do")) return VB_BLOCK_DO;
    return VB_BLOCK_NONE;
}

static bool declaration_prefix(const VbLexTokens *tokens, const int *sig, size_t count) {
    int angle = 0;
    for (size_t i = 0; i < count; ++i) {
        const VbLexToken token = tokens->items[sig[i]];
        if (op(token, "<")) ++angle;
        if (op(token, ">")) --angle;
        if (!angle && !vb_format_modifier(token) && !op(token, ">")) return false;
    }
    return true;
}

static bool lambda_type_token(VbLexToken token) {
    return word_kind(token.kind) || op(token, ".") || op(token, "(") ||
           op(token, ")") || op(token, "?") || op(token, ",");
}

VbFormatBlock vb_format_lambda(const VbLexTokens *tokens, const int *sig, size_t count, bool statement_start) {
    for (size_t i = count; i-- > 0;) {
        const VbLexToken token = tokens->items[sig[i]];
        const bool sub = keyword(token, "Sub");
        if (!sub && !keyword(token, "Function")) continue;
        if (i) {
            const VbLexToken prev = tokens->items[sig[i - 1]];
            if (keyword(prev, "End") || keyword(prev, "Exit") || keyword(prev, "Declare") || keyword(prev, "Delegate"))
                return VB_BLOCK_NONE;
        }
        if (statement_start && declaration_prefix(tokens, sig, i)) return VB_BLOCK_NONE;

        size_t j = i + 1;
        if (j >= count || !op(tokens->items[sig[j]], "(")) return VB_BLOCK_NONE;
        int depth = 0;
        for (; j < count; ++j) {
            const VbLexToken part = tokens->items[sig[j]];
            if (op(part, "(")) ++depth;
            if (op(part, ")") && --depth == 0) break;
        }
        if (j == count) return VB_BLOCK_NONE;
        if (++j < count) {
            if (sub || !keyword(tokens->items[sig[j]], "As")) return VB_BLOCK_NONE;
            for (++j; j < count; ++j)
                if (!lambda_type_token(tokens->items[sig[j]])) return VB_BLOCK_NONE;
        }
        return sub ? VB_BLOCK_LAMBDASUB : VB_BLOCK_LAMBDAFUNCTION;
    }
    return VB_BLOCK_NONE;
}

static bool primitive(VbLexToken token) {
    static const char *const types[] = {
        "Boolean", "Byte", "Char", "Date", "Decimal", "Double", "Integer", "Long", "Object",
        "SByte", "Short", "Single", "String", "UInteger", "ULong", "UShort",
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i)
        if (keyword(token, types[i])) return true;
    return false;
}

static bool option_keyword(VbLexToken token) {
    return word(token, "Strict") || word(token, "Explicit") || word(token, "Infer") || word(token, "Compare");
}

static bool await_operand(VbLexToken token) {
    return token.kind == VB_LEX_IDENTIFIER || op(token, "(") || keyword(token, "Me") ||
           keyword(token, "MyBase") || keyword(token, "New") || keyword(token, "Global") || primitive(token);
}

StrView vb_format_spelling(VbLexToken token, const VbLexToken *prev, const VbLexToken *prev2,
                           const VbLexToken *next) {
    if (prev && member(*prev)) return token.text;
    if (token.kind == VB_LEX_KEYWORD) return sv_from_cstr(token.canon);
    if (token.kind != VB_LEX_IDENTIFIER) return token.text;
    const char *canonical = vb_lex_keyword(token.text);
    if (!canonical) return token.text;
    const StrView name = sv_from_cstr(canonical);
    if (prev && keyword(*prev, "Option") && option_keyword(token)) return name;
    if (prev && prev2 && option_keyword(*prev) && keyword(*prev2, "Option") &&
        (sv_eq_cstr(name, "Off") || sv_eq_cstr(name, "Binary") || sv_eq_cstr(name, "Text"))) return name;
    if (next && (sv_eq_cstr(name, "Async") || sv_eq_cstr(name, "Iterator")) &&
        (keyword(*next, "Sub") || keyword(*next, "Function") || vb_format_modifier(*next))) return name;
    if (next && sv_eq_cstr(name, "Custom") && keyword(*next, "Event")) return name;
    if (prev && sv_eq_cstr(name, "Preserve") && keyword(*prev, "ReDim")) return name;
    if (prev && sv_eq_cstr(name, "Until") && (keyword(*prev, "Do") || keyword(*prev, "Loop"))) return name;
    if (prev && keyword(*prev, "Declare") &&
        (sv_eq_cstr(name, "Ansi") || sv_eq_cstr(name, "Unicode") || sv_eq_cstr(name, "Auto"))) return name;
    if (next && prev && sv_eq_cstr(name, "Key") && op(*next, ".") && (op(*prev, "{") || op(*prev, ","))) return name;
    if (next && prev && sv_eq_cstr(name, "From") && op(*next, "{") && vb_format_operand(prev)) return name;
    if (next && sv_eq_cstr(name, "Await") && !vb_format_operand(prev) && await_operand(*next)) return name;
    if (next && !prev && sv_eq_cstr(name, "Yield") && !op(*next, "=") && !op(*next, ".") && !op(*next, "(")) return name;
    return token.text;
}
