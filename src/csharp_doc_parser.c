// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

#include <stdio.h>
static CsGreenDiagnostic xml_error(int offset, int width, CsXmlParseErrorCode code, CsErrorArgs args) {
    CsGreenDiagnostic d = {.offset = offset, .width = width, .code = CS_ERROR_WRN_XMLParseError};
    d.args[d.arg_count++] = cs_xml_error_name(code);
    for (size_t i = 0; i < args.len && d.arg_count < 4; ++i)
        d.args[d.arg_count++] = cs_text_copy(args.items[i]);
    return d;
}
static CsGreenDiagnostic error_override(int offset, int width, CsGreenDiagnostic inner, CsGreenText number) {
    return cs_base_make_error_span(offset, width, CS_ERROR_WRN_ErrorOverride,
                                   (CsErrorArgs){.items = {cs_diagnostic_message(inner), number}, .len = 2});
}
CsGreenNode *cs_xml_lookup_token(CsLexer *self, CsGreenText text, CsSyntaxBuilder *leading) {
    if (leading) {
        if (leading->count != 1) return NULL;
        CsGreenNode *first = ((CsGreenNode **)leading->data)[0];
        if (first->type != CS_GREEN_TRIVIA || first->kind != CS_SYNTAX_KIND_WhitespaceTrivia ||
            !cs_text_equal(first->text, CS_TEXT(u" ")))
            return NULL;
    }
    int index = cs_doc_known_token(cs_fact_text(text), leading != NULL);
    if (index < 0) return NULL;
    if (!self->xml_tokens[index])
        self->xml_tokens[index] =
            cs_identifier_token(CS_SYNTAX_KIND_None, leading ? cs_green_space() : NULL, text, text, NULL);
    return self->xml_tokens[index];
}
void cs_document_re_initialize(CsParser *self, CsLexerMode modeflags) {
    cs_base_re_initialize(self);
    cs_base_set_mode(self, CS_LEXER_MODE_XmlDocComment | CS_LEXER_MODE_XmlDocCommentLocationStart | modeflags);
    self->_isDelimited = (modeflags & CS_LEXER_MODE_XmlDocCommentStyleDelimited) != CS_LEXER_MODE_None;
}

CsLexerMode cs_document_swap_mode(CsParser *self, CsLexerMode mode) {
    CsLexerMode tmp = cs_base_mode(self);
    cs_base_set_mode(self,
                     mode | (tmp & (CS_LEXER_MODE_MaskXmlDocCommentLocation | CS_LEXER_MODE_MaskXmlDocCommentStyle)));
    return tmp;
}

void cs_document_reset_mode(CsParser *self, CsLexerMode mode) {
    cs_base_set_mode(self, mode);
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *nodes;
    CsGreenText ending;
} DocumentParseDocumentationCommentState;

static void document_parse_documentation_comment_nodes(void *context) {
    DocumentParseDocumentationCommentState *state = ((DocumentParseDocumentationCommentState *)context);
    cs_document_parse_xml_nodes(state->parser, state->nodes);
}

static CsSyntaxKind document_parse_documentation_comment_current(void *context) {
    return cs_base_current_token(((DocumentParseDocumentationCommentState *)context)->parser)->kind;
}

static void document_parse_documentation_comment_remainder(void *context, bool endTag) {
    DocumentParseDocumentationCommentState *state = ((DocumentParseDocumentationCommentState *)context);
    cs_document_parse_remainder(state->parser, state->nodes, endTag);
}

static void *document_parse_documentation_comment_end(void *context) {
    return cs_base_eat_token_kind(((DocumentParseDocumentationCommentState *)context)->parser,
                                  CS_SYNTAX_KIND_EndOfDocumentationCommentToken);
}

static CsFactText document_parse_documentation_comment_last_trivia(void *context, void *end) {
    DocumentParseDocumentationCommentState *state = ((DocumentParseDocumentationCommentState *)context);
    CsGreenNode *trivia = ((CsGreenNode *)end)->leading;
    if (cs_list_count(trivia) > 0) state->ending = cs_node_string(cs_list_at(trivia, cs_list_count(trivia) - 1), false);
    return (CsFactText){state->ending.data, state->ending.size};
}

CsGreenNode *cs_document_parse_documentation_comment(CsParser *self, bool *isTerminated) {
    DocumentParseDocumentationCommentState frame = {self, cs_list_acquire(&self->_pool), {0}};
    static const CsDocCommentOps ops = {
        document_parse_documentation_comment_nodes,       document_parse_documentation_comment_current,
        document_parse_documentation_comment_remainder,   document_parse_documentation_comment_end,
        document_parse_documentation_comment_last_trivia,
    };
    CsGreenNode *eoc = ((CsGreenNode *)cs_doc_parse_comment(&ops, &frame, self->_isDelimited, isTerminated));
    CsSyntaxKind kind = self->_isDelimited ? CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia
                                           : CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia;
    CsGreenNode *result = cs_factory_make_DocumentationCommentTrivia(kind, cs_list_build(frame.nodes), eoc);
    cs_syntax_pool_release(&self->_pool, frame.nodes);
    return result;
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *tokens;
} DocumentParseTextRunState;

static CsSyntaxKind document_parse_text_run(void *context) {
    CsParser *parser = ((DocumentParseTextRunState *)context)->parser;
    return cs_base_current_token(parser)->kind;
}

static void document_parse_text_run_eat_token(void *context, CsDocTextIssue issue) {
    DocumentParseTextRunState *state = ((DocumentParseTextRunState *)context);
    CsGreenNode *token = cs_base_eat_token(state->parser);
    if (issue == CS_DOC_TEXT_LESS_THAN) {
        token = cs_document_with_xml_parse_error(
            state->parser, token, CS_XML_PARSE_ERROR_CODE_XML_LessThanInAttributeValue, (CsErrorArgs){0});
    } else if (issue == CS_DOC_TEXT_DOUBLE_HYPHEN) {
        token = cs_document_with_xml_parse_error(state->parser, token, CS_XML_PARSE_ERROR_CODE_XML_IncorrectComment,
                                                 (CsErrorArgs){0});
    }
    cs_list_add(state->tokens, token);
}

void cs_document_parse_text_run(CsParser *self, CsDocTextRun run, CsSyntaxBuilder *tokens) {
    DocumentParseTextRunState runState = {self, tokens};
    cs_doc_parse_text(run, document_parse_text_run, document_parse_text_run_eat_token, &runState);
}

void cs_document_parse_remainder(CsParser *self, CsSyntaxBuilder *nodes, bool endTag) {
    CsLexerMode saveMode = cs_document_swap_mode(self, CS_LEXER_MODE_XmlCDataSectionText);
    CsSyntaxBuilder *textTokens = cs_list_acquire(&self->_pool);
    cs_document_parse_text_run(self, CS_DOC_RUN_REMAINDER, textTokens);
    CsGreenNode *allRemainderText = cs_factory_make_XmlText(cs_list_build(textTokens));
    CsXmlParseErrorCode code =
        endTag ? CS_XML_PARSE_ERROR_CODE_XML_EndTagNotExpected : CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfXml;
    allRemainderText =
        cs_document_with_additional_diagnostics(self, allRemainderText, xml_error(0, 1, code, (CsErrorArgs){0}));
    cs_list_add(nodes, allRemainderText);
    cs_syntax_pool_release(&self->_pool, textTokens);
    cs_document_reset_mode(self, saveMode);
}

static CsSyntaxKind document_parse_xml_nodes_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *document_parse_xml_nodes_parse(void *context, CsDocNodeKind kind) {
    CsParser *parser = ((CsParser *)context);
    switch (kind) {
        case CS_DOC_TEXT: return cs_document_parse_xml_text(parser);
        case CS_DOC_ELEMENT: return cs_document_parse_xml_element(parser);
        case CS_DOC_COMMENT: return cs_document_parse_xml_section(parser, kind);
        case CS_DOC_CDATA: return cs_document_parse_xml_section(parser, kind);
        case CS_DOC_INSTRUCTION: return cs_document_parse_xml_section(parser, kind);
        case CS_DOC_STOP: return NULL;
    }
    return NULL;
}

static void document_parse_xml_nodes_append(void *list, void *node) {
    cs_list_add((*((CsSyntaxBuilder **)list)), ((CsGreenNode *)node));
}

void cs_document_parse_xml_nodes(CsParser *self, CsSyntaxBuilder *nodes) {
    static const CsDocNodeOps ops = {
        document_parse_xml_nodes_current,
        document_parse_xml_nodes_parse,
        document_parse_xml_nodes_append,
    };
    cs_doc_parse_nodes(&ops, self, &nodes);
}

bool cs_document_is_xml_node_start_or_stop(CsParser *self) {
    return cs_doc_node_boundary(cs_base_current_token(self)->kind);
}

CsGreenNode *cs_document_parse_xml_text(CsParser *self) {
    CsSyntaxBuilder *textTokens = cs_list_acquire(&self->_pool);
    cs_document_parse_text_run(self, CS_DOC_RUN_TEXT, textTokens);
    CsGreenNode *list = cs_list_build(textTokens);
    cs_syntax_pool_release(&self->_pool, textTokens);
    return cs_factory_make_XmlText(list);
}

typedef struct {
    CsParser *parser;
    CsLexerMode savedMode;
    CsSyntaxBuilder *attributes;
    CsSyntaxBuilder *children;
} DocumentParseXmlElementState;

static CsSyntaxKind document_parse_xml_element_current(void *context) {
    return cs_base_current_token(((DocumentParseXmlElementState *)context)->parser)->kind;
}

static void *document_parse_xml_element_eat(void *context, CsSyntaxKind expected, bool report) {
    DocumentParseXmlElementState *state = ((DocumentParseXmlElementState *)context);
    CsParser *parser = state->parser;
    if (expected == CS_SYNTAX_KIND_None) return cs_base_eat_token(parser);
    CsGreenNode *token = cs_base_eat_token_report(parser, expected, report);
    if (expected == CS_SYNTAX_KIND_LessThanToken) state->savedMode = cs_base_mode(parser);
    return token;
}

static void *document_parse_xml_element_name(void *context) {
    return cs_document_parse_xml_name(((DocumentParseXmlElementState *)context)->parser);
}

static void document_parse_xml_element_attributes(void *context, void **name) {
    DocumentParseXmlElementState *state = ((DocumentParseXmlElementState *)context);
    CsGreenNode *elementName = ((CsGreenNode *)(*name));
    state->attributes = cs_list_acquire(&state->parser->_pool);
    cs_document_parse_xml_attributes(state->parser, &elementName, state->attributes);
    (*name) = elementName;
}

static void document_parse_xml_element_children(void *context) {
    DocumentParseXmlElementState *state = ((DocumentParseXmlElementState *)context);
    state->children = cs_list_acquire(&state->parser->_pool);
    cs_document_parse_xml_nodes(state->parser, state->children);
}

static void document_parse_xml_element_mode(void *context, bool tag) {
    cs_document_swap_mode(((DocumentParseXmlElementState *)context)->parser,
                          tag ? CS_LEXER_MODE_XmlElementTag : CS_LEXER_MODE_XmlDocComment);
}

static void document_parse_xml_element_restore(void *context) {
    DocumentParseXmlElementState *state = ((DocumentParseXmlElementState *)context);
    cs_document_reset_mode(state->parser, state->savedMode);
}

static bool document_parse_xml_element_missing(const void *node) {
    return ((((const CsGreenNode *)node)->flags & CS_GREEN_NOT_MISSING) == 0);
}

static bool document_parse_xml_element_space(const void *left, const void *right) {
    return cs_green_trivia_width(((const CsGreenNode *)left), true) > 0 ||
           cs_green_trivia_width(((const CsGreenNode *)right), false) > 0;
}

static bool document_parse_xml_element_matches(void *start, void *end) {
    return cs_document_matching_xml_names(((CsGreenNode *)start), ((CsGreenNode *)end));
}

static void *document_parse_xml_element_diagnose(void *context, void *node, CsDocTagIssue issue, void *start) {
    CsParser *parser = ((DocumentParseXmlElementState *)context)->parser;
    CsGreenNode *syntax = ((CsGreenNode *)node);
    CsGreenNode *startName = ((CsGreenNode *)start);
    switch (issue) {
        case CS_DOC_TAG_SPACE:
            return cs_document_with_xml_parse_error(parser, syntax, CS_XML_PARSE_ERROR_CODE_XML_InvalidWhitespace,
                                                    (CsErrorArgs){0});
        case CS_DOC_TAG_MISMATCH:
            return cs_document_with_xml_parse_error(
                parser, syntax, CS_XML_PARSE_ERROR_CODE_XML_ElementTypeMatch,
                (CsErrorArgs){.items = {cs_text_copy(cs_node_string(syntax, false)),
                                        cs_text_copy(cs_node_string(startName, false))},
                              .len = 2});
        case CS_DOC_TAG_MISSING_END:
            return cs_document_with_xml_parse_error(
                parser, syntax, CS_XML_PARSE_ERROR_CODE_XML_EndTagExpected,
                (CsErrorArgs){.items = {cs_text_copy(cs_node_string(startName, false))}, .len = 1});
        case CS_DOC_TAG_MISSING_CLOSE:
            return cs_document_with_xml_parse_error(
                parser, syntax, CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfTag,
                (CsErrorArgs){.items = {cs_text_copy(cs_node_string(startName, false))}, .len = 1});
    }
    return syntax;
}

static bool document_parse_xml_element_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_GreaterThanToken;
}

static bool document_parse_xml_element_is_xml_node_start_or_stop(CsParser *p) {
    return cs_document_is_xml_node_start_or_stop(p);
}

static void document_parse_xml_element_recover(void *context, void **node) {
    CsParser *parser = ((DocumentParseXmlElementState *)context)->parser;
    CsGreenNode *name = ((CsGreenNode *)(*node));
    cs_document_skip_bad_tokens(parser, &name, NULL, document_parse_xml_element_current_token,
                                document_parse_xml_element_is_xml_node_start_or_stop,
                                CS_XML_PARSE_ERROR_CODE_XML_InvalidToken);
    (*node) = name;
}

static void *document_parse_xml_element_missing_token(CsSyntaxKind kind) {
    return cs_missing_token(kind);
}

static void *document_parse_xml_element_missing_name(void) {
    return cs_factory_make_XmlName(NULL, cs_missing_token(CS_SYNTAX_KIND_IdentifierToken));
}

CsGreenNode *cs_document_parse_xml_element(CsParser *self) {
    DocumentParseXmlElementState frame = {self, CS_LEXER_MODE_None, NULL, NULL};
    static const CsDocElementOps ops = {
        document_parse_xml_element_current,       document_parse_xml_element_eat,
        document_parse_xml_element_name,          document_parse_xml_element_attributes,
        document_parse_xml_element_children,      document_parse_xml_element_mode,
        document_parse_xml_element_restore,       document_parse_xml_element_missing,
        document_parse_xml_element_space,         document_parse_xml_element_matches,
        document_parse_xml_element_diagnose,      document_parse_xml_element_recover,
        document_parse_xml_element_missing_token, document_parse_xml_element_missing_name,
    };
    CsDocElement element = {0};
    cs_doc_parse_element(&ops, &frame, &element);
    CsGreenNode *open = ((CsGreenNode *)element.open);
    CsGreenNode *name = ((CsGreenNode *)element.name);
    CsGreenNode *close = ((CsGreenNode *)element.close);
    CsGreenNode *result;
    if (element.end_open) {
        CsGreenNode *startTag = cs_factory_make_XmlElementStartTag(open, name, cs_list_build(frame.attributes), close);
        CsGreenNode *endTag = cs_factory_make_XmlElementEndTag(
            ((CsGreenNode *)element.end_open), ((CsGreenNode *)element.end_name), ((CsGreenNode *)element.end_close));
        result = cs_factory_make_XmlElement(startTag, cs_list_build(frame.children), endTag);
        cs_syntax_pool_release(&self->_pool, frame.children);
    } else {
        result = cs_factory_make_XmlEmptyElement(open, name, cs_list_build(frame.attributes), close);
    }
    cs_syntax_pool_release(&self->_pool, frame.attributes);
    return result;
}

bool cs_document_matching_xml_names(CsGreenNode *name, CsGreenNode *endName) {
    // PERF: because of deduplication we often get the same name for name and endName,
    //       so we will check for such case first before materializing text for entire nodes
    //       and comparing that.
    if (name == endName) {
        return true;
    }
    // (The C# then tries `!name.HasLeadingTrivia && !endName.HasTrailingTrivia && name.IsEquivalentTo(endName)`,
    // a shortcut whose `true` implies equal ToString()s; the ToString comparison alone decides the same.)
    const CsGreenText start = cs_node_string(name, false);
    const CsGreenText end = cs_node_string(endName, false);
    return cs_doc_name_equal((CsFactText){start.data, start.size}, (CsFactText){end.data, end.size});
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *attributes;
    CsGreenText name;
} DocumentParseXmlAttributesState;

static CsSyntaxKind document_parse_xml_attributes_current(void *context) {
    return cs_base_current_token(((DocumentParseXmlAttributesState *)context)->parser)->kind;
}

static void *document_parse_xml_attributes_parse(void *context, void *element) {
    return cs_document_parse_xml_attribute(((DocumentParseXmlAttributesState *)context)->parser,
                                           ((CsGreenNode *)element));
}

static CsFactText document_parse_xml_attributes_name(void *context, void *attribute) {
    DocumentParseXmlAttributesState *state = ((DocumentParseXmlAttributesState *)context);
    state->name = cs_node_string(cs_node_field(attribute, CS_FIELD_Name), false);
    return (CsFactText){state->name.data, state->name.size};
}

static size_t document_parse_xml_attributes_seen_count(void *context) {
    return ((DocumentParseXmlAttributesState *)context)->parser->_attributesSeen.len;
}

static CsFactText document_parse_xml_attributes_seen_name(void *context, size_t index) {
    CsGreenText name = ((DocumentParseXmlAttributesState *)context)->parser->_attributesSeen.items[index];
    return (CsFactText){name.data, name.size};
}

static void document_parse_xml_attributes_append(void *context, void *attribute, bool duplicate) {
    DocumentParseXmlAttributesState *state = ((DocumentParseXmlAttributesState *)context);
    CsGreenNode *node = ((CsGreenNode *)attribute);
    if (duplicate) {
        node = cs_document_with_xml_parse_error(state->parser, node, CS_XML_PARSE_ERROR_CODE_XML_DuplicateAttribute,
                                                (CsErrorArgs){.items = {cs_text_copy(state->name)}, .len = 1});
    } else {
        array_push(&state->parser->_attributesSeen, state->name);
    }
    cs_list_add(state->attributes, node);
}

static bool document_parse_xml_attributes_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_IdentifierName;
}

static bool document_parse_xml_attributes_cs_doc_attribute_recovery_stop(CsParser *p) {
    return cs_doc_attribute_recovery_stop(cs_base_current_token(p)->kind);
}

static bool document_parse_xml_attributes_recover(void *context, void **element) {
    DocumentParseXmlAttributesState *state = ((DocumentParseXmlAttributesState *)context);
    CsGreenNode *name = ((CsGreenNode *)(*element));
    const CsSkipResult skip = cs_document_skip_bad_tokens(
        state->parser, &name, state->attributes, document_parse_xml_attributes_current_token,
        document_parse_xml_attributes_cs_doc_attribute_recovery_stop, CS_XML_PARSE_ERROR_CODE_XML_InvalidToken);
    (*element) = name;
    return skip == CS_SKIP_RESULT_Continue;
}

void cs_document_parse_xml_attributes(CsParser *self, CsGreenNode **elementName, CsSyntaxBuilder *attrs) {
    DocumentParseXmlAttributesState frame = {self, attrs, {0}};
    static const CsDocAttributeOps ops = {
        document_parse_xml_attributes_current,   document_parse_xml_attributes_parse,
        document_parse_xml_attributes_name,      document_parse_xml_attributes_seen_count,
        document_parse_xml_attributes_seen_name, document_parse_xml_attributes_append,
        document_parse_xml_attributes_recover,
    };
    self->_attributesSeen.len = 0;
    void *element = (*elementName);
    cs_doc_parse_attributes(&ops, &frame, &element);
    (*elementName) = ((CsGreenNode *)element);
}

typedef struct {
    CsParser *parser;
    CsParserPredicate unexpected;
    CsParserPredicate abort;
    CsXmlParseErrorCode error;
    CsSyntaxBuilder *tokens;
} DocumentSkipBadTokensRecovery;

static bool document_skip_bad_tokens_unexpected(void *context) {
    DocumentSkipBadTokensRecovery *state = ((DocumentSkipBadTokensRecovery *)context);
    return state->unexpected(state->parser);
}

static bool document_skip_bad_tokens_abort(void *context) {
    DocumentSkipBadTokensRecovery *state = ((DocumentSkipBadTokensRecovery *)context);
    return state->abort(state->parser);
}

static void document_skip_bad_tokens_allocate(void *context, bool first) {
    DocumentSkipBadTokensRecovery *state = ((DocumentSkipBadTokensRecovery *)context);
    if (first) state->tokens = cs_list_acquire(&state->parser->_pool);
    CsGreenNode *token = cs_base_eat_token(state->parser);
    if (first)
        token = cs_document_with_xml_parse_error(state->parser, token, state->error,
                                                 (CsErrorArgs){.items = {token->text}, .len = 1});
    cs_list_add(state->tokens, token);
}

CsSkipResult cs_document_skip_bad_tokens(CsParser *self, CsGreenNode **startNode, CsSyntaxBuilder *list,
                                         CsParserPredicate isNotExpectedFunction, CsParserPredicate abortFunction,
                                         CsXmlParseErrorCode error) {
    DocumentSkipBadTokensRecovery recovery = {self, isNotExpectedFunction, abortFunction, error, NULL};
    const bool resume = cs_doc_skip_tokens(document_skip_bad_tokens_unexpected, document_skip_bad_tokens_abort,
                                           document_skip_bad_tokens_allocate, &recovery);
    if ((recovery.tokens != NULL)) {
        // Structured XML trivia can only carry skipped text, not nested structured trivia.
        CsGreenNode *skipped = cs_list_build(recovery.tokens);
        if ((list == NULL) || ((int)list->count) == 0) {
            (*startNode) = cs_base_add_trailing_skipped_syntax(self, (*startNode), skipped);
        } else {
            ((CsGreenNode **)list->data)[((int)list->count) - 1] = cs_base_add_trailing_skipped_syntax(
                self, ((CsGreenNode **)list->data)[((int)list->count) - 1], skipped);
        }
        cs_syntax_pool_release(&self->_pool, recovery.tokens);
    }
    return resume ? CS_SKIP_RESULT_Continue : CS_SKIP_RESULT_Abort;
}

typedef struct {
    CsParser *parser;
    CsLexerMode savedMode;
    CsSyntaxBuilder *tokens;
} DocumentParseXmlAttributeState;

static void *document_parse_xml_attribute_start_quote(void *context) {
    return cs_document_parse_xml_attribute_start_quote(((DocumentParseXmlAttributeState *)context)->parser);
}

static CsSyntaxKind document_parse_xml_attribute_kind(const void *node) {
    return ((CsSyntaxKind)((const CsGreenNode *)node)->kind);
}

static bool document_parse_xml_attribute_missing_without_text(const void *node) {
    const CsGreenNode *quote = ((const CsGreenNode *)node);
    return ((quote->flags & CS_GREEN_NOT_MISSING) == 0) && quote->full_width == 0;
}

static void document_parse_xml_attribute_enter(void *context, CsDocAttributeKind kind, bool single) {
    DocumentParseXmlAttributeState *state = ((DocumentParseXmlAttributeState *)context);
    CsLexerMode mode = {0};
    switch (kind) {
        case CS_DOC_ATTR_CREF: mode = single ? CS_LEXER_MODE_XmlCrefQuote : CS_LEXER_MODE_XmlCrefDoubleQuote; break;
        case CS_DOC_ATTR_NAME: mode = single ? CS_LEXER_MODE_XmlNameQuote : CS_LEXER_MODE_XmlNameDoubleQuote; break;
        default: mode = single ? CS_LEXER_MODE_XmlAttributeTextQuote : CS_LEXER_MODE_XmlAttributeTextDoubleQuote; break;
    }
    state->savedMode = cs_document_swap_mode(state->parser, mode);
}

static void *document_parse_xml_attribute_value(void *context, CsDocAttributeKind kind) {
    DocumentParseXmlAttributeState *state = ((DocumentParseXmlAttributeState *)context);
    switch (kind) {
        case CS_DOC_ATTR_CREF: return cs_document_parse_cref_attribute_value(state->parser);
        case CS_DOC_ATTR_NAME: return cs_document_parse_name_attribute_value(state->parser);
        default: cs_document_parse_text_run(state->parser, CS_DOC_RUN_ATTRIBUTE, state->tokens); return NULL;
    }
}

static void document_parse_xml_attribute_leave(void *context) {
    DocumentParseXmlAttributeState *state = ((DocumentParseXmlAttributeState *)context);
    cs_document_reset_mode(state->parser, state->savedMode);
}

static void *document_parse_xml_attribute_end_quote(void *context, CsSyntaxKind kind) {
    return cs_document_parse_xml_attribute_end_quote(((DocumentParseXmlAttributeState *)context)->parser, kind);
}

static void *document_parse_xml_attribute_missing_quote(CsSyntaxKind kind) {
    return cs_missing_token(kind);
}

CsGreenNode *cs_document_parse_xml_attribute(CsParser *self, CsGreenNode *elementName) {
    CsGreenNode *attrName = cs_document_parse_xml_name(self);
    if (cs_green_trivia_width(attrName, false) == 0) {
        // The Xml spec requires whitespace here: STag ::= '<' Name (S Attribute)* S? '>'
        attrName = cs_document_with_xml_parse_error(self, attrName, CS_XML_PARSE_ERROR_CODE_XML_WhitespaceMissing,
                                                    (CsErrorArgs){0});
    }
    CsGreenNode *equals = cs_base_eat_token_report(self, CS_SYNTAX_KIND_EqualsToken, false);
    if (((equals->flags & CS_GREEN_NOT_MISSING) == 0)) {
        equals = cs_document_with_xml_parse_error(self, equals, CS_XML_PARSE_ERROR_CODE_XML_MissingEqualsAttribute,
                                                  (CsErrorArgs){0});
        if (!cs_doc_attribute_has_value(true, cs_base_current_token(self)->kind)) {
            return cs_factory_make_XmlTextAttribute(attrName, equals, cs_missing_token(CS_SYNTAX_KIND_DoubleQuoteToken),
                                                    NULL, cs_missing_token(CS_SYNTAX_KIND_DoubleQuoteToken));
        }
    }
    const CsGreenText attrNameText = cs_node_field(attrName, CS_FIELD_LocalName)->value_text;
    const CsGreenText elementText = cs_node_field(elementName, CS_FIELD_LocalName)->value_text;
    CsDocAttributeKind attrKind = cs_doc_attribute_kind(
        (CsFactText){attrNameText.data, attrNameText.size}, cs_node_field(attrName, CS_FIELD_Prefix) != NULL,
        (CsFactText){elementText.data, elementText.size}, cs_node_field(elementName, CS_FIELD_Prefix) != NULL);
    if (attrKind == CS_DOC_ATTR_CREF && cs_document_is_verbatim_cref(self)) attrKind = CS_DOC_ATTR_TEXT;
    DocumentParseXmlAttributeState frame = {self, CS_LEXER_MODE_None, NULL};
    if (attrKind == CS_DOC_ATTR_TEXT) frame.tokens = cs_list_acquire(&self->_pool);
    static const CsDocAttributeValueOps ops = {
        document_parse_xml_attribute_start_quote,
        document_parse_xml_attribute_kind,
        document_parse_xml_attribute_missing_without_text,
        document_parse_xml_attribute_enter,
        document_parse_xml_attribute_value,
        document_parse_xml_attribute_leave,
        document_parse_xml_attribute_end_quote,
        document_parse_xml_attribute_missing_quote,
    };
    CsDocAttributeValue parsed = {0};
    cs_doc_parse_attribute_value(&ops, &frame, attrKind, &parsed);
    CsGreenNode *start = ((CsGreenNode *)parsed.start);
    CsGreenNode *value = ((CsGreenNode *)parsed.value);
    CsGreenNode *end = ((CsGreenNode *)parsed.end);
    switch (attrKind) {
        case CS_DOC_ATTR_CREF: return cs_factory_make_XmlCrefAttribute(attrName, equals, start, value, end);
        case CS_DOC_ATTR_NAME: return cs_factory_make_XmlNameAttribute(attrName, equals, start, value, end);
        default: {
            CsGreenNode *node =
                cs_factory_make_XmlTextAttribute(attrName, equals, start, cs_list_build(frame.tokens), end);
            cs_syntax_pool_release(&self->_pool, frame.tokens);
            return node;
        }
    }
}

bool cs_document_is_verbatim_cref(CsParser *self) {
    // As in XMLDocWriter::ReplaceReferences, if the first character of the value is not colon and the second character
    // is, then don't process the cref - just emit it as-is.
    bool isVerbatim = false;
    CsBaseResetPoint resetPoint = cs_base_get_reset_point(self);
    CsGreenNode *openQuote = cs_base_eat_token_kind(self, cs_doc_quote_kind(cs_base_current_token(self)->kind));
    // NOTE: Don't need to save mode, since we're already using a reset point.
    cs_document_swap_mode(self, CS_LEXER_MODE_XmlCharacter);
    CsGreenNode *current = cs_base_current_token(self);
    if (cs_doc_cref_prefix(current->kind, (CsFactText){current->value_text.data, current->value_text.size},
                           openQuote->kind)) {
        cs_base_eat_token(self);
        current = cs_base_current_token(self);
        isVerbatim = cs_doc_cref_colon(current->kind, (CsFactText){current->value_text.data, current->value_text.size});
    }
    cs_base_reset(self, &resetPoint);
    cs_base_release(self, &resetPoint);
    return isVerbatim;
}

CsGreenNode *cs_document_parse_xml_attribute_start_quote(CsParser *self) {
    if (cs_document_is_non_ascii_quotation_mark(cs_base_current_token(self))) {
        return cs_document_skip_non_ascii_quotation_mark(self);
    }
    const CsSyntaxKind quoteKind = cs_doc_quote_kind(cs_base_current_token(self)->kind);
    CsGreenNode *startQuote = cs_base_eat_token_report(self, quoteKind, false);
    if (((startQuote->flags & CS_GREEN_NOT_MISSING) == 0)) {
        startQuote = cs_document_with_xml_parse_error(
            self, startQuote, CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoStartQuote, (CsErrorArgs){0});
    }
    return startQuote;
}

CsGreenNode *cs_document_parse_xml_attribute_end_quote(CsParser *self, CsSyntaxKind quoteKind) {
    if (cs_document_is_non_ascii_quotation_mark(cs_base_current_token(self))) {
        return cs_document_skip_non_ascii_quotation_mark(self);
    }
    CsGreenNode *endQuote = cs_base_eat_token_report(self, quoteKind, false);
    if (((endQuote->flags & CS_GREEN_NOT_MISSING) == 0)) {
        endQuote = cs_document_with_xml_parse_error(self, endQuote, CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoEndQuote,
                                                    (CsErrorArgs){0});
    }
    return endQuote;
}

CsGreenNode *cs_document_skip_non_ascii_quotation_mark(CsParser *self) {
    CsGreenNode *quote = cs_missing_token(CS_SYNTAX_KIND_DoubleQuoteToken);
    quote = cs_base_add_trailing_skipped_syntax(self, quote, cs_base_eat_token(self));
    quote = cs_document_with_xml_parse_error(self, quote, CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNonAsciiQuote,
                                             (CsErrorArgs){0});
    return quote;
}

bool cs_document_is_non_ascii_quotation_mark(CsGreenNode *token) {
    return cs_doc_non_ascii_quote((CsFactText){token->text.data, token->text.size});
}

static CsSyntaxKind document_parse_xml_name_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *document_parse_xml_name_eat(void *context, CsSyntaxKind expected) {
    CsParser *parser = ((CsParser *)context);
    return expected == CS_SYNTAX_KIND_None ? cs_base_eat_token(parser) : cs_base_eat_token_kind(parser, expected);
}

static int document_parse_xml_name_trivia_width(const void *token, bool trailing) {
    const CsGreenNode *node = ((const CsGreenNode *)token);
    return trailing ? cs_green_trivia_width(node, true) : cs_green_trivia_width(node, false);
}

static void *document_parse_xml_name_space_error(void *context, void *token, int width) {
    return cs_document_with_additional_diagnostics(
        ((CsParser *)context), ((CsGreenNode *)token),
        xml_error(-width, width, CS_XML_PARSE_ERROR_CODE_XML_InvalidWhitespace, (CsErrorArgs){0}));
}

static void *document_parse_xml_name_prefix(void *identifier, void *colon) {
    return cs_factory_make_XmlPrefix(((CsGreenNode *)identifier), ((CsGreenNode *)colon));
}

static void *document_parse_xml_name_name(void *prefix, void *identifier) {
    return cs_factory_make_XmlName(((CsGreenNode *)prefix), ((CsGreenNode *)identifier));
}

CsGreenNode *cs_document_parse_xml_name(CsParser *self) {
    static const CsDocNameOps ops = {
        document_parse_xml_name_current,     document_parse_xml_name_eat,    document_parse_xml_name_trivia_width,
        document_parse_xml_name_space_error, document_parse_xml_name_prefix, document_parse_xml_name_name,
    };
    return ((CsGreenNode *)cs_doc_parse_name(&ops, self));
}

typedef struct {
    CsParser *parser;
    CsLexerMode savedMode;
    bool entered;
} DocumentParseXmlSectionState;

static void *document_parse_xml_section_eat(void *context, CsSyntaxKind kind) {
    return cs_base_eat_token_kind(((DocumentParseXmlSectionState *)context)->parser, kind);
}

static void document_parse_xml_section_enter(void *context, CsDocNodeKind kind, bool name) {
    DocumentParseXmlSectionState *state = ((DocumentParseXmlSectionState *)context);
    CsLexerMode mode = {0};
    if (name)
        mode = CS_LEXER_MODE_XmlElementTag;
    else if (kind == CS_DOC_COMMENT)
        mode = CS_LEXER_MODE_XmlCommentText;
    else if (kind == CS_DOC_CDATA)
        mode = CS_LEXER_MODE_XmlCDataSectionText;
    else
        mode = CS_LEXER_MODE_XmlProcessingInstructionText;
    const CsLexerMode previous = cs_document_swap_mode(state->parser, mode);
    if (!state->entered) state->savedMode = previous;
    state->entered = true;
}

static void *document_parse_xml_section_name(void *context) {
    return cs_document_parse_xml_name(((DocumentParseXmlSectionState *)context)->parser);
}

static void *document_parse_xml_section_text(void *context, CsDocTextRun run) {
    CsParser *parser = ((DocumentParseXmlSectionState *)context)->parser;
    CsSyntaxBuilder *tokens = cs_list_acquire(&parser->_pool);
    cs_document_parse_text_run(parser, run, tokens);
    CsGreenNode *list = cs_list_build(tokens);
    cs_syntax_pool_release(&parser->_pool, tokens);
    return list;
}

static void document_parse_xml_section_restore(void *context) {
    DocumentParseXmlSectionState *state = ((DocumentParseXmlSectionState *)context);
    cs_document_reset_mode(state->parser, state->savedMode);
}

CsGreenNode *cs_document_parse_xml_section(CsParser *self, CsDocNodeKind section) {
    DocumentParseXmlSectionState frame = {self, CS_LEXER_MODE_None, false};
    static const CsDocSectionOps ops = {
        document_parse_xml_section_eat,  document_parse_xml_section_enter,   document_parse_xml_section_name,
        document_parse_xml_section_text, document_parse_xml_section_restore,
    };
    CsDocSection result = {0};
    cs_doc_parse_section(&ops, &frame, section, &result);
    CsGreenNode *start = ((CsGreenNode *)result.start);
    CsGreenNode *body = ((CsGreenNode *)result.text);
    CsGreenNode *end = ((CsGreenNode *)result.end);
    if (section == CS_DOC_COMMENT) return cs_factory_make_XmlComment(start, body, end);
    if (section == CS_DOC_CDATA) return cs_factory_make_XmlCDataSection(start, body, end);
    return cs_factory_make_XmlProcessingInstruction(start, ((CsGreenNode *)result.name), body, end);
}

CsGreenDiagnostic cs_document_get_expected_token_error(CsParser *self, CsSyntaxKind expected, CsSyntaxKind actual,
                                                       int offset, int width) {
    // NOTE: There are no errors in crefs - only warnings.  We accomplish this by wrapping every diagnostic in
    // ErrorCode.WRN_ErrorOverride.
    if (cs_document_in_cref(self)) {
        CsGreenDiagnostic rawInfo = cs_base_get_expected_token_error(self, expected, actual, offset, width);
        CsGreenDiagnostic crefInfo =
            error_override(rawInfo.offset, rawInfo.width, rawInfo, cs_base_arg_int(rawInfo.code));
        return crefInfo;
    }
    switch (expected) {
        case CS_SYNTAX_KIND_IdentifierToken:
            return xml_error(offset, width, CS_XML_PARSE_ERROR_CODE_XML_ExpectedIdentifier, (CsErrorArgs){0});
        default:
            return xml_error(offset, width, CS_XML_PARSE_ERROR_CODE_XML_InvalidToken,
                             (CsErrorArgs){.items = {cs_kind_text(actual)}, .len = 1});
    }
}

CsGreenDiagnostic cs_document_get_expected_missing_node_or_token_error(CsParser *self, CsGreenNode *missingNodeOrToken,
                                                                       CsSyntaxKind expected, CsSyntaxKind actual) {
    // NOTE: There are no errors in crefs - only warnings.  We accomplish this by wrapping every diagnostic in
    // ErrorCode.WRN_ErrorOverride.
    if (cs_document_in_cref(self)) {
        return cs_base_get_expected_missing_node_or_token_error(self, missingNodeOrToken, expected, actual);
    }
    switch (expected) {
        case CS_SYNTAX_KIND_IdentifierToken:
            return xml_error(0, 0, CS_XML_PARSE_ERROR_CODE_XML_ExpectedIdentifier, (CsErrorArgs){0});
        default:
            return xml_error(0, 0, CS_XML_PARSE_ERROR_CODE_XML_InvalidToken,
                             (CsErrorArgs){.items = {cs_kind_text(actual)}, .len = 1});
    }
}

CsGreenNode *cs_document_with_xml_parse_error(CsParser *self, CsGreenNode *node, CsXmlParseErrorCode code,
                                              CsErrorArgs args) {
    return cs_document_with_additional_diagnostics(self, node, xml_error(0, cs_node_width(node), code, args));
}

CsGreenNode *cs_document_with_additional_diagnostics(CsParser *self, CsGreenNode *node, CsGreenDiagnostic diagnostic) {
    (void)self;
    // Don't attach any diagnostics to syntax nodes within a documentation comment if the DocumentationMode
    // is not at least Diagnose. (It is Parse here, so: never.)
    (void)diagnostic;
    return node;
}

static void *document_parse_cref_attribute_value_type(void *context) {
    return cs_document_parse_cref_type(((CsParser *)context), true, true);
}

static void *document_parse_cref_attribute_value_member(void *context) {
    return cs_document_parse_member_cref(((CsParser *)context));
}

static void *document_parse_cref_attribute_value_parameters(void *context) {
    return cs_document_parse_cref_parameter_list(((CsParser *)context));
}

static void *document_parse_cref_attribute_value_dot(void *context) {
    return cs_base_eat_token_kind(((CsParser *)context), CS_SYNTAX_KIND_DotToken);
}

static bool document_parse_cref_attribute_value_at_end(void *context) {
    return cs_document_is_end_of_cref_attribute(((CsParser *)context));
}

static CsSyntaxKind document_parse_cref_attribute_value_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static CsSyntaxKind document_parse_cref_attribute_value_kind(const void *node) {
    return ((CsSyntaxKind)((const CsGreenNode *)node)->kind);
}

static bool document_parse_cref_attribute_value_diagnostics(const void *node) {
    return ((((const CsGreenNode *)node)->flags & CS_GREEN_DIAGNOSTICS) != 0);
}

static void *document_parse_cref_attribute_value_make(CsSyntaxKind kind, void *type, void *token, void *member) {
    CsGreenNode *prefix = ((CsGreenNode *)type);
    CsGreenNode *child = ((CsGreenNode *)member);
    if (kind == CS_SYNTAX_KIND_TypeCref) return cs_factory_make_TypeCref(prefix);
    if (kind == CS_SYNTAX_KIND_NameMemberCref) return cs_factory_make_NameMemberCref(prefix, child);
    return cs_factory_make_QualifiedCref(prefix, ((CsGreenNode *)token), child);
}

static void *document_parse_cref_attribute_value_recover(void *context, void *node) {
    return cs_document_recover_attribute_value(((CsParser *)context), ((CsGreenNode *)node), true);
}

static void *document_parse_cref_attribute_value_warn(void *context, void *node) {
    CsGreenNode *result = ((CsGreenNode *)node);
    return cs_base_add_error_args(((CsParser *)context), result, CS_ERROR_WRN_BadXMLRefSyntax,
                                  (CsErrorArgs){.items = {cs_base_arg_text(cs_node_string(result, true))}, .len = 1});
}

CsGreenNode *cs_document_parse_cref_attribute_value(CsParser *self) {
    static const CsDocCrefOps ops = {
        document_parse_cref_attribute_value_type,       document_parse_cref_attribute_value_member,
        document_parse_cref_attribute_value_parameters, document_parse_cref_attribute_value_dot,
        document_parse_cref_attribute_value_at_end,     document_parse_cref_attribute_value_current,
        document_parse_cref_attribute_value_kind,       document_parse_cref_attribute_value_diagnostics,
        document_parse_cref_attribute_value_make,       document_parse_cref_attribute_value_recover,
        document_parse_cref_attribute_value_warn,
    };
    return ((CsGreenNode *)cs_doc_parse_cref(&ops, self));
}

CsGreenNode *cs_document_parse_member_cref(CsParser *self) {
    const CsGreenNode *token = cs_base_current_token(self);
    switch (cs_doc_cref_member_kind(((CsSyntaxKind)token->kind), ((CsSyntaxKind)token->contextual_kind))) {
        case CS_SYNTAX_KIND_IndexerMemberCref: return cs_document_parse_indexer_member_cref(self);
        case CS_SYNTAX_KIND_OperatorMemberCref: return cs_document_parse_operator_member_cref(self);
        case CS_SYNTAX_KIND_ConversionOperatorMemberCref:
            return cs_document_parse_conversion_operator_member_cref(self);
        case CS_SYNTAX_KIND_ExtensionMemberCref: return cs_document_parse_possible_extension_member_cref(self);
        default: return cs_document_parse_name_member_cref(self);
    }
}

CsGreenNode *cs_document_parse_name_member_cref(CsParser *self) {
    CsGreenNode *name = cs_document_parse_cref_name(self, true);
    CsGreenNode *parameters = cs_document_parse_cref_parameter_list(self);
    return cs_factory_make_NameMemberCref(name, parameters);
}

CsGreenNode *cs_document_parse_indexer_member_cref(CsParser *self) {
    CsGreenNode *thisKeyword = cs_base_eat_token(self);
    CsGreenNode *parameters = cs_document_parse_bracketed_cref_parameter_list(self);
    return cs_factory_make_IndexerMemberCref(thisKeyword, parameters);
}

static CsSyntaxKind document_parse_possible_extension_member_cref_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *document_parse_possible_extension_member_cref_eat(void *context) {
    return cs_base_eat_token(((CsParser *)context));
}

static void *document_parse_possible_extension_member_cref_arguments(void *context) {
    return cs_document_parse_type_arguments(((CsParser *)context), true);
}

static void *document_parse_possible_extension_member_cref_parameters(void *context) {
    return cs_document_parse_cref_parameter_list(((CsParser *)context));
}

static void *document_parse_possible_extension_member_cref_member(void *context) {
    return cs_document_parse_member_cref(((CsParser *)context));
}

static CsSyntaxKind document_parse_possible_extension_member_cref_kind(const void *node) {
    return ((CsSyntaxKind)((const CsGreenNode *)node)->kind);
}

static void *document_parse_possible_extension_member_cref_misplaced(void *context, void *member) {
    return cs_base_add_error_as_warning(((CsParser *)context), ((CsGreenNode *)member), CS_ERROR_ERR_MisplacedExtension,
                                        (CsErrorArgs){0});
}

CsGreenNode *cs_document_parse_possible_extension_member_cref(CsParser *self) {
    static const CsDocExtensionOps ops = {
        document_parse_possible_extension_member_cref_current,
        document_parse_possible_extension_member_cref_eat,
        document_parse_possible_extension_member_cref_arguments,
        document_parse_possible_extension_member_cref_parameters,
        document_parse_possible_extension_member_cref_member,
        document_parse_possible_extension_member_cref_kind,
        document_parse_possible_extension_member_cref_misplaced,
    };
    CsDocExtension result = {0};
    cs_doc_parse_extension(&ops, self, &result);
    CsGreenNode *identifier = ((CsGreenNode *)result.identifier);
    CsGreenNode *arguments = ((CsGreenNode *)result.arguments);
    CsGreenNode *parameters = ((CsGreenNode *)result.parameters);
    if (!result.dot) {
        CsGreenNode *name =
            arguments ? cs_factory_make_GenericName(identifier, arguments) : cs_factory_make_IdentifierName(identifier);
        return cs_factory_make_NameMemberCref(name, parameters);
    }
    return cs_factory_make_ExtensionMemberCref(cs_base_convert_to_keyword(identifier), arguments, parameters,
                                               ((CsGreenNode *)result.dot), ((CsGreenNode *)result.member));
}

static CsSyntaxKind document_parse_operator_member_cref_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static CsSyntaxKind document_parse_operator_member_cref_kind(const void *token) {
    return ((CsSyntaxKind)((const CsGreenNode *)token)->kind);
}

static bool document_parse_operator_member_cref_adjacent(void *context, const void *left) {
    CsParser *parser = ((CsParser *)context);
    return cs_green_trivia_width(left, true) == 0 && cs_green_trivia_width(cs_base_current_token(parser), false) == 0;
}

static void *document_parse_operator_member_cref_eat(void *context) {
    return cs_base_eat_token(((CsParser *)context));
}

static void *document_parse_operator_member_cref_invalid(void *context, bool skip) {
    CsParser *parser = ((CsParser *)context);
    CsGreenNode *token = cs_missing_token(CS_SYNTAX_KIND_PlusToken);
    CsSpanPair pair = cs_base_get_diagnostic_span_for_missing_node_or_token(parser, token);
    int offset = pair.first, width = pair.second;
    if (skip) token = cs_base_add_trailing_skipped_syntax(parser, token, cs_base_eat_token(parser));
    const CsGreenDiagnostic raw =
        cs_base_make_error_span(offset, width, CS_ERROR_ERR_OvlOperatorExpected, (CsErrorArgs){0});
    return cs_document_with_additional_diagnostics(parser, token,
                                                   error_override(offset, width, raw, cs_base_arg_int(raw.code)));
}

static void *document_parse_operator_member_cref_combine(CsSyntaxKind kind, void *first, void *second, void *third) {
    CsGreenNode *head = ((CsGreenNode *)first);
    CsGreenNode *last = ((CsGreenNode *)third ? third : second);
    CsTextBuffer text = {0}, value = {0};
    void *items[] = {first, second, third};
    for (int i = 0; i < 3; ++i) {
        void *item = items[i];
        if (!item) break;
        CsGreenNode *token = ((CsGreenNode *)item);
        cs_buffer_append(&text, token->text);
        cs_buffer_append(&value, token->value_text);
    }
    return cs_text_token(head->leading, kind, cs_buffer_text(text), cs_buffer_text(value), last->trailing);
}

CsGreenNode *cs_document_parse_operator_member_cref(CsParser *self) {
    CsGreenNode *operatorKeyword = cs_base_eat_token(self);
    CsGreenNode *checkedKeyword = cs_document_try_eat_checked_keyword(self, &operatorKeyword);
    static const CsDocOperatorOps ops = {
        document_parse_operator_member_cref_current,  document_parse_operator_member_cref_kind,
        document_parse_operator_member_cref_adjacent, document_parse_operator_member_cref_eat,
        document_parse_operator_member_cref_invalid,  document_parse_operator_member_cref_combine,
    };
    CsGreenNode *operatorToken = ((CsGreenNode *)cs_doc_parse_operator(&ops, self));
    CsGreenNode *parameters = cs_document_parse_cref_parameter_list(self);
    return cs_factory_make_OperatorMemberCref(operatorKeyword, checkedKeyword, operatorToken, parameters);
}

static CsSyntaxKind document_conversion_ops_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *document_conversion_ops_eat(void *context, CsSyntaxKind expected) {
    CsParser *parser = ((CsParser *)context);
    return expected == CS_SYNTAX_KIND_None ? cs_base_eat_token(parser) : cs_base_eat_token_kind(parser, expected);
}

static void *document_conversion_ops_misplaced(void *context, void *keyword, void *modifier) {
    CsParser *parser = ((CsParser *)context);
    CsGreenNode *misplaced = cs_base_add_error_as_warning(parser, ((CsGreenNode *)modifier),
                                                          CS_ERROR_ERR_MisplacedUnchecked, (CsErrorArgs){0});
    return cs_base_add_trailing_skipped_syntax(parser, ((CsGreenNode *)keyword), misplaced);
}

static void *document_conversion_ops_type(void *context) {
    return cs_document_parse_cref_type(((CsParser *)context), false, false);
}

static void *document_conversion_ops_parameters(void *context) {
    return cs_document_parse_cref_parameter_list(((CsParser *)context));
}

const CsDocConversionOps *cs_document_conversion_ops(void) {
    static const CsDocConversionOps ops = {
        document_conversion_ops_current, document_conversion_ops_eat,        document_conversion_ops_misplaced,
        document_conversion_ops_type,    document_conversion_ops_parameters,
    };
    return &ops;
}

CsGreenNode *cs_document_try_eat_checked_keyword(CsParser *self, CsGreenNode **operatorKeyword) {
    void *keyword = (*operatorKeyword);
    CsGreenNode *checked = ((CsGreenNode *)cs_doc_parse_checked(cs_document_conversion_ops(), self, &keyword));
    (*operatorKeyword) = ((CsGreenNode *)keyword);
    return checked;
}

CsGreenNode *cs_document_parse_conversion_operator_member_cref(CsParser *self) {
    CsDocConversion conversion = {0};
    cs_doc_parse_conversion(cs_document_conversion_ops(), self, &conversion);
    return cs_factory_make_ConversionOperatorMemberCref(
        ((CsGreenNode *)conversion.direction), ((CsGreenNode *)conversion.keyword),
        ((CsGreenNode *)conversion.checked_token), ((CsGreenNode *)conversion.type),
        ((CsGreenNode *)conversion.parameters));
}

CsGreenNode *cs_document_parse_cref_parameter_list(CsParser *self) {
    return cs_document_parse_base_cref_parameter_list(self, false);
}

CsGreenNode *cs_document_parse_bracketed_cref_parameter_list(CsParser *self) {
    return cs_document_parse_base_cref_parameter_list(self, true);
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *list;
} DocumentParseBaseCrefParameterListState;

static CsSyntaxKind document_parse_base_cref_parameter_list_current(void *context) {
    return cs_base_current_token(((DocumentParseBaseCrefParameterListState *)context)->parser)->kind;
}

static void *document_parse_base_cref_parameter_list_eat(void *context, CsSyntaxKind kind) {
    DocumentParseBaseCrefParameterListState *state = ((DocumentParseBaseCrefParameterListState *)context);
    CsGreenNode *token = cs_base_eat_token_kind(state->parser, kind);
    if (kind == CS_SYNTAX_KIND_OpenBracketToken || kind == CS_SYNTAX_KIND_OpenParenToken) {
        state->list = cs_list_acquire(&state->parser->_pool);
    }
    return token;
}

static bool document_parse_base_cref_parameter_list_missing(const void *token) {
    return ((((const CsGreenNode *)token)->flags & CS_GREEN_NOT_MISSING) == 0);
}

static void *document_parse_base_cref_parameter_list_parameter(void *context) {
    return cs_document_parse_cref_parameter(((DocumentParseBaseCrefParameterListState *)context)->parser);
}

static void document_parse_base_cref_parameter_list_add(void *context, void *node, bool separator) {
    CsSyntaxBuilder **list = &((DocumentParseBaseCrefParameterListState *)context)->list;
    CsGreenNode *item = ((CsGreenNode *)node);
    if (separator)
        cs_list_add((*list), item);
    else
        cs_list_add((*list), item);
}

CsGreenNode *cs_document_parse_base_cref_parameter_list(CsParser *self, bool useSquareBrackets) {
    DocumentParseBaseCrefParameterListState frame = {self, NULL};
    static const CsDocCrefListOps ops = {
        document_parse_base_cref_parameter_list_current, document_parse_base_cref_parameter_list_eat,
        document_parse_base_cref_parameter_list_missing, document_parse_base_cref_parameter_list_parameter,
        document_parse_base_cref_parameter_list_add,
    };
    void *open;
    void *close;
    if (!cs_doc_parse_cref_parameters(&ops, &frame, useSquareBrackets, &open, &close)) return NULL;
    CsGreenNode *startToken = ((CsGreenNode *)open);
    CsGreenNode *endToken = ((CsGreenNode *)close);
    CsGreenNode *result =
        useSquareBrackets ? cs_factory_make_CrefBracketedParameterList(startToken, cs_list_build(frame.list), endToken)
                          : cs_factory_make_CrefParameterList(startToken, cs_list_build(frame.list), endToken);
    cs_syntax_pool_release(&self->_pool, frame.list);
    return result;
}

static CsSyntaxKind document_parse_cref_parameter_current(void *context) {
    return cs_base_current_token(((CsParser *)context))->kind;
}

static void *document_parse_cref_parameter_eat(void *context) {
    return cs_base_eat_token(((CsParser *)context));
}

static void *document_parse_cref_parameter_misplaced(void *context, void *refKind, void *modifier) {
    CsParser *parser = ((CsParser *)context);
    CsGreenNode *misplaced = cs_base_add_error_as_warning(parser, ((CsGreenNode *)modifier),
                                                          CS_ERROR_ERR_RefReadOnlyWrongOrdering, (CsErrorArgs){0});
    return cs_base_add_trailing_skipped_syntax(parser, ((CsGreenNode *)refKind), misplaced);
}

static void *document_parse_cref_parameter_type(void *context) {
    return cs_document_parse_cref_type(((CsParser *)context), false, false);
}

CsGreenNode *cs_document_parse_cref_parameter(CsParser *self) {
    static const CsDocCrefParameterOps ops = {
        document_parse_cref_parameter_current,
        document_parse_cref_parameter_eat,
        document_parse_cref_parameter_misplaced,
        document_parse_cref_parameter_type,
    };
    CsDocCrefParameter result = {0};
    cs_doc_parse_cref_parameter(&ops, self, &result);
    return cs_factory_make_CrefParameter(((CsGreenNode *)result.ref_kind), ((CsGreenNode *)result.readonly_token),
                                         ((CsGreenNode *)result.type));
}

CsGreenNode *cs_document_parse_cref_name(CsParser *self, bool typeArgumentsMustBeIdentifiers) {
    CsGreenNode *identifierToken = cs_base_eat_token_kind(self, CS_SYNTAX_KIND_IdentifierToken);
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_LessThanToken) {
        return cs_factory_make_IdentifierName(identifierToken);
    }
    return cs_factory_make_GenericName(identifierToken,
                                       cs_document_parse_type_arguments(self, typeArgumentsMustBeIdentifiers));
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *list;
} DocumentParseTypeArgumentsState;

static CsSyntaxKind document_parse_type_arguments_current(void *context) {
    return cs_base_current_token(((DocumentParseTypeArgumentsState *)context)->parser)->kind;
}

static void *document_parse_type_arguments_eat(void *context, CsSyntaxKind kind) {
    DocumentParseTypeArgumentsState *state = ((DocumentParseTypeArgumentsState *)context);
    if (kind != CS_SYNTAX_KIND_None) return cs_base_eat_token_kind(state->parser, kind);
    CsGreenNode *open = cs_base_eat_token(state->parser);
    state->list = cs_list_acquire(&state->parser->_pool);
    return open;
}

static void *document_parse_type_arguments_type(void *context, bool identifiersOnly) {
    return cs_document_parse_cref_type(((DocumentParseTypeArgumentsState *)context)->parser, identifiersOnly, false);
}

static CsSyntaxKind document_parse_type_arguments_node_kind(const void *node) {
    return ((CsSyntaxKind)((const CsGreenNode *)node)->kind);
}

static void *document_parse_type_arguments_invalid_type(void *context, void *node) {
    CsGreenDiagnostic inner = {0};
    inner.code = CS_ERROR_ERR_TypeParamMustBeIdentifier;
    char number[8];
    snprintf(number, sizeof number, "%04u", (unsigned)inner.code);
    return cs_base_add_error_args(
        ((DocumentParseTypeArgumentsState *)context)->parser, ((CsGreenNode *)node), CS_ERROR_WRN_ErrorOverride,
        (CsErrorArgs){.items = {cs_diagnostic_message(inner), cs_text_utf16(sv_from_cstr(number))}, .len = 2});
}

static void document_parse_type_arguments_add(void *context, void *node, bool separator) {
    CsSyntaxBuilder **list = &((DocumentParseTypeArgumentsState *)context)->list;
    CsGreenNode *item = ((CsGreenNode *)node);
    if (separator)
        cs_list_add((*list), item);
    else
        cs_list_add((*list), item);
}

CsGreenNode *cs_document_parse_type_arguments(CsParser *self, bool typeArgumentsMustBeIdentifiers) {
    DocumentParseTypeArgumentsState frame = {self, NULL};
    static const CsDocCrefArgumentOps ops = {
        document_parse_type_arguments_current,      document_parse_type_arguments_eat,
        document_parse_type_arguments_type,         document_parse_type_arguments_node_kind,
        document_parse_type_arguments_invalid_type, document_parse_type_arguments_add,
    };
    void *open;
    void *close;
    cs_doc_parse_cref_arguments(&ops, &frame, typeArgumentsMustBeIdentifiers, &open, &close);
    CsGreenNode *openToken = cs_base_check_feature_availability(((CsGreenNode *)open), 0, false);
    // IDS_FeatureGenerics
    CsGreenNode *result =
        cs_factory_make_TypeArgumentList(openToken, cs_list_build(frame.list), ((CsGreenNode *)close));
    cs_syntax_pool_release(&self->_pool, frame.list);
    return result;
}

CsGreenNode *cs_document_parse_cref_type(CsParser *self, bool typeArgumentsMustBeIdentifiers, bool checkForMember) {
    CsGreenNode *typeWithoutSuffix =
        cs_document_parse_cref_type_helper(self, typeArgumentsMustBeIdentifiers, checkForMember);
    return typeArgumentsMustBeIdentifiers ? typeWithoutSuffix
                                          : cs_document_parse_cref_type_suffix(self, typeWithoutSuffix);
}

typedef struct {
    CsParser *parser;
    CsBaseResetPoint reset;
} DocumentParseCrefTypeHelperState;

static CsSyntaxKind document_parse_cref_type_helper_peek(void *context, int offset) {
    CsParser *parser = ((DocumentParseCrefTypeHelperState *)context)->parser;
    CsGreenNode *token = offset == 0 ? cs_base_current_token(parser) : cs_base_peek_token(parser, offset);
    return token->kind;
}

static void *document_parse_cref_type_helper_eat(void *context) {
    return cs_base_eat_token(((DocumentParseCrefTypeHelperState *)context)->parser);
}

static void *document_parse_cref_type_helper_name(void *context, bool identifiersOnly) {
    return cs_document_parse_cref_name(((DocumentParseCrefTypeHelperState *)context)->parser, identifiersOnly);
}

static bool document_parse_cref_type_helper_missing(const void *node) {
    return ((((const CsGreenNode *)node)->flags & CS_GREEN_NOT_MISSING) == 0);
}

static void document_parse_cref_type_helper_save(void *context) {
    DocumentParseCrefTypeHelperState *state = ((DocumentParseCrefTypeHelperState *)context);
    state->reset = cs_base_get_reset_point(state->parser);
}

static void document_parse_cref_type_helper_release(void *context, bool rewind) {
    DocumentParseCrefTypeHelperState *state = ((DocumentParseCrefTypeHelperState *)context);
    if (rewind) cs_base_reset(state->parser, &state->reset);
    cs_base_release(state->parser, &state->reset);
}

static void *document_parse_cref_type_helper_predefined(void *token) {
    return cs_factory_make_PredefinedType(((CsGreenNode *)token));
}

static void *document_parse_cref_type_helper_alias(void *token) {
    CsGreenNode *alias = ((CsGreenNode *)token);
    if (alias->contextual_kind == CS_SYNTAX_KIND_GlobalKeyword) alias = cs_base_convert_to_keyword(alias);
    return cs_factory_make_IdentifierName(cs_base_check_feature_availability(alias, 0, false));
    // IDS_FeatureGlobalNamespace
}

static void *document_parse_cref_type_helper_qualified(void *left, void *delimiter, void *right, bool alias) {
    CsGreenNode *prefix = ((CsGreenNode *)left);
    CsGreenNode *separator = ((CsGreenNode *)delimiter);
    CsGreenNode *name = ((CsGreenNode *)right);
    return alias ? cs_factory_make_AliasQualifiedName(prefix, separator, name)
                 : cs_factory_make_QualifiedName(prefix, separator, name);
}

CsGreenNode *cs_document_parse_cref_type_helper(CsParser *self, bool typeArgumentsMustBeIdentifiers,
                                                bool checkForMember) {
    DocumentParseCrefTypeHelperState frame = {self, {0}};
    static const CsDocCrefTypeOps ops = {
        document_parse_cref_type_helper_peek,       document_parse_cref_type_helper_eat,
        document_parse_cref_type_helper_name,       document_parse_cref_type_helper_missing,
        document_parse_cref_type_helper_save,       document_parse_cref_type_helper_release,
        document_parse_cref_type_helper_predefined, document_parse_cref_type_helper_alias,
        document_parse_cref_type_helper_qualified,
    };
    return ((CsGreenNode *)cs_doc_parse_cref_type(&ops, &frame, typeArgumentsMustBeIdentifiers, checkForMember));
}

typedef struct {
    CsParser *parser;
    CsGreenNode *omitted;
    CsSyntaxBuilder *ranks;
    CsSyntaxBuilder *dimensions;
} DocumentParseCrefTypeSuffixState;

static CsSyntaxKind document_parse_cref_type_suffix_current(void *context) {
    return cs_base_current_token(((DocumentParseCrefTypeSuffixState *)context)->parser)->kind;
}

static void *document_parse_cref_type_suffix_eat(void *context, CsSyntaxKind expected) {
    CsParser *parser = ((DocumentParseCrefTypeSuffixState *)context)->parser;
    return expected == CS_SYNTAX_KIND_None ? cs_base_eat_token(parser) : cs_base_eat_token_kind(parser, expected);
}

static void *document_parse_cref_type_suffix_wrap(void *kind, void *token, CsSyntaxKind suffix) {
    CsGreenNode *element = ((CsGreenNode *)kind);
    CsGreenNode *symbol = ((CsGreenNode *)token);
    return suffix == CS_SYNTAX_KIND_QuestionToken ? cs_factory_make_NullableType(element, symbol)
                                                  : cs_factory_make_PointerType(element, symbol);
}

static void document_parse_cref_type_suffix_begin_array(void *context) {
    DocumentParseCrefTypeSuffixState *state = ((DocumentParseCrefTypeSuffixState *)context);
    state->omitted =
        cs_factory_make_OmittedArraySizeExpression(cs_default_token(CS_SYNTAX_KIND_OmittedArraySizeExpressionToken));
    state->ranks = cs_list_acquire(&state->parser->_pool);
}

static void document_parse_cref_type_suffix_begin_rank(void *context) {
    DocumentParseCrefTypeSuffixState *state = ((DocumentParseCrefTypeSuffixState *)context);
    state->dimensions = cs_list_acquire(&state->parser->_pool);
}

static void document_parse_cref_type_suffix_dimension(void *context, void *comma) {
    DocumentParseCrefTypeSuffixState *state = ((DocumentParseCrefTypeSuffixState *)context);
    cs_list_add(state->dimensions, state->omitted);
    if (comma) cs_list_add(state->dimensions, ((CsGreenNode *)comma));
}

static void document_parse_cref_type_suffix_end_rank(void *context, void *open, void *close) {
    DocumentParseCrefTypeSuffixState *state = ((DocumentParseCrefTypeSuffixState *)context);
    cs_list_add(state->ranks, cs_factory_make_ArrayRankSpecifier(
                                  ((CsGreenNode *)open), cs_list_build(state->dimensions), ((CsGreenNode *)close)));
    cs_syntax_pool_release(&state->parser->_pool, state->dimensions);
}

static void *document_parse_cref_type_suffix_end_array(void *context, void *element) {
    DocumentParseCrefTypeSuffixState *state = ((DocumentParseCrefTypeSuffixState *)context);
    CsGreenNode *array = cs_factory_make_ArrayType(((CsGreenNode *)element), cs_list_build(state->ranks));
    cs_syntax_pool_release(&state->parser->_pool, state->ranks);
    return array;
}

CsGreenNode *cs_document_parse_cref_type_suffix(CsParser *self, CsGreenNode *type) {
    DocumentParseCrefTypeSuffixState frame = {self, NULL, NULL, NULL};
    static const CsDocCrefSuffixOps ops = {
        document_parse_cref_type_suffix_current,    document_parse_cref_type_suffix_eat,
        document_parse_cref_type_suffix_wrap,       document_parse_cref_type_suffix_begin_array,
        document_parse_cref_type_suffix_begin_rank, document_parse_cref_type_suffix_dimension,
        document_parse_cref_type_suffix_end_rank,   document_parse_cref_type_suffix_end_array,
    };
    return ((CsGreenNode *)cs_doc_parse_cref_suffix(&ops, &frame, type));
}

bool cs_document_is_end_of_cref_attribute(CsParser *self) {
    const CsGreenNode *token = cs_base_current_token(self);
    const CsLexerMode mode = cs_base_mode(self);
    return cs_doc_attribute_end(((CsSyntaxKind)token->kind), (CsFactText){token->text.data, token->text.size},
                                (mode & CS_LEXER_MODE_XmlCrefQuote) == CS_LEXER_MODE_XmlCrefQuote,
                                (mode & CS_LEXER_MODE_XmlCrefDoubleQuote) == CS_LEXER_MODE_XmlCrefDoubleQuote);
}

bool cs_document_in_cref(CsParser *self) {
    CsLexerMode m = cs_base_mode(self) & (CS_LEXER_MODE_XmlCrefDoubleQuote | CS_LEXER_MODE_XmlCrefQuote);
    return m == CS_LEXER_MODE_XmlCrefQuote || m == CS_LEXER_MODE_XmlCrefDoubleQuote;
}

CsGreenNode *cs_document_parse_name_attribute_value(CsParser *self) {
    // Never report a parse error - just fail to bind the name later on.
    CsGreenNode *identifierToken = cs_base_eat_token_report(self, CS_SYNTAX_KIND_IdentifierToken, false);
    return cs_factory_make_IdentifierName(cs_document_recover_attribute_value(self, identifierToken, false));
}

typedef struct {
    CsParser *parser;
    bool cref;
    CsSyntaxBuilder *skipped;
} DocumentRecoverAttributeValueState;

static bool document_recover_attribute_value_at_end(void *context) {
    DocumentRecoverAttributeValueState *state = ((DocumentRecoverAttributeValueState *)context);
    return state->cref ? cs_document_is_end_of_cref_attribute(state->parser)
                       : cs_document_is_end_of_name_attribute(state->parser);
}

static void document_recover_attribute_value_skip(void *context) {
    DocumentRecoverAttributeValueState *state = ((DocumentRecoverAttributeValueState *)context);
    if (state->skipped == NULL) state->skipped = cs_list_acquire(&state->parser->_pool);
    cs_list_add(state->skipped, cs_base_eat_token(state->parser));
}

static void *document_recover_attribute_value_attach(void *context, void *original) {
    DocumentRecoverAttributeValueState *state = ((DocumentRecoverAttributeValueState *)context);
    CsGreenNode *result =
        cs_base_add_trailing_skipped_syntax(state->parser, ((CsGreenNode *)original), cs_list_build(state->skipped));
    cs_syntax_pool_release(&state->parser->_pool, state->skipped);
    return result;
}

CsGreenNode *cs_document_recover_attribute_value(CsParser *self, CsGreenNode *node, bool cref) {
    DocumentRecoverAttributeValueState frame = {self, cref, NULL};
    static const CsDocValueRecoveryOps ops = {
        document_recover_attribute_value_at_end,
        document_recover_attribute_value_skip,
        document_recover_attribute_value_attach,
    };
    return ((CsGreenNode *)cs_doc_recover_value(&ops, &frame, node));
}

bool cs_document_is_end_of_name_attribute(CsParser *self) {
    const CsGreenNode *token = cs_base_current_token(self);
    const CsLexerMode mode = cs_base_mode(self);
    return cs_doc_attribute_end(((CsSyntaxKind)token->kind), (CsFactText){token->text.data, token->text.size},
                                (mode & CS_LEXER_MODE_XmlNameQuote) == CS_LEXER_MODE_XmlNameQuote,
                                (mode & CS_LEXER_MODE_XmlNameDoubleQuote) == CS_LEXER_MODE_XmlNameDoubleQuote);
}
