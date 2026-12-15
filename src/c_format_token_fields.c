#include "c_format_token_fields.h"

#include "base/mem.h"
#include "c_format_indent_list.h"

CFmtTokenFields cfmt_token_fields(const CFmtLexToken *record) {
    if (!record) return (CFmtTokenFields){.Newlines = -1, .PackingKind = CFMT_TOKEN_PACKING_INCONCLUSIVE};
    return (CFmtTokenFields){
        .Kind = record->kind,
        .PPKind = record->pp_kind,
        .Type = record->type,
        .PackingKind = CFMT_TOKEN_PACKING_INCONCLUSIVE,
        .TokenText = record->text,
        .Newlines = -1,
        .WhitespaceStart = record->whitespace_start,
        .WhitespaceEnd = record->whitespace_end,
        .NewlinesBefore = record->newlines,
        .LastNewlineOffset = record->last_newline_offset,
        .OriginalColumn = record->column,
        .ColumnWidth = record->width,
        .LastLineColumnWidth = record->last_line_width,
        .HasIdentifierInfo = record->identifier,
        .HasUnescapedNewline = record->unescaped_newline,
        .IsMultiline = record->multiline,
        .IsFirst = record->first,
        .IsUnterminatedLiteral = record->unterminated,
        .Finalized = record->finalized,
    };
}

CFmtCursorToken cfmt_describe_cursor_token(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtCursorToken){
        token->NewlinesBefore, token->OriginalColumn, token->Kind == CFMT_TOK_eof,
        token->Kind == CFMT_TOK_comment, cfmt_token_is_line_comment(token->Kind, token->TokenText),
        token->HasUnescapedNewline,
    };
}

void cfmt_token_add_fake_paren(CFmtTokenFields *token, CFmtPrecedence precedence) {
    array_push(&token->FakeLParens, precedence);
}

void cfmt_token_role_comma(CFmtTokenFields *token, const void *comma) {
    if (!token->Role) token->Role = xcalloc(1, sizeof *token->Role);
    cfmt_indent_list_comma(token->Role, comma);
}

void cfmt_token_role_clear(CFmtTokenFields *token) {
    if (!token->Role) return;
    cfmt_indent_list_free(token->Role);
    free(token->Role);
    token->Role = NULL;
}

void cfmt_token_fields_free(CFmtTokenFields *token) {
    array_free(&token->FakeLParens);
    array_free(&token->Children);
    cfmt_token_role_clear(token);
}
