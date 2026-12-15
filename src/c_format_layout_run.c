#include "c_format_layout_run.h"

#include "c_format_parser_setup.h"
#include "c_format_annotation_setup.h"
#include "c_format_line_runtime.h"

bool cfmt_layout_run(CFmtLayoutRun *run, const CFmtLayoutRunOps *ops, const CFmtStyle *style, const CFmtUnwrappedLines *unwrapped,
                     size_t predicted, size_t token_count, CFmtLayoutSink sink) {
    if (!sink.begin_run(sink.context, predicted, token_count ? token_count : 1)) return false;
    if (!unwrapped->len) return true;
    CFmtAnnotationState state = {0};
    const CFmtAnnotationPass pass = cfmt_annotation_pass(style, cfmt_parse_annotation_line);
    array_reserve(&run->lines, unwrapped->len);
    for (size_t i = 0; i < unwrapped->len; ++i) {
        CFmtAnnotatedLineFields *line = cfmt_annotated_line_create(&unwrapped->items[i]);
        array_push(&run->lines, line);
        cfmt_annotate_line(&pass, &state, line);
    }
    for (size_t i = 0; i < run->lines.len; ++i) cfmt_measure_annotated_line(&pass, run->lines.items[i]);
    cfmt_set_layout_comment_levels(&run->lines);
    cfmt_annotation_free(&state);
    run->replacements = ops->format(ops->context, &run->lines);
    if (run->replacements.len) array_resize(&run->views, run->replacements.len);
    for (size_t i = 0; i < run->replacements.len; ++i) {
        const CFmtReplacement *edit = &run->replacements.items[i];
        run->views.items[i] = (CFmtReplacementView){edit->offset, edit->length, str_view(&edit->text)};
    }
    return sink.edits(sink.context, run->views.items, run->views.len);
}

void cfmt_layout_run_free(CFmtLayoutRun *run) {
    array_free(&run->views);
    cfmt_replacements_free(&run->replacements);
    cfmt_layout_lines_free(&run->lines);
}

typedef struct LayoutSource {
    CFmtLayoutSourceRun stage;
    void *context;
    bool (*consume)(void *, const CFmtLayoutSourceRun *);
} LayoutSource;

static bool consume_run(void *opaque, const CFmtUnwrappedLines *lines, size_t predicted) {
    LayoutSource *source = opaque;
    CFmtLayoutRun run = {0};
    CFmtLayoutSourceRun stage = source->stage;
    stage.unwrapped = lines;
    stage.predicted = predicted;
    stage.run = &run;
    bool keep_going = source->consume(source->context, &stage);
    cfmt_layout_run_free(&run);
    return keep_going;
}

bool cfmt_layout_parse_source(StrView source, const CFmtOptions *options, bool crlf, CFmtLayoutSink sink,
                              void *context, bool (*consume)(void *, const CFmtLayoutSourceRun *)) {
    CFmtStyle style = cfmt_style(options);
    CFmtTokenPool pool;
    cfmt_token_pool_init(&pool);
    bool ok = cfmt_token_pool_lex(&pool, source, style.TabWidth);
    if (ok) {
        LayoutSource layout = {
            .stage = {.source = source, .style = &style, .crlf = crlf, .token_count = pool.tokens.len, .sink = sink},
            .context = context, .consume = consume,
        };
        cfmt_parse_pool(&pool, &style, &layout, consume_run);
    }
    cfmt_token_pool_free(&pool);
    return ok;
}


static CFmtReplacements format_source_run(const void *opaque, const CFmtLayoutLines *lines) {
    const CFmtLayoutSourceRun *source = opaque;
    CFmtWhitespaceRuntime whitespace = cfmt_whitespace_runtime(source->source, source->style, source->crlf);
    cfmt_format_layout_lines(lines, source->source, source->style, &whitespace);
    CFmtReplacements replacements = cfmt_whitespace_finish(&whitespace);
    cfmt_whitespace_runtime_free(&whitespace);
    return replacements;
}

static bool consume_layout(void *opaque, const CFmtLayoutSourceRun *source) {
    (void)opaque;
    const CFmtLayoutRunOps ops = {source, format_source_run};
    return cfmt_layout_run(source->run, &ops, source->style, source->unwrapped,
                           source->predicted, source->token_count, source->sink);
}

bool cfmt_layout_runs(StrView source, const CFmtOptions *options, bool use_crlf, CFmtLayoutSink sink) {
    return cfmt_layout_parse_source(source, options, use_crlf, sink, NULL, consume_layout);
}
