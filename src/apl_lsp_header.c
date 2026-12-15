#include "apl_lsp_header.h"

typedef struct HeaderItem {
    const AplToken *name;
    StrView left_operand, right_operand;
    bool optional, is_operator;
} HeaderItem;

static AplTok kind_at(const AplToken *tokens, size_t count, size_t i) {
    return i < count ? tokens[i].kind : APL_TOK_UNKNOWN;
}

static size_t parse_result(AplTradfnHeader *header, const AplToken *tokens, size_t count, size_t p) {
    const AplTok kind = kind_at(tokens, count, p);
    if (kind == APL_TOK_NAME && kind_at(tokens, count, p + 1) == APL_TOK_ASSIGN) {
        header->result = str_from(tokens[p].text);
        return p + 2;
    }
    if (kind == APL_TOK_LBRACE && kind_at(tokens, count, p + 1) == APL_TOK_NAME &&
        kind_at(tokens, count, p + 2) == APL_TOK_RBRACE && kind_at(tokens, count, p + 3) == APL_TOK_ASSIGN) {
        header->result = str_from(tokens[p + 1].text);
        header->shy_result = true;
        return p + 4;
    }
    if (kind == APL_TOK_LPAREN) {
        size_t end = p + 1;
        while (kind_at(tokens, count, end) == APL_TOK_NAME) end++;
        if (end > p + 1 && kind_at(tokens, count, end) == APL_TOK_RPAREN &&
            kind_at(tokens, count, end + 1) == APL_TOK_ASSIGN) {
            str_push(&header->result, '(');
            for (size_t i = p + 1; i < end; i++) {
                if (i > p + 1) str_push(&header->result, ' ');
                str_append(&header->result, tokens[i].text);
            }
            str_push(&header->result, ')');
            return end + 2;
        }
    }
    return p;
}

static size_t parse_item(const AplToken *tokens, size_t count, size_t p, HeaderItem *item) {
    const AplTok kind = kind_at(tokens, count, p);
    if (kind == APL_TOK_NAME) {
        item->name = &tokens[p];
        return p + 1;
    }
    if (kind == APL_TOK_LBRACE && kind_at(tokens, count, p + 1) == APL_TOK_NAME &&
        kind_at(tokens, count, p + 2) == APL_TOK_RBRACE) {
        item->name = &tokens[p + 1];
        item->optional = true;
        return p + 3;
    }
    if (kind == APL_TOK_LPAREN && kind_at(tokens, count, p + 1) == APL_TOK_NAME &&
        kind_at(tokens, count, p + 2) == APL_TOK_NAME) {
        const AplTok right = kind_at(tokens, count, p + 3);
        const bool dyadic = right == APL_TOK_NAME && kind_at(tokens, count, p + 4) == APL_TOK_RPAREN;
        if (right == APL_TOK_RPAREN || dyadic) {
            item->name = &tokens[p + 2];
            item->left_operand = tokens[p + 1].text;
            item->is_operator = true;
            if (dyadic) item->right_operand = tokens[p + 3].text;
            return p + (dyadic ? 5 : 4);
        }
    }
    return p;
}

static StrView argument_name(const HeaderItem *item) {
    return item->is_operator ? (StrView){0} : item->name->text;
}

AplTradfnHeader apl_lsp_parse_tradfn_header(const AplToken *tokens, size_t count, size_t from) {
    AplTradfnHeader header = {0};
    size_t p = parse_result(&header, tokens, count, from);
    HeaderItem items[3] = {0};
    size_t len = 0;
    bool bad = false;
    while (p < count && tokens[p].kind != APL_TOK_SEMICOLON) {
        HeaderItem item = {0};
        const size_t next = parse_item(tokens, count, p, &item);
        if (next == p) {
            bad = true;
            break;
        }
        if (len < sizeof(items) / sizeof(*items)) items[len] = item;
        len++;
        p = next;
    }

    const HeaderItem *name = NULL;
    if (!bad && len > 0 && len <= 3) {
        name = &items[len == 3 ? 1 : 0];
        if (len > 1) header.right = argument_name(&items[len - 1]);
        if (len == 3) {
            header.left = argument_name(&items[0]);
            header.left_optional = items[0].optional;
        }
        header.name_token = name->name;
    }
    const bool malformed = !name || name->optional || (len >= 2 && items[len - 1].is_operator) ||
                           (len == 3 && items[0].is_operator);
    if (malformed) {
        array_push(&header.issues, ((AplHeaderIssue){APL_HEADER_MALFORMED, from < count ? from : 0}));
        // Keep a definition so that the closing ∇ still closes this header.
        header.name = SV_LIT("?");
    } else {
        header.name = name->name->text;
        header.is_operator = name->is_operator;
        header.left_operand = name->left_operand;
        header.right_operand = name->right_operand;
    }

    while (p < count && tokens[p].kind == APL_TOK_SEMICOLON) {
        const AplTok next = kind_at(tokens, count, p + 1);
        if (next == APL_TOK_NAME || next == APL_TOK_SYS_NAME) {
            strlist_push(&header.locals, tokens[p + 1].text);
            if (next == APL_TOK_SYS_NAME)
                array_push(&header.issues, ((AplHeaderIssue){APL_HEADER_SYSTEM_LOCAL, p + 1}));
            p += 2;
        } else {
            array_push(&header.issues, ((AplHeaderIssue){APL_HEADER_EXPECTED_LOCAL, p}));
            p++;
        }
    }
    if (p < count && !malformed)
        array_push(&header.issues, ((AplHeaderIssue){APL_HEADER_UNEXPECTED_TOKEN, p}));
    return header;
}

void apl_lsp_tradfn_header_free(AplTradfnHeader *header) {
    str_free(&header->result);
    strlist_free(&header->locals);
    array_free(&header->issues);
    *header = (AplTradfnHeader){0};
}
