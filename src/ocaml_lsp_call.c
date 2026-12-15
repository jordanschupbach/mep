#include "ocaml_lsp_call.h"
#include "ocaml_lsp_document.h"
#include "ocaml_lsp_target.h"

#include <ctype.h>
#include <string.h>

#include "ocaml_lex.h"
#include "ocaml_lsp_odoc.h"
#include "ocaml_lsp_type.h"

typedef struct Atom {
    size_t first, last;
    StrView label;
} Atom;

typedef ARRAY(Atom) Atoms;

static bool open_token(StrView text) {
    return sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{") ||
           sv_eq_cstr(text, "[|") || sv_eq_cstr(text, "begin") || sv_eq_cstr(text, "[<") ||
           sv_eq_cstr(text, "[>") || sv_eq_cstr(text, "{<");
}

static bool close_token(StrView text) {
    return sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}") ||
           sv_eq_cstr(text, "|]") || sv_eq_cstr(text, "end") || sv_eq_cstr(text, ">}");
}

static bool name_token(OcamlTokenKind kind) {
    return kind == OCAML_TOKEN_IDENT || kind == OCAML_TOKEN_UIDENT;
}

static bool atom_token(const OcamlToken *token) {
    return name_token(token->kind) || token->kind == OCAML_TOKEN_NUMBER || token->kind == OCAML_TOKEN_STRING ||
           token->kind == OCAML_TOKEN_CHAR || token->kind == OCAML_TOKEN_QSTRING || token->kind == OCAML_TOKEN_TAG ||
           sv_eq_cstr(token->text, "true") || sv_eq_cstr(token->text, "false");
}

bool ocaml_lsp_comment_or_string(TSNode root, uint32_t cursor) {
    const uint32_t positions[] = {cursor, cursor ? cursor - 1 : cursor};
    for (size_t i = 0; i < sizeof positions / sizeof *positions; ++i) {
        TSNode node = ts_node_descendant_for_byte_range(root, positions[i], positions[i]);
        for (int k = 0; k < 3 && !ts_node_is_null(node); ++k) {
            const char *type = ts_node_type(node);
            if ((!strcmp(type, "comment") || !strcmp(type, "string") || !strcmp(type, "quoted_string") ||
                 !strcmp(type, "character")) && ts_node_start_byte(node) < cursor && cursor < ts_node_end_byte(node))
                return true;
            node = ts_node_parent(node);
        }
    }
    return false;
}

static void collect_atoms(const OcamlToken *tokens, size_t count, Atoms *atoms) {
    size_t depth = 0, atom_end = 0;
    for (size_t k = count; k-- > 0;) {
        const OcamlToken *token = &tokens[k];
        const StrView text = token->text;
        if (close_token(text)) {
            if (!depth) atom_end = k;
            ++depth;
            continue;
        }
        if (depth) {
            if (open_token(text) && --depth == 0) {
                const Atom atom = {k, atom_end, {0}};
                array_push(atoms, atom);
            }
            continue;
        }
        if (open_token(text)) break;
        if (token->kind == OCAML_TOKEN_LABEL) {
            StrView label = sv_tail(text, 1);
            const bool colon = sv_ends_with(label, SV_LIT(":"));
            if (colon) --label.len;
            if (colon && atoms->len && !array_last(atoms).label.len && array_last(atoms).first > k) {
                array_last(atoms).label = label;
            } else {
                const Atom atom = {k, k, label};
                array_push(atoms, atom);
            }
            continue;
        }
        if (atom_token(token)) {
            size_t first = k;
            while (first >= 2 && sv_eq_cstr(tokens[first - 1].text, ".") &&
                   tokens[first - 2].kind == OCAML_TOKEN_UIDENT) first -= 2;
            const Atom atom = {first, k, {0}};
            array_push(atoms, atom);
            k = first;
            continue;
        }
        if (!sv_eq_cstr(text, ".") && !sv_eq_cstr(text, "!")) break;
    }
    if (depth) atoms->len = 0;
}

static bool call_path(const OcamlToken *tokens, Atom head, StrList *path) {
    if (head.label.len) return false;
    for (size_t i = head.first; i <= head.last; ++i) {
        if (name_token(tokens[i].kind)) strlist_push(path, tokens[i].text);
        else if (!sv_eq_cstr(tokens[i].text, ".")) return false;
    }
    if (!path->len) return false;
    const unsigned char initial = (unsigned char)str_cstr(&path->items[path->len - 1])[0];
    return islower(initial) || initial == '_';
}

OcamlCall ocaml_lsp_call(StrView source, TSNode root, uint32_t cursor) {
    OcamlCall call = {0};
    if (ocaml_lsp_comment_or_string(root, cursor)) return call;
    OcamlLex lex = ocaml_lex(sv_sub(source, 0, cursor));
    Atoms atoms = {0};
    if (!lex.error) {
        // Keep the token views but compact comments out before scanning the application.
        size_t count = 0;
        for (size_t i = 0; i < lex.tokens.len; ++i)
            if (lex.tokens.items[i].kind != OCAML_TOKEN_COMMENT) lex.tokens.items[count++] = lex.tokens.items[i];
        collect_atoms(lex.tokens.items, count, &atoms);
        if (atoms.len && call_path(lex.tokens.items, array_last(&atoms), &call.path)) {
            call.start = (uint32_t)lex.tokens.items[array_last(&atoms).first].begin;
            const OcamlToken *last = &lex.tokens.items[count - 1];
            const bool touching = last->end == cursor;
            const bool after_label = touching && last->kind == OCAML_TOKEN_LABEL && sv_ends_with(last->text, SV_LIT(":"));
            const bool typing = touching && !after_label && atoms.len > 1;
            if (after_label) call.label = sv_sub(last->text, 1, last->text.len - 2);
            else if (typing) call.label = atoms.items[0].label;
            for (size_t i = typing ? 1 : 0; i + 1 < atoms.len; ++i)
                if (!atoms.items[i].label.len) ++call.positional;
        } else {
            strlist_free(&call.path);
        }
    }
    array_free(&atoms);
    ocaml_lex_free(&lex);
    return call;
}

int ocaml_lsp_active_parameter(const OcamlCall *call, const StrList *labels) {
    if (call->label.len) {
        int active = 0;
        for (size_t i = 0; i < labels->len; ++i)
            if (sv_eq(str_view(&labels->items[i]), call->label)) active = (int)i;
        return active;
    }
    size_t positional = call->positional;
    for (size_t i = 0; i < labels->len; ++i) {
        if (labels->items[i].len) continue;
        if (!positional) return (int)i;
        --positional;
    }
    return labels->len ? (int)(labels->len - 1) : 0;
}

static StrView binding_label(StrView parameter) {
    if (!parameter.len || (parameter.ptr[0] != '~' && parameter.ptr[0] != '?')) return (StrView){0};
    const size_t start = parameter.len > 1 && parameter.ptr[1] == '(' ? 2 : 1;
    size_t end = start;
    while (end < parameter.len) {
        const unsigned char c = (unsigned char)parameter.ptr[end];
        if (!isalnum(c) && c != '_' && c != '\'') break;
        ++end;
    }
    return sv_sub(parameter, start, end - start);
}

OcamlValueSignature ocaml_lsp_value_signature(StrView name, StrView type, const StrView *parameters,
                                               size_t count, StrView documentation) {
    OcamlValueSignature out = {0};
    if (!type.len && !count) return out;
    out.found = true;
    out.label = str_from(name);
    if (type.len) {
        // Each parameter must be an exact substring of the displayed signature.
        str_append_cstr(&out.label, " : ");
        OcamlArrows arrows = ocaml_split_arrows(type);
        for (size_t i = 0; i < arrows.parameters.len; ++i) {
            const OcamlArrowParam *parameter = &arrows.parameters.items[i];
            const StrView text = str_view(&parameter->text);
            strlist_push(&out.parameters, text);
            strlist_push(&out.labels, parameter->label);
            str_append(&out.label, text);
            str_append_cstr(&out.label, " -> ");
        }
        if (arrows.valid) str_append(&out.label, str_view(&arrows.result));
        ocaml_arrows_free(&arrows);
    } else {
        for (size_t i = 0; i < count; ++i) {
            str_push(&out.label, ' ');
            str_append(&out.label, parameters[i]);
            strlist_push(&out.parameters, parameters[i]);
            strlist_push(&out.labels, binding_label(parameters[i]));
        }
    }
    ARRAY(StrView) labels = {0};
    array_reserve(&labels, out.labels.len);
    for (size_t i = 0; i < out.labels.len; ++i) array_push(&labels, str_view(&out.labels.items[i]));
    out.documentation = ocaml_odoc_markdown(documentation);
    out.parameter_docs = ocaml_odoc_parameter_docs(documentation, labels.items, labels.len);
    array_free(&labels);
    return out;
}

void ocaml_lsp_value_signature_free(OcamlValueSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->parameters);
    strlist_free(&signature->labels);
    strlist_free(&signature->parameter_docs);
    signature->found = false;
}

static OcamlValueSignature item_signature(const OcamlTargetModel *model, OcamlItemRef ref, StrView name) {
    if (!ref) return (OcamlValueSignature){0};
    const OcamlOutlineItem item = model->describe(ref);
    ARRAY(StrView) parameters = {0};
    if (!item.type.len) {
        array_reserve(&parameters, item.parameter_count);
        for (size_t i = 0; i < item.parameter_count; ++i) array_push(&parameters, model->parameter(ref, i));
    }
    OcamlValueSignature signature =
        ocaml_lsp_value_signature(name, item.type, parameters.items, parameters.len, item.documentation);
    array_free(&parameters);
    return signature;
}

static OcamlValueSignature binding_signature(const OcamlTargetModel *model, const OcamlLocalBinding *binding,
                                             StrView display) {
    if (binding->top_level) {
        const uint32_t kinds = (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL);
        const OcamlFoundItem twin = ocaml_resolve_find(model->scope, model->twin, binding->name, kinds, 0);
        OcamlValueSignature signature = item_signature(model, twin.item.item, display);
        if (signature.found) return signature;
        const TSPoint start = ts_node_start_point(binding->node);
        const OcamlItemRef own = ocaml_lsp_item_at(model->outline, model->scope->local,
                                                   (int)start.row, (int)start.column);
        signature = item_signature(model, own, display);
        if (signature.found) return signature;
    }
    ARRAY(StrView) parameters = {0};
    array_reserve(&parameters, binding->parameters.len);
    for (size_t i = 0; i < binding->parameters.len; ++i)
        array_push(&parameters, str_view(&binding->parameters.items[i]));
    OcamlValueSignature signature =
        ocaml_lsp_value_signature(display, (StrView){0}, parameters.items, parameters.len, (StrView){0});
    array_free(&parameters);
    return signature;
}

static OcamlValueSignature resolve_signature(const OcamlTargetModel *model, const OcamlCall *call, StrView display) {
    const OcamlResolveScope *scope = model->scope;
    const StrView name = str_view(&call->path.items[call->path.len - 1]);
    const uint32_t kinds = (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL);
    OcamlFoundItem found;
    if (call->path.len == 1) {
        const OcamlLocalBinding *binding = ocaml_lsp_binding_at(scope->locals, name, call->start);
        if (binding) return binding_signature(model, binding, display);
        found = ocaml_resolve_unqualified(scope, name, kinds, call->start, true);
    } else {
        ARRAY(StrView) parent = {0};
        array_reserve(&parent, call->path.len - 1);
        for (size_t i = 0; i + 1 < call->path.len; ++i)
            array_push(&parent, str_view(&call->path.items[i]));
        const OcamlModuleRef module = ocaml_resolve_at(scope, parent.items, parent.len, call->start);
        array_free(&parent);
        found = ocaml_resolve_find(scope, module, name, kinds, 0);
    }
    return item_signature(model, found.item.item, display);
}

OcamlSignatureHelp ocaml_lsp_signature_help(const OcamlDocument *document, uint32_t cursor,
                                           const OcamlTargetModel *model) {
    OcamlSignatureHelp result = {0};
    OcamlCall call = ocaml_lsp_call(str_view(&document->source), ts_tree_root_node(document->tree), cursor);
    if (call.path.len) {
        Str display = STR_INIT;
        for (size_t i = 0; i < call.path.len; ++i) {
            if (display.len) str_push(&display, '.');
            str_append(&display, str_view(&call.path.items[i]));
        }
        result.signature = resolve_signature(model, &call, str_view(&display));
        result.active_parameter = ocaml_lsp_active_parameter(&call, &result.signature.labels);
        str_free(&display);
    }
    strlist_free(&call.path);
    return result;
}
