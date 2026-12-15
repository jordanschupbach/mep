#include "nix_parse_driver.h"

#include "base/array.h"

int nix_parse_next_action(int state, int token) {
    const int action = nix_parse_has_explicit[state] ? nix_parse_action[state][token] : 0;
    if (action != 0) return action;
    const int rule = nix_parse_default_reduce[state];
    return rule >= 0 ? -rule - 1 : NIX_PARSE_EXPLICIT_ERROR;
}

size_t nix_parse_simulate(const int *states, size_t state_count, const int *tokens, size_t token_count) {
    ARRAY(int) stack = ARRAY_INIT;
    if (state_count == 0) return 0;
    array_reserve(&stack, state_count);
    memcpy(stack.items, states, state_count * sizeof(*states));
    stack.len = state_count;

    size_t i = 0;
    for (int guard = 0; guard < 100000; ++guard) {
        const int state = array_last(&stack);
        if (state == NIX_PARSE_FINAL_STATE) {
            i = token_count;
            break;
        }
        if (nix_parse_has_explicit[state] && i >= token_count) break;
        const int action = nix_parse_next_action(state, i < token_count ? tokens[i] : T_END);
        if (action == NIX_PARSE_EXPLICIT_ERROR) break;
        if (action > 0) {
            array_push(&stack, action - 1);
            ++i;
            continue;
        }

        const int rule = -action - 1;
        const size_t pop = (size_t)nix_parse_rule_len[rule];
        if (pop >= stack.len) break;
        stack.len -= pop;
        const int next = nix_parse_goto[array_last(&stack)][nix_parse_rule_lhs[rule]];
        if (next < 0) break;
        array_push(&stack, next);
    }
    array_free(&stack);
    return i;
}

Str nix_parse_syntax_message(int state, int token) {
    Str message = str_from(SV_LIT("syntax error, unexpected "));
    str_append_cstr(&message, nix_parse_token_names[token]);

    // Bison includes the expected alternatives only when there are at most four.
    int expected[4];
    size_t count = 0;
    for (int t = 0; t < NIX_PARSE_TOKEN_COUNT; ++t) {
        const int action = nix_parse_action[state][t];
        if (t == T_ERROR || action == 0 || action == NIX_PARSE_EXPLICIT_ERROR) continue;
        if (count == sizeof(expected) / sizeof(expected[0])) return message;
        expected[count++] = t;
    }
    for (size_t i = 0; i < count; ++i) {
        str_append_cstr(&message, i == 0 ? ", expecting " : " or ");
        str_append_cstr(&message, nix_parse_token_names[expected[i]]);
    }
    return message;
}

typedef struct ParseDriver {
    NixParseLexed lexed;
    size_t next;
    ARRAY(NixLexToken) inserted;  // newest inserted token is read first
    ARRAY(int) states;
    ARRAY(NixParseLoc) locations;
    int repairs;
} ParseDriver;

static const NixLexToken *peek_token(const ParseDriver *driver) {
    if (driver->inserted.len) return &array_last(&driver->inserted);
    return &driver->lexed.tokens[driver->next];
}

static NixLexToken take_token(ParseDriver *driver) {
    const NixLexToken token = *peek_token(driver);
    if (driver->inserted.len) --driver->inserted.len;
    else if (token.tok != T_END) ++driver->next;
    return token;
}

static size_t upcoming(const ParseDriver *driver, int *tokens, size_t limit) {
    size_t count = 0;
    for (size_t i = driver->inserted.len; i && count < limit; --i)
        tokens[count++] = driver->inserted.items[i - 1].tok;
    for (size_t i = driver->next; i < driver->lexed.token_count && count < limit; ++i) {
        tokens[count++] = driver->lexed.tokens[i].tok;
        if (tokens[count - 1] == T_END) break;
    }
    return count;
}

static void insert_token(ParseDriver *driver, int kind) {
    const int pos = array_last(&driver->locations).end;
    const int src = peek_token(driver)->src_start;
    const NixLexToken token = {.tok = kind, .begin = pos, .end = pos,
                               .src_start = src, .src_end = src, .synthetic = true};
    array_push(&driver->inserted, token);
}

static bool accepts(const ParseDriver *driver, const int *tokens, size_t count) {
    return nix_parse_simulate(driver->states.items, driver->states.len, tokens, count) == count;
}

static size_t repair_order(int *order) {
    static const int preferred[] = {T_SEMI, T_RBRACE, T_RPAREN, T_RBRACK, T_IN_KW, T_THEN, T_ELSE, T_ID,
                                    T_ASSIGN, T_COLON, T_QUOTE, T_IND_STRING_CLOSE, T_PATH_END, T_COMMA};
    bool seen[NIX_PARSE_TOKEN_COUNT] = {0};
    size_t count = 0;
    for (size_t i = 0; i < sizeof(preferred) / sizeof(*preferred); ++i) {
        order[count++] = preferred[i];
        seen[preferred[i]] = true;
    }
    for (int token = 3; token < NIX_PARSE_TOKEN_COUNT; ++token)
        if (!seen[token] && token != T_NOT && token != T_NEGATE) order[count++] = token;
    return count;
}

enum { REPAIR_DEPTH = 12, REPAIR_FRONTIER = 400 };

typedef struct RepairSequence {
    int tokens[REPAIR_DEPTH + 1];  // includes room to test the terminating T_END
} RepairSequence;

static bool close_at_end(ParseDriver *driver, const int *order, size_t order_count) {
    // Breadth-first, so the shortest accepting sequence wins. Order within
    // each level is significant for the tree the editor gets back.
    RepairSequence *frontier = xcalloc(REPAIR_FRONTIER, sizeof(*frontier));
    RepairSequence *next = xcalloc(REPAIR_FRONTIER, sizeof(*next));
    size_t count = 1;
    bool repaired = false;
    for (size_t depth = 0; depth < REPAIR_DEPTH && count && !repaired; ++depth) {
        size_t next_count = 0;
        for (size_t i = 0; i < count && !repaired; ++i) {
            for (size_t j = 0; j < order_count; ++j) {
                RepairSequence probe = frontier[i];
                probe.tokens[depth] = order[j];
                probe.tokens[depth + 1] = T_END;
                if (accepts(driver, probe.tokens, depth + 2)) {
                    for (size_t k = depth + 1; k > 0; --k) insert_token(driver, probe.tokens[k - 1]);
                    repaired = true;
                    break;
                }
                if (next_count < REPAIR_FRONTIER && accepts(driver, probe.tokens, depth + 1))
                    next[next_count++] = probe;
            }
        }
        RepairSequence *old = frontier;
        frontier = next;
        next = old;
        count = next_count;
    }
    free(frontier);
    free(next);
    return repaired;
}

static bool recover(ParseDriver *driver) {
    if (++driver->repairs > 200) return false;
    int order[NIX_PARSE_TOKEN_COUNT];
    const size_t order_count = repair_order(order);
    if (peek_token(driver)->tok == T_END) return close_at_end(driver, order, order_count);

    for (size_t need = 3; need > 0; --need) {
        int probe[4];
        const size_t ahead = upcoming(driver, probe + 1, need);
        for (size_t i = 0; i < order_count; ++i) {
            probe[0] = order[i];
            if (accepts(driver, probe, ahead + 1)) {
                insert_token(driver, order[i]);
                return true;
            }
        }
        // Check whether deleting the current token lets parsing continue.
        const size_t rest = upcoming(driver, probe, need + 1);
        if (rest > 1 && probe[0] != T_END && accepts(driver, probe + 1, rest - 1)) {
            take_token(driver);
            return true;
        }
    }
    // No local repair fits. Drop this token and try again.
    take_token(driver);
    return true;
}

static bool drive(ParseDriver *driver, const NixParseActions *actions) {
    array_push(&driver->states, 0);
    array_push(&driver->locations, ((NixParseLoc){0}));
    bool have_token = false;
    bool reported = false;
    NixLexToken lookahead = {0};
    for (;;) {
        const int state = array_last(&driver->states);
        if (state == NIX_PARSE_FINAL_STATE) return true;
        int token = T_END;
        if (nix_parse_has_explicit[state]) {
            if (!have_token) {
                lookahead = take_token(driver);
                have_token = true;
                if (lookahead.error.len) actions->lexer_error(actions->context, &lookahead);
            }
            token = lookahead.tok;
        }
        const int action = nix_parse_next_action(state, token);
        if (action == NIX_PARSE_EXPLICIT_ERROR) {
            if (!reported) {
                actions->syntax_error(actions->context, state, &lookahead);
                reported = true;
            }
            lookahead.error = (StrView){0};
            array_push(&driver->inserted, lookahead);
            have_token = false;
            if (!recover(driver)) return false;
        } else if (action > 0) {
            actions->shift(actions->context, &lookahead);
            array_push(&driver->states, action - 1);
            array_push(&driver->locations, ((NixParseLoc){lookahead.begin, lookahead.end}));
            have_token = false;
        } else {
            const int rule = -action - 1;
            const size_t count = (size_t)nix_parse_rule_len[rule];
            const size_t base = driver->states.len - count;
            const int end = array_last(&driver->locations).end;
            const NixParseLoc here = {count ? driver->locations.items[base].begin : end, end};
            const int next_state = nix_parse_goto[driver->states.items[base - 1]][nix_parse_rule_lhs[rule]];
            actions->reduce(actions->context, rule, driver->locations.items + base, count, here, next_state >= 0);
            if (next_state < 0) return false;
            driver->states.len = base;
            driver->locations.len = base;
            array_push(&driver->states, next_state);
            array_push(&driver->locations, here);
        }
    }
}

bool nix_parse_drive(NixParseLexed lexed, const NixParseActions *actions) {
    ParseDriver driver = {.lexed = lexed};
    const bool accepted = drive(&driver, actions);
    array_free(&driver.inserted);
    array_free(&driver.states);
    array_free(&driver.locations);
    return accepted;
}
