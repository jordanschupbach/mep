// State shared by the C# syntax, directive and documentation lexers.
#include "csharp_parser_internal.h"
#include "csharp_tree_diagnostics.h"

void cs_lexer_init(CsLexer *l, CsGreenText text, bool directives, bool colon) {
    *l = (CsLexer){._allowPreprocessorDirectives = directives, ._interpolationFollowedByColon = colon};
    cs_lexer_cursor_init(&l->TextWindow, text.data, (int)text.size);
    l->_leadingTriviaCache = cs_list_builder();
    l->_trailingTriviaCache = cs_list_builder();
}
void cs_lexer_dispose(CsLexer *l) {
    if (l->_xmlParser) cs_parser_dispose(l->_xmlParser);
    if (l->_directiveParser) cs_parser_dispose(l->_directiveParser);
    cs_directive_release(l->_directives);
    array_free(&l->_errors);
}
CsDirectiveState cs_lex_directives(CsLexer *l) {
    return l->_directives;
}
bool cs_lex_interpolation_followed_by_colon(CsLexer *l) {
    return l->_interpolationFollowedByColon;
}
bool cs_lex_suppress_documentation_comment_parse(CsLexer *l) {
    (void)l;
    return false;
}
void cs_lex_reset(CsLexer *l, int position, CsDirectiveState directives) {
    l->TextWindow.position = position;
    CsDirectiveState next = cs_directive_retain(directives);
    cs_directive_release(l->_directives);
    l->_directives = next;
}
void cs_lex_start(CsLexer *l) {
    l->LexemeStartPosition = l->TextWindow.position;
    l->_errors.len = 0;
}
bool cs_lex_has_errors(CsLexer *l) {
    return l->_errors.len != 0;
}
CsErrors cs_lex_get_errors(CsLexer *l) {
    // Trivia may be scanned before the token is constructed.
    CsErrors copy = {0};
    if (l->_errors.len) {
        copy.len = l->_errors.len;
        copy.items = cs_node_alloc(copy.len * sizeof(*copy.items), alignof(CsGreenDiagnostic));
        memcpy(copy.items, l->_errors.items, copy.len * sizeof(*copy.items));
    }
    return copy;
}
CsGreenText cs_diagnostic_message(CsGreenDiagnostic error) {
    Str message = STR_INIT;
    cs_tree_format_diagnostic(&error, &message);
    CsGreenText text = cs_text_utf16(str_view(&message));
    str_free(&message);
    return text;
}
void cs_lex_add_error_diagnostic(CsLexer *l, CsGreenDiagnostic error) {
    array_push(&l->_errors, error);
}
void cs_lex_add_error_optional(CsLexer *l, CsGreenDiagnostic error) {
    if (error.code) cs_lex_add_error_diagnostic(l, error);
}
void cs_lex_add_error_at_args(CsLexer *l, int position, int width, CsErrorCode code, CsErrorArgs args) {
    cs_lex_add_error_diagnostic(l, cs_lex_make_error_at_args(l, position, width, code, args));
}
void cs_lex_add_error_at(CsLexer *l, int position, int width, CsErrorCode code) {
    cs_lex_add_error_diagnostic(l, cs_lex_make_error_at(l, position, width, code));
}
void cs_lex_add_error(CsLexer *l, CsErrorCode code) {
    cs_lex_add_error_diagnostic(l, cs_lex_make_error(code));
}
void cs_lex_add_error_args(CsLexer *l, CsErrorCode code, CsErrorArgs args) {
    cs_lex_add_error_diagnostic(l, cs_lex_make_error_args(code, args));
}
int cs_lex_get_lexeme_offset_from_position(CsLexer *l, int position) {
    return position >= l->LexemeStartPosition ? position - l->LexemeStartPosition : position;
}
int cs_lex_current_lexeme_width(CsLexer *l) {
    return l->TextWindow.position - l->LexemeStartPosition;
}
CsGreenText cs_lex_get_non_interned_lexeme_text(CsLexer *l) {
    return cs_text_slice(cs_window_text(&l->TextWindow), (size_t)l->LexemeStartPosition,
                         (size_t)cs_lex_current_lexeme_width(l));
}
CsGreenText cs_lex_get_interned_lexeme_text(CsLexer *l) {
    return cs_lex_get_non_interned_lexeme_text(l);
}
CsGreenText cs_lex_intern(CsGreenText text) {
    return cs_text_copy(text);
}
CsLexerMode cs_lex_mode_of(CsLexerMode mode) {
    return mode & CS_LEXER_MODE_MaskLexMode;
}
bool cs_lex_mode_is(CsLexer *l, CsLexerMode mode) {
    return cs_lex_mode_of(l->_mode) == mode;
}
bool cs_lex_location_is(CsLexer *l, CsXmlDocCommentLocation loc) {
    return ((l->_mode & CS_LEXER_MODE_MaskXmlDocCommentLocation) >> 16) == loc;
}
void cs_lex_mutate_location(CsLexer *l, CsXmlDocCommentLocation loc) {
    l->_mode = (l->_mode & ~(uint32_t)CS_LEXER_MODE_MaskXmlDocCommentLocation) | (loc << 16);
}
bool cs_lex_style_is(CsLexer *l, CsXmlDocCommentStyle style) {
    return ((l->_mode & CS_LEXER_MODE_MaskXmlDocCommentStyle) >> 20) == style;
}
int cs_lex_consume_at_sign_sequence(CsLexer *l) {
    return cs_lexer_scan_run(&l->TextWindow, u'@');
}
