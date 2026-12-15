#ifndef MEP_BASH_LSP_RECORDS_H
#define MEP_BASH_LSP_RECORDS_H

#include "base/array.h"
#include "base/map.h"
#include "bash_lsp_index_scan.h"
#include "bash_parse_source.h"

struct BashCommand;
struct BashList;

#ifdef __cplusplus
#include "base/cxx_fields.h"
enum class BashOccKind : int { Read, Write, Declare };
#define BASH_INDEX_NAME mep_cxx::StrField
extern "C" {
#else
typedef enum BashOccKind { BASH_OCC_READ, BASH_OCC_WRITE, BASH_OCC_DECLARE } BashOccKind;
#define BASH_INDEX_NAME Str
#endif

typedef struct BashOccurrence {
    BASH_INDEX_NAME name;
    BashRange range;
    BashOccKind kind;
    const struct BashCommand *fn;
    const struct BashCommand *scope;
    bool renameable, quoted, in_arith, reads_too, guarded;
    BashIndexVarInfo flags;
} BashOccurrence;

typedef struct BashFunctionDef {
    BASH_INDEX_NAME name;
    BashRange name_range;
    const struct BashCommand *cmd;
    const struct BashCommand *parent;
    bool conditional;
} BashFunctionDef;

typedef ARRAY(BashOccurrence) BashOccurrences;
typedef ARRAY(BashFunctionDef) BashFunctions;

typedef struct BashIndexSubscript {
    Str name;
    BashRange range;
} BashIndexSubscript;
typedef ARRAY(BashIndexSubscript) BashIndexSubscripts;

typedef struct BashIndexFacts {
    bool uses_eval, sources_files, indirect_prefix, set_e, indirect_any, has_shebang, posix_sh;
} BashIndexFacts;

typedef struct BashIndexRecords {
    BashOccurrences vars, calls;
    BashFunctions definitions;
    BashIndexFacts facts;
    StrMap associative_names, string_refs;
    StrList indirect_names;
    BashIndexSubscripts subscripts;
} BashIndexRecords;

typedef struct BashIndexWordView {
    StrView raw, plain;
    BashRange range;
    bool is_plain;
} BashIndexWordView;

typedef struct BashIndexAssignmentView {
    StrView name, target;
    BashRange name_range, target_range, subscript_range;
    bool declaration, array, has_subscript, append;
} BashIndexAssignmentView;

typedef struct BashIndexCommandInput {
    size_t word_count, assignment_count;
    BashIndexWordView (*word)(void *context, size_t index);
    BashIndexAssignmentView (*assignment)(void *context, size_t index);
    bool (*literal)(void *context, size_t index, StrView *text);
    void *context;
} BashIndexCommandInput;

typedef enum BashIndexCompound {
    BASH_INDEX_COMPOUND_OTHER, BASH_INDEX_COMPOUND_SIMPLE, BASH_INDEX_COMPOUND_FUNCTION,
    BASH_INDEX_COMPOUND_BRANCH, BASH_INDEX_COMPOUND_LOOP_VARIABLE, BASH_INDEX_COMPOUND_COPROC, BASH_INDEX_COMPOUND_TEST,
} BashIndexCompound;

typedef struct BashIndexCommandView {
    BashIndexCompound kind;
    StrView name;
    BashRange name_range;
    size_t redirects, conditions;
    size_t bodies, cases, subcommands;
} BashIndexCommandView;

typedef struct BashIndexRedirectView {
    StrView descriptor;
    BashRange range;
} BashIndexRedirectView;

typedef struct BashIndexConditionView {
    StrView text;
    BashRange range;
    bool unary, plain;
} BashIndexConditionView;

typedef struct BashIndexCompoundOps {
    BashIndexCommandView (*view)(const struct BashCommand *command);
    BashIndexRedirectView (*redirect)(const struct BashCommand *command, size_t index);
    BashIndexConditionView (*condition)(const struct BashCommand *command, size_t index);
    bool (*literal)(const struct BashCommand *command, size_t index, StrView *text, void *context);
    void (*simple)(const struct BashCommand *command, const struct BashCommand *function, void *context);
} BashIndexCompoundOps;

typedef struct BashIndexWalkCursor {
    size_t item, pipeline, command;
} BashIndexWalkCursor;

typedef struct BashIndexWalkEntry {
    const struct BashCommand *command;
    size_t pipelines, commands;
} BashIndexWalkEntry;

typedef struct BashIndexWalkOps {
    BashIndexCommandView (*view)(const struct BashCommand *command);
    BashIndexWalkEntry (*next)(const struct BashList *list, BashIndexWalkCursor *cursor);
    const struct BashList *(*body)(const struct BashCommand *command, size_t index, bool case_item);
    const struct BashCommand *(*subcommand)(const struct BashCommand *command, size_t index);
} BashIndexWalkOps;

void bash_index_collect_command(BashIndexRecords *records, const struct BashCommand *command,
    const struct BashCommand *function, const BashIndexCompoundOps *ops, void *context);
void bash_index_mark_conditional(BashIndexRecords *records, const struct BashList *program, const BashIndexWalkOps *ops);

void bash_index_collect_simple(BashIndexRecords *records, BashIndexScopes *scopes,
    const struct BashCommand *function, const BashIndexCommandInput *input);

BashOccurrence *bash_index_add_occurrence(BashOccurrences *list, StrView name, BashRange range,
    BashOccKind kind, const struct BashCommand *function, BashIndexVarInfo flags, bool renameable);
void bash_index_add_function(BashIndexRecords *records, StrView name, BashRange range,
    const struct BashCommand *command, const struct BashCommand *parent);
void bash_index_function_conditional(BashIndexRecords *records, const struct BashCommand *command, bool conditional);
void bash_index_records_finish(BashIndexRecords *records, BashIndexScopes *scopes);
void bash_index_record_string_refs(BashIndexRecords *records, StrView text);
void bash_index_record_subscript(BashIndexRecords *records, StrView name, BashRange range);
void bash_index_record_associative(BashIndexRecords *records, StrView name);
void bash_index_record_indirect(BashIndexRecords *records, StrView name);
bool bash_index_reached_indirectly(const BashIndexRecords *records, StrView name);
bool bash_index_has_string_ref(const BashIndexRecords *records, StrView name);
void bash_index_record_parameter(BashIndexRecords *records, const struct BashCommand *function, StrView name,
    BashRange range, StrView op, bool quoted, bool indirect, bool has_subscript);
void bash_index_record_arithmetic(BashIndexRecords *records, const struct BashCommand *function, StrView name,
    BashRange range, bool assigned, bool renameable, bool scalar);
BashOccurrence *bash_index_record_name_operand(BashIndexRecords *records, const struct BashCommand *function,
    StrView text, BashRange range, BashOccKind kind, BashIndexVarInfo flags, bool literal, bool guarded);
const BashOccurrence *bash_index_occurrence_at(const BashOccurrences *list, int line, int col);
bool bash_index_defines_function(const BashIndexRecords *records, StrView name);
void bash_index_records_free(BashIndexRecords *records);

#ifdef __cplusplus
}
#endif

#undef BASH_INDEX_NAME

#endif
