#include "csharp_format_driver.h"

#include "base/thread.h"
#include "csharp_format_text.h"

#include <string.h>

static bool prepare(StrView source, StrView new_line, int tab_size, int indent_size, CsFormatInput* input) {
    if (!utf8_valid(source)) return false;
    bool bom = sv_starts_with(source, SV_LIT("\xef\xbb\xbf"));
    *input = (CsFormatInput){
        .body = bom ? sv_make(source.ptr + 3, source.len - 3) : source,
        .new_line = new_line.len ? new_line : SV_LIT("\n"),
        .tab_size = tab_size > 0 ? tab_size : 4,
        .indent_size = indent_size > 0 ? indent_size : 4,
        .bom = bom,
    };
    return true;
}

static void run_on_stack(void (*run)(void*), void* context) {
#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
    // Recursive formatter walks can be as deep as a chain of binary expressions.
    Thread thread;
    if (thread_start_stack(&thread, run, context, (size_t)512 * 1024 * 1024)) {
        thread_join(&thread);
        return;
    }
#endif
    run(context);
}

typedef struct {
    const CsFormatOptions* options;
    CsFormatResult* result;
    CsFormatInput input;
    bool ok;
} FormatJob;

static void format_body(void* context) {
    FormatJob* job = context;
    job->ok = cs_format_parse_body(&job->input, job->options, &job->result->text, &job->result->error_line);
}

bool cs_format_source(StrView source, const CsFormatOptions* options, CsFormatResult* result) {
    *result = (CsFormatResult){0};
    FormatJob job = {.options = options, .result = result};
    if (!prepare(source, options->new_line, options->tab_size, options->indent_size, &job.input)) {
        result->error = "the file is not valid UTF-8";
        str_append(&result->text, source);
        return false;
    }
    if (job.input.bom) str_append(&result->text, SV_LIT("\xef\xbb\xbf"));
    run_on_stack(format_body, &job);
    if (!job.ok) {
        str_free(&result->text);
        str_append(&result->text, source);
        result->error = "formatting would change the code here (mep's C# formatter refused the file)";
    }
    return job.ok;
}

static bool proof_text_equal(CsFormatProofText a, CsFormatProofText b, bool ignore_whitespace) {
    if (!ignore_whitespace) {
        return a.length == b.length &&
               (!a.length || memcmp(a.units, b.units, a.length * sizeof(*a.units)) == 0);
    }
    size_t i = 0;
    size_t j = 0;
    for (;;) {
        while (i < a.length && cs_format_dotnet_whitespace(a.units[i])) ++i;
        while (j < b.length && cs_format_dotnet_whitespace(b.units[j])) ++j;
        if (i == a.length || j == b.length) return i == a.length && j == b.length;
        if (a.units[i++] != b.units[j++]) return false;
    }
}

typedef struct {
    const void* tree;
    const void* node;
    size_t count;
    size_t next;
} ProofTriviaCursor;

static bool next_kept_trivia(const CsFormatProofOps* ops, ProofTriviaCursor* cursor, bool trailing,
                             CsFormatProofTrivia* trivia) {
    while (cursor->next < cursor->count) {
        *trivia = ops->trivia(cursor->tree, cursor->node, trailing, cursor->next++);
        if (trivia->kind != CS_SYNTAX_KIND_WhitespaceTrivia && trivia->kind != CS_SYNTAX_KIND_EndOfLineTrivia) {
            return true;
        }
    }
    return false;
}

static bool proof_trivia_equal(const CsFormatProofOps* ops, ProofTriviaCursor a, ProofTriviaCursor b, bool trailing) {
    CsFormatProofTrivia left;
    CsFormatProofTrivia right;
    for (;;) {
        bool has_left = next_kept_trivia(ops, &a, trailing, &left);
        bool has_right = next_kept_trivia(ops, &b, trailing, &right);
        if (!has_left || !has_right) return has_left == has_right;
        if (left.kind != right.kind ||
            !proof_text_equal(left.text, right.text, left.kind != CS_SYNTAX_KIND_DisabledTextTrivia)) return false;
    }
}

static bool proof_nodes_equal(const CsFormatProofOps* ops, const void* original, const void* a,
                              const void* formatted, const void* b, int* position) {
    CsFormatProofNode left = ops->node(a);
    CsFormatProofNode right = ops->node(b);
    if (left.kind != right.kind || left.token != right.token || left.children != right.children) {
        *position = ops->start(a);
        return false;
    }
    if (left.token) {
        if (left.missing != right.missing || !proof_text_equal(left.text, right.text, false) ||
            !proof_trivia_equal(ops, (ProofTriviaCursor){original, a, left.leading, 0},
                                (ProofTriviaCursor){formatted, b, right.leading, 0}, false) ||
            !proof_trivia_equal(ops, (ProofTriviaCursor){original, a, left.trailing, 0},
                                (ProofTriviaCursor){formatted, b, right.trailing, 0}, true)) {
            *position = ops->start(a);
            return false;
        }
        return true;
    }
    for (size_t i = 0; i < left.children; ++i) {
        if (!proof_nodes_equal(ops, original, ops->child(a, i), formatted, ops->child(b, i), position)) return false;
    }
    return true;
}

bool cs_format_verify(const CsFormatProofOps* ops, const void* original, const void* original_root,
                      const void* formatted, const void* formatted_root, int* position) {
    *position = 0;
    if (!proof_nodes_equal(ops, original, original_root, formatted, formatted_root, position)) return false;
    size_t count = ops->diagnostic_count(original);
    if (count != ops->diagnostic_count(formatted)) return false;
    for (size_t i = 0; i < count; ++i) {
        CsFormatProofDiagnostic left = ops->diagnostic(original, i);
        CsFormatProofDiagnostic right = ops->diagnostic(formatted, i);
        if (left.code != right.code) {
            *position = left.start;
            return false;
        }
    }
    return true;
}
