#include "csharp_doc_grammar.h"

#include <string.h>

CsDocNodeKind cs_doc_node_kind(CsSyntaxKind token) {
    switch (token) {
        case CS_SYNTAX_KIND_XmlTextLiteralToken:
        case CS_SYNTAX_KIND_XmlTextLiteralNewLineToken:
        case CS_SYNTAX_KIND_XmlEntityLiteralToken:
            return CS_DOC_TEXT;
        case CS_SYNTAX_KIND_LessThanToken: return CS_DOC_ELEMENT;
        case CS_SYNTAX_KIND_XmlCommentStartToken: return CS_DOC_COMMENT;
        case CS_SYNTAX_KIND_XmlCDataStartToken: return CS_DOC_CDATA;
        case CS_SYNTAX_KIND_XmlProcessingInstructionStartToken: return CS_DOC_INSTRUCTION;
        default: return CS_DOC_STOP;
    }
}

bool cs_doc_node_boundary(CsSyntaxKind token) {
    switch (token) {
        case CS_SYNTAX_KIND_LessThanToken:
        case CS_SYNTAX_KIND_LessThanSlashToken:
        case CS_SYNTAX_KIND_XmlCommentStartToken:
        case CS_SYNTAX_KIND_XmlCDataStartToken:
        case CS_SYNTAX_KIND_XmlProcessingInstructionStartToken:
        case CS_SYNTAX_KIND_GreaterThanToken:
        case CS_SYNTAX_KIND_SlashGreaterThanToken:
        case CS_SYNTAX_KIND_EndOfDocumentationCommentToken:
            return true;
        default:
            return false;
    }
}

void cs_doc_parse_nodes(const CsDocNodeOps* ops, void* parser, void* list) {
    for (;;) {
        const CsDocNodeKind kind = cs_doc_node_kind(ops->current(parser));
        if (kind == CS_DOC_STOP) return;
        void* node = ops->parse(parser, kind);
        if (!node) return;
        ops->append(list, node);
    }
}

void cs_doc_parse_element(const CsDocElementOps* ops, void* context, CsDocElement* result) {
    *result = (CsDocElement){0};
    result->open = ops->eat(context, CS_SYNTAX_KIND_LessThanToken, true);
    ops->mode(context, true);
    result->name = ops->name(context);
    if (ops->space(result->open, result->name)) {
        result->name = ops->diagnose(context, result->name, CS_DOC_TAG_SPACE, NULL);
    }
    ops->attributes(context, &result->name);
    if (ops->current(context) != CS_SYNTAX_KIND_GreaterThanToken) {
        result->close = ops->eat(context, CS_SYNTAX_KIND_SlashGreaterThanToken, false);
        if (ops->missing(result->close) && !ops->missing(result->name)) {
            result->close = ops->diagnose(context, result->close, CS_DOC_TAG_MISSING_CLOSE, result->name);
        }
        ops->restore(context);
        return;
    }

    result->close = ops->eat(context, CS_SYNTAX_KIND_None, true);
    ops->mode(context, false);
    ops->children(context);
    result->end_open = ops->eat(context, CS_SYNTAX_KIND_LessThanSlashToken, false);
    if (ops->missing(result->end_open)) {
        ops->restore(context);
        result->end_open = ops->diagnose(context, result->end_open, CS_DOC_TAG_MISSING_END, result->name);
        result->end_name = ops->missing_name();
        result->end_close = ops->missing_token(CS_SYNTAX_KIND_GreaterThanToken);
    } else {
        ops->mode(context, true);
        result->end_name = ops->name(context);
        if (ops->space(result->end_open, result->end_name)) {
            result->end_name = ops->diagnose(context, result->end_name, CS_DOC_TAG_SPACE, NULL);
        }
        if (!ops->missing(result->end_name) && !ops->matches(result->name, result->end_name)) {
            result->end_name = ops->diagnose(context, result->end_name, CS_DOC_TAG_MISMATCH, result->name);
        }
        if (ops->current(context) != CS_SYNTAX_KIND_GreaterThanToken) ops->recover(context, &result->end_name);
        result->end_close = ops->eat(context, CS_SYNTAX_KIND_GreaterThanToken, true);
    }
    ops->restore(context);
}

static bool text_equals(CsFactText text, const char16_t* expected, size_t length) {
    return text.length == length && (!length || memcmp(text.data, expected, length * sizeof(*expected)) == 0);
}

typedef struct {
    CsFactText spelling;
    bool leading_space;
} DocKnownToken;

static const DocKnownToken known_tokens[] = {
#define DOC_TOKEN(text, space) {{text, sizeof(text) / sizeof(char16_t) - 1}, space}
    DOC_TOKEN(u"see", false),
    DOC_TOKEN(u"code", false),
    DOC_TOKEN(u"list", false),
    DOC_TOKEN(u"param", false),
    DOC_TOKEN(u"value", false),
    DOC_TOKEN(u"example", false),
    DOC_TOKEN(u"include", false),
    DOC_TOKEN(u"remarks", false),
    DOC_TOKEN(u"seealso", false),
    DOC_TOKEN(u"summary", false),
    DOC_TOKEN(u"exception", false),
    DOC_TOKEN(u"typeparam", false),
    DOC_TOKEN(u"permission", false),
    // The original lookup never returned the cached typeparamref token.
    DOC_TOKEN(u"cref", true),
    DOC_TOKEN(u"file", true),
    DOC_TOKEN(u"name", true),
    DOC_TOKEN(u"path", true),
    DOC_TOKEN(u"type", true),
#undef DOC_TOKEN
};

_Static_assert(sizeof(known_tokens) / sizeof(known_tokens[0]) == CS_DOC_KNOWN_TOKEN_COUNT, "XML token count");

int cs_doc_known_token(CsFactText text, bool leading_space) {
    for (int i = 0; i < CS_DOC_KNOWN_TOKEN_COUNT; ++i) {
        const DocKnownToken entry = known_tokens[i];
        if (entry.leading_space == leading_space && text_equals(text, entry.spelling.data, entry.spelling.length)) {
            return i;
        }
    }
    return -1;
}

CsFactText cs_doc_known_spelling(int index, bool* leading_space) {
    *leading_space = known_tokens[index].leading_space;
    return known_tokens[index].spelling;
}

CsSyntaxKind cs_doc_quote_kind(CsSyntaxKind current) {
    return current == CS_SYNTAX_KIND_SingleQuoteToken ? current : CS_SYNTAX_KIND_DoubleQuoteToken;
}

bool cs_doc_name_equal(CsFactText start, CsFactText end) {
    return text_equals(start, end.data, end.length);
}

static void* check_name_spacing(const CsDocNameOps* ops, void* context, const void* left, void* right) {
    const int width = ops->trivia_width(left, true) + ops->trivia_width(right, false);
    return width > 0 ? ops->space_error(context, right, width) : right;
}

void* cs_doc_parse_name(const CsDocNameOps* ops, void* context) {
    void* identifier = ops->eat(context, CS_SYNTAX_KIND_IdentifierToken);
    void* prefix = NULL;
    if (ops->current(context) == CS_SYNTAX_KIND_ColonToken) {
        void* colon = ops->eat(context, CS_SYNTAX_KIND_None);
        colon = check_name_spacing(ops, context, identifier, colon);
        prefix = ops->prefix(identifier, colon);
        identifier = ops->eat(context, CS_SYNTAX_KIND_IdentifierToken);
        identifier = check_name_spacing(ops, context, colon, identifier);
    }
    return ops->name(prefix, identifier);
}

void cs_doc_parse_attributes(const CsDocAttributeOps* ops, void* context, void** element) {
    for (;;) {
        if (ops->current(context) == CS_SYNTAX_KIND_IdentifierToken) {
            void* attribute = ops->parse(context, *element);
            const CsFactText name = ops->name(context, attribute);
            const size_t count = ops->seen_count(context);
            bool duplicate = false;
            for (size_t i = 0; i < count; ++i) {
                const CsFactText seen = ops->seen_name(context, i);
                if (text_equals(name, seen.data, seen.length)) {
                    duplicate = true;
                    break;
                }
            }
            ops->append(context, attribute, duplicate);
        } else if (!ops->recover(context, element)) {
            return;
        }
    }
}

bool cs_doc_attribute_recovery_stop(CsSyntaxKind kind) {
    switch (kind) {
        case CS_SYNTAX_KIND_GreaterThanToken:
        case CS_SYNTAX_KIND_SlashGreaterThanToken:
        case CS_SYNTAX_KIND_LessThanToken:
        case CS_SYNTAX_KIND_LessThanSlashToken:
        case CS_SYNTAX_KIND_EndOfDocumentationCommentToken:
        case CS_SYNTAX_KIND_EndOfFileToken:
            return true;
        default:
            return false;
    }
}

bool cs_doc_skip_tokens(bool (*unexpected)(void*), bool (*abort)(void*),
                        void (*consume)(void*, bool first), void* context) {
    bool first = true;
    while (unexpected(context)) {
        if (abort(context)) return false;
        consume(context, first);
        first = false;
    }
    return !first;
}

bool cs_doc_supports_name_attribute(CsFactText local_name) {
    return text_equals(local_name, u"param", 5) || text_equals(local_name, u"paramref", 8) ||
           text_equals(local_name, u"typeparam", 9) || text_equals(local_name, u"typeparamref", 12);
}

bool cs_doc_non_ascii_quote(CsFactText text) {
    return text.length == 1 && cs_fact_is_non_ascii_quotation_mark(text.data[0]);
}

void cs_doc_parse_attribute_value(const CsDocAttributeValueOps* ops, void* context, CsDocAttributeKind kind,
                                  CsDocAttributeValue* result) {
    result->start = ops->start_quote(context);
    const CsSyntaxKind quote = ops->kind(result->start);
    if (kind == CS_DOC_ATTR_TEXT && ops->missing_without_text(result->start)) {
        result->value = NULL;
        result->end = ops->missing_quote(quote);
        return;
    }
    ops->enter(context, kind, quote == CS_SYNTAX_KIND_SingleQuoteToken);
    result->value = ops->value(context, kind);
    ops->leave(context);
    result->end = ops->end_quote(context, quote);
}

CsDocAttributeKind cs_doc_attribute_kind(CsFactText name, bool prefixed, CsFactText element, bool element_prefixed) {
    if (prefixed) return CS_DOC_ATTR_TEXT;
    if (text_equals(name, u"cref", 4)) return CS_DOC_ATTR_CREF;
    if (!element_prefixed && text_equals(name, u"name", 4) && cs_doc_supports_name_attribute(element)) {
        return CS_DOC_ATTR_NAME;
    }
    return CS_DOC_ATTR_TEXT;
}

void cs_doc_parse_text(CsDocTextRun run, CsSyntaxKind (*current)(void*),
                       void (*consume)(void*, CsDocTextIssue), void* context) {
    for (;;) {
        const CsSyntaxKind kind = current(context);
        const bool literal = kind == CS_SYNTAX_KIND_XmlTextLiteralToken ||
                             kind == CS_SYNTAX_KIND_XmlTextLiteralNewLineToken;
        if (run == CS_DOC_RUN_ATTRIBUTE && kind == CS_SYNTAX_KIND_LessThanToken) {
            consume(context, CS_DOC_TEXT_LESS_THAN);
        } else if (run == CS_DOC_RUN_COMMENT && kind == CS_SYNTAX_KIND_MinusMinusToken) {
            consume(context, CS_DOC_TEXT_DOUBLE_HYPHEN);
        } else if (literal ||
                   ((run == CS_DOC_RUN_TEXT || run == CS_DOC_RUN_ATTRIBUTE) &&
                    kind == CS_SYNTAX_KIND_XmlEntityLiteralToken) ||
                   (run == CS_DOC_RUN_REMAINDER && kind != CS_SYNTAX_KIND_EndOfDocumentationCommentToken)) {
            consume(context, CS_DOC_TEXT_OK);
        } else {
            return;
        }
    }
}

bool cs_doc_attribute_end(CsSyntaxKind kind, CsFactText text, bool single_quote, bool double_quote) {
    switch (kind) {
        case CS_SYNTAX_KIND_SingleQuoteToken: return single_quote;
        case CS_SYNTAX_KIND_DoubleQuoteToken: return double_quote;
        case CS_SYNTAX_KIND_EndOfFileToken:
        case CS_SYNTAX_KIND_EndOfDocumentationCommentToken:
            return true;
        case CS_SYNTAX_KIND_BadToken:
            // A literal '<' can start a new XML element even inside a malformed attribute.
            return text_equals(text, u"<", 1) || cs_doc_non_ascii_quote(text);
        default:
            return false;
    }
}

static bool cref_character(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_XmlTextLiteralToken || kind == CS_SYNTAX_KIND_XmlEntityLiteralToken;
}

bool cs_doc_cref_prefix(CsSyntaxKind kind, CsFactText value, CsSyntaxKind quote) {
    if (!cref_character(kind) || text_equals(value, u":", 1)) return false;
    const CsFactText spelling = cs_fact_kind_text(quote);
    return !text_equals(value, spelling.data, spelling.length);
}

bool cs_doc_cref_colon(CsSyntaxKind kind, CsFactText value) {
    return cref_character(kind) && text_equals(value, u":", 1);
}

static bool cref_ref_kind(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_RefKeyword || kind == CS_SYNTAX_KIND_InKeyword ||
           kind == CS_SYNTAX_KIND_OutKeyword;
}

static bool possible_cref_parameter(CsSyntaxKind kind) {
    return cref_ref_kind(kind) || kind == CS_SYNTAX_KIND_IdentifierToken || cs_fact_is_predefined_type(kind);
}

bool cs_doc_parse_cref_parameters(const CsDocCrefListOps* ops, void* context, bool bracketed,
                                  void** open, void** close) {
    const CsSyntaxKind open_kind = bracketed ? CS_SYNTAX_KIND_OpenBracketToken : CS_SYNTAX_KIND_OpenParenToken;
    const CsSyntaxKind close_kind = bracketed ? CS_SYNTAX_KIND_CloseBracketToken : CS_SYNTAX_KIND_CloseParenToken;
    if (ops->current(context) != open_kind) return false;
    *open = ops->eat(context, open_kind);

    CsSyntaxKind kind = ops->current(context);
    while (kind == CS_SYNTAX_KIND_CommaToken || possible_cref_parameter(kind)) {
        ops->add(context, ops->parameter(context), false);
        if (ops->current(context) != close_kind) {
            void* comma = ops->eat(context, CS_SYNTAX_KIND_CommaToken);
            if (!ops->missing(comma) || possible_cref_parameter(ops->current(context))) {
                ops->add(context, comma, true);
            }
        }
        kind = ops->current(context);
    }

    // Remaining invalid tokens are handled by cref-level recovery.
    *close = ops->eat(context, close_kind);
    return true;
}

void cs_doc_parse_cref_arguments(const CsDocCrefArgumentOps* ops, void* context, bool identifiers_only,
                                 void** open, void** close) {
    *open = ops->eat(context, CS_SYNTAX_KIND_None);
    for (;;) {
        void* type = ops->type(context, identifiers_only);
        if (identifiers_only && ops->node_kind(type) != CS_SYNTAX_KIND_IdentifierName) {
            type = ops->invalid_type(context, type);
        }
        ops->add(context, type, false);

        const CsSyntaxKind kind = ops->current(context);
        if (kind != CS_SYNTAX_KIND_CommaToken && kind != CS_SYNTAX_KIND_IdentifierToken &&
            !cs_fact_is_predefined_type(kind)) {
            break;
        }
        ops->add(context, ops->eat(context, CS_SYNTAX_KIND_CommaToken), true);
    }
    *close = ops->eat(context, CS_SYNTAX_KIND_GreaterThanToken);
}

void* cs_doc_parse_cref_suffix(const CsDocCrefSuffixOps* ops, void* context, void* type) {
    if (ops->current(context) == CS_SYNTAX_KIND_QuestionToken) {
        type = ops->wrap(type, ops->eat(context, CS_SYNTAX_KIND_None), CS_SYNTAX_KIND_QuestionToken);
    }
    while (ops->current(context) == CS_SYNTAX_KIND_AsteriskToken) {
        type = ops->wrap(type, ops->eat(context, CS_SYNTAX_KIND_None), CS_SYNTAX_KIND_AsteriskToken);
    }
    if (ops->current(context) != CS_SYNTAX_KIND_OpenBracketToken) return type;

    ops->begin_array(context);
    do {
        void* open = ops->eat(context, CS_SYNTAX_KIND_None);
        ops->begin_rank(context);
        while (ops->current(context) == CS_SYNTAX_KIND_CommaToken) {
            ops->dimension(context, ops->eat(context, CS_SYNTAX_KIND_None));
        }
        ops->dimension(context, NULL);
        void* close = ops->eat(context, CS_SYNTAX_KIND_CloseBracketToken);
        ops->end_rank(context, open, close);
    } while (ops->current(context) == CS_SYNTAX_KIND_OpenBracketToken);

    return ops->end_array(context, type);
}

static bool trailing_member(const CsDocCrefTypeOps* ops, void* context, const void* name, bool check_for_member) {
    return check_for_member && (ops->missing(name) || ops->peek(context, 0) != CS_SYNTAX_KIND_DotToken);
}

void* cs_doc_parse_cref_type(const CsDocCrefTypeOps* ops, void* context, bool identifiers_only,
                             bool check_for_member) {
    const CsSyntaxKind kind = ops->peek(context, 0);
    if (cs_fact_is_predefined_type(kind)) return ops->predefined(ops->eat(context));

    void* left;
    if (kind == CS_SYNTAX_KIND_IdentifierToken && ops->peek(context, 1) == CS_SYNTAX_KIND_ColonColonToken) {
        void* alias = ops->alias(ops->eat(context));
        void* delimiter = ops->eat(context);
        void* name = ops->name(context, identifiers_only);
        left = ops->qualified(alias, delimiter, name, true);
    } else {
        ops->save(context);
        left = ops->name(context, identifiers_only);
        const bool rewind = trailing_member(ops, context, left, check_for_member);
        ops->release(context, rewind);
        if (rewind) return NULL;
    }

    while (ops->peek(context, 0) == CS_SYNTAX_KIND_DotToken) {
        ops->save(context);
        void* dot = ops->eat(context);
        void* right = ops->name(context, identifiers_only);
        const bool rewind = trailing_member(ops, context, right, check_for_member);
        ops->release(context, rewind);
        if (rewind) break;
        left = ops->qualified(left, dot, right, false);
    }
    return left;
}

void* cs_doc_parse_cref(const CsDocCrefOps* ops, void* context) {
    void* type = ops->type(context);
    void* result;
    if (!type) {
        result = ops->member(context);
    } else if (ops->at_end(context)) {
        result = ops->make(CS_SYNTAX_KIND_TypeCref, type, NULL, NULL);
    } else if (ops->kind(type) != CS_SYNTAX_KIND_QualifiedName &&
               ops->current(context) == CS_SYNTAX_KIND_OpenParenToken) {
        result = ops->make(CS_SYNTAX_KIND_NameMemberCref, type, NULL, ops->parameters(context));
    } else {
        void* dot = ops->dot(context);
        void* member = ops->member(context);
        result = ops->make(CS_SYNTAX_KIND_QualifiedCref, type, dot, member);
    }

    const bool needs_warning = !ops->at_end(context) || ops->diagnostics(result);
    if (!ops->at_end(context)) result = ops->recover(context, result);
    if (needs_warning) result = ops->warn(context, result);
    return result;
}

CsSyntaxKind cs_doc_cref_member_kind(CsSyntaxKind token, CsSyntaxKind contextual_kind) {
    switch (token) {
        case CS_SYNTAX_KIND_ThisKeyword: return CS_SYNTAX_KIND_IndexerMemberCref;
        case CS_SYNTAX_KIND_OperatorKeyword: return CS_SYNTAX_KIND_OperatorMemberCref;
        case CS_SYNTAX_KIND_ExplicitKeyword:
        case CS_SYNTAX_KIND_ImplicitKeyword: return CS_SYNTAX_KIND_ConversionOperatorMemberCref;
        case CS_SYNTAX_KIND_IdentifierToken:
            if (contextual_kind == CS_SYNTAX_KIND_ExtensionKeyword) return CS_SYNTAX_KIND_ExtensionMemberCref;
            break;
        default:
            break;
    }
    return CS_SYNTAX_KIND_NameMemberCref;
}

void cs_doc_parse_extension(const CsDocExtensionOps* ops, void* context, CsDocExtension* result) {
    *result = (CsDocExtension){0};
    result->identifier = ops->eat(context);
    if (ops->current(context) == CS_SYNTAX_KIND_LessThanToken) result->arguments = ops->arguments(context);
    if (ops->current(context) == CS_SYNTAX_KIND_OpenParenToken) result->parameters = ops->parameters(context);
    if (!result->parameters || ops->current(context) != CS_SYNTAX_KIND_DotToken) return;

    result->dot = ops->eat(context);
    result->member = ops->member(context);
    if (ops->kind(result->member) == CS_SYNTAX_KIND_ExtensionMemberCref) {
        result->member = ops->misplaced(context, result->member);
    }
}

static CsSyntaxKind compound_operator(CsSyntaxKind kind) {
    switch (kind) {
        case CS_SYNTAX_KIND_PlusToken: return CS_SYNTAX_KIND_PlusEqualsToken;
        case CS_SYNTAX_KIND_MinusToken: return CS_SYNTAX_KIND_MinusEqualsToken;
        case CS_SYNTAX_KIND_AsteriskToken: return CS_SYNTAX_KIND_AsteriskEqualsToken;
        case CS_SYNTAX_KIND_SlashToken: return CS_SYNTAX_KIND_SlashEqualsToken;
        case CS_SYNTAX_KIND_PercentToken: return CS_SYNTAX_KIND_PercentEqualsToken;
        case CS_SYNTAX_KIND_AmpersandToken: return CS_SYNTAX_KIND_AmpersandEqualsToken;
        case CS_SYNTAX_KIND_BarToken: return CS_SYNTAX_KIND_BarEqualsToken;
        case CS_SYNTAX_KIND_CaretToken: return CS_SYNTAX_KIND_CaretEqualsToken;
        case CS_SYNTAX_KIND_LessThanLessThanToken: return CS_SYNTAX_KIND_LessThanLessThanEqualsToken;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanToken: return CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken;
        case CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken: return CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken;
        default: return CS_SYNTAX_KIND_None;
    }
}

void* cs_doc_parse_operator(const CsDocOperatorOps* ops, void* context) {
    CsSyntaxKind kind = ops->current(context);
    void* token;
    if (cs_fact_is_any_overloadable_operator(kind)) {
        token = ops->eat(context);
    } else {
        const bool skip = cs_fact_is_unary_operator_declaration_token(kind) ||
                          cs_fact_is_binary_expression_operator_token(kind);
        token = ops->invalid(context, skip);
    }

    // Bare greater-than tokens also close generic arguments. Join only adjacent tokens.
    if (ops->kind(token) == CS_SYNTAX_KIND_GreaterThanToken && ops->adjacent(context, token)) {
        kind = ops->current(context);
        if (kind == CS_SYNTAX_KIND_GreaterThanToken) {
            void* second = ops->eat(context);
            kind = ops->current(context);
            if (ops->adjacent(context, second) &&
                (kind == CS_SYNTAX_KIND_GreaterThanToken || kind == CS_SYNTAX_KIND_GreaterThanEqualsToken)) {
                void* third = ops->eat(context);
                const CsSyntaxKind joined = kind == CS_SYNTAX_KIND_GreaterThanToken
                                                ? CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanToken
                                                : CS_SYNTAX_KIND_GreaterThanGreaterThanGreaterThanEqualsToken;
                token = ops->combine(joined, token, second, third);
            } else {
                token = ops->combine(CS_SYNTAX_KIND_GreaterThanGreaterThanToken, token, second, NULL);
            }
        } else if (kind == CS_SYNTAX_KIND_EqualsToken || kind == CS_SYNTAX_KIND_GreaterThanEqualsToken) {
            const CsSyntaxKind joined = kind == CS_SYNTAX_KIND_EqualsToken ? CS_SYNTAX_KIND_GreaterThanEqualsToken
                                                                          : CS_SYNTAX_KIND_GreaterThanGreaterThanEqualsToken;
            token = ops->combine(joined, token, ops->eat(context), NULL);
        }
    }

    const CsSyntaxKind compound = compound_operator(ops->kind(token));
    if (compound != CS_SYNTAX_KIND_None && ops->adjacent(context, token) &&
        ops->current(context) == CS_SYNTAX_KIND_EqualsToken) {
        token = ops->combine(compound, token, ops->eat(context), NULL);
    }
    return token;
}

void* cs_doc_parse_checked(const CsDocConversionOps* ops, void* context, void** keyword) {
    switch (ops->current(context)) {
        case CS_SYNTAX_KIND_CheckedKeyword:
            return ops->eat(context, CS_SYNTAX_KIND_None);
        case CS_SYNTAX_KIND_UncheckedKeyword:
            *keyword = ops->misplaced(context, *keyword, ops->eat(context, CS_SYNTAX_KIND_None));
            break;
        default:
            break;
    }
    return NULL;
}

void cs_doc_parse_conversion(const CsDocConversionOps* ops, void* context, CsDocConversion* result) {
    result->direction = ops->eat(context, CS_SYNTAX_KIND_None);
    result->keyword = ops->eat(context, CS_SYNTAX_KIND_OperatorKeyword);
    result->checked_token = cs_doc_parse_checked(ops, context, &result->keyword);
    result->type = ops->type(context);
    result->parameters = ops->parameters(context);
}

void* cs_doc_parse_comment(const CsDocCommentOps* ops, void* context, bool delimited, bool* terminated) {
    ops->nodes(context);
    const CsSyntaxKind kind = ops->current(context);
    if (kind != CS_SYNTAX_KIND_EndOfDocumentationCommentToken) {
        ops->remainder(context, kind == CS_SYNTAX_KIND_LessThanSlashToken);
    }
    void* end = ops->end(context);
    *terminated = !delimited || text_equals(ops->last_trivia(context, end), u"*/", 2);
    return end;
}

void cs_doc_parse_section(const CsDocSectionOps* ops, void* context, CsDocNodeKind section, CsDocSection* result) {
    CsSyntaxKind start_kind;
    CsSyntaxKind end_kind;
    switch (section) {
        case CS_DOC_COMMENT:
            start_kind = CS_SYNTAX_KIND_XmlCommentStartToken;
            end_kind = CS_SYNTAX_KIND_XmlCommentEndToken;
            break;
        case CS_DOC_CDATA:
            start_kind = CS_SYNTAX_KIND_XmlCDataStartToken;
            end_kind = CS_SYNTAX_KIND_XmlCDataEndToken;
            break;
        default:
            start_kind = CS_SYNTAX_KIND_XmlProcessingInstructionStartToken;
            end_kind = CS_SYNTAX_KIND_XmlProcessingInstructionEndToken;
            break;
    }

    result->start = ops->eat(context, start_kind);
    result->name = NULL;
    if (section == CS_DOC_INSTRUCTION) {
        ops->enter(context, section, true);
        result->name = ops->name(context);
    }
    ops->enter(context, section, false);
    result->text = ops->text(context, section == CS_DOC_COMMENT ? CS_DOC_RUN_COMMENT : CS_DOC_RUN_RAW);
    result->end = ops->eat(context, end_kind);
    ops->restore(context);
}

void cs_doc_parse_cref_parameter(const CsDocCrefParameterOps* ops, void* context, CsDocCrefParameter* result) {
    *result = (CsDocCrefParameter){0};
    const CsSyntaxKind kind = ops->current(context);
    if (cref_ref_kind(kind)) {
        result->ref_kind = ops->eat(context);
        if (ops->current(context) == CS_SYNTAX_KIND_ReadOnlyKeyword) {
            void* modifier = ops->eat(context);
            if (kind == CS_SYNTAX_KIND_RefKeyword) result->readonly_token = modifier;
            else result->ref_kind = ops->misplaced(context, result->ref_kind, modifier);
        }
    }
    result->type = ops->type(context);
}

bool cs_doc_attribute_has_value(bool equals_missing, CsSyntaxKind next) {
    return !equals_missing || next == CS_SYNTAX_KIND_SingleQuoteToken || next == CS_SYNTAX_KIND_DoubleQuoteToken;
}

void* cs_doc_recover_value(const CsDocValueRecoveryOps* ops, void* context, void* node) {
    if (ops->at_end(context)) return node;
    do {
        ops->skip(context);
    } while (!ops->at_end(context));
    return ops->attach(context, node);
}
