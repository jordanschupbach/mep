#include "csharp_tree_diagnostics.h"

#include "csharp_syntax_tables.h"
#include "csharp_syntax_text.h"

#include <stdlib.h>

typedef struct {
    const CsGreenDiagnostic* record;
    Str* message;
} DiagnosticText;

static void append_utf8(void* context, const char* bytes, size_t count) {
    str_append_n(context, bytes, count);
}

static void append_text(void* context, const char* bytes, size_t count) {
    DiagnosticText* text = context;
    str_append_n(text->message, bytes, count);
}

static void append_argument(void* context, size_t index) {
    DiagnosticText* text = context;
    const CsGreenText arg = text->record->args[index];
    cs_syntax_utf16_to_utf8(arg.data, arg.size, append_utf8, text->message);
}

void cs_tree_format_diagnostic(const CsGreenDiagnostic* record, Str* message) {
    static const CsSyntaxDiagnosticSink sink = {append_text, append_argument};
    DiagnosticText text = {record, message};
    cs_syntax_format_error(record->code, record->arg_count, &sink, &text);
}

typedef struct {
    const CsGreenNode* node;
    int next_slot;
    bool processed;
} DiagnosticFrame;

static bool push_frame(CsSyntaxBuilder* stack, const CsGreenNode* node) {
    DiagnosticFrame* frame = cs_syntax_builder_append(stack, sizeof(*frame));
    if (!frame) return false;
    *frame = (DiagnosticFrame){.node = node};
    return true;
}

static bool push_node(CsSyntaxBuilder* stack, const CsGreenNode* node) {
    if (node->type != CS_GREEN_TOKEN) return push_frame(stack, node);
    /* LIFO order visits leading trivia, the token, and then trailing trivia. */
    return (!node->trailing || push_frame(stack, node->trailing)) &&
           push_frame(stack, node) &&
           (!node->leading || push_frame(stack, node->leading));
}

static bool append_diagnostics(CsSyntaxBuilder* output, const CsGreenNode* node, int position, int length) {
    if (!node->diag_count) return true;
    const int leading = node->type == CS_GREEN_TOKEN ? 0 : cs_green_trivia_width(node, false);
    for (int i = 0; i < node->diag_count; ++i) {
        const CsGreenDiagnostic* record = &node->diags[i];
        CsTreeDiagnostic* result = cs_syntax_builder_append(output, sizeof(*result));
        if (!result) return false;
        const int start = position + leading + record->offset;
        const int clipped_start = start < length ? start : length;
        const int end = clipped_start + record->width;
        *result = (CsTreeDiagnostic){
            .code = record->code, .severity = cs_syntax_error(record->code).severity,
            .start = clipped_start, .end = end < length ? end : length,
        };
        cs_tree_format_diagnostic(record, &result->message);
    }
    return true;
}

bool cs_tree_collect_diagnostics(const CsGreenNode* root, CsSyntaxBuilder* output) {
    if (!(root->flags & CS_GREEN_DIAGNOSTICS)) return true;
    CsSyntaxBuilder stack = {0};
    int position = 0;
    bool ok = push_node(&stack, root);
    while (ok && stack.count) {
        DiagnosticFrame* frame = &((DiagnosticFrame*)stack.data)[stack.count - 1];
        const CsGreenNode* node = frame->node;
        if (!frame->processed) {
            ok = append_diagnostics(output, node, position, root->full_width);
            if (!ok) break;
            frame->processed = true;
        }
        if (node->slot_count == 0) {
            position += node->type == CS_GREEN_TOKEN ? (int)node->text.size : node->full_width;
            --stack.count;
            continue;
        }

        const CsGreenNode* next = NULL;
        while (frame->next_slot < node->slot_count) {
            const CsGreenNode* child = node->slots[frame->next_slot++];
            if (!child) continue;
            if (child->flags & CS_GREEN_DIAGNOSTICS) {
                next = child;
                break;
            }
            position += child->full_width;
        }
        if (next) ok = push_node(&stack, next);
        else --stack.count;
    }

    free(stack.data);
    return ok;
}

void cs_tree_free_diagnostics(CsSyntaxBuilder* output) {
    CsTreeDiagnostic* records = output->data;
    for (size_t i = 0; i < output->count; ++i) str_free(&records[i].message);
    free(records);
    *output = (CsSyntaxBuilder){0};
}
