#include "bash_lsp_records.h"

#include "base/sort.h"
#include "bash_parse_lex.h"

BashOccurrence *bash_index_add_occurrence(BashOccurrences *list, StrView name, BashRange range,
    BashOccKind kind, const struct BashCommand *function, BashIndexVarInfo flags, bool renameable) {
    BashOccurrence occurrence = {
        .name = str_from(name), .range = range, .kind = kind, .fn = function, .renameable = renameable, .flags = flags,
    };
    array_push(list, occurrence);
    return &array_last(list);
}

void bash_index_add_function(BashIndexRecords *records, StrView name, BashRange range,
    const struct BashCommand *command, const struct BashCommand *parent) {
    bash_index_add_occurrence(&records->calls, name, range, BASH_OCC_DECLARE, parent, (BashIndexVarInfo){0}, true);
    BashFunctionDef definition = {.name = str_from(name), .name_range = range, .cmd = command, .parent = parent};
    array_push(&records->definitions, definition);
}

void bash_index_function_conditional(BashIndexRecords *records, const struct BashCommand *command, bool conditional) {
    for (size_t i = 0; i < records->definitions.len; ++i) {
        BashFunctionDef *definition = &records->definitions.items[i];
        if (definition->cmd == command) definition->conditional = conditional;
    }
}

bool bash_index_defines_function(const BashIndexRecords *records, StrView name) {
    for (size_t i = 0; i < records->definitions.len; ++i) {
        if (sv_eq(str_view(&records->definitions.items[i].name), name)) return true;
    }
    return false;
}

static bool associative_key(const BashOccurrence *occurrence, const BashRange *keys, size_t count) {
    if (!occurrence->in_arith) return false;
    for (size_t i = 0; i < count; ++i) {
        if (bash_range_contains(&keys[i], occurrence->range.line, occurrence->range.col)) return true;
    }
    return false;
}

static int source_order(const void *a, const void *b, void *context) {
    (void)context;
    const BashRange *left = &((const BashOccurrence *)a)->range;
    const BashRange *right = &((const BashOccurrence *)b)->range;
    if (left->line != right->line) return left->line < right->line ? -1 : 1;
    return (left->col > right->col) - (left->col < right->col);
}

void bash_index_records_finish(BashIndexRecords *records, BashIndexScopes *scopes) {
    ARRAY(BashRange) keys = ARRAY_INIT;
    for (size_t i = 0; i < records->subscripts.len; ++i) {
        const BashIndexSubscript *item = &records->subscripts.items[i];
        if (strmap_has(&records->associative_names, str_view(&item->name))) array_push(&keys, item->range);
    }
    size_t kept = 0;
    for (size_t i = 0; i < records->vars.len; ++i) {
        BashOccurrence *occurrence = &records->vars.items[i];
        if (associative_key(occurrence, keys.items, keys.len)) {
            str_free(&occurrence->name);
            continue;
        }
        const StrView name = str_view(&occurrence->name);
        occurrence->scope = occurrence->fn && bash_index_has_local(scopes, occurrence->fn, name)
                                ? occurrence->fn : NULL;
        bash_index_merge_var(scopes, occurrence->scope, name, occurrence->flags);
        records->vars.items[kept++] = *occurrence;
    }
    records->vars.len = kept;
    array_free(&keys);

    kept = 0;
    for (size_t i = 0; i < records->calls.len; ++i) {
        BashOccurrence *occurrence = &records->calls.items[i];
        if (occurrence->kind != BASH_OCC_DECLARE && !bash_index_defines_function(records, str_view(&occurrence->name))) {
            str_free(&occurrence->name);
            continue;
        }
        records->calls.items[kept++] = *occurrence;
    }
    records->calls.len = kept;
    sort_stable(records->vars.items, records->vars.len, sizeof(BashOccurrence), source_order, NULL);
    sort_stable(records->calls.items, records->calls.len, sizeof(BashOccurrence), source_order, NULL);
}

static bool shorter_range(const BashRange *a, const BashRange *b) {
    const int64_t a_lines = (int64_t)a->end_line - a->line;
    const int64_t b_lines = (int64_t)b->end_line - b->line;
    if (a_lines != b_lines) return a_lines < b_lines;
    return (int64_t)a->end_col - a->col < (int64_t)b->end_col - b->col;
}

const BashOccurrence *bash_index_occurrence_at(const BashOccurrences *list, int line, int col) {
    const BashOccurrence *best = NULL;
    for (size_t i = 0; i < list->len; ++i) {
        const BashOccurrence *occurrence = &list->items[i];
        if (!bash_range_touches(&occurrence->range, line, col)) continue;
        if (!best || shorter_range(&occurrence->range, &best->range)) best = occurrence;
    }
    return best;
}

void bash_index_records_free(BashIndexRecords *records) {
    for (size_t i = 0; i < records->vars.len; ++i) str_free(&records->vars.items[i].name);
    for (size_t i = 0; i < records->calls.len; ++i) str_free(&records->calls.items[i].name);
    for (size_t i = 0; i < records->definitions.len; ++i) str_free(&records->definitions.items[i].name);
    for (size_t i = 0; i < records->subscripts.len; ++i) str_free(&records->subscripts.items[i].name);
    array_free(&records->subscripts);
    strmap_free(&records->associative_names);
    strmap_free(&records->string_refs);
    strlist_free(&records->indirect_names);
    array_free(&records->vars);
    array_free(&records->calls);
    array_free(&records->definitions);
}

static void insert_name(StrMap *set, StrView name) {
    if (!set->core.value_size) strmap_init(set, sizeof(bool));
    strmap_put(set, name, NULL);
}

static void record_string_ref(void *context, StrView name) {
    BashIndexRecords *records = context;
    insert_name(&records->string_refs, name);
}

void bash_index_record_string_refs(BashIndexRecords *records, StrView text) {
    bash_index_string_refs(text, record_string_ref, records);
}

void bash_index_record_subscript(BashIndexRecords *records, StrView name, BashRange range) {
    BashIndexSubscript subscript = {str_from(name), range};
    array_push(&records->subscripts, subscript);
}

void bash_index_record_associative(BashIndexRecords *records, StrView name) {
    insert_name(&records->associative_names, name);
}

void bash_index_record_indirect(BashIndexRecords *records, StrView name) {
    strlist_push(&records->indirect_names, name);
}

bool bash_index_reached_indirectly(const BashIndexRecords *records, StrView name) {
    for (size_t i = 0; i < records->indirect_names.len; ++i) {
        const StrView indirect = str_view(&records->indirect_names.items[i]);
        if (sv_eq(name, indirect) || (records->facts.indirect_prefix && sv_starts_with(name, indirect))) return true;
    }
    return false;
}

bool bash_index_has_string_ref(const BashIndexRecords *records, StrView name) {
    return strmap_has(&records->string_refs, name);
}

void bash_index_record_parameter(BashIndexRecords *records, const struct BashCommand *function, StrView name,
    BashRange range, StrView op, bool quoted, bool indirect, bool has_subscript) {
    if (indirect) {
        if (sv_eq_cstr(op, "!*") || sv_eq_cstr(op, "!@")) {
            records->facts.indirect_prefix = true;
            bash_index_record_indirect(records, name);
            return;
        }
        if (!has_subscript) records->facts.indirect_any = true;
    }
    if (!bash_lex_is_name(name)) return;
    const bool assigns = sv_eq_cstr(op, "=") || sv_eq_cstr(op, ":=");
    const BashIndexVarInfo flags = {.scalar = assigns};
    BashOccurrence *occurrence = bash_index_add_occurrence(&records->vars, name, range,
        assigns ? BASH_OCC_WRITE : BASH_OCC_READ, function, flags, true);
    occurrence->quoted = quoted;
    occurrence->reads_too = assigns;
    occurrence->guarded = assigns || sv_eq_cstr(op, "-") || sv_eq_cstr(op, ":-") || sv_eq_cstr(op, "+") ||
                          sv_eq_cstr(op, ":+") || sv_eq_cstr(op, "?") || sv_eq_cstr(op, ":?");
}

void bash_index_record_arithmetic(BashIndexRecords *records, const struct BashCommand *function, StrView name,
    BashRange range, bool assigned, bool renameable, bool scalar) {
    const BashIndexVarInfo flags = {.scalar = scalar && assigned};
    BashOccurrence *occurrence = bash_index_add_occurrence(&records->vars, name, range,
        assigned ? BASH_OCC_WRITE : BASH_OCC_READ, function, flags, renameable);
    occurrence->in_arith = true;
    occurrence->reads_too = assigned;
}

BashOccurrence *bash_index_record_name_operand(BashIndexRecords *records, const struct BashCommand *function,
    StrView text, BashRange range, BashOccKind kind, BashIndexVarInfo flags, bool literal, bool guarded) {
    const size_t subscript = sv_find_char(text, '[', 0);
    const StrView name = subscript == SV_NPOS ? text : sv_make(text.ptr, subscript);
    if (!bash_lex_is_name(name)) return NULL;
    if (kind == BASH_OCC_WRITE && !flags.array) flags.scalar = true;
    if (literal) {
        range.end_line = range.line;
        range.end_col = range.col + (int)name.len;
    }
    BashOccurrence *occurrence = bash_index_add_occurrence(&records->vars, name, range, kind, function, flags, literal);
    occurrence->guarded = guarded;
    return occurrence;
}

static BashIndexWordView word_at(const BashIndexCommandInput *input, size_t index) {
    return input->word(input->context, index);
}

static StrView plain_at(const BashIndexCommandInput *input, size_t index) {
    const BashIndexWordView word = word_at(input, index);
    return word.is_plain ? word.plain : SV_LIT("");
}

static void record_call(BashIndexRecords *records, const struct BashCommand *function, BashIndexWordView word) {
    if (word.is_plain) {
        bash_index_add_occurrence(&records->calls, word.plain, word.range, BASH_OCC_READ, function,
                                  (BashIndexVarInfo){0}, true);
    }
}

static BashOccurrence *record_operand(BashIndexRecords *records, const struct BashCommand *function,
    const BashIndexCommandInput *input, size_t index, BashOccKind kind, BashIndexVarInfo flags, bool guarded) {
    StrView text;
    if (!input->literal(input->context, index, &text)) return NULL;
    const BashIndexWordView word = word_at(input, index);
    return bash_index_record_name_operand(records, function, text, word.range, kind, flags, word.is_plain, guarded);
}

static void record_assignment(BashIndexRecords *records, const struct BashCommand *function,
    BashIndexAssignmentView assignment, BashIndexVarInfo flags) {
    flags.array = flags.array || assignment.array || assignment.has_subscript;
    flags.scalar = !flags.array;
    BashOccurrence *occurrence = bash_index_add_occurrence(&records->vars, assignment.name, assignment.name_range,
        BASH_OCC_WRITE, function, flags, true);
    occurrence->reads_too = assignment.append;
}

static void collect_declaration(BashIndexRecords *records, BashIndexScopes *scopes, const struct BashCommand *function,
    const BashIndexCommandInput *input, StrView command) {
    BashIndexDeclaration declaration = bash_index_declaration(command, function != NULL);
    for (size_t i = 1; i < input->word_count; ++i) {
        bash_index_declaration_option(&declaration, plain_at(input, i));
    }
    const BashIndexVarInfo flags = {
        .array = declaration.array, .readonly = declaration.readonly, .exported = declaration.exported,
        .nameref = declaration.nameref, .integer = declaration.integer,
    };
    for (size_t i = 0; i < input->assignment_count; ++i) {
        const BashIndexAssignmentView assignment = input->assignment(input->context, i);
        if (!assignment.declaration) continue;
        if (declaration.associative) bash_index_record_associative(records, assignment.name);
        record_assignment(records, function, assignment, flags);
        if (declaration.local) bash_index_add_local(scopes, function, assignment.name);
        if (flags.nameref && bash_lex_is_name(assignment.target)) {
            bash_index_record_indirect(records, assignment.target);
            bash_index_add_occurrence(&records->vars, assignment.target, assignment.target_range, BASH_OCC_READ,
                                      function, (BashIndexVarInfo){0}, true);
        }
    }
    for (size_t i = 1; i < input->word_count; ++i) {
        const BashIndexWordView word = word_at(input, i);
        const bool name = bash_lex_is_name(word.raw);
        if (declaration.associative && name) bash_index_record_associative(records, word.raw);
        if (!word.is_plain || bash_index_option_letters(word.plain).len ||
            sv_find_char(word.raw, '=', 0) != SV_NPOS) continue;
        if (declaration.functions) {
            record_call(records, function, word);
        } else if (!declaration.print && name) {
            bash_index_add_occurrence(&records->vars, word.raw, word.range, BASH_OCC_DECLARE, function, flags, true);
            if (declaration.local) bash_index_add_local(scopes, function, word.raw);
        }
    }
}

static void collect_read(BashIndexRecords *records, const struct BashCommand *function,
    const BashIndexCommandInput *input, bool mapfile) {
    bool names = false;
    for (size_t i = 1; i < input->word_count; ++i) {
        const bool has_next = i + 1 < input->word_count;
        const StrView word = plain_at(input, i);
        const BashIndexOperandKind operand = mapfile ? bash_index_mapfile_operand(word, has_next)
                                                    : bash_index_read_operand(word, names, has_next);
        switch (operand) {
            case BASH_INDEX_OPERAND_NAME: {
                names = true;
                const BashIndexVarInfo flags = {.array = mapfile};
                BashOccurrence *occurrence = record_operand(records, function, input, i, BASH_OCC_WRITE, flags, false);
                // The final read name takes the rest of the line even when unused.
                if (occurrence && !mapfile && !has_next) occurrence->reads_too = true;
                break;
            }
            case BASH_INDEX_OPERAND_END_OPTIONS: names = true; break;
            case BASH_INDEX_OPERAND_OPTION: break;
            case BASH_INDEX_OPERAND_SKIP_VALUE: ++i; break;
            case BASH_INDEX_OPERAND_ARRAY:
                record_operand(records, function, input, ++i, BASH_OCC_WRITE, (BashIndexVarInfo){.array = true}, false);
                break;
            case BASH_INDEX_OPERAND_CALLBACK:
                record_call(records, function, word_at(input, ++i));
                break;
        }
    }
}

static void collect_unset(BashIndexRecords *records, const struct BashCommand *function,
                          const BashIndexCommandInput *input) {
    bool functions = false;
    for (size_t i = 1; i < input->word_count; ++i) {
        const BashIndexWordView word = word_at(input, i);
        const StrView letters = word.is_plain ? bash_index_option_letters(word.plain) : SV_LIT("");
        if (letters.len) {
            if (sv_find_char(letters, 'f', 0) != SV_NPOS) functions = true;
        } else if (functions) {
            record_call(records, function, word);
        } else {
            BashOccurrence *occurrence = record_operand(records, function, input, i, BASH_OCC_WRITE,
                                                        (BashIndexVarInfo){0}, false);
            if (occurrence) occurrence->reads_too = true;  // unset does not assign a value.
        }
    }
}

static void collect_let(BashIndexRecords *records, const struct BashCommand *function,
                        const BashIndexCommandInput *input) {
    for (size_t i = 1; i < input->word_count; ++i) {
        StrView text;
        if (!input->literal(input->context, i, &text)) continue;
        const BashIndexWordView word = word_at(input, i);
        size_t cursor = 0;
        BashIndexArithmeticRef ref;
        while (bash_index_arithmetic_ref(text, &cursor, &ref)) {
            BashRange range = word.range;
            if (word.is_plain) {
                range.col += (int)ref.start;
                range.end_line = range.line;
                range.end_col = range.col + (int)ref.name.len;
            }
            bash_index_record_arithmetic(records, function, ref.name, range, ref.assigned, word.is_plain, false);
        }
    }
}

void bash_index_collect_simple(BashIndexRecords *records, BashIndexScopes *scopes,
    const struct BashCommand *function, const BashIndexCommandInput *input) {
    const BashIndexVarInfo no_flags = {0};
    const size_t count = input->word_count;
    for (size_t i = 0; i < input->assignment_count; ++i) {
        const BashIndexAssignmentView assignment = input->assignment(input->context, i);
        if (assignment.has_subscript) {
            bash_index_record_subscript(records, assignment.name, assignment.subscript_range);
        }
        if (!assignment.declaration) record_assignment(records, function, assignment, no_flags);
    }
    if (!count) return;
    const BashIndexWordView command = word_at(input, 0);
    if (!command.is_plain) return;
    record_call(records, function, command);
    switch (bash_index_builtin(command.plain)) {
        case BASH_INDEX_OTHER: break;
        case BASH_INDEX_DECLARATION:
            collect_declaration(records, scopes, function, input, command.plain);
            break;
        case BASH_INDEX_READ: collect_read(records, function, input, false); break;
        case BASH_INDEX_MAPFILE: collect_read(records, function, input, true); break;
        case BASH_INDEX_GETOPTS:
            if (count >= 3) record_operand(records, function, input, 2, BASH_OCC_WRITE, no_flags, false);
            break;
        case BASH_INDEX_PRINTF:
            if (count >= 3 && sv_eq_cstr(plain_at(input, 1), "-v")) {
                record_operand(records, function, input, 2, BASH_OCC_WRITE, no_flags, false);
            }
            break;
        case BASH_INDEX_WAIT:
            for (size_t i = 1; i + 1 < count; ++i) {
                if (sv_find_char(bash_index_option_letters(plain_at(input, i)), 'p', 0) != SV_NPOS) {
                    record_operand(records, function, input, i + 1, BASH_OCC_WRITE, no_flags, false);
                }
            }
            break;
        case BASH_INDEX_UNSET: collect_unset(records, function, input); break;
        case BASH_INDEX_EVAL: records->facts.uses_eval = true; break;
        case BASH_INDEX_SOURCE: records->facts.sources_files = true; break;
        case BASH_INDEX_SET:
            for (size_t i = 1; i < count; ++i) {
                const StrView next = i + 1 < count ? plain_at(input, i + 1) : SV_LIT("");
                if (bash_index_errexit_option(plain_at(input, i), next)) records->facts.set_e = true;
            }
            break;
        case BASH_INDEX_COMPLETE:
            for (size_t i = 1; i + 1 < count; ++i) {
                if (sv_eq_cstr(plain_at(input, i), "-F")) record_call(records, function, word_at(input, i + 1));
            }
            break;
        case BASH_INDEX_TRAP:
            if (count >= 2) {
                const BashIndexWordView word = word_at(input, 1);
                if (word.is_plain && bash_lex_is_name(word.plain)) record_call(records, function, word);
                else records->facts.uses_eval = true;
            }
            break;
        case BASH_INDEX_TEST:
            for (size_t i = 1; i + 1 < count; ++i) {
                if (sv_eq_cstr(plain_at(input, i), "-v")) {
                    record_operand(records, function, input, i + 1, BASH_OCC_READ, no_flags, true);
                }
            }
            break;
        case BASH_INDEX_LET: collect_let(records, function, input); break;
    }
}

void bash_index_collect_command(BashIndexRecords *records, const struct BashCommand *command,
    const struct BashCommand *function, const BashIndexCompoundOps *ops, void *context) {
    const BashIndexCommandView view = ops->view(command);
    const BashIndexVarInfo none = {0};
    for (size_t i = 0; i < view.redirects; ++i) {
        const BashIndexRedirectView redirect = ops->redirect(command, i);
        if (redirect.descriptor.len <= 2 || redirect.descriptor.ptr[0] != '{') continue;
        BashRange range = redirect.range;
        ++range.col;
        --range.end_col;
        const StrView name = sv_make(redirect.descriptor.ptr + 1, redirect.descriptor.len - 2);
        bash_index_add_occurrence(&records->vars, name, range, BASH_OCC_WRITE, function, none, true)->reads_too = true;
    }
    switch (view.kind) {
        case BASH_INDEX_COMPOUND_OTHER:
        case BASH_INDEX_COMPOUND_BRANCH: break;
        case BASH_INDEX_COMPOUND_SIMPLE: ops->simple(command, function, context); break;
        case BASH_INDEX_COMPOUND_FUNCTION:
            bash_index_add_function(records, view.name, view.name_range, command, function);
            break;
        case BASH_INDEX_COMPOUND_LOOP_VARIABLE:
        case BASH_INDEX_COMPOUND_COPROC:
            if (bash_lex_is_name(view.name)) {
                const BashIndexVarInfo flags = {.array = view.kind == BASH_INDEX_COMPOUND_COPROC};
                bash_index_add_occurrence(&records->vars, view.name, view.name_range, BASH_OCC_WRITE,
                                          function, flags, true);
            }
            break;
        case BASH_INDEX_COMPOUND_TEST:
            for (size_t i = 0; i + 1 < view.conditions; ++i) {
                const BashIndexConditionView test = ops->condition(command, i);
                if (!test.unary || (!sv_eq_cstr(test.text, "-v") && !sv_eq_cstr(test.text, "-R"))) continue;
                StrView literal;
                if (!ops->literal(command, i + 1, &literal, context)) continue;
                const BashIndexConditionView operand = ops->condition(command, i + 1);
                bash_index_record_name_operand(records, function, literal, operand.range, BASH_OCC_READ,
                                               none, operand.plain, true);
            }
            break;
    }
}

static void walk_index_list(BashIndexRecords *records, const struct BashList *list,
                            bool conditional, const BashIndexWalkOps *ops);

static void walk_index_command(BashIndexRecords *records, const struct BashCommand *command,
                               bool conditional, const BashIndexWalkOps *ops) {
    const BashIndexCommandView view = ops->view(command);
    const bool function = view.kind == BASH_INDEX_COMPOUND_FUNCTION;
    const bool branches = view.kind == BASH_INDEX_COMPOUND_BRANCH || view.kind == BASH_INDEX_COMPOUND_LOOP_VARIABLE;
    if (function) bash_index_function_conditional(records, command, conditional);
    for (size_t i = 0; i < view.bodies; ++i) {
        walk_index_list(records, ops->body(command, i, false), conditional || branches, ops);
    }
    for (size_t i = 0; i < view.cases; ++i) {
        walk_index_list(records, ops->body(command, i, true), true, ops);
    }
    for (size_t i = 0; i < view.subcommands; ++i) {
        walk_index_command(records, ops->subcommand(command, i), !function && conditional, ops);
    }
}

static void walk_index_list(BashIndexRecords *records, const struct BashList *list,
                            bool conditional, const BashIndexWalkOps *ops) {
    if (!list) return;
    BashIndexWalkCursor cursor = {0};
    for (;;) {
        const BashIndexWalkEntry next = ops->next(list, &cursor);
        if (!next.command) break;
        walk_index_command(records, next.command, conditional || next.pipelines > 1 || next.commands > 1, ops);
    }
}

void bash_index_mark_conditional(BashIndexRecords *records, const struct BashList *program, const BashIndexWalkOps *ops) {
    walk_index_list(records, program, false, ops);
}
