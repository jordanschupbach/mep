#include "octave_lsp_signature.h"

#include "base/mem.h"
#include "octave_lsp_help.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_types.h"
#include "octave_lsp_vocab.h"

typedef struct CallFrame {
    int open, commas;
} CallFrame;

static bool before_position(const OctaveLexToken *token, int line, int col) {
    return token->line < line || (token->line == line && token->col < col);
}

static CallFrame active_call(const OctaveTokenBuffer *tokens, int line, int col) {
    ARRAY(CallFrame) stack = {0};
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLexToken *token = &tokens->items[i];
        if (!before_position(token, line, col)) break;
        if (token->synthetic) continue;
        if (token->kind == OCTAVE_TOKEN_Op && token->text.len == 1) {
            const char op = token->text.ptr[0];
            if (op == '(' || op == '[' || op == '{') {
                const CallFrame frame = {.open = (int)i};
                array_push(&stack, frame);
            } else if (stack.len && (op == ')' || op == ']' || op == '}')) {
                --stack.len;
            }
        } else if (token->kind == OCTAVE_TOKEN_Comma && stack.len) {
            ++stack.items[stack.len - 1].commas;
        } else if (token->kind == OCTAVE_TOKEN_Newline) {
            stack.len = 0;
        }
    }
    CallFrame call = {0};
    for (size_t i = stack.len; i-- > 0;) {
        const CallFrame frame = stack.items[i];
        if (sv_eq_cstr(str_view(&tokens->items[frame.open].text), "(")) {
            call = frame;
            break;
        }
    }
    array_free(&stack);
    return call;
}

static void fence_help(Str *documentation, StrView help) {
    if (!help.len) return;
    str_append(documentation, SV_LIT("```text\n"));
    str_append(documentation, help);
    str_append(documentation, SV_LIT("```"));
}

static bool doc_label(const OctaveLspNativeDoc *doc, Str *label, Str *documentation) {
    const StrView signature = str_view(&doc->signature);
    if (!doc->found || !sv_starts_with(signature, SV_LIT("function "))) return false;
    str_set(label, sv_tail(signature, 9));
    fence_help(documentation, str_view(&doc->help));
    return true;
}

static void remove_receiver(Str *label) {
    const StrView text = str_view(label);
    const size_t open = sv_find_char(text, '(', 0);
    if (open == SV_NPOS) return;
    const size_t end = sv_find_any(text, ",)", open);
    if (end != SV_NPOS) {
        str_erase(label, open + 1, label->ptr[end] == ',' ? end + 1 - open : end - open - 1);
    }
    size_t i = open + 1;
    while (i < label->len && label->ptr[i] == ' ') ++i;
    str_erase(label, open + 1, i - open - 1);
}

static const OctaveLspFunction *local_function(const OctaveLspScopes *analysis, StrView name) {
    for (size_t i = 0; i < analysis->functions.len; ++i) {
        const OctaveLspFunction *function = &analysis->functions.items[i];
        if (sv_eq(name, function->name)) return function;
    }
    return NULL;
}

static StrView *list_views(const StrList *list) {
    StrView *views = xcalloc(list->len, sizeof(*views));
    for (size_t i = 0; i < list->len; ++i) views[i] = str_view(&list->items[i]);
    return views;
}

static bool external_label(const OctaveTokenBuffer *tokens, StrView path, StrView name, Str *label, Str *documentation) {
    StrList dirs = {0}, imports = {0}, candidates = {0};
    octave_lsp_search_path(tokens, path, &dirs);
    octave_lsp_imports(tokens, &imports);
    StrView *dir_views = list_views(&dirs), *import_views = list_views(&imports);
    OctaveLspNativeDoc doc;
    octave_lsp_doc_resolve(name, dir_views, dirs.len, import_views, imports.len, &candidates, &doc);
    const bool found = doc_label(&doc, label, documentation);
    octave_lsp_doc_free(&doc);
    free(import_views);
    free(dir_views);
    strlist_free(&candidates);
    strlist_free(&imports);
    strlist_free(&dirs);
    return found;
}

static void builtin_label(StrView name, int active, Str *label) {
    const OctaveVocabEntry *entry = OctaveVocabFind(name.ptr, name.len);
    if (!entry) return;
    StrView usage = sv_from_cstr(entry->usage), line;
    while (sv_split_next(&usage, '\n', &line)) {
        const size_t open = sv_find_char(line, '(', 0);
        if (open == SV_NPOS) continue;
        int commas = 0;
        for (size_t i = open; i < line.len; ++i) {
            if (line.ptr[i] == ',') ++commas;
        }
        if (!label->len) str_set(label, line);
        if (commas >= active || sv_find(line, SV_LIT("..."), 0) != SV_NPOS) {
            str_set(label, line);
            return;
        }
    }
}

static void split_parameters(StrView label, size_t open, size_t close, StrList *parameters) {
    StrView rest = sv_sub(label, open + 1, close - open - 1), parameter;
    while (sv_split_next(&rest, ',', &parameter)) {
        size_t first = 0, last = parameter.len;
        while (first < last && parameter.ptr[first] == ' ') ++first;
        while (first < last && parameter.ptr[last - 1] == ' ') --last;
        if (first < last) strlist_push(parameters, sv_sub(parameter, first, last - first));
    }
}

void octave_lsp_signature_at(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                              StrView path, int line, int col, OctaveLspNativeSignature *result) {
    *result = (OctaveLspNativeSignature){0};
    const CallFrame call = active_call(input->tokens, line, col);
    if (!call.open) return;
    const int index = call.open - 1;
    const OctaveLexToken *callee = &input->tokens->items[index];
    if (callee->kind != OCTAVE_TOKEN_Name && callee->kind != OCTAVE_TOKEN_StructElt) return;
    const StrView name = str_view(&callee->text);
    Str label = {0};
    if (callee->kind == OCTAVE_TOKEN_StructElt) {
        bool instance = false;
        OctaveLspNativeDoc doc;
        octave_lsp_member_at(input, path, index, &instance, &doc);
        const bool found = doc_label(&doc, &label, &result->documentation);
        octave_lsp_doc_free(&doc);
        if (!found) return;
        if (instance) remove_receiver(&label);
    } else {
        const OctaveLspFunction *function = local_function(input->analysis, name);
        if (function) {
            octave_lsp_function_signature(input->nodes, input->tokens, function->node, function->name, &label);
            OctaveLspRange range;
            if (octave_lsp_node_range(&input->nodes->items[function->node], input->tokens, input->line_starts,
                                      input->line_count, &range)) {
                Str help = {0};
                octave_lsp_function_help(lines, count, range.line, function == input->analysis->functions.items, &help);
                fence_help(&result->documentation, str_view(&help));
                str_free(&help);
            }
        } else if (!external_label(input->tokens, path, name, &label, &result->documentation)) {
            builtin_label(name, call.commas, &label);
        }
    }
    const StrView text = str_view(&label);
    const size_t open = sv_find_char(text, '(', 0), close = sv_rfind_char(text, ')');
    if (open == SV_NPOS || close == SV_NPOS || close < open) {
        str_free(&label);
        return;
    }
    result->found = true;
    result->label = label;
    split_parameters(text, open, close, &result->parameters);
    result->active_parameter = call.commas;
    if (result->parameters.len && (size_t)call.commas >= result->parameters.len) {
        result->active_parameter = (int)result->parameters.len - 1;
    }
}

void octave_lsp_signature_free(OctaveLspNativeSignature *result) {
    str_free(&result->label);
    str_free(&result->documentation);
    strlist_free(&result->parameters);
}
