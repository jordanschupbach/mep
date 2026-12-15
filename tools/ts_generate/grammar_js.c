// Evaluate grammar.js with mep's JavaScript engine and the tree-sitter DSL.
#include "grammar_js.h"
#include "base/fs.h"
#include "base/map.h"
#include "html_doc.h"
#include "js_engine.h"
#include "ts_generate_embedded.h"

#include <ctype.h>

static void quote(Str *out, StrView text) {
    str_push(out, '"');
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (ch == '"' || ch == '\\') str_push(out, '\\');
        str_push(out, ch);
    }
    str_push(out, '"');
}

static size_t skip_ascii_space(StrView text, size_t pos) {
    while (pos < text.len && isspace((unsigned char)text.ptr[pos])) ++pos;
    return pos;
}

// Find require( [quote]path[quote] ) as in the original module scanner.
static bool next_require(StrView source, size_t *pos, StrView *name) {
    const StrView prefix = SV_LIT("require(");
    size_t found;
    while ((found = sv_find(source, prefix, *pos)) != SV_NPOS) {
        *pos = found + 1;
        const size_t open = skip_ascii_space(source, found + prefix.len);
        if (open == source.len || (source.ptr[open] != '\'' && source.ptr[open] != '"')) continue;
        const size_t close = sv_find_any(source, "'\"", open + 1);
        if (close == SV_NPOS || close == open + 1) continue;
        const size_t end = skip_ascii_space(source, close + 1);
        if (end == source.len || source.ptr[end] != ')') continue;
        *name = sv_sub(source, open + 1, close - open - 1);
        *pos = end + 1;
        return true;
    }
    return false;
}

static bool define_module(StrView path, StrMap *seen, Str *script, Str *error);

static bool load_dependency(StrView parent, StrView name, StrMap *seen, Str *script, Str *deps, Str *error) {
    if (!sv_starts_with(name, SV_LIT("./")) && !sv_starts_with(name, SV_LIT("../"))) {
        str_appendf(error, "%s: cannot require '", parent.ptr);
        str_append(error, name);
        str_append_cstr(error, "' (only relative paths)");
        return false;
    }
    Str joined = path_join(path_dirname(parent), name);
    Str dependency = STR_INIT;
    if (!fs_weakly_canonical(str_cstr(&joined), &dependency)) str_set(&dependency, str_view(&joined));
    str_free(&joined);
    if (!fs_exists(str_cstr(&dependency))) {
        Str with_ext = str_from(str_view(&dependency));
        str_append_cstr(&with_ext, ".js");
        if (fs_exists(str_cstr(&with_ext))) {
            str_free(&dependency);
            dependency = with_ext;
        } else {
            str_free(&with_ext);
        }
    }
    const bool ok = define_module(str_view(&dependency), seen, script, error);
    if (ok) {
        if (deps->len) str_append_cstr(deps, ", ");
        quote(deps, name);
        str_append_cstr(deps, ": ");
        quote(deps, str_view(&dependency));
    }
    str_free(&dependency);
    return ok;
}

// Define dependencies before their importer. The visited set also handles
// cycles; the JS module loader resolves exports when a module executes.
static bool define_module(StrView path, StrMap *seen, Str *script, Str *error) {
    bool added;
    strmap_put(seen, path, &added);
    if (!added) return true;

    Str source = STR_INIT;
    if (!fs_read_file(path.ptr, &source)) {
        str_appendf(error, "cannot read %s", path.ptr);
        str_free(&source);
        return false;
    }
    const bool json = sv_eq(path_extension(path), SV_LIT("json"));
    Str deps = STR_INIT;
    size_t pos = 0;
    StrView name;
    bool ok = true;
    while (!json && ok && next_require(str_view(&source), &pos, &name)) {
        ok = load_dependency(path, name, seen, script, &deps, error);
    }
    if (ok) {
        str_append_cstr(script, "__mepDefine(");
        quote(script, path);
        if (json) {
            str_append_cstr(script, ", {}, ");
            str_append(script, str_view(&source));
            str_append_cstr(script, ");\n");
        } else {
            str_append_cstr(script, ", {");
            str_append(script, str_view(&deps));
            str_append_cstr(script, "}, function (module, exports, require) {\n");
            str_append(script, str_view(&source));
            str_append_cstr(script, "\n});\n");
        }
    }
    str_free(&source);
    str_free(&deps);
    return ok;
}

static void capture_line(void *context, StrView line) {
    str_set(context, line);
}

bool tsgen_evaluate_grammar_js(const char *path, Str *json, Str *error) {
    str_clear(json);
    str_clear(error);
    Str main = STR_INIT;
    if (!fs_weakly_canonical(path, &main)) str_set(&main, sv_from_cstr(path));
    const StrView error_prefix = SV_LIT("mep-ts-generate error: ");
    Str script = str_from_cstr(kDslJs);
    str_append_cstr(&script, "const kError = ");
    quote(&script, error_prefix);
    str_append_cstr(&script, ";\n");
    StrMap seen;
    strmap_init(&seen, 1);
    const bool defined = define_module(str_view(&main), &seen, &script, error);
    strmap_free(&seen);
    if (defined) {
        str_append_cstr(&script, "try { console.log(__mepGrammarJson(");
        quote(&script, str_view(&main));
        str_append_cstr(&script, ")); } catch (e) { console.log(kError + (e && e.message !== undefined ? e.message : e)); }\n");

        HtmlDoc doc;
        html_doc_init(&doc);
        html_parse(SV_LIT(""), &doc, true, false);
        strlist_push(&doc.scripts, str_view(&script));
        Str js_error = STR_INIT;
        js_run_scripts(&doc, capture_line, json, capture_line, &js_error);
        html_doc_free(&doc);
        if (sv_starts_with(str_view(json), error_prefix))
            str_set(&js_error, sv_tail(str_view(json), error_prefix.len));
        if (js_error.len || !json->len)
            str_appendf(error, "Failed to evaluate %s -- %s", path, js_error.len ? str_cstr(&js_error) : "no output");
        str_free(&js_error);
    }
    str_free(&script);
    str_free(&main);
    return defined && !error->len;
}
