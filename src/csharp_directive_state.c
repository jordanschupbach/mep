#include "csharp_directive_state.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

CsSyntaxKind cs_directive_parse_kind(CsSyntaxKind keyword, bool hash_has_trivia) {
    switch (keyword) {
        case CS_SYNTAX_KIND_IfKeyword:
        case CS_SYNTAX_KIND_ElifKeyword:
        case CS_SYNTAX_KIND_ElseKeyword:
        case CS_SYNTAX_KIND_EndIfKeyword:
        case CS_SYNTAX_KIND_RegionKeyword:
        case CS_SYNTAX_KIND_EndRegionKeyword:
        case CS_SYNTAX_KIND_LineKeyword:
        case CS_SYNTAX_KIND_PragmaKeyword:
        case CS_SYNTAX_KIND_ReferenceKeyword:
        case CS_SYNTAX_KIND_LoadKeyword:
        case CS_SYNTAX_KIND_NullableKeyword:
        case CS_SYNTAX_KIND_ExclamationToken:
            return keyword;
        case CS_SYNTAX_KIND_DefineKeyword:
        case CS_SYNTAX_KIND_UndefKeyword:
            return CS_SYNTAX_KIND_DefineKeyword;
        case CS_SYNTAX_KIND_ErrorKeyword:
        case CS_SYNTAX_KIND_WarningKeyword:
            return CS_SYNTAX_KIND_ErrorKeyword;
        case CS_SYNTAX_KIND_ColonToken:
            if (!hash_has_trivia) return keyword;
            break;
        default:
            break;
    }
    return CS_SYNTAX_KIND_None;
}

void cs_directive_lex_trivia(const CsDirectiveTriviaOps* ops, void* context, bool following_token) {
    CsDirectiveRecord directive;
    ops->directive(context, true, true, following_token, &directive);
    if (!cs_directive_is_branch(directive.kind) || directive.branch_taken) return;

    size_t depth = 1;
    while (depth && ops->disabled(context)) {
        ops->directive(context, false, depth == 1, false, &directive);
        if (directive.kind == CS_SYNTAX_KIND_EndIfDirectiveTrivia ||
            (cs_directive_is_branch(directive.kind) && directive.branch_taken)) {
            --depth;
        } else if (directive.kind == CS_SYNTAX_KIND_IfDirectiveTrivia) {
            ++depth;
        }
    }
}

bool cs_directive_has_identifier(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_DefineDirectiveTrivia || kind == CS_SYNTAX_KIND_UndefDirectiveTrivia;
}

bool cs_directive_is_branch(CsSyntaxKind kind) {
    return kind == CS_SYNTAX_KIND_IfDirectiveTrivia || kind == CS_SYNTAX_KIND_ElifDirectiveTrivia ||
           kind == CS_SYNTAX_KIND_ElseDirectiveTrivia;
}


struct CsDirectiveCell {
    atomic_size_t references;
    CsDirectiveRecord record;
    CsDirectiveCell* previous;
};

static CsDirectiveCell empty;

static bool has_cell(const CsDirectiveCell* cell) {
    return cell && cell != &empty;
}

static CsDirectiveCell* retain(CsDirectiveCell* cell) {
    if (has_cell(cell)) atomic_fetch_add_explicit(&cell->references, 1, memory_order_relaxed);
    return cell;
}

static void release(CsDirectiveCell* cell) {
    while (has_cell(cell) && atomic_fetch_sub_explicit(&cell->references, 1, memory_order_acq_rel) == 1) {
        CsDirectiveCell* previous = cell->previous;
        free(cell);
        cell = previous;
    }
}

static CsDirectiveCell* push(CsDirectiveRecord record, CsDirectiveCell* previous) {
    CsDirectiveCell* cell = malloc(sizeof(*cell));
    if (!cell) return NULL;
    atomic_init(&cell->references, 1);
    cell->record = record;
    cell->previous = retain(previous);
    return cell;
}

CsDirectiveState cs_directive_empty(void) {
    return (CsDirectiveState){.head = &empty};
}

bool cs_directive_is_empty(CsDirectiveState state) {
    return state.head == &empty;
}

CsDirectiveState cs_directive_retain(CsDirectiveState state) {
    retain(state.head);
    return state;
}

void cs_directive_release(CsDirectiveState state) {
    release(state.head);
}

static CsDirectiveCell* find_opening(CsDirectiveCell* cell, CsSyntaxKind opening, size_t* distance) {
    while (has_cell(cell) && cell->record.kind != opening) {
        ++*distance;
        cell = cell->previous;
    }
    return cell;
}

static bool complete(CsDirectiveCell* head, CsDirectiveCell* opening, size_t count, bool conditional,
                     CsDirectiveCell** out) {
    if (count > SIZE_MAX / sizeof(CsDirectiveCell*)) return false;
    const CsDirectiveCell** prefix = count ? malloc(count * sizeof(*prefix)) : NULL;
    if (count && !prefix) return false;
    for (size_t i = 0; i < count; ++i) {
        prefix[i] = head;
        head = head->previous;
    }
    CsDirectiveCell* result = retain(opening->previous);
    bool include = !conditional || opening->record.branch_taken;
    while (count) {
        const CsDirectiveRecord record = prefix[--count]->record;
        if (conditional && cs_directive_is_branch(record.kind)) {
            include = record.branch_taken;
        } else if (include) {
            CsDirectiveCell* next = push(record, result);
            release(result);
            if (!next) {
                free(prefix);
                return false;
            }
            result = next;
        }
    }
    free(prefix);
    *out = result;
    return true;
}

bool cs_directive_add(CsDirectiveState state, CsDirectiveRecord directive, CsDirectiveState* out) {
    const bool conditional = directive.kind == CS_SYNTAX_KIND_EndIfDirectiveTrivia;
    if (conditional || directive.kind == CS_SYNTAX_KIND_EndRegionDirectiveTrivia) {
        const CsSyntaxKind opening_kind = conditional ? CS_SYNTAX_KIND_IfDirectiveTrivia
                                                      : CS_SYNTAX_KIND_RegionDirectiveTrivia;
        size_t count = 0;
        CsDirectiveCell* opening = find_opening(state.head, opening_kind, &count);
        if (has_cell(opening)) {
            CsDirectiveCell* result;
            if (!complete(state.head, opening, count, conditional, &result)) return false;
            *out = (CsDirectiveState){result, state.seen_any_if};
            return true;
        }
    }
    CsDirectiveCell* head = push(directive, state.head ? state.head : &empty);
    if (!head) return false;
    *out = (CsDirectiveState){head, state.seen_any_if || directive.kind == CS_SYNTAX_KIND_IfDirectiveTrivia};
    return true;
}

CsDirectiveDefineState cs_directive_is_defined(CsDirectiveState state, CsFactText name) {
    CsDirectiveCell* cell = state.head;
    while (has_cell(cell)) {
        const CsSyntaxKind kind = cell->record.kind;
        if (cs_directive_has_identifier(kind)) {
            const CsFactText identifier = cell->record.identifier;
            if (identifier.length == name.length &&
                (!name.length || memcmp(identifier.data, name.data, name.length * sizeof(char16_t)) == 0)) {
                return kind == CS_SYNTAX_KIND_DefineDirectiveTrivia ? CS_DIRECTIVE_DEFINED : CS_DIRECTIVE_UNDEFINED;
            }
        } else if (kind == CS_SYNTAX_KIND_ElifDirectiveTrivia || kind == CS_SYNTAX_KIND_ElseDirectiveTrivia) {
            size_t ignored = 0;
            cell = find_opening(cell->previous, CS_SYNTAX_KIND_IfDirectiveTrivia, &ignored);
            if (!has_cell(cell)) break;
        }
        cell = cell->previous;
    }
    return CS_DIRECTIVE_UNSPECIFIED;
}

bool cs_directive_previous_branch_taken(CsDirectiveState state) {
    for (const CsDirectiveCell* cell = state.head; has_cell(cell); cell = cell->previous) {
        const CsSyntaxKind kind = cell->record.kind;
        if (cs_directive_is_branch(kind) && cell->record.branch_taken) return true;
        if (kind == CS_SYNTAX_KIND_IfDirectiveTrivia) break;
    }
    return false;
}

CsSyntaxKind cs_directive_previous_branch_or_region(CsDirectiveState state) {
    for (const CsDirectiveCell* cell = state.head; has_cell(cell); cell = cell->previous) {
        const CsSyntaxKind kind = cell->record.kind;
        if (cs_directive_is_branch(kind) || kind == CS_SYNTAX_KIND_RegionDirectiveTrivia) return kind;
    }
    return CS_SYNTAX_KIND_None;
}

enum {
#define CS_ERROR(name, number, severity, message) name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

unsigned cs_directive_hash_placement(int position, bool trailing_trivia) {
    return position != 0 || trailing_trivia ? ERR_BadDirectivePlacement : 0;
}

void* cs_directive_keyword_placement(const CsDirectiveTokenOps* ops, void* context, void* keyword,
                                     bool active, bool following_token, bool seen_if) {
    switch (ops->read(keyword).kind) {
        case CS_SYNTAX_KIND_DefineKeyword:
        case CS_SYNTAX_KIND_UndefKeyword:
            if (following_token) keyword = ops->error(context, keyword, ERR_PPDefFollowsToken);
            break;
        case CS_SYNTAX_KIND_ExclamationToken:
            keyword = ops->error(context, keyword, ERR_PPShebangInProjectBasedProgram);
            break;
        case CS_SYNTAX_KIND_ColonToken:
            if (active) {
                keyword = ops->error(context, keyword, ERR_PPIgnoredNeedsFileBasedProgram);
                if (following_token) keyword = ops->error(context, keyword, ERR_PPIgnoredFollowsToken);
                if (seen_if) keyword = ops->error(context, keyword, ERR_PPIgnoredFollowsIf);
            }
            break;
        default:
            break;
    }
    return keyword;
}

size_t cs_directive_identifier_limit(void) {
    return 128;
}

int cs_directive_message(const CsDirectiveMessageOps* ops, const void* trailing, const void* leading, void* buffer) {
    int width = 0;
    bool skip_whitespace = true;
    const int trailing_count = ops->count(trailing);
    for (int i = 0; i < trailing_count; ++i) {
        const void* item = ops->item(trailing, i);
        if (skip_whitespace && ops->kind(item) == CS_SYNTAX_KIND_WhitespaceTrivia) continue;
        skip_whitespace = false;
        width += ops->append(buffer, item);
    }
    const int leading_count = ops->count(leading);
    for (int i = 0; i < leading_count; ++i) {
        width += ops->append(buffer, ops->item(leading, i));
    }
    return width;
}

unsigned cs_directive_message_error(CsSyntaxKind keyword) {
    return keyword == CS_SYNTAX_KIND_ErrorKeyword ? ERR_ErrorDirective : WRN_WarningDirective;
}

bool cs_directive_message_is_version(CsSyntaxKind keyword, CsFactText message) {
    static const char16_t version[] = u"version";
    const size_t length = sizeof(version) / sizeof(version[0]) - 1;
    return keyword == CS_SYNTAX_KIND_ErrorKeyword && message.length == length &&
           memcmp(message.data, version, length * sizeof(version[0])) == 0;
}

enum { MAX_LINE_VALUE = 0xfeefed, MAX_CHARACTER_VALUE = 0x10000 };

static unsigned line_error(int value) {
    if (value < 1) return ERR_InvalidLineNumber;
    if (value > MAX_LINE_VALUE) return WRN_TooManyLinesForDebugger;
    return 0;
}

static bool adjacent(const CsDirectiveTokenOps* ops, const void* left, const void* right) {
    if (!left || !right) return false;
    const CsDirectiveToken a = ops->read(left);
    const CsDirectiveToken b = ops->read(right);
    return !a.missing && !b.missing && !a.trailing_trivia && !b.leading_trivia;
}

static void* line_span_token(const CsDirectiveTokenOps* ops, void* context, CsSyntaxKind kind,
                             unsigned diagnostic, bool* report) {
    void* token = ops->eat(context, kind, diagnostic, *report);
    if (ops->read(token).missing) *report = false;
    return token;
}

static void* line_span_number(const CsDirectiveTokenOps* ops, void* context, bool is_line,
                              bool* report, int* value) {
    void* token = line_span_token(ops, context, CS_SYNTAX_KIND_NumericLiteralToken,
                                  ERR_LineSpanDirectiveInvalidValue, report);
    const CsDirectiveToken state = ops->read(token);
    *value = 0;
    if (!state.missing && state.kind == CS_SYNTAX_KIND_NumericLiteralToken) {
        *value = state.value;
        if (*value < 1 || *value > (is_line ? MAX_LINE_VALUE : MAX_CHARACTER_VALUE)) {
            token = ops->error(context, token, ERR_LineSpanDirectiveInvalidValue);
            *report = false;
        }
    }
    return token;
}

typedef struct {
    void* node;
    void* open;
    void* close;
    int line;
    int character;
} LinePosition;

static LinePosition line_position(const CsDirectiveTokenOps* ops, void* context, bool* report) {
    LinePosition position;
    position.open = line_span_token(ops, context, CS_SYNTAX_KIND_OpenParenToken, 0, report);
    void* line = line_span_number(ops, context, true, report, &position.line);
    void* comma = line_span_token(ops, context, CS_SYNTAX_KIND_CommaToken, 0, report);
    void* character = line_span_number(ops, context, false, report, &position.character);
    position.close = line_span_token(ops, context, CS_SYNTAX_KIND_CloseParenToken, 0, report);
    position.node = ops->position(position.open, line, comma, character, position.close);
    return position;
}

bool cs_directive_parse_line(const CsDirectiveTokenOps* ops, void* context, const void* keyword,
                             bool active, CsDirectiveLine* result) {
    *result = (CsDirectiveLine){0};
    const CsSyntaxKind kind = ops->read(ops->current(context)).kind;
    if (kind != CS_SYNTAX_KIND_OpenParenToken) {
        const bool numeric = kind != CS_SYNTAX_KIND_DefaultKeyword && kind != CS_SYNTAX_KIND_HiddenKeyword;
        result->line = numeric ? ops->eat(context, CS_SYNTAX_KIND_NumericLiteralToken, ERR_InvalidLineNumber, active)
                               : ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
        const CsDirectiveToken line = ops->read(result->line);
        if (numeric) {
            if (active && !line.missing && line.kind == CS_SYNTAX_KIND_NumericLiteralToken) {
                const unsigned diagnostic = line_error(line.value);
                if (diagnostic) result->line = ops->error(context, result->line, diagnostic);
            }
            const CsDirectiveToken next = ops->read(ops->current(context));
            if (next.kind == CS_SYNTAX_KIND_StringLiteralToken &&
                (line.missing || line.trailing_trivia || next.leading_trivia)) {
                result->file = ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
            }
        }
        result->end = ops->end(context, line.missing || !active, false, numeric && !result->file);
        return false;
    }

    bool report = active;
    const LinePosition start = line_position(ops, context, &report);
    result->start = start.node;
    if (adjacent(ops, keyword, start.open)) {
        result->start = ops->error(context, result->start, ERR_LineSpanDirectiveRequiresSpace);
    }
    result->minus = line_span_token(ops, context, CS_SYNTAX_KIND_MinusToken, 0, &report);
    const LinePosition end = line_position(ops, context, &report);
    result->end_position = end.node;
    if (report && (end.line < start.line || (end.line == start.line && end.character < start.character))) {
        result->end_position = ops->error(context, result->end_position, ERR_LineSpanDirectiveEndLessThanStart);
    }
    if (ops->read(ops->current(context)).kind == CS_SYNTAX_KIND_NumericLiteralToken) {
        int ignored;
        result->offset = line_span_number(ops, context, false, &report, &ignored);
        if (adjacent(ops, end.close, result->offset)) {
            result->offset = ops->error(context, result->offset, ERR_LineSpanDirectiveRequiresSpace);
        }
    }
    result->file = line_span_token(ops, context, CS_SYNTAX_KIND_StringLiteralToken, ERR_MissingPPFile, &report);
    if (adjacent(ops, result->offset ? result->offset : end.close, result->file)) {
        result->file = ops->error(context, result->file, ERR_LineSpanDirectiveRequiresSpace);
    }
    result->end = ops->end(context, !report, false, false);
    return true;
}

void cs_directive_parse_nullable(const CsDirectiveTokenOps* ops, void* context, bool active,
                                 CsDirectiveNullable* result) {
    switch (ops->read(ops->current(context)).kind) {
        case CS_SYNTAX_KIND_EnableKeyword:
        case CS_SYNTAX_KIND_DisableKeyword:
        case CS_SYNTAX_KIND_RestoreKeyword:
            result->setting = ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
            break;
        default:
            result->setting = ops->eat(context, CS_SYNTAX_KIND_DisableKeyword,
                                       ERR_NullableDirectiveQualifierExpected, active);
            break;
    }

    const bool missing_setting = ops->read(result->setting).missing;
    switch (ops->read(ops->current(context)).kind) {
        case CS_SYNTAX_KIND_WarningsKeyword:
        case CS_SYNTAX_KIND_AnnotationsKeyword:
            result->target = ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
            break;
        case CS_SYNTAX_KIND_EndOfDirectiveToken:
        case CS_SYNTAX_KIND_EndOfFileToken:
            result->target = NULL;
            break;
        default:
            result->target = ops->eat(context, CS_SYNTAX_KIND_WarningsKeyword,
                                      ERR_NullableDirectiveTargetExpected, !missing_setting && active);
            break;
    }

    const bool missing_target = result->target && ops->read(result->target).missing;
    result->end = ops->end(context, missing_setting || missing_target || !active, false, false);
}

bool cs_directive_parse_script_file(const CsDirectiveTokenOps* ops, void* context, void* keyword, bool active,
                                    CsDirectiveScriptFile* result) {
    const bool load = ops->read(keyword).kind == CS_SYNTAX_KIND_LoadKeyword;
    result->keyword = keyword;
    // The parser uses regular source mode, where both directives are script-only.
    if (active) {
        const unsigned diagnostic = load ? ERR_LoadDirectiveOnlyAllowedInScripts
                                         : ERR_ReferenceDirectiveOnlyAllowedInScripts;
        result->keyword = ops->error(context, keyword, diagnostic);
    }
    result->file = ops->eat(context, CS_SYNTAX_KIND_StringLiteralToken, ERR_ExpectedPPFile, active);
    result->end = ops->end(context, ops->read(result->file).missing || !active, false, false);
    return load;
}

void cs_directive_parse_symbol(const CsDirectiveTokenOps* ops, void* context, void* keyword,
                               bool following_token, void* (*truncate)(void* token), CsDirectiveSymbol* result) {
    result->prefix = cs_directive_keyword_placement(ops, context, keyword, false, following_token, false);
    result->name = truncate(ops->eat(context, CS_SYNTAX_KIND_IdentifierToken, ERR_IdentifierExpected, true));
    result->end = ops->end(context, ops->read(result->name).missing, false, false);
}

void cs_directive_parse_unknown(const CsDirectiveTokenOps* ops, void* context, void* hash,
                                CsDirectiveSymbol* result) {
    result->prefix = hash;
    result->name = ops->eat(context, CS_SYNTAX_KIND_IdentifierToken, 0, false);
    result->end = ops->end(context, true, false, false);
    if (ops->read(result->name).missing) {
        result->prefix = ops->error(context, hash, ERR_PPDirectiveExpected);
    } else {
        result->name = ops->error(context, result->name, ERR_PPDirectiveExpected);
    }
}

static bool checksum_bytes_valid(CsFactText text) {
    if (text.length % 2 != 0) return false;
    for (size_t i = 0; i < text.length; ++i) {
        if (!cs_fact_is_hex_digit(text.data[i])) return false;
    }
    return true;
}

bool cs_directive_parse_pragma(const CsDirectiveTokenOps* ops, void* context, bool active,
                               void (*add_id)(void* list, void* token, CsSyntaxKind kind),
                               void* list, CsDirectivePragma* result) {
    *result = (CsDirectivePragma){0};
    const CsDirectiveToken token = ops->read(ops->current(context));
    if (token.contextual_kind == CS_SYNTAX_KIND_WarningKeyword) {
        result->keyword = ops->eat_contextual(context, CS_SYNTAX_KIND_WarningKeyword);
        CsSyntaxKind kind = ops->read(ops->current(context)).kind;
        if (kind != CS_SYNTAX_KIND_DisableKeyword && kind != CS_SYNTAX_KIND_RestoreKeyword) {
            result->style = ops->eat(context, CS_SYNTAX_KIND_DisableKeyword, WRN_IllegalPPWarning, active);
            result->end = ops->end(context, true, true, false);
            return false;
        }

        result->style = ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
        bool has_error = false;
        for (;;) {
            kind = ops->read(ops->current(context)).kind;
            if (kind == CS_SYNTAX_KIND_EndOfDirectiveToken) break;

            const bool valid = kind == CS_SYNTAX_KIND_NumericLiteralToken || kind == CS_SYNTAX_KIND_IdentifierToken;
            void* id = valid ? ops->eat(context, CS_SYNTAX_KIND_None, 0, true)
                             : ops->eat(context, CS_SYNTAX_KIND_NumericLiteralToken,
                                        WRN_IdentifierOrNumericLiteralExpected, active);
            has_error = has_error || ops->read(id).diagnostics;
            add_id(list, id, kind == CS_SYNTAX_KIND_IdentifierToken ? kind : CS_SYNTAX_KIND_NumericLiteralToken);
            if (ops->read(ops->current(context)).kind != CS_SYNTAX_KIND_CommaToken) break;

            add_id(list, ops->eat(context, CS_SYNTAX_KIND_None, 0, true), CS_SYNTAX_KIND_CommaToken);
        }
        result->end = ops->end(context, has_error || !active, true, false);
        return false;
    }

    if (token.kind == CS_SYNTAX_KIND_ChecksumKeyword) {
        result->keyword = ops->eat(context, CS_SYNTAX_KIND_None, 0, true);
        result->file = ops->eat(context, CS_SYNTAX_KIND_StringLiteralToken, WRN_IllegalPPChecksum, active);
        const CsDirectiveToken file = ops->read(result->file);
        result->guid = ops->eat(context, CS_SYNTAX_KIND_StringLiteralToken, WRN_IllegalPPChecksum,
                                active && !file.missing);
        const CsDirectiveToken guid = ops->read(result->guid);
        const bool bad_guid = active && !guid.missing && !cs_directive_guid_valid(guid.text);
        if (bad_guid) result->guid = ops->error(context, result->guid, WRN_IllegalPPChecksum);

        result->bytes = ops->eat(context, CS_SYNTAX_KIND_StringLiteralToken, WRN_IllegalPPChecksum,
                                 active && !guid.missing);
        const CsDirectiveToken bytes = ops->read(result->bytes);
        const bool bad_bytes = active && !bytes.missing && !checksum_bytes_valid(bytes.text);
        if (bad_bytes) result->bytes = ops->error(context, result->bytes, WRN_IllegalPPChecksum);

        const bool has_error = file.diagnostics || guid.diagnostics || bytes.diagnostics || bad_guid || bad_bytes;
        result->end = ops->end(context, has_error, true, false);
        return true;
    }

    result->keyword = ops->eat(context, CS_SYNTAX_KIND_WarningKeyword, WRN_IllegalPragma, active);
    result->style = ops->eat(context, CS_SYNTAX_KIND_DisableKeyword, 0, false);
    result->end = ops->end(context, true, true, false);
    return false;
}

void* cs_directive_parse_end(const CsDirectiveEndOps* ops, void* context, bool ignore_errors,
                             bool after_pragma, bool after_line_number) {
    unsigned diagnostic = 0;
    if (!ignore_errors) {
        if (after_pragma) diagnostic = WRN_EndOfPPLineExpected;
        else if (after_line_number) diagnostic = ERR_MissingPPFile;
        else diagnostic = ERR_EndOfPPLineExpected;
    }

    CsSyntaxKind kind = ops->current(context);
    while (kind != CS_SYNTAX_KIND_EndOfDirectiveToken && kind != CS_SYNTAX_KIND_EndOfFileToken) {
        ops->skip(context, diagnostic);
        diagnostic = 0;
        kind = ops->current(context);
    }
    return ops->finish(context, kind == CS_SYNTAX_KIND_EndOfDirectiveToken);
}

static unsigned nesting_error(CsDirectiveState state, CsSyntaxKind keyword) {
    const CsSyntaxKind opening = cs_directive_previous_branch_or_region(state);
    const bool region = opening == CS_SYNTAX_KIND_RegionDirectiveTrivia;
    const bool branch = cs_directive_is_branch(opening);
    switch (keyword) {
        case CS_SYNTAX_KIND_ElifKeyword:
        case CS_SYNTAX_KIND_ElseKeyword:
            if (opening == CS_SYNTAX_KIND_IfDirectiveTrivia || opening == CS_SYNTAX_KIND_ElifDirectiveTrivia)
                return 0;
            break;
        case CS_SYNTAX_KIND_EndIfKeyword:
            if (branch) return 0;
            break;
        case CS_SYNTAX_KIND_EndRegionKeyword:
            if (region) return 0;
            break;
        default:
            return 0;
    }
    if (region) return ERR_EndRegionDirectiveExpected;
    if (branch) return ERR_EndifDirectiveExpected;
    return ERR_UnexpectedDirective;
}

void cs_directive_parse_conditional(const CsDirectiveConditionalOps* ops, void* context, CsDirectiveState state,
                                    CsSyntaxKind keyword, bool active, bool end_active,
                                    CsDirectiveConditional* result) {
    *result = (CsDirectiveConditional){0};
    const bool initial = keyword == CS_SYNTAX_KIND_IfKeyword;
    const bool elif = keyword == CS_SYNTAX_KIND_ElifKeyword;
    const bool otherwise = keyword == CS_SYNTAX_KIND_ElseKeyword;
    const bool region = keyword == CS_SYNTAX_KIND_RegionKeyword || keyword == CS_SYNTAX_KIND_EndRegionKeyword;

    if (initial || elif) result->expression = ops->expression(context);
    result->end = ops->end(context, region);
    result->diagnostic = nesting_error(state, keyword);
    if (result->diagnostic) {
        result->active = active;
        if (elif) result->end = ops->preserve(result->end, result->expression);
        return;
    }

    result->active = initial || region ? active : end_active;
    if (initial || elif) result->condition = ops->evaluate(context, result->expression);
    if (initial || elif || otherwise) {
        result->taken = result->active && (otherwise || result->condition) &&
                        (initial || !cs_directive_previous_branch_taken(state));
    }
}

static void apply_node(const CsDirectiveTreeOps* ops, void* context, const void* node, CsDirectiveNode state) {
    if (state.token) {
        if (!state.contains_directives) return;
        if (state.leading) {
            const CsDirectiveNode trivia = ops->read(state.leading);
            if (trivia.contains_directives) apply_node(ops, context, state.leading, trivia);
        }
        if (state.trailing) {
            const CsDirectiveNode trivia = ops->read(state.trailing);
            if (trivia.contains_directives) apply_node(ops, context, state.trailing, trivia);
        }
    } else if (state.directive) {
        ops->apply(context, node);
    } else if (state.contains_directives) {
        for (int i = 0; i < state.slots; ++i) {
            const void* child = ops->slot(node, i);
            if (child) apply_node(ops, context, child, ops->read(child));
        }
    }
}

void cs_directive_apply_tree(const CsDirectiveTreeOps* ops, void* context, const void* node) {
    if (node) apply_node(ops, context, node, ops->read(node));
}

bool cs_directive_dotnet_whitespace(char16_t c) {
    if (c == u' ' || (c >= u'\t' && c <= u'\r') || c == 0x85 || c == 0xA0) return true;
    if (c < 0x100) return false;
    const int category = cs_fact_unicode_category(c);
    return category == 11 || category == 12 || category == 13;
}

static bool equal_ascii_ignore_case(CsFactText text, const char* lower, size_t length) {
    if (text.length != length) return false;
    for (size_t i = 0; i < length; ++i) {
        char16_t c = text.data[i];
        if (c >= u'A' && c <= u'Z') c = (char16_t)(c + (u'a' - u'A'));
        if (c != (unsigned char)lower[i]) return false;
    }
    return true;
}

static bool bool_try_parse(CsFactText text, bool* value) {
    size_t first = 0, last = text.length;
    while (first < last && (!text.data[first] || cs_directive_dotnet_whitespace(text.data[first]))) ++first;
    while (last > first && (!text.data[last - 1] || cs_directive_dotnet_whitespace(text.data[last - 1]))) --last;
    if (first == last) return false;
    const CsFactText trimmed = {text.data + first, last - first};
    if (equal_ascii_ignore_case(trimmed, "true", 4)) {
        *value = true;
        return true;
    }
    if (equal_ascii_ignore_case(trimmed, "false", 5)) {
        *value = false;
        return true;
    }
    return false;
}

typedef enum {
    PREC_NONE, PREC_OR, PREC_AND, PREC_EQUALITY
} DirectivePrecedence;

static DirectivePrecedence expression_precedence(CsSyntaxKind token) {
    switch (token) {
        case CS_SYNTAX_KIND_BarBarToken: return PREC_OR;
        case CS_SYNTAX_KIND_AmpersandAmpersandToken: return PREC_AND;
        case CS_SYNTAX_KIND_EqualsEqualsToken:
        case CS_SYNTAX_KIND_ExclamationEqualsToken: return PREC_EQUALITY;
        default: return PREC_NONE;
    }
}

static void* parse_expression(const CsDirectiveParseOps* ops, void* context, DirectivePrecedence minimum);

static void* parse_operand(const CsDirectiveParseOps* ops, void* context) {
    const CsSyntaxKind kind = ops->current(context);
    switch (kind) {
        case CS_SYNTAX_KIND_ExclamationToken: {
            void* token = ops->eat(context, CS_SYNTAX_KIND_None);
            void* operand = parse_operand(ops, context);
            return ops->make(CS_SYNTAX_KIND_LogicalNotExpression, token, operand, NULL);
        }
        case CS_SYNTAX_KIND_OpenParenToken: {
            void* open = ops->eat(context, CS_SYNTAX_KIND_None);
            void* inner = parse_expression(ops, context, PREC_OR);
            void* close = ops->eat(context, CS_SYNTAX_KIND_CloseParenToken);
            return ops->make(CS_SYNTAX_KIND_ParenthesizedExpression, open, inner, close);
        }
        case CS_SYNTAX_KIND_TrueKeyword:
        case CS_SYNTAX_KIND_FalseKeyword:
            return ops->make(cs_fact_get_literal_expression(kind), ops->eat(context, CS_SYNTAX_KIND_None), NULL, NULL);
        default:
            return ops->identifier(context, kind == CS_SYNTAX_KIND_IdentifierToken);
    }
}

static void* parse_expression(const CsDirectiveParseOps* ops, void* context, DirectivePrecedence minimum) {
    void* left = parse_operand(ops, context);
    for (;;) {
        const CsSyntaxKind kind = ops->current(context);
        const DirectivePrecedence precedence = expression_precedence(kind);
        if (precedence < minimum) return left;

        void* token = ops->eat(context, CS_SYNTAX_KIND_None);
        // Roslyn parses equality right to left and the logical operators left to right.
        const DirectivePrecedence right_minimum = precedence == PREC_EQUALITY ? PREC_EQUALITY :
                                                    (DirectivePrecedence)(precedence + 1);
        void* right = parse_expression(ops, context, right_minimum);
        left = ops->make(cs_fact_get_binary_expression(kind), left, token, right);
    }
}

void* cs_directive_parse_expression(const CsDirectiveParseOps* ops, void* context) {
    return parse_expression(ops, context, PREC_OR);
}

bool cs_directive_eval(const CsDirectiveExprOps* ops, const void* context, const void* expression) {
    if (!expression) return false;
    const CsSyntaxKind kind = ops->kind(expression);
    switch (kind) {
        case CS_SYNTAX_KIND_ParenthesizedExpression:
            return cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_EXPRESSION));
        case CS_SYNTAX_KIND_TrueLiteralExpression:
        case CS_SYNTAX_KIND_FalseLiteralExpression: {
            const void* token = ops->field(expression, CS_DIRECTIVE_TOKEN);
            return token && ops->kind(token) == CS_SYNTAX_KIND_TrueKeyword;
        }
        case CS_SYNTAX_KIND_LogicalAndExpression:
        case CS_SYNTAX_KIND_BitwiseAndExpression:
            return cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_LEFT)) &&
                   cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_RIGHT));
        case CS_SYNTAX_KIND_LogicalOrExpression:
        case CS_SYNTAX_KIND_BitwiseOrExpression:
            return cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_LEFT)) ||
                   cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_RIGHT));
        case CS_SYNTAX_KIND_EqualsExpression:
        case CS_SYNTAX_KIND_NotEqualsExpression: {
            const bool left = cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_LEFT));
            const bool right = cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_RIGHT));
            return kind == CS_SYNTAX_KIND_EqualsExpression ? left == right : left != right;
        }
        case CS_SYNTAX_KIND_LogicalNotExpression:
            return !cs_directive_eval(ops, context, ops->field(expression, CS_DIRECTIVE_OPERAND));
        case CS_SYNTAX_KIND_IdentifierName: {
            /* Preserve the historical recheck after the lexer interprets identifier escapes. */
            const CsFactText name = ops->identifier(expression);
            bool literal;
            return bool_try_parse(name, &literal) ? literal : ops->defined(context, name);
        }
        default:
            return false;
    }
}

static bool guid_all_hex(const char16_t* text, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (!cs_fact_is_hex_digit(text[i])) return false;
    }
    return true;
}

static bool guid_contains(CsFactText text, char16_t c) {
    for (size_t i = 0; i < text.length; ++i) {
        if (text.data[i] == c) return true;
    }
    return false;
}

static bool guid_compat_hex(const char16_t* text, size_t length, size_t limit) {
    size_t i = 0;
    if (i < length && text[i] == u'+') ++i;
    if (length - i > 1 && text[i] == u'0' && (text[i + 1] | 0x20) == u'x') i += 2;
    while (i < length && text[i] == u'0') ++i;
    return length - i <= limit && guid_all_hex(text + i, length - i);
}

static bool guid_d(CsFactText text) {
    const char16_t* g = text.data;
    if (text.length != 36 || g[8] != u'-' || g[13] != u'-' || g[18] != u'-' || g[23] != u'-') return false;
    if (!guid_all_hex(g + 24, 12)) return false;
    if (guid_all_hex(g, 8) && guid_all_hex(g + 9, 4) && guid_all_hex(g + 14, 4) && guid_all_hex(g + 19, 4))
        return true;
    if (!guid_contains(text, u'X') && !guid_contains(text, u'x') && !guid_contains(text, u'+')) return false;
    return guid_compat_hex(g, 8, 8) && guid_compat_hex(g + 9, 4, 4) &&
           guid_compat_hex(g + 14, 4, 4) && guid_compat_hex(g + 19, 4, 4);
}

/* The X form ignores whitespace even inside prefixes and components. */
static void guid_skip_space(CsFactText* input) {
    while (input->length && cs_directive_dotnet_whitespace(*input->data)) {
        ++input->data;
        --input->length;
    }
}

static bool guid_eat(CsFactText* input, char16_t c) {
    guid_skip_space(input);
    if (!input->length || *input->data != c) return false;
    ++input->data;
    --input->length;
    return true;
}

static bool guid_component(CsFactText* input, unsigned limit) {
    if (!guid_eat(input, u'0') || (!guid_eat(input, u'x') && !guid_eat(input, u'X'))) return false;
    bool any = false;
    unsigned digits = 0;
    for (;;) {
        guid_skip_space(input);
        if (!input->length || !cs_fact_is_hex_digit(*input->data)) break;
        if ((*input->data != u'0' || digits) && ++digits > limit) return false;
        any = true;
        ++input->data;
        --input->length;
    }
    return any;
}

static bool guid_x(CsFactText text) {
    if (!guid_eat(&text, u'{') || !guid_component(&text, 8) || !guid_eat(&text, u',') ||
        !guid_component(&text, 4) || !guid_eat(&text, u',') || !guid_component(&text, 4) ||
        !guid_eat(&text, u',') || !guid_eat(&text, u'{')) return false;
    for (int i = 0; i < 8; ++i) {
        if ((i && !guid_eat(&text, u',')) || !guid_component(&text, 2)) return false;
    }
    if (!guid_eat(&text, u'}') || !guid_eat(&text, u'}')) return false;
    guid_skip_space(&text);
    return !text.length;
}

bool cs_directive_guid_valid(CsFactText text) {
    guid_skip_space(&text);
    while (text.length && cs_directive_dotnet_whitespace(text.data[text.length - 1])) --text.length;
    if (!text.length) return false;
    switch (text.data[0]) {
        case u'(':
            return text.length == 38 && text.data[37] == u')' && guid_d((CsFactText){text.data + 1, 36});
        case u'{':
            if (guid_contains(text, u',')) return guid_x(text);
            return text.length == 38 && text.data[37] == u'}' && guid_d((CsFactText){text.data + 1, 36});
        default:
            if (guid_contains(text, u'-')) return guid_d(text);
            return text.length == 32 && guid_all_hex(text.data, text.length);
    }
}
