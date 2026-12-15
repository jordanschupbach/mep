#include "c_format_annotation_setup.h"

#include "c_format_consume_annotation.h"

typedef struct Context {
    uint16_t kind;
    unsigned binding, longest_selector;
    unsigned flags;
    bool expression;
    CFmtTokenFields *first_selector, *first_name;
    CFmtAnnotatingContextKind type;
} Context;

typedef struct AnnotationParser {
    ARRAY(Context) contexts;
    CFmtAnnotatedLineFields *line;
    CFmtTokenFields *current;
    bool auto_found;
    CFmtAnnotationScopes *scopes;
    IntMap failed_angles;
    CFmtScopeAnnotation scope;
    CFmtParameterSink parameters;
    CFmtBracketAnnotation brackets;
    CFmtTokenAnnotationParser directives;
    CFmtConsumeAnnotation consume;
} AnnotationParser;

static Context *parent(void *opaque, unsigned out) {
    AnnotationParser *parser = opaque;
    return &parser->contexts.items[parser->contexts.len - 1 - out];
}

static unsigned scope_flags(void *opaque, unsigned out) {
    const Context *context = parent(opaque, out);
    return context->flags | (context->expression ? CFMT_SCOPE_EXPRESSION : 0u);
}

static void set_scope_flag(void *opaque, CFmtScopeFlags flag, bool enabled) {
    Context *context = parent(opaque, 0);
    if (flag == CFMT_SCOPE_EXPRESSION) context->expression = enabled;
    else if (enabled) context->flags |= (unsigned)flag;
    else context->flags &= ~(unsigned)flag;
}

static void set_type(void *opaque, uint8_t type) {
    ((CFmtTokenFields *)opaque)->Type = type;
}

static void finalize_type(void *opaque, uint8_t type) {
    CFmtTokenFields *token = opaque;
    token->Type = type;
    token->TypeIsFinalized = true;
}

static void pack(void *opaque, CFmtParameterPacking packing) {
    ((CFmtTokenFields *)opaque)->PackingKind = (uint8_t)packing;
}

static bool parse_parens(void *opaque, bool condition) {
    AnnotationParser *parser = opaque;
    const CFmtAnnotatedLineFields *line = parser->line;
    const CFmtParenAnnotation parens = {
        &parser->scope, scope_flags, set_scope_flag, finalize_type, pack,
        line->InPPDirective, line->MustBeDeclaration, line->InMacroBody && parser->scopes->len != 0,
    };
    return cfmt_annotate_parens(&parens, condition);
}

static CFmtAnnotatingToken describe_token(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtAnnotatingToken){
        token->Previous, token->Next, token->MatchingParen, token->TokenText, token->Kind, token->Type,
        token->TypeIsFinalized, token->HasIdentifierInfo, token->BlockKind == CFMT_BRACE_INITIALIZER,
        token->BlockKind == CFMT_BRACE_BLOCK, token->ClosesTemplateDeclaration,
    };
}

static void reset_token(void *opaque) {
    CFmtTokenFields *token = opaque;
    cfmt_token_role_clear(token);
    token->MatchingParen = NULL;
    array_clear(&token->FakeLParens);
    token->FakeRParens = 0;
}

static void set_depth(void *opaque, unsigned depth, unsigned binding) {
    CFmtTokenFields *token = opaque;
    token->NestingLevel = depth;
    token->BindingStrength = binding;
}

static void set_kind(void *opaque, uint16_t kind) {
    ((CFmtTokenFields *)opaque)->Kind = kind;
}

static bool is_attribute(const void *token) {
    return cfmt_decl_is_cpp_attribute(cfmt_describe_declaration_token, token);
}

static const CFmtAnnotatingOps token_ops = {
    describe_token, set_type, reset_token, set_depth, set_kind, finalize_type, is_attribute,
};

static void next(void *opaque) {
    AnnotationParser *parser = opaque;
    Context *context = parent(parser, 0);
    CFmtAnnotatedLineFields *line = parser->line;
    CFmtAnnotatingContext state = {
        &context->type, parser->contexts.items[0].type, (unsigned)(parser->contexts.len - 1), context->binding,
        &context->expression, line->MustBeDeclaration, line->First, context->first_name,
        line->MightBeFunctionDecl, line->InMacroBody, line->InPragmaDirective, line->InPPDirective,
        (context->flags & CFMT_SCOPE_CAN_BE_EXPRESSION) != 0, parser->auto_found, (context->flags & CFMT_SCOPE_CARET) != 0,
        cfmt_annotation_in_class(parser->scopes),
    };
    parser->current = cfmt_annotating_advance(&token_ops, &state, parser->current);
    context->first_name = state.first_start_of_name;
    set_scope_flag(parser, CFMT_SCOPE_CARET, state.saw_caret);
    parser->auto_found = state.saw_auto;
}

static bool consume_token(void *opaque) {
    return cfmt_annotating_consume(&((AnnotationParser *)opaque)->consume);
}

static void *current(void *opaque) {
    return ((AnnotationParser *)opaque)->current;
}

static void set_current(void *opaque, void *token) {
    ((AnnotationParser *)opaque)->current = token;
}

static CFmtScopeToken describe_scope(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtScopeToken){
        token->Previous, token->Next, token->TokenText, token->Kind, token->ParentBracket, token->Type,
        token->MatchingParen, token->NewlinesBefore, token->ObjCSelectorNameParts, token->BlockParameterCount,
        token->ParameterCount, token->ColumnWidth, token->HasUnescapedNewline, token->HasIdentifierInfo,
        token->BlockKind == CFMT_BRACE_INITIALIZER, token->BlockKind == CFMT_BRACE_BLOCK, token->TypeIsFinalized,
    };
}

static unsigned depth(void *opaque) {
    return (unsigned)((AnnotationParser *)opaque)->contexts.len;
}

static bool is_expression(void *opaque, unsigned out) {
    return parent(opaque, out)->expression;
}

static void push_context(void *opaque, uint16_t kind, unsigned increase) {
    AnnotationParser *parser = opaque;
    const Context *outer = parent(parser, 0);
    Context context = {
        .kind = kind, .binding = outer->binding + increase, .expression = outer->expression,
        .flags = CFMT_SCOPE_CAN_BE_EXPRESSION, .type = CFMT_CONTEXT_UNKNOWN,
    };
    array_push(&parser->contexts, context);
}

static void pop_context(void *opaque) {
    --((AnnotationParser *)opaque)->contexts.len;
}

static void set_expression(void *opaque, bool expression, CFmtAnnotatingContextKind type) {
    Context *context = parent(opaque, 0);
    context->expression = expression;
    context->type = type;
}

static void set_parent_bracket(void *opaque, void *token) {
    ((CFmtTokenFields *)token)->ParentBracket = parent(opaque, 0)->kind;
}

static void match(void *left, void *right) {
    ((CFmtTokenFields *)left)->MatchingParen = right;
    ((CFmtTokenFields *)right)->MatchingParen = left;
}

static void finalize(void *opaque) {
    ((CFmtTokenFields *)opaque)->Finalized = true;
}

static void count_parameter(void *opaque, void *left, void *token) {
    AnnotationParser *parser = opaque;
    cfmt_annotating_count_parameter(&parser->scope, &parser->parameters, left, token);
}

static void set_counts(void *opaque, unsigned parameters, unsigned blocks) {
    CFmtTokenFields *token = opaque;
    token->ParameterCount = parameters;
    token->BlockParameterCount = blocks;
}

static void comma(void *opaque, void *opening, void *token) {
    (void)opaque;
    cfmt_token_role_comma(opening, token);
}

static CFmtAnnotatingContextKind context_type(void *opaque) {
    return parent(opaque, 0)->type;
}

static void overwrite_type(void *opaque, uint8_t type) {
    CFmtTokenFields *token = opaque;
    token->TypeIsFinalized = false;
    token->Type = type;
}

static void end_attribute(void *opaque, bool value) {
    ((CFmtTokenFields *)opaque)->EndsCppAttributeGroup = value;
}

static void *first_selector(void *opaque) {
    return parent(opaque, 0)->first_selector;
}

static void set_first_selector(void *opaque, void *token) {
    parent(opaque, 0)->first_selector = token;
}

static unsigned longest_selector(void *opaque) {
    return parent(opaque, 0)->longest_selector;
}

static void set_selector_parts(void *opaque, unsigned count) {
    ((CFmtTokenFields *)opaque)->ObjCSelectorNameParts = count;
}

static void set_selector_length(void *opaque, unsigned length) {
    ((CFmtTokenFields *)opaque)->LongestObjCSelectorName = length;
}

static void set_parameter_count(void *opaque, unsigned count) {
    ((CFmtTokenFields *)opaque)->ParameterCount = count;
}

static CFmtAnnotationToken describe_directive(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtAnnotationToken){
        token->Previous, token->Next, token->TokenText, token->Kind, token->Type, token->PPKind,
        token->HasIdentifierInfo,
    };
}

static void clear_failed_angles(void *opaque) {
    intmap_clear(&((AnnotationParser *)opaque)->failed_angles);
}

static void parse_plain_parens(void *opaque) {
    (void)parse_parens(opaque, false);
}

static void mark_expression(void *opaque) {
    parent(opaque, 0)->expression = true;
}

static void set_spaces(void *opaque, unsigned spaces) {
    ((CFmtTokenFields *)opaque)->SpacesRequiredBefore = spaces;
}

static void force_break(void *opaque) {
    ((CFmtTokenFields *)opaque)->MustBreakBefore = true;
}

static void set_parameter_index(void *opaque, unsigned index) {
    ((CFmtTokenFields *)opaque)->ParameterIndex = index;
}

static void set_longest_selector(void *opaque, unsigned width) {
    parent(opaque, 0)->longest_selector = width;
}

static void mark_function(void *opaque, void *opening) {
    ((AnnotationParser *)opaque)->line->MightBeFunctionDecl = true;
    ((CFmtTokenFields *)opening)->MightBeFunctionDeclParen = true;
}

static void *first_name(void *opaque) {
    return parent(opaque, 0)->first_name;
}

static void mark_multi_variable(void *opaque, void *name) {
    ((AnnotationParser *)opaque)->line->IsMultiVariableDeclStmt = true;
    ((CFmtTokenFields *)name)->PartOfMultiVariableDeclStmt = true;
}

CFmtLineType cfmt_parse_annotation_line(const void *unused, void *opaque, CFmtAnnotationScopes *scopes) {
    (void)unused;
    CFmtAnnotatedLineFields *line = opaque;
    AnnotationParser parser = {.line = line, .current = line->First, .scopes = scopes};
    array_push(&parser.contexts, ((Context){
        .kind = CFMT_TOK_unknown, .binding = 1, .flags = CFMT_SCOPE_CAN_BE_EXPRESSION, .type = CFMT_CONTEXT_UNKNOWN,
    }));
    intmap_init(&parser.failed_angles, sizeof(bool));
    cfmt_annotating_reset_token(&token_ops, parser.current);
    parser.scope = (CFmtScopeAnnotation){
        &parser, current, set_current, describe_scope, next, consume_token, depth, is_expression,
        push_context, pop_context, set_expression, set_parent_bracket, match, set_type, finalize,
        count_parameter, &parser.failed_angles,
    };
    parser.parameters = (CFmtParameterSink){&parser, set_counts, comma};
    parser.brackets = (CFmtBracketAnnotation){
        &parser.scope, scope_flags, set_scope_flag, context_type, overwrite_type, end_attribute,
        is_attribute, first_selector, set_first_selector, longest_selector, set_selector_parts,
        set_selector_length, set_parameter_count, line->First, line->InPragmaDirective,
    };
    parser.directives = (CFmtTokenAnnotationParser){
        &parser, current, describe_directive, clear_failed_angles, next, consume_token, parse_plain_parens,
        mark_expression, set_type, set_spaces, line->First, line->Last, line->InMacroBody,
    };
    parser.consume = (CFmtConsumeAnnotation){
        &parser.brackets, &parser.directives, scopes, parse_parens, force_break, finalize_type,
        set_parameter_index, set_longest_selector, mark_function, first_name, mark_multi_variable,
        line->MustBeDeclaration,
    };
    CFmtLineType result = cfmt_annotating_parse_line(&parser.directives);
    intmap_free(&parser.failed_angles);
    array_free(&parser.contexts);
    return result;
}
