#include "c_format.h"

#include "c_format_layout.h"
#include "c_format_verify.h"

#include <stdlib.h>

typedef struct FormatRun {
    CFmtReplacements merged;
    size_t budget;
    Str failure;
} FormatRun;

void cfmt_options_default(CFmtOptions *options) {
    *options = (CFmtOptions){
        .column_limit = 80, .indent_width = 2, .continuation_indent_width = 4,
        .tab_width = 8, .verify = true, .max_work = 60000000,
    };
}

static bool begin_run(void *context, size_t predicted, size_t token_count) {
    FormatRun *run = context;
    if (!run->budget || !token_count || predicted <= run->budget / token_count) return true;
    str_appendf(&run->failure, "too many #if branch combinations (%zu) to lay out a file this size; left unchanged",
                predicted);
    return false;
}

static bool collect_edits(void *context, const CFmtReplacementView *edits, size_t count) {
    FormatRun *run = context;
    if (cfmt_replacements_merge(&run->merged, edits, count)) return true;
    run->failure = str_from(SV_LIT("conflicting layouts for different #if branches; left unchanged"));
    return false;
}

bool cfmt_format(StrView source, const CFmtOptions *options, CFmtResult *result) {
    CFmtOptions defaults;
    if (!options) {
        cfmt_options_default(&defaults);
        options = &defaults;
    }
    *result = (CFmtResult){0};
    FormatRun run = {.budget = options->max_work};
    const CFmtLayoutSink sink = {&run, begin_run, collect_edits};
    if (!cfmt_layout_runs(source, options, cfmt_input_uses_crlf(source), sink)) {
        cfmt_replacements_free(&run.merged);
        str_free(&run.failure);
        return false;
    }
    if (run.failure.len) {
        cfmt_replacements_free(&run.merged);
        result->text = str_from(source);
        result->error = run.failure;
        return true;
    }

    Str output = cfmt_replacements_apply(&run.merged, source);
    cfmt_replacements_free(&run.merged);
    if (options->verify) {
        const CFmtVerifyStatus status = cfmt_verify(source, str_view(&output), getenv("MEP_CFMT_DEBUG") != NULL,
                                                   &result->error, &result->error_line);
        if (status != CFMT_VERIFY_SAME) {
            str_free(&output);
            if (status == CFMT_VERIFY_LEX_ERROR) return false;
            result->text = str_from(source);
            return true;
        }
    }
    result->ok = true;
    result->text = output;
    return true;
}

void cfmt_result_free(CFmtResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (CFmtResult){0};
}
