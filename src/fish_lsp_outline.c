#include "fish_lsp_outline.h"

#include "base/map.h"

void fish_lsp_symbols(const FishLspIndex *index, FishLspEmitSymbol emit, void *ctx) {
    ARRAY(int) symbols = ARRAY_INIT;
    if (index->functions.len) array_reserve(&symbols, index->functions.len);
    int next_symbol = 0;
    for (size_t i = 0; i < index->functions.len; i++) {
        const FishLspIndexedFunction *record = &index->functions.items[i];
        const FishLspFunction *function = &record->declaration;
        if (!function->name.len) {
            array_push(&symbols, -1);
            continue;
        }
        int parent = record->parent;
        while (parent >= 0 && symbols.items[parent] < 0) parent = index->functions.items[parent].parent;
        emit(ctx, (FishLspNativeSymbol){
            str_view(&function->name), str_view(&function->description), function->block,
            function->name_range, 12, parent < 0 ? -1 : symbols.items[parent],
        });
        array_push(&symbols, next_symbol++);
    }
    array_free(&symbols);

    StrMap seen;
    strmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < index->variables.len; i++) {
        const FishLspIndexedVariable *var = &index->variables.items[i];
        if (!var->definition || var->function >= 0 || var->kind != FISH_DEF_SET) continue;
        StrView name = str_view(&var->name);
        bool added;
        strmap_put(&seen, name, &added);
        if (added) emit(ctx, (FishLspNativeSymbol){name, SV_LIT(""), var->range, var->range, 13, -1});
    }
    strmap_free(&seen);

    for (size_t i = 0; i < index->statements.len; i++) {
        const FishLspStatement *stmt = &index->statements.items[i].statement;
        StrView command = str_view(&stmt->command);
        bool abbreviation = sv_eq_cstr(command, "abbr");
        if (!abbreviation && !sv_eq_cstr(command, "alias")) continue;
        size_t arg = 0;
        while (arg < stmt->arguments.len) {
            const FishLspWord *word = &stmt->arguments.items[arg];
            StrView text = str_view(&word->plain);
            if (!word->is_plain || text.len <= 1 || text.ptr[0] != '-') break;
            arg++;
        }
        if (arg >= stmt->arguments.len) continue;
        const FishLspWord *word = &stmt->arguments.items[arg];
        if (!word->is_plain || !word->plain.len) continue;
        StrView name = str_view(&word->plain);
        const char *equals = memchr(name.ptr, '=', name.len);
        if (equals) name.len = (size_t)(equals - name.ptr);
        if (!name.len) continue;
        emit(ctx, (FishLspNativeSymbol){
            name, command, {stmt->command_range.start, stmt->end - stmt->command_range.start},
            {word->start, name.len}, abbreviation ? 14 : 12, -1,
        });
    }
}

typedef struct FishFoldRange {
    int start, end;
    bool comment;
} FishFoldRange;

typedef struct FishFolds {
    ARRAY(FishFoldRange) ranges;
    IntMap seen;
} FishFolds;

static void add_fold(FishFolds *folds, int start, int end, bool comment) {
    if (end <= start) return;
    uint64_t key = ((uint64_t)(uint32_t)start << 32) | (uint32_t)end;
    bool added;
    intmap_put(&folds->seen, key, &added);
    if (added) {
        FishFoldRange range = {start, end, comment};
        array_push(&folds->ranges, range);
    }
}

static void add_block_folds(FishFolds *folds, const FishParseRanges *ranges, FishLspSourceView source, bool cases) {
    for (size_t i = 0; i < ranges->len; i++) {
        FishCheckRange range = ranges->items[i];
        int start, end, column;
        fish_lsp_source_position(source, range.start, &start, &column);
        fish_lsp_source_position(source, range.start + range.len, &end, &column);
        add_fold(folds, start, cases ? end : end - 1, false);
    }
}

static int compare_folds(const void *left, const void *right) {
    const FishFoldRange *a = left, *b = right;
    if (a->start != b->start) return (a->start > b->start) - (a->start < b->start);
    return (a->end < b->end) - (a->end > b->end);
}

void fish_lsp_folds(const FishLspIndex *index, const FishParseTree *tree, FishLspSourceView source,
                   FishLspEmitFold emit, void *ctx) {
    FishFolds folds = {0};
    intmap_init(&folds.seen, sizeof(char));
    add_block_folds(&folds, &index->blocks, source, false);
    add_block_folds(&folds, &index->case_items, source, true);

    int run_start = -1, previous = -2;
    for (size_t i = 0; i < tree->comments.len; i++) {
        size_t offset = tree->comments.items[i].start;
        int line, column;
        fish_lsp_source_position(source, offset, &line, &column);
        size_t first = source.line_starts[line];
        while (first < offset && (source.text[first] == U' ' || source.text[first] == U'\t')) first++;
        if (first != offset) continue;
        if (line != previous + 1) {
            if (run_start >= 0) add_fold(&folds, run_start, previous, true);
            run_start = line;
        }
        previous = line;
    }
    if (run_start >= 0) add_fold(&folds, run_start, previous, true);
    if (folds.ranges.len > 1) qsort(folds.ranges.items, folds.ranges.len, sizeof *folds.ranges.items, compare_folds);
    for (size_t i = 0; i < folds.ranges.len; i++) {
        FishFoldRange fold = folds.ranges.items[i];
        emit(ctx, fold.start, fold.end, fold.comment);
    }
    intmap_free(&folds.seen);
    array_free(&folds.ranges);
}
