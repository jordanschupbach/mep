// Headless CAD and FEM commands use the same session as Lua and RPC.
#include "driver.h"

#if !defined(__EMSCRIPTEN__)
static const JsonValue *field(const JsonValue *obj, const char *key) {
    static const JsonValue missing = {0};
    const JsonValue *v = json_object_get(obj, sv_from_cstr(key));
    return v ? v : &missing;
}

// Resolve $name.field references only in the input. Results returned
// by earlier calls are data, even when a string looks like a reference.
static void resolve_params(JsonValue *v, const JsonValue *named) {
    if (v->type == JSON_STRING) {
        StrView text = str_view(&v->string);
        if (text.len < 2 || text.ptr[0] != '$') return;
        size_t dot = sv_find_char(text, '.', 1);
        if (dot == SV_NPOS) return;
        const JsonValue *result = json_object_get(named, sv_sub(text, 1, dot - 1));
        if (!result) return;
        const JsonValue *value = json_object_get(result, sv_tail(text, dot + 1));
        if (value) json_copy(v, value);
        else json_set_null(v);
    } else if (v->type == JSON_ARRAY) {
        for (size_t i = 0; i < v->len; ++i) resolve_params(&v->items[i], named);
    } else if (v->type == JSON_OBJECT) {
        for (size_t i = 0; i < v->nmembers; ++i) resolve_params(&v->members[i].value, named);
    }
}

int RunHeadlessCadFem(const char *script, const char *output) {
    Str text = {0}, error = {0};
    JsonValue input = {0}, named = {0}, results = {0}, report = {0};
    int status = 1;
    if (!fs_read_file(script, &text)) {
        fprintf(stderr, "mep --cad-fem: cannot read %s\n", script);
        goto done;
    }
    if (!json_parse(str_view(&text), &input)) {
        fprintf(stderr, "mep --cad-fem: %s is not valid JSON\n", script);
        goto done;
    }
    if (input.type != JSON_OBJECT && input.type != JSON_ARRAY) {
        fprintf(stderr, "mep --cad-fem: %s must be a call or a list of calls\n", script);
        goto done;
    }
    CadFemSession *session = cad_fem_session_new();
    json_set_array(&results);
    size_t count = input.type == JSON_ARRAY ? input.len : 1;
    for (size_t i = 0; i < count; ++i) {
        const JsonValue *call = input.type == JSON_ARRAY ? &input.items[i] : &input;
        const Str *method = &field(call, "method")->string;
        const JsonValue *args = json_object_get(call, SV_LIT("params"));
        JsonValue params = {0}, result = {0};
        if (args) json_copy(&params, args);
        else json_set_object(&params);
        resolve_params(&params, &named);
        bool ok = cad_fem_session_call(session, str_view(method), &params, &result, &error);
        json_free(&params);
        if (!ok) {
            fprintf(stderr, "mep --cad-fem: call %zu (%s): %s\n", i, str_cstr(method), str_cstr(&error));
            json_set_bool(json_object_set(&report, SV_LIT("ok")), false);
            json_set_number(json_object_set(&report, SV_LIT("failed")), (double)i);
            json_set_string(json_object_set(&report, SV_LIT("method")), str_view(method));
            json_set_string(json_object_set(&report, SV_LIT("error")), str_view(&error));
            json_free(&result);
            break;
        }
        const JsonValue *name = json_object_get(call, SV_LIT("as"));
        if (name) json_copy(json_object_set(&named, str_view(&name->string)), &result);
        JsonValue *record = json_array_push(&results);
        json_set_string(json_object_set(record, SV_LIT("method")), str_view(method));
        json_object_append(record, SV_LIT("result"), &result);
    }
    cad_fem_session_free(session);
    if (results.len == count) {
        status = 0;
        json_set_bool(json_object_set(&report, SV_LIT("ok")), true);
        json_set_number(json_object_set(&report, SV_LIT("calls")), (double)count);
    }
    json_object_append(&report, SV_LIT("results"), &results);
    str_free(&text);
    json_dump(&text, &report);
    str_append_cstr(&text, "\n");
    if (!output) fputs(str_cstr(&text), stdout);
    else if (!fs_write_file(output, str_view(&text))) {
        fprintf(stderr, "mep --cad-fem: cannot write %s\n", output);
        status = 1;
    }
done:
    json_free(&report);
    json_free(&results);
    json_free(&named);
    json_free(&input);
    str_free(&text);
    str_free(&error);
    return status;
}

int RunHeadlessCadExport(const char *input, const char *output) {
    CadFemSession *session = cad_fem_session_new();
    JsonValue params = {0}, result = {0}, write = {0};
    Str error = {0};
    json_set_string(json_object_set(&params, SV_LIT("path")), sv_from_cstr(input));
    bool ok = cad_fem_session_call(session, SV_LIT("part.import"), &params, &result, &error);
    if (ok) {
        json_copy(json_object_set(&write, SV_LIT("document")), field(&result, "document"));
        json_set_string(json_object_set(&write, SV_LIT("path")), sv_from_cstr(output));
        ok = cad_fem_session_call(session, SV_LIT("part.export"), &write, &result, &error);
    }
    if (ok) printf("%s: %lld bytes, %d bodies\n", output, (long long)field(&result, "bytes")->number,
                   (int)field(&result, "bodies")->number);
    else fprintf(stderr, "mep --cad-export: %s\n", str_cstr(&error));
    str_free(&error);
    json_free(&params);
    json_free(&result);
    json_free(&write);
    cad_fem_session_free(session);
    return ok ? 0 : 1;
}
#endif
