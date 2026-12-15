// Structural indentation for Pascal source.
#include "pascal_format.h"
#include "pascal_lexer.h"

#include "base/mem.h"

#include <ctype.h>
#include <string.h>

typedef enum FrameKind { FRAME_BLOCK, FRAME_BODY, FRAME_SECT, FRAME_USES, FRAME_ROUTINE,
                         FRAME_HANG, FRAME_IF, FRAME_PAREN } FrameKind;
typedef enum BlockKind { BLOCK_BEGIN, BLOCK_TRY, BLOCK_CASE, BLOCK_REPEAT, BLOCK_ASM, BLOCK_INIT } BlockKind;

typedef struct Frame {
    FrameKind kind;
    BlockKind block;
    int level, line;
    bool routine_body, bodyless, has_locals;
    bool align, line_start, label;
} Frame;

typedef ARRAY(Frame) Frames;

typedef struct State {
    Frames frames;
    bool in_stmt;
    int stmt_indent, stmt_line;
    bool body_header, unit_interface;
} State;

typedef struct IfSave {
    State start, first_end;
    bool had_else;
} IfSave;

typedef struct PascalFormatter {
    StrView source;
    const PascalTokens *tokens;
    int indent;
    State state;
    ARRAY(IfSave) directives;
    Str *error;
    int error_line;
    int *level, *comment_of, *follow;
    bool *continuation;
    ARRAY(int) pending_comments;
    ARRAY(size_t) line_starts;
    int token_line, current_level;
} PascalFormatter;

static void fail(PascalFormatter *f, const char *msg, int line) {
    if (!f->error->len) {
        str_set(f->error, sv_from_cstr(msg));
        f->error_line = line + 1;
    }
}

static bool is_code(PascalTokenKind kind) {
    return kind != PASCAL_NEWLINE && kind != PASCAL_COMMENT && kind != PASCAL_DOC_COMMENT && kind != PASCAL_DIRECTIVE;
}

static bool word_is(StrView word, const char *keyword) {
    for (size_t i = 0; i < word.len; ++i)
        if (!keyword[i] || tolower((unsigned char)word.ptr[i]) != keyword[i]) return false;
    return keyword[word.len] == '\0';
}

static size_t next_code(const PascalFormatter *f, size_t i) {
    for (size_t j = i + 1; j < f->tokens->len; ++j) {
        if (is_code(f->tokens->items[j].kind)) return j;
    }
    return f->tokens->len;
}

static bool last_on_line(const PascalFormatter *f, size_t i) {
    for (size_t j = i + 1; j < f->tokens->len; ++j) {
        const PascalTokenKind kind = f->tokens->items[j].kind;
        if (kind == PASCAL_NEWLINE) return true;
        if (is_code(kind)) return false;
    }
    return true;
}

static StrView word_at(const PascalFormatter *f, size_t i) {
    if (i >= f->tokens->len || f->tokens->items[i].kind != PASCAL_IDENTIFIER) return SV_LIT("");
    return f->tokens->items[i].text;
}

static StrView text_at(const PascalFormatter *f, size_t i) {
    return i < f->tokens->len ? f->tokens->items[i].text : SV_LIT("");
}

static Frame *top(PascalFormatter *f) {
    return f->state.frames.len ? &f->state.frames.items[f->state.frames.len - 1] : NULL;
}

static bool top_is(const PascalFormatter *f, FrameKind kind) {
    return f->state.frames.len && f->state.frames.items[f->state.frames.len - 1].kind == kind;
}

static void pop_hangs(PascalFormatter *f) {
    while (top_is(f, FRAME_HANG) || top_is(f, FRAME_IF)) --f->state.frames.len;
}

static Frame context(const PascalFormatter *f) {
    for (size_t i = f->state.frames.len; i-- > 0;) {
        const Frame frame = f->state.frames.items[i];
        if (frame.kind != FRAME_HANG && frame.kind != FRAME_IF) return frame;
    }
    return (Frame){.kind = FRAME_HANG};
}

static int inner(const PascalFormatter *f) {
    for (size_t i = f->state.frames.len; i-- > 0;) {
        const Frame *frame = &f->state.frames.items[i];
        switch (frame->kind) {
        case FRAME_IF: continue;
        case FRAME_HANG:
        case FRAME_PAREN: return frame->level;
        default: return frame->level + 1;
        }
    }
    return 0;
}

static int statement_level(const PascalFormatter *f) {
    if (f->state.in_stmt && !top_is(f, FRAME_PAREN) && !top_is(f, FRAME_USES)) return f->state.stmt_indent + 1;
    return inner(f);
}

static void push(PascalFormatter *f, FrameKind kind, int level, BlockKind block) {
    const Frame frame = {.kind = kind, .block = block, .level = level, .line = f->token_line};
    array_push(&f->state.frames, frame);
}

static size_t lead(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i;
}

static size_t original_lead(const PascalFormatter *f, int line) {
    return lead(sv_tail(f->source, f->line_starts.items[line]));
}

static bool in_asm(PascalFormatter *f) { return top_is(f, FRAME_BLOCK) && top(f)->block == BLOCK_ASM; }

static bool is_routine_word(StrView w) {
    return word_is(w, "procedure") || word_is(w, "function") || word_is(w, "constructor") || word_is(w, "destructor") || word_is(w, "operator");
}
static bool is_section_word(StrView w) {
    return word_is(w, "type") || word_is(w, "var") || word_is(w, "const") || word_is(w, "label") || word_is(w, "resourcestring") || word_is(w, "threadvar");
}
static bool is_visibility(StrView w) {
    return word_is(w, "private") || word_is(w, "protected") || word_is(w, "public") || word_is(w, "published") || word_is(w, "strict") ||
           word_is(w, "automated");
}

// Whether token i (procedure/function/... or `class` before one) starts a routine header.
static bool header_at(const PascalFormatter *f, size_t i, size_t prev) {
    StrView w = word_at(f, i);
    if (word_is(w, "class")) {
        if (!is_routine_word(word_at(f, next_code(f, i)))) return false;
    } else if (!is_routine_word(w)) {
        return false;
    }
    if (prev >= f->tokens->len) return true;
    const StrView p = f->tokens->items[prev].text;
    const StrView pw = word_at(f, prev);
    if (word_is(pw, "class") && !word_is(w, "class")) return false;  // handled at `class`
    if (sv_eq_cstr(p, "=") || sv_eq_cstr(p, ":") || sv_eq_cstr(p, "(") || sv_eq_cstr(p, ",") || word_is(pw, "to") || word_is(pw, "of")) return false;
    return true;
}

// Whether token i opens a class/record/object/interface body that ends with `end`.
static bool body_opener(const PascalFormatter *f, size_t i, size_t prev) {
    const StrView w = word_at(f, i);
    const StrView pw = prev < f->tokens->len ? word_at(f, prev) : SV_LIT("");
    const StrView p = prev < f->tokens->len ? f->tokens->items[prev].text : SV_LIT("");
    if (word_is(w, "record")) return true;
    if (word_is(w, "object")) return !word_is(pw, "of");
    const bool after_eq = sv_eq_cstr(p, "=") || word_is(pw, "packed") || word_is(pw, "bitpacked");
    if (word_is(w, "type")) return sv_eq_cstr(p, "=") && word_is(word_at(f, next_code(f, i)), "helper");
    if (!word_is(w, "class") && !word_is(w, "interface") && !word_is(w, "dispinterface") && !word_is(w, "objcclass") && !word_is(w, "objcprotocol") &&
        !word_is(w, "objccategory"))
        return false;
    if (!after_eq) return false;
    size_t j = next_code(f, i);
    if (word_is(word_at(f, j), "of")) return false;
    while (word_is(word_at(f, j), "abstract") || word_is(word_at(f, j), "sealed") || word_is(word_at(f, j), "external")) j = next_code(f, j);
    if (sv_eq_cstr(text_at(f, j), "(")) {
        int depth = 0;
        for (; j < f->tokens->len; j = next_code(f, j)) {
            if (sv_eq_cstr(f->tokens->items[j].text, "(")) depth++;
            if (sv_eq_cstr(f->tokens->items[j].text, ")") && --depth == 0) break;
        }
        j = next_code(f, j);
    }
    return !sv_eq_cstr(text_at(f, j), ";");
}

static void process_token(PascalFormatter *f, size_t i, size_t prev, bool first) {
    const PascalToken *t = &f->tokens->items[i];
    const StrView w = t->kind == PASCAL_IDENTIFIER ? t->text : SV_LIT("");
    const StrView tx = t->text;
    int level = -2;  // computed below for a line's first token
    int open_level = -1;
    bool clears = false;        // ends the statement in progress
    bool hang_after = false;    // a `then`/`do`/`else`/label at the end of the line hangs the next one
    bool label = false;
    bool routine_body = false;

    // Inside an asm block only its `end` counts.
    const Frame ctx = context(f);
    if (in_asm(f) && !word_is(w, "end")) {
        if (first) f->level[(size_t)(t->line)] = -1;
        return;
    }

    if (top_is(f, FRAME_PAREN)) {
        if (first && top(f)->align) f->follow[(size_t)(t->line)] = top(f)->line;
        if (sv_eq_cstr(tx, ")") || sv_eq_cstr(tx, "]")) {
            level = top(f)->level - 1;
            // `[Attribute]` or `['{GUID}']` alone on a line ends no statement but starts none either.
            if (sv_eq_cstr(tx, "]") && top(f)->line_start && last_on_line(f, i)) clears = true;
            --f->state.frames.len;
        } else {
            level = statement_level(f);
        }
    } else if (sv_eq_cstr(tx, ")") || sv_eq_cstr(tx, "]")) {
        fail(f, sv_eq_cstr(tx, ")") ? "unbalanced ')'" : "unbalanced ']'", t->line);
        level = inner(f);
    } else if (word_is(w, "end")) {
        pop_hangs(f);
        const bool dot = sv_eq_cstr(text_at(f, next_code(f, i)), ".");
        while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES) || (dot && top_is(f, FRAME_ROUTINE))) --f->state.frames.len;
        if (top_is(f, FRAME_BLOCK) || top_is(f, FRAME_BODY)) {
            level = top(f)->level;
            const bool body = top(f)->routine_body;
            --f->state.frames.len;
            if (body && top_is(f, FRAME_ROUTINE)) --f->state.frames.len;
        } else if (dot || !f->state.frames.len) {
            level = 0;
            if (!dot) fail(f, "'end' with no open block", t->line);
        } else {
            fail(f, "'end' with no open block", t->line);
            level = inner(f);
        }
        if (dot) f->state.frames.len = 0;
        clears = true;
    } else if (word_is(w, "until")) {
        pop_hangs(f);
        if (top_is(f, FRAME_BLOCK) && top(f)->block == BLOCK_REPEAT) {
            level = top(f)->level;
            --f->state.frames.len;
        } else {
            fail(f, "'until' with no 'repeat'", t->line);
            level = inner(f);
        }
    } else if (word_is(w, "except") || word_is(w, "finally")) {
        pop_hangs(f);
        if (top_is(f, FRAME_BLOCK) && top(f)->block == BLOCK_TRY) {
            level = top(f)->level;
        } else {
            fail(f, word_is(w, "except") ? "'except' with no 'try'" : "'finally' with no 'try'", t->line);
            level = inner(f);
        }
        clears = true;
    } else if (word_is(w, "else") || (word_is(w, "otherwise") && ctx.kind == FRAME_BLOCK && ctx.block == BLOCK_CASE)) {
        while (top_is(f, FRAME_HANG)) --f->state.frames.len;
        if (top_is(f, FRAME_IF)) {
            level = top(f)->level;
            --f->state.frames.len;
            hang_after = true;
        } else if (top_is(f, FRAME_BLOCK) && (top(f)->block == BLOCK_CASE || top(f)->block == BLOCK_TRY)) {
            level = top(f)->level;
        } else {
            level = inner(f);
            hang_after = true;
        }
        clears = true;
    } else if (word_is(w, "begin") || (word_is(w, "asm") && (top_is(f, FRAME_ROUTINE) || top_is(f, FRAME_SECT)))) {
        if (top_is(f, FRAME_HANG)) {
            // After a case label both styles are common: `begin` under the label or one level in; the
            // source's choice is kept.
            level = top(f)->level - 1;
            if (top(f)->label && original_lead(f, t->line) > original_lead(f, top(f)->line)) level = top(f)->level;
            --f->state.frames.len;
            open_level = level;
        } else {
            while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES)) --f->state.frames.len;
            if (top_is(f, FRAME_ROUTINE)) {
                level = top(f)->level;
                open_level = level;
                routine_body = true;
            } else if (!f->state.frames.len) {
                level = 0;
                open_level = 0;
            } else {
                level = statement_level(f);
            }
        }
        clears = true;
    } else if ((word_is(w, "try") || word_is(w, "repeat") || word_is(w, "asm") || word_is(w, "case")) &&
               !((ctx.kind == FRAME_BODY))) {
        level = statement_level(f);
        clears = !word_is(w, "case");
    } else if (is_visibility(w) && ctx.kind == FRAME_BODY && top_is(f, FRAME_BODY)) {
        level = top(f)->level;
        clears = true;
    } else if (word_is(w, "interface") && !(prev < f->tokens->len && sv_eq_cstr(f->tokens->items[prev].text, "="))) {
        f->state.frames.len = 0;
        f->state.unit_interface = true;
        level = 0;
        clears = true;
    } else if (word_is(w, "implementation")) {
        f->state.frames.len = 0;
        f->state.unit_interface = false;
        level = 0;
        clears = true;
    } else if (word_is(w, "initialization") || word_is(w, "finalization")) {
        f->state.frames.len = 0;
        level = 0;
        push(f, FRAME_BLOCK, 0, BLOCK_INIT);
        clears = true;
    } else if ((word_is(w, "program") || word_is(w, "unit") || word_is(w, "library") || word_is(w, "package")) && !f->state.frames.len && first) {
        level = 0;
    } else if ((is_section_word(w) || word_is(w, "uses")) && !(word_is(w, "type") && prev < f->tokens->len && sv_eq_cstr(f->tokens->items[prev].text, "=")) &&
               !((ctx.kind == FRAME_BODY || ctx.kind == FRAME_BLOCK))) {
        while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES)) --f->state.frames.len;
        pop_hangs(f);
        while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES)) --f->state.frames.len;
        level = top_is(f, FRAME_ROUTINE) ? top(f)->level : (!f->state.frames.len ? 0 : inner(f));
        if (top_is(f, FRAME_ROUTINE)) top(f)->has_locals = true;
        push(f, word_is(w, "uses") ? FRAME_USES : FRAME_SECT, level, BLOCK_BEGIN);
        clears = true;
    } else if (header_at(f, i, prev) && !((ctx.kind == FRAME_BODY || ctx.kind == FRAME_BLOCK))) {
        while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES)) --f->state.frames.len;
        pop_hangs(f);
        while (top_is(f, FRAME_SECT) || top_is(f, FRAME_USES)) --f->state.frames.len;
        if (top_is(f, FRAME_ROUTINE)) {
            level = top(f)->level + 1;
            top(f)->has_locals = true;
            push(f, FRAME_ROUTINE, level, BLOCK_BEGIN);
        } else if (f->state.unit_interface) {
            level = !f->state.frames.len ? 0 : inner(f);
        } else {
            level = !f->state.frames.len ? 0 : inner(f);
            push(f, FRAME_ROUTINE, level, BLOCK_BEGIN);
        }
    } else if ((word_is(w, "forward") || word_is(w, "external")) && top_is(f, FRAME_ROUTINE) && !top(f)->has_locals && prev < f->tokens->len &&
               sv_eq_cstr(f->tokens->items[prev].text, ";")) {
        top(f)->bodyless = true;
        level = inner(f);
    } else {
        level = statement_level(f);
    }

    if (first) {
        if (level < 0) level = 0;
        f->level[(size_t)(t->line)] = level;
        f->current_level = level;
        if (!f->state.in_stmt || clears) {
            f->state.stmt_indent = level;
            f->state.stmt_line = t->line;
        }
        // Comment lines just above take this line's level, unless it closes a block.
        const bool closer = word_is(w, "end") || word_is(w, "until") || word_is(w, "except") || word_is(w, "finally");
        if (!closer) {
            for (size_t j = 0; j < f->pending_comments.len; ++j) f->level[f->pending_comments.items[j]] = level;
        }
        f->pending_comments.len = 0;
    }

    // Post: open frames.
    if (word_is(w, "begin") || (word_is(w, "asm") && !(ctx.kind == FRAME_BODY))) {
        const int bl = open_level >= 0 ? open_level : (first ? level : f->state.stmt_indent);
        push(f, FRAME_BLOCK, bl, word_is(w, "asm") ? BLOCK_ASM : BLOCK_BEGIN);
        top(f)->routine_body = routine_body;
        if (routine_body && f->state.frames.len >= 2) f->state.frames.items[f->state.frames.len - 2].has_locals = true;
    } else if ((word_is(w, "try") || word_is(w, "repeat") || word_is(w, "case")) && !(ctx.kind == FRAME_BODY)) {
        const int bl = first ? level : f->state.stmt_indent;
        push(f, FRAME_BLOCK, bl, word_is(w, "try") ? BLOCK_TRY : (word_is(w, "repeat") ? BLOCK_REPEAT : BLOCK_CASE));
    } else if (word_is(w, "if")) {
        push(f, FRAME_IF, first ? level : f->state.stmt_indent, BLOCK_BEGIN);
    } else if (body_opener(f, i, prev)) {
        push(f, FRAME_BODY, first ? level : f->state.stmt_indent, BLOCK_BEGIN);
        f->state.body_header = true;
        clears = true;
    } else if (sv_eq_cstr(tx, "(") || sv_eq_cstr(tx, "[")) {
        push(f, FRAME_PAREN, f->current_level + 1, BLOCK_BEGIN);
        top(f)->align = !last_on_line(f, i);
        top(f)->line_start = first;
    } else if (sv_eq_cstr(tx, ";")) {
        pop_hangs(f);
        if (top_is(f, FRAME_USES)) --f->state.frames.len;
        if (top_is(f, FRAME_ROUTINE) && top(f)->bodyless) --f->state.frames.len;
        clears = true;
    } else if (sv_eq_cstr(tx, ":") && top_is(f, FRAME_BLOCK) && top(f)->block == BLOCK_CASE) {
        clears = true;
        hang_after = true;
        label = true;
    } else if (word_is(w, "then") || word_is(w, "do") || word_is(w, "of") || word_is(w, "except") || word_is(w, "finally") || word_is(w, "otherwise")) {
        clears = true;
        hang_after = word_is(w, "then") || word_is(w, "do");
    }

    if (clears) {
        f->state.in_stmt = false;
    } else if (!f->state.body_header) {
        f->state.in_stmt = true;
    }
    if (hang_after && last_on_line(f, i)) {
        push(f, FRAME_HANG, f->state.stmt_indent + 1, BLOCK_BEGIN);
        top(f)->label = label;
        top(f)->line = f->state.stmt_line;
    }
}


static void copy_state(State *target, const State *source) {
    Frames frames = target->frames;
    array_reserve(&frames, source->frames.len);
    if (source->frames.len) memcpy(frames.items, source->frames.items, source->frames.len * sizeof(*frames.items));
    frames.len = source->frames.len;
    *target = *source;
    target->frames = frames;
}

static void free_snapshot(IfSave *save) {
    array_free(&save->start.frames);
    array_free(&save->first_end.frames);
}

static void process_directive(PascalFormatter *f, const PascalToken *token) {
    const StrView text = token->text;
    const size_t start = text.ptr[0] == '{' ? 2 : 3;
    size_t end = start;
    while (end < text.len && isalpha((unsigned char)text.ptr[end])) ++end;
    const StrView name = sv_sub(text, start, end - start);
    if (word_is(name, "if") || word_is(name, "ifdef") || word_is(name, "ifndef") || word_is(name, "ifopt")) {
        IfSave snapshot = {0};
        copy_state(&snapshot.start, &f->state);
        array_push(&f->directives, snapshot);
    } else if (f->directives.len) {
        IfSave *snapshot = &f->directives.items[f->directives.len - 1];
        if (word_is(name, "else") || word_is(name, "elseif")) {
            if (!snapshot->had_else) {
                copy_state(&snapshot->first_end, &f->state);
                snapshot->had_else = true;
            }
            copy_state(&f->state, &snapshot->start);
        } else if (word_is(name, "endif") || word_is(name, "ifend")) {
            if (snapshot->had_else) copy_state(&f->state, &snapshot->first_end);
            free_snapshot(snapshot);
            --f->directives.len;
        }
    }
}

static void classify_lines(PascalFormatter *f) {
    array_push(&f->line_starts, 0);
    for (size_t i = 0; i < f->source.len; ++i)
        if (f->source.ptr[i] == '\n') array_push(&f->line_starts, i + 1);
    const size_t count = f->line_starts.len;
    f->level = xcalloc(count, sizeof(*f->level));
    f->comment_of = xcalloc(count, sizeof(*f->comment_of));
    f->continuation = xcalloc(count, sizeof(*f->continuation));
    f->follow = xcalloc(count, sizeof(*f->follow));
    for (size_t i = 0; i < count; ++i) f->level[i] = f->comment_of[i] = f->follow[i] = -1;

    size_t previous = f->tokens->len;
    int seen_line = -1;
    for (size_t i = 0; i < f->tokens->len; ++i) {
        const PascalToken *token = &f->tokens->items[i];
        if (token->kind == PASCAL_NEWLINE) {
            if (f->state.body_header) f->state.in_stmt = false;
            f->state.body_header = false;
            continue;
        }
        const int line = token->line;
        f->token_line = line;
        const bool first = line != seen_line && !f->continuation[line];
        seen_line = line;
        if (!is_code(token->kind)) {
            for (int l = line + 1; l <= token->end_line && (size_t)l < count; ++l) {
                f->continuation[l] = true;
                if (token->kind != PASCAL_DIRECTIVE) f->comment_of[l] = line;
            }
            if (token->kind == PASCAL_DIRECTIVE) {
                process_directive(f, token);
            } else if (first && !in_asm(f)) {
                if (top_is(f, FRAME_PAREN) && top(f)->align) f->follow[line] = top(f)->line;
                f->level[line] = statement_level(f);
                f->current_level = f->level[line];
                array_push(&f->pending_comments, line);
            }
        } else {
            process_token(f, i, previous, first);
            previous = i;
        }
    }
    if (!f->error->len) {
        for (size_t i = f->state.frames.len; i-- > 0;) {
            const Frame *frame = &f->state.frames.items[i];
            if (frame->kind == FRAME_BLOCK || frame->kind == FRAME_BODY || frame->kind == FRAME_PAREN) {
                fail(f, frame->kind == FRAME_PAREN ? "unclosed bracket" : "block with no 'end'", frame->line);
                break;
            }
        }
    }
}

static void formatter_free(PascalFormatter *f) {
    for (size_t i = 0; i < f->directives.len; ++i) free_snapshot(&f->directives.items[i]);
    array_free(&f->directives);
    array_free(&f->state.frames);
    array_free(&f->line_starts);
    array_free(&f->pending_comments);
    free(f->level);
    free(f->comment_of);
    free(f->continuation);
    free(f->follow);
}

static StrView line_text(const PascalFormatter *f, size_t line) {
    const size_t start = f->line_starts.items[line];
    const size_t end = line + 1 < f->line_starts.len ? f->line_starts.items[line + 1] - 1 : f->source.len;
    if (start == end) return SV_LIT("");
    return sv_sub(f->source, start, end - start);
}

static bool in_set(char c, const char *set) { return c != '\0' && strchr(set, c); }

static bool only_space(StrView text, const char *allowed) {
    for (size_t i = 0; i < text.len; ++i)
        if (!in_set(text.ptr[i], allowed)) return false;
    return true;
}

static StrView rstrip(StrView text) {
    while (text.len && in_set(text.ptr[text.len - 1], " \t\r\f\v")) --text.len;
    return text;
}

static bool is_assign_op(StrView text) {
    return sv_eq_cstr(text, ":=") || sv_eq_cstr(text, "+=") || sv_eq_cstr(text, "-=") ||
           sv_eq_cstr(text, "*=") || sv_eq_cstr(text, "/=");
}

static bool word_like(const PascalToken *token) {
    return token->kind == PASCAL_IDENTIFIER || token->kind == PASCAL_NUMBER || token->kind == PASCAL_STRING ||
           token->kind == PASCAL_CHAR || sv_eq_cstr(token->text, ")") || sv_eq_cstr(token->text, "]");
}

static StrView spacing(const PascalFormatter *f, const PascalToken *previous, const PascalToken *token) {
    const size_t end = previous->offset + previous->text.len;
    const StrView gap = sv_sub(f->source, end, token->offset - end);
    const StrView text = token->text;
    const bool comma_or_semi = sv_eq_cstr(text, ",") || sv_eq_cstr(text, ";");
    if (comma_or_semi && word_like(previous) && only_space(gap, " \t")) return SV_LIT("");
    if (gap.len) return gap;
    if (sv_eq_cstr(previous->text, ",") && !comma_or_semi && !sv_eq_cstr(text, ")") && !sv_eq_cstr(text, "]"))
        return SV_LIT(" ");
    if (is_assign_op(previous->text) || is_assign_op(text)) return SV_LIT(" ");
    return gap;
}

static void indent_line(Str *out, int64_t spaces) {
    for (int64_t i = 0; i < spaces; ++i) str_push(out, ' ');
}

static void render_line(const PascalFormatter *f, size_t line, size_t first_token, const int *delta, Str *out) {
    const StrView raw = line_text(f, line);
    if (only_space(raw, " \t\r\f\v")) return;
    if (f->level[line] < 0) {
        str_set(out, rstrip(raw));
        return;
    }
    const int followed = f->follow[line];
    const int64_t spaces = followed >= 0 ? (int64_t)lead(raw) + delta[followed] : (int64_t)f->level[line] * f->indent;
    indent_line(out, spaces);
    const PascalToken *previous = NULL;
    for (size_t i = first_token; i < f->tokens->len; ++i) {
        const PascalToken *token = &f->tokens->items[i];
        if (token->kind == PASCAL_NEWLINE) break;
        if (previous) str_append(out, spacing(f, previous, token));
        const size_t newline = sv_find_char(token->text, '\n', 0);
        str_append(out, sv_sub(token->text, 0, newline));
        if (newline != SV_NPOS) break;
        previous = token;
    }
    const size_t length = rstrip(str_view(out)).len;
    if (length < out->len) str_erase(out, length, out->len - length);
}

static int comment_delta(const PascalFormatter *f, const int *delta, int head) {
    const int shift = head >= 0 ? delta[head] : 0;
    if (shift >= 0) return shift;
    for (size_t i = (size_t)head + 1; i < f->line_starts.len && f->comment_of[i] == head; ++i) {
        const StrView raw = line_text(f, i);
        size_t spaces = 0;
        while (spaces < raw.len && raw.ptr[spaces] == ' ') ++spaces;
        if (spaces < raw.len && (int64_t)spaces < -(int64_t)shift && !only_space(raw, " \t\r")) return 0;
    }
    return shift;
}

static void render(const PascalFormatter *f, Str *out) {
    const size_t count = f->line_starts.len;
    size_t *first = xcalloc(count, sizeof(*first));
    int *delta = xcalloc(count, sizeof(*delta));
    Str *lines = xcalloc(count, sizeof(*lines));
    for (size_t i = 0; i < count; ++i) first[i] = f->tokens->len;
    for (size_t i = f->tokens->len; i-- > 0;) {
        const PascalToken *token = &f->tokens->items[i];
        if (token->kind != PASCAL_NEWLINE) first[token->line] = i;
    }
    for (size_t i = 0; i < count; ++i) {
        if (f->continuation[i]) continue;
        const StrView raw = line_text(f, i);
        if (f->level[i] >= 0 && !only_space(raw, " \t\r\f\v")) {
            const int followed = f->follow[i];
            int64_t shift = followed >= 0 ? (int64_t)lead(raw) + delta[followed] : (int64_t)f->level[i] * f->indent;
            if (shift < 0) shift = 0;
            delta[i] = (int)shift - (int)lead(raw);
        }
        render_line(f, i, first[i], delta, &lines[i]);
    }
    for (size_t i = 0; i < count; ++i) {
        if (!f->continuation[i]) continue;
        StrView raw = rstrip(line_text(f, i));
        if (!raw.len) continue;
        const int shift = comment_delta(f, delta, f->comment_of[i]);
        if (shift > 0) indent_line(&lines[i], shift);
        else if (shift < 0) raw = sv_tail(raw, (size_t)-(int64_t)shift);
        str_append(&lines[i], raw);
    }
    size_t last = count;
    while (last && !lines[last - 1].len) --last;
    for (size_t i = 0; i < count; ++i) {
        if (i < last) {
            str_append(out, str_view(&lines[i]));
            str_push(out, '\n');
        }
        str_free(&lines[i]);
    }
    free(lines);
    free(delta);
    free(first);
}

// Comments can change indentation while retaining all their non-space bytes.
static bool same_comment(StrView a, StrView b) {
    size_t i = 0, j = 0;
    for (;;) {
        while (i < a.len && in_set(a.ptr[i], " \t\r\n\f\v")) ++i;
        while (j < b.len && in_set(b.ptr[j], " \t\r\n\f\v")) ++j;
        if (i == a.len || j == b.len) return i == a.len && j == b.len;
        if (a.ptr[i++] != b.ptr[j++]) return false;
    }
}

static void check_tokens(const PascalTokens *before, const PascalTokens *after, PascalFormatResult *result) {
    size_t i = 0, j = 0;
    for (;;) {
        while (i < before->len && before->items[i].kind == PASCAL_NEWLINE) ++i;
        while (j < after->len && after->items[j].kind == PASCAL_NEWLINE) ++j;
        if (i == before->len || j == after->len) break;
        const PascalToken *a = &before->items[i++], *b = &after->items[j++];
        const bool comment = a->kind == PASCAL_COMMENT || a->kind == PASCAL_DOC_COMMENT;
        if (a->kind != b->kind || (comment ? !same_comment(a->text, b->text) : !sv_eq(a->text, b->text))) {
            str_set(&result->error, SV_LIT("formatting would change the code here (mep's formatter refused)"));
            result->error_line = a->line + 1;
            return;
        }
    }
    if (i != before->len || j != after->len)
        str_set(&result->error, SV_LIT("formatting would change the code (mep's formatter refused)"));
}

void pascal_format(StrView source, const PascalFormatOptions *options, PascalFormatResult *result) {
    *result = (PascalFormatResult){0};
    PascalLexResult before;
    pascal_lex(source, &before);
    Str output = {0};
    if (before.error.len) {
        str_set(&result->error, str_view(&before.error));
        result->error_line = before.error_line + 1;
    } else {
        int indent = options ? options->indent : 2;
        if (indent <= 0 || indent > 16) indent = 2;
        PascalFormatter formatter = {.source = source, .tokens = &before.tokens, .indent = indent,
                                     .error = &result->error};
        classify_lines(&formatter);
        result->error_line = formatter.error_line;
        if (!result->error.len) {
            render(&formatter, &output);
            PascalLexResult after;
            pascal_lex(str_view(&output), &after);
            check_tokens(&before.tokens, &after.tokens, result);
            pascal_lex_free(&after);
        }
        formatter_free(&formatter);
    }
    pascal_lex_free(&before);
    result->ok = !result->error.len;
    if (result->ok) {
        result->text = output;
    } else {
        str_free(&output);
        str_set(&result->text, source);
    }
}

void pascal_format_result_free(PascalFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
