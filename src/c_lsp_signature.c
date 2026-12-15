#include "c_lsp_signature.h"

#include "c_ast_lex.h"
#include "c_ast_parse_unit.h"
#include "c_lsp_binding.h"
#include "c_lsp_macros.h"
#include "c_lsp_symbols.h"
#include "c_lsp_vocab.h"

static StrView callee(StrView text, size_t open) {
    size_t end = open;
    while (end && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t')) --end;
    size_t start = end;
    while (start && c_ast_ident_char((unsigned char)text.ptr[start - 1])) --start;
    StrView name = sv_sub(text, start, end - start);
    return c_ast_keyword(name) ? SV_LIT("") : name;
}

CLspCallSite c_lsp_call_site(const StrView *lines, size_t line_count, int line, int col) {
    int depth = 0;
    int active = 0;

    // Scan backward to the innermost opener, even in unfinished source.
    const int last = line > 41 ? line - 41 : 0;
    for (int l = line; l >= last; --l) {
        if ((size_t)l >= line_count) continue;
        StrView text = lines[l];
        size_t end = text.len;
        if (l == line && (col <= 0 || (size_t)col < end)) end = col > 0 ? (size_t)col : 0;
        while (end) {
            char c = text.ptr[--end];
            if (c == ')' || c == ']' || c == '}') {
                ++depth;
            } else if (c == '(' || c == '[' || c == '{') {
                if (depth > 0) --depth;
                else if (c == '(') return (CLspCallSite){callee(text, end), active};
                else return (CLspCallSite){0};
            } else if (depth == 0) {
                if (c == ';') return (CLspCallSite){0};
                if (c == ',') ++active;
            }
        }
    }
    return (CLspCallSite){0};
}

static void split_parameters(StrView params, StrList *out) {
    int nesting = 0;
    size_t start = 0;
    for (size_t i = 0; i < params.len; ++i) {
        char c = params.ptr[i];
        if (c == '(' || c == '[') ++nesting;
        if (c == ')' || c == ']') --nesting;
        if (c == ',' && nesting == 0) {
            strlist_push(out, sv_trim(sv_sub(params, start, i - start)));
            start = i + 1;
        }
    }
    StrView tail = sv_trim(sv_tail(params, start));
    if (tail.len) strlist_push(out, tail);
}

bool c_lsp_standard_signature(StrView name, CLspStandardSignature *out) {
    *out = (CLspStandardSignature){0};
    CLspVocabEntry entry;
    if (!c_lsp_lookup_standard_name(name, &entry)) return false;
    StrView detail = sv_from_cstr(entry.detail);
    size_t open = sv_find_char(detail, '(', 0);
    if (open == SV_NPOS && !sv_starts_with(detail, SV_LIT("#define"))) return false;

    out->label = detail;
    out->documentation = str_from_cstr(entry.doc);
    StrView header = c_lsp_header_of(name);
    if (header.len) {
        if (out->documentation.len) str_append_cstr(&out->documentation, "\n\n");
        str_push(&out->documentation, '<');
        str_append(&out->documentation, header);
        str_push(&out->documentation, '>');
    }
    size_t close = sv_rfind_char(detail, ')');
    if (open != SV_NPOS && close != SV_NPOS && close > open)
        split_parameters(sv_sub(detail, open + 1, close - open - 1), &out->parameters);
    return true;
}

void c_lsp_standard_signature_free(CLspStandardSignature *signature) {
    str_free(&signature->documentation);
    strlist_free(&signature->parameters);
}

void c_lsp_signature_help(const StrView *lines, size_t count, CPos cursor, CLspSignatureResult *out) {
    *out = (CLspSignatureResult){0};
    const CLspCallSite call = c_lsp_call_site(lines, count, cursor.line, cursor.col);
    if (!call.name.len) return;
    out->active_parameter = call.active_parameter;

    CAstFrontend frontend;
    c_ast_frontend_read(&frontend, lines, count);
    CNode *unit = c_ast_parse_unit(&frontend, NULL);
    const CNode *function = c_lsp_enclosing_function(unit, cursor.line);
    const CLspBindingTarget target = c_lsp_binding_target(unit, function, cursor, call.name);
    const CNode *node = target.node;
    if (node && node->params.len) {
        out->found = true;
        out->label = target.parameter ? c_lsp_describe_parameter(node) : c_lsp_describe_declaration(node);
        for (size_t i = 0; i < node->params.len; ++i) {
            Str label = c_lsp_describe_parameter(node->params.items[i]);
            strlist_push(&out->parameters, str_view(&label));
            str_free(&label);
        }
    } else {
        const CAstDirective *macro = c_lsp_last_macro(&frontend, call.name);
        if (macro && macro->function_like) {
            out->found = true;
            out->label = c_lsp_render_macro(macro->name, true, &macro->params, macro->body);
            out->documentation = str_from_cstr("A function-like macro, so its arguments are text, not values.");
            for (size_t i = 0; i < macro->params.len; ++i)
                strlist_push(&out->parameters, str_view(&macro->params.items[i]));
        } else {
            CLspStandardSignature standard;
            if (c_lsp_standard_signature(call.name, &standard)) {
                out->found = true;
                out->label = str_from(standard.label);
                out->documentation = standard.documentation;
                out->parameters = standard.parameters;
            }
        }
    }
    c_ast_node_free(unit);
    c_ast_frontend_free(&frontend);
}

void c_lsp_signature_result_free(CLspSignatureResult *result) {
    str_free(&result->label);
    str_free(&result->documentation);
    strlist_free(&result->parameters);
}
