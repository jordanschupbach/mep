// Parser lifetime and saved language contexts. See csharp_syntax.h for Roslyn attribution.
#include "csharp_parser_internal.h"
#include "csharp_parser.h"

void cs_parser_init(CsParser *p, CsLexer *lexer, CsLexerMode mode, bool reset_mode) {
    *p = (CsParser){
        .lexer = lexer, ._mode = mode, ._allowModeReset = reset_mode, ._termState = CS_TERMINATOR_STATE_EndOfFile};
    cs_base_re_initialize(p);
}
void cs_parser_dispose(CsParser *p) {
    array_free(&p->_lexedTokens);
    array_free(&p->_blendedTokens);
    array_free(&p->_attributesSeen);
}
static CsGreenNode *run_parse(void *context, CsGreenText text, CsSyntaxArena *storage) {
    (void)context;
    void *previous = cs_syntax_swap_arena(storage);
    CsLexer lexer;
    cs_lexer_init(&lexer, text, true, false);
    CsParser parser;
    cs_parser_init(&parser, &lexer, CS_LEXER_MODE_Syntax, false);
    CsGreenNode *root = cs_lang_parse_compilation_unit(&parser);
    cs_parser_dispose(&parser);
    cs_lexer_dispose(&lexer);
    cs_syntax_swap_arena(previous);
    return root;
}
bool cs_parse_language_utf8(CsParsedTree *tree, const char *text, size_t length) {
    return cs_parse_source_utf8(&tree->source, text, length) && cs_parsed_tree_build(tree, run_parse, NULL);
}

CsNamespaceBodyBuilder cs_namespace_new(CsSyntaxBuilderPool *pool) {
    CsNamespaceBodyBuilder b;
    b.Externs = cs_list_acquire(pool);
    b.Usings = cs_list_acquire(pool);
    b.Attributes = cs_list_acquire(pool);
    b.Members = cs_list_acquire(pool);
    return b;
}
void cs_namespace_free(CsNamespaceBodyBuilder b, CsSyntaxBuilderPool *pool) {
    cs_syntax_pool_release(pool, b.Members);
    cs_syntax_pool_release(pool, b.Attributes);
    cs_syntax_pool_release(pool, b.Usings);
    cs_syntax_pool_release(pool, b.Externs);
}

CsDisposableResetPoint cs_checkpoint(CsParser *p, bool reset) {
    return (CsDisposableResetPoint){p, reset, cs_lang_get_reset_point(p)};
}
void cs_checkpoint_reset(CsDisposableResetPoint *point) {
    cs_lang_reset(point->parser, &point->point);
}
void cs_checkpoint_free(CsDisposableResetPoint *point) {
    if (!point->parser) return;
    if (point->reset) cs_checkpoint_reset(point);
    cs_lang_release(point->parser, &point->point);
    point->parser = NULL;
}
// -1 leaves the corresponding flag unchanged.
CsParserSyntaxContextResetter cs_context_save(CsParser *p, int async, int query, int field, int force) {
    CsSyntaxFactoryContext *c = &p->_syntaxFactoryContext;
    CsParserSyntaxContextResetter state = {p, *c};
    if (async >= 0) c->IsInAsync = async != 0;
    if (query >= 0) c->IsInQuery = query != 0;
    if (field >= 0) c->IsInFieldKeywordContext = field != 0;
    if (force >= 0) c->ForceConditionalAccessExpression = force != 0;
    return state;
}
void cs_context_restore(CsParserSyntaxContextResetter *state) {
    if (state->parser) state->parser->_syntaxFactoryContext = state->saved;
    state->parser = NULL;
}
bool cs_check_depth(CsParser *p) {
    if (!p->stack_exhausted && !cs_parser_stack_limit(p->_recursionDepth)) return true;
    if (!p->stack_exhausted) p->stack_error_position = p->lexer->TextWindow.position;
    p->stack_exhausted = true;
    p->_recursionDepth--;
    cs_base_force_end_of_file(p);
    return false;
}
CsGreenNode *cs_lang_parse_with_stack_guard(CsParser *p, CsParseElementFn parse, CsParseElementFn empty) {
    CsGreenNode *result = parse(p);
    return p->stack_exhausted ? cs_lang_create_for_global_failure(p, p->stack_error_position, empty(p)) : result;
}
bool cs_base_is_script(CsParser *p) {
    (void)p;
    return false;
}
CsLexerMode cs_base_mode(CsParser *p) {
    return p->_mode;
}
int cs_base_current_token_position(CsParser *p) {
    return cs_parser_position(&p->_cursor);
}
CsGreenText cs_base_arg_text(CsGreenText s) {
    return cs_text_copy(s);
}
// The parser targets the latest language version.
CsGreenNode *cs_base_check_feature_availability(CsGreenNode *node, int feature, bool force_warning) {
    (void)feature;
    (void)force_warning;
    return node;
}
bool cs_base_is_feature_enabled(int feature) {
    (void)feature;
    return true;
}
bool cs_lang_is_in_async(CsParser *p) {
    return p->_syntaxFactoryContext.IsInAsync;
}
bool cs_lang_is_in_query(CsParser *p) {
    return p->_syntaxFactoryContext.IsInQuery;
}
bool cs_lang_is_in_field_keyword_context(CsParser *p) {
    return p->_syntaxFactoryContext.IsInFieldKeywordContext;
}
bool cs_lang_force_conditional_access_expression(CsParser *p) {
    return p->_syntaxFactoryContext.ForceConditionalAccessExpression;
}
void cs_lang_set_is_in_async(CsParser *p, bool v) {
    p->_syntaxFactoryContext.IsInAsync = v;
}
void cs_lang_set_is_in_query(CsParser *p, bool v) {
    p->_syntaxFactoryContext.IsInQuery = v;
}
void cs_lang_set_is_in_field_keyword_context(CsParser *p, bool v) {
    p->_syntaxFactoryContext.IsInFieldKeywordContext = v;
}

// The arena keeps completed text alive when a buffer grows.
void cs_buffer_append(CsTextBuffer *b, CsGreenText text) {
    if (!text.size) return;
    size_t count = b->size + text.size;
    if (count > b->capacity) {
        size_t capacity = b->capacity ? b->capacity * 2 : 32;
        if (capacity < count) capacity = count;
        char16_t *data = cs_node_alloc(capacity * sizeof(*data), alignof(char16_t));
        if (b->size) memcpy(data, b->data, b->size * sizeof(*data));
        b->data = data;
        b->capacity = capacity;
    }
    memcpy(b->data + b->size, text.data, text.size * sizeof(char16_t));
    b->size = count;
}
void cs_buffer_write(CsTextBuffer *b, const CsGreenNode *node) {
    if (!node) return;
    if (node->type == CS_GREEN_TOKEN || node->type == CS_GREEN_TRIVIA) {
        cs_buffer_write(b, node->leading);
        cs_buffer_append(b, node->text);
        cs_buffer_write(b, node->trailing);
    } else
        for (int i = 0; i < node->slot_count; ++i)
            cs_buffer_write(b, node->slots[i]);
}
CsGreenText cs_node_string(const CsGreenNode *node, bool full) {
    CsTextBuffer buffer = {0};
    cs_buffer_write(&buffer, node);
    CsGreenText text = cs_buffer_text(buffer);
    if (!node || full || node->type == CS_GREEN_TRIVIA) return text;
    return cs_text_slice(text, (size_t)cs_green_trivia_width(node, false), (size_t)cs_node_width(node));
}
CsGreenNode *cs_list_concat(CsGreenNode *a, CsGreenNode *b) {
    if (!a || !b) return a ? a : b;
    CsSyntaxBuilder *builder = cs_list_builder();
    cs_list_add(builder, a);
    cs_list_add(builder, b);
    return cs_list_build(builder);
}

bool cs_parse_language_utf16(CsParsedTree *tree, CsGreenText text) {
    return cs_parse_source_utf16(&tree->source, text.data, text.size) && cs_parsed_tree_build(tree, run_parse, NULL);
}
