// The ISO 10303-21 physical file, and nothing about geometry.
//
// The grammar is small and completely regular, which is the one genuinely
// pleasant thing about STEP: a file is a header section and a data
// section, a section is a list of entity instances, an instance is an id,
// a type name and a parenthesised argument list, and an argument is one
// of nine things. All of that is below and all of it is handled. What is
// hard about STEP is entirely in the layer above.

#include "cad_step.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"

// --- Values, entities and files ------------------------------------------

bool cad_step_value_is_number(const CadStepValue *value) {
    return value->kind == CAD_STEP_INTEGER || value->kind == CAD_STEP_REAL;
}

double cad_step_value_as_double(const CadStepValue *value) {
    return value->kind == CAD_STEP_INTEGER ? (double)value->integer : value->real;
}

void cad_step_value_free(CadStepValue *value) {
    str_free(&value->text);
    cad_step_values_free(&value->items);
    value->kind = CAD_STEP_UNSET;
}

void cad_step_values_free(CadStepValues *values) {
    for (size_t i = 0; i < values->len; i++) cad_step_value_free(&values->items[i]);
    array_free(values);
}

bool cad_step_entity_is_complex(const CadStepEntity *entity) { return entity->parts.len != 0; }

void cad_step_entity_free(CadStepEntity *entity) {
    str_free(&entity->type);
    cad_step_values_free(&entity->arguments);
    cad_step_entities_free(&entity->parts);
}

void cad_step_entities_free(CadStepEntities *entities) {
    for (size_t i = 0; i < entities->len; i++) cad_step_entity_free(&entities->items[i]);
    array_free(entities);
}

void cad_step_file_free(CadStepFile *file) {
    cad_step_entities_free(&file->header);
    cad_step_entities_free(&file->entities);
}

static int entity_vs_id(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const CadStepEntity *)a)->id, y = *(const int *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

const CadStepEntity *cad_step_file_get(const CadStepFile *file, int id) {
    const size_t i = sort_lower_bound(file->entities.items, file->entities.len, sizeof(CadStepEntity), &id,
                                      entity_vs_id, NULL);
    return i < file->entities.len && file->entities.items[i].id == id ? &file->entities.items[i] : NULL;
}

void cad_step_file_of_type(const CadStepFile *file, StrView type, CadStepEntityPtrs *out) {
    for (size_t i = 0; i < file->entities.len; i++) {
        const CadStepEntity *entity = &file->entities.items[i];
        if (sv_eq(str_view(&entity->type), type)) {
            array_push(out, entity);
            continue;
        }
        for (size_t k = 0; k < entity->parts.len; k++) {
            if (sv_eq(str_view(&entity->parts.items[k].type), type)) {
                array_push(out, entity);
                break;
            }
        }
    }
}

StrView cad_step_file_schema_name(const CadStepFile *file) {
    for (size_t i = 0; i < file->header.len; i++) {
        const CadStepEntity *entity = &file->header.items[i];
        if (!sv_eq_cstr(str_view(&entity->type), "FILE_SCHEMA")) continue;
        if (entity->arguments.len == 0 || entity->arguments.items[0].items.len == 0) continue;
        return str_view(&entity->arguments.items[0].items.items[0].text);
    }
    return sv_make("", 0);
}

// --- Parsing --------------------------------------------------------------

typedef struct Scanner {
    const char *text;
    size_t size;
    size_t pos;
    int line;
    Str error;
} Scanner;

// The message as given (it may hold any byte, NUL included).
static bool fail(Scanner *s, Str *message) {
    if (s->error.len == 0) {
        str_clear(&s->error);
        str_appendf(&s->error, "line %d: ", s->line);
        str_append(&s->error, str_view(message));
    }
    str_free(message);
    return false;
}

static bool fail_cstr(Scanner *s, const char *message) {
    Str m = str_from_cstr(message);
    return fail(s, &m);
}

static bool done(const Scanner *s) { return s->pos >= s->size; }
static char peek(const Scanner *s) { return s->pos < s->size ? s->text[s->pos] : '\0'; }
static char take(Scanner *s) {
    const char c = s->text[s->pos++];
    if (c == '\n') ++s->line;
    return c;
}

// Whitespace and comments. A Part 21 comment is /* ... */ and may
// span lines; there is no line comment, which is why an unterminated
// one swallows the rest of the file and is worth reporting rather
// than running off the end.
static bool skip(Scanner *s) {
    for (;;) {
        while (!done(s) && (peek(s) == ' ' || peek(s) == '\t' || peek(s) == '\r' || peek(s) == '\n')) {
            take(s);
        }
        if (s->pos + 1 < s->size && s->text[s->pos] == '/' && s->text[s->pos + 1] == '*') {
            const int started = s->line;
            s->pos += 2;
            bool closed = false;
            while (s->pos + 1 < s->size) {
                if (s->text[s->pos] == '*' && s->text[s->pos + 1] == '/') {
                    s->pos += 2;
                    closed = true;
                    break;
                }
                take(s);
            }
            if (!closed) {
                Str m = str_printf("a comment opened on line %d is never closed", started);
                return fail(s, &m);
            }
            continue;
        }
        return true;
    }
}

static bool expect(Scanner *s, char c) {
    if (!skip(s)) return false;
    if (peek(s) != c) {
        Str m = STR_INIT;
        str_append_cstr(&m, "expected '");
        str_push(&m, c);
        str_append_cstr(&m, "' but found '");
        if (done(s)) {
            str_append_cstr(&m, "end of file");
        } else {
            str_push(&m, peek(s));
        }
        str_push(&m, '\'');
        return fail(s, &m);
    }
    take(s);
    return true;
}

// A keyword: a type name, a section name, or the tail of an
// enumeration. Part 21 allows letters, digits, underscores, and a
// leading ! for entities outside the schema. Replaces `out`.
static void keyword(Scanner *s, Str *out) {
    str_clear(out);
    if (!skip(s)) return;
    if (peek(s) == '!') str_push(out, take(s));
    while (!done(s)) {
        const char c = peek(s);
        if (isalnum((unsigned char)c) != 0 || c == '_') {
            str_push(out, take(s));
        } else {
            break;
        }
    }
}

static bool parse_value(Scanner *s, CadStepValue *out);

// A string literal. Part 21 escapes a quote by doubling it, and encodes
// non-ASCII with \X2\....\X0\ and friends. The doubling is handled here;
// the encodings are left as written, because turning them into UTF-8 is
// a presentation decision and the round trip has to be exact.
static bool parse_string(Scanner *s, CadStepValue *out) {
    if (!expect(s, '\'')) return false;
    out->kind = CAD_STEP_STRING;
    str_clear(&out->text);
    for (;;) {
        if (done(s)) return fail_cstr(s, "a string literal is never closed");
        const char c = take(s);
        if (c != '\'') {
            str_push(&out->text, c);
            continue;
        }
        if (peek(s) == '\'') {
            take(s);
            str_push(&out->text, '\'');
            continue;
        }
        return true;
    }
}

static bool parse_number(Scanner *s, CadStepValue *out) {
    const size_t start = s->pos;
    if (peek(s) == '+' || peek(s) == '-') take(s);
    bool any = false;
    while (!done(s) && isdigit((unsigned char)peek(s)) != 0) {
        take(s);
        any = true;
    }
    bool real = false;
    if (peek(s) == '.') {
        real = true;
        take(s);
        while (!done(s) && isdigit((unsigned char)peek(s)) != 0) {
            take(s);
            any = true;
        }
    }
    if (peek(s) == 'E' || peek(s) == 'e') {
        real = true;
        take(s);
        if (peek(s) == '+' || peek(s) == '-') take(s);
        while (!done(s) && isdigit((unsigned char)peek(s)) != 0) take(s);
    }
    if (!any) return fail_cstr(s, "expected a number");
    Str token = str_from(sv_make(s->text + start, s->pos - start));
    if (real) {
        out->kind = CAD_STEP_REAL;
        out->real = strtod(str_cstr(&token), NULL);
    } else {
        out->kind = CAD_STEP_INTEGER;
        out->integer = strtoll(str_cstr(&token), NULL, 10);
        out->real = (double)out->integer;
    }
    str_free(&token);
    return true;
}

static bool parse_list(Scanner *s, CadStepValues *out) {
    if (!expect(s, '(')) return false;
    if (!skip(s)) return false;
    if (peek(s) == ')') {
        take(s);
        return true;
    }
    for (;;) {
        CadStepValue value;
        memset(&value, 0, sizeof value);
        if (!parse_value(s, &value)) {
            cad_step_value_free(&value);
            return false;
        }
        array_push(out, value);
        if (!skip(s)) return false;
        if (peek(s) == ',') {
            take(s);
            continue;
        }
        return expect(s, ')');
    }
}

static bool parse_value(Scanner *s, CadStepValue *out) {
    if (!skip(s)) return false;
    if (done(s)) return fail_cstr(s, "the file ends in the middle of a value");
    const char c = peek(s);
    if (c == '$') {
        take(s);
        out->kind = CAD_STEP_UNSET;
        return true;
    }
    if (c == '*') {
        take(s);
        out->kind = CAD_STEP_DERIVED;
        return true;
    }
    if (c == '#') {
        take(s);
        CadStepValue number;
        memset(&number, 0, sizeof number);
        if (!parse_number(s, &number)) return false;
        out->kind = CAD_STEP_REFERENCE;
        out->reference = (int)number.integer;
        return true;
    }
    if (c == '\'') return parse_string(s, out);
    if (c == '"') {
        take(s);
        out->kind = CAD_STEP_BINARY;
        while (!done(s) && peek(s) != '"') str_push(&out->text, take(s));
        return expect(s, '"');
    }
    if (c == '.') {
        take(s);
        out->kind = CAD_STEP_ENUMERATION;
        keyword(s, &out->text);
        return expect(s, '.');
    }
    if (c == '(') {
        out->kind = CAD_STEP_LIST;
        return parse_list(s, &out->items);
    }
    if (c == '+' || c == '-' || isdigit((unsigned char)c) != 0) {
        return parse_number(s, out);
    }
    if (isalpha((unsigned char)c) != 0 || c == '!' || c == '_') {
        out->kind = CAD_STEP_TYPED;
        keyword(s, &out->text);
        return parse_list(s, &out->items);
    }
    Str m = STR_INIT;
    str_push(&m, '\'');
    str_push(&m, c);
    str_append_cstr(&m, "' does not start any kind of value");
    return fail(s, &m);
}

// One instance: `#12 = TYPE(args);` or the complex form
// `#12 = (A(args) B(args));`. `out` is zeroed on entry; the caller frees
// it either way.
static bool parse_instance(Scanner *s, CadStepEntity *out) {
    if (!skip(s)) return false;
    if (!expect(s, '#')) return false;
    CadStepValue id;
    memset(&id, 0, sizeof id);
    if (!parse_number(s, &id)) return false;
    out->id = (int)id.integer;
    out->line = s->line;
    if (!expect(s, '=')) return false;
    if (!skip(s)) return false;
    if (peek(s) == '(') {
        // Complex: a parenthesised run of simple records.
        take(s);
        for (;;) {
            if (!skip(s)) return false;
            if (peek(s) == ')') {
                take(s);
                break;
            }
            CadStepEntity part;
            memset(&part, 0, sizeof part);
            part.id = out->id;
            part.line = s->line;
            keyword(s, &part.type);
            if (part.type.len == 0) {
                cad_step_entity_free(&part);
                return fail_cstr(s, "expected a type name inside a complex instance");
            }
            if (!parse_list(s, &part.arguments)) {
                cad_step_entity_free(&part);
                return false;
            }
            array_push(&out->parts, part);
        }
        if (out->parts.len != 0) str_set(&out->type, str_view(&out->parts.items[0].type));
    } else {
        keyword(s, &out->type);
        if (out->type.len == 0) return fail_cstr(s, "expected a type name after '='");
        if (!parse_list(s, &out->arguments)) return false;
    }
    return expect(s, ';');
}

static void set_error(Str *error, const Scanner *s) { str_set(error, str_view(&s->error)); }

// The body of cad_step_parse_file; the data entities are left in file
// order, `ids` holding the ones seen.
static bool parse_file(Scanner *s, CadStepFile *out, IntMap *ids, Str *error) {
    if (!skip(s)) {
        set_error(error, s);
        return false;
    }
    // ISO-10303-21; ... END-ISO-10303-21;
    Str word = STR_INIT;
    keyword(s, &word);
    if (!sv_eq_cstr(str_view(&word), "ISO")) {
        str_free(&word);
        str_set(error, SV_LIT("this does not begin with ISO-10303-21, so it is not a STEP physical file"));
        return false;
    }
    // The tag is ISO-10303-21, which the keyword scanner stops at the
    // hyphen of; skip to the semicolon rather than re-implementing it.
    while (!done(s) && peek(s) != ';') take(s);
    bool ok = false;
    if (!expect(s, ';')) {
        set_error(error, s);
        goto out;
    }

    bool seen_data = false;
    for (;;) {
        if (!skip(s)) {
            set_error(error, s);
            goto out;
        }
        if (done(s)) break;
        if (peek(s) == '#') {
            CadStepEntity entity;
            memset(&entity, 0, sizeof entity);
            if (!parse_instance(s, &entity)) {
                cad_step_entity_free(&entity);
                set_error(error, s);
                goto out;
            }
            bool added = false;
            intmap_put(ids, (uint64_t)(int64_t)entity.id, &added);
            if (!added) {
                str_clear(error);
                str_appendf(error, "line %d: #%d is defined twice", entity.line, entity.id);
                cad_step_entity_free(&entity);
                goto out;
            }
            array_push(&out->entities, entity);
            continue;
        }
        keyword(s, &word);
        if (sv_eq_cstr(str_view(&word), "HEADER")) {
            if (!expect(s, ';')) {
                set_error(error, s);
                goto out;
            }
            // The header's entities have no ids.
            Str name = STR_INIT;
            for (;;) {
                if (!skip(s)) {
                    set_error(error, s);
                    str_free(&name);
                    goto out;
                }
                const size_t mark = s->pos;
                const int mark_line = s->line;
                keyword(s, &name);
                if (sv_eq_cstr(str_view(&name), "ENDSEC")) {
                    if (!expect(s, ';')) {
                        set_error(error, s);
                        str_free(&name);
                        goto out;
                    }
                    break;
                }
                if (name.len == 0) {
                    str_clear(error);
                    str_appendf(error, "line %d: the header section is malformed", mark_line);
                    str_free(&name);
                    goto out;
                }
                s->pos = mark;
                s->line = mark_line;
                CadStepEntity entity;
                memset(&entity, 0, sizeof entity);
                entity.line = s->line;
                keyword(s, &entity.type);
                if (!parse_list(s, &entity.arguments) || !expect(s, ';')) {
                    cad_step_entity_free(&entity);
                    set_error(error, s);
                    str_free(&name);
                    goto out;
                }
                array_push(&out->header, entity);
            }
            str_free(&name);
            continue;
        }
        if (sv_eq_cstr(str_view(&word), "DATA")) {
            seen_data = true;
            // DATA may carry a parameter list: DATA('name');
            if (!skip(s)) {
                set_error(error, s);
                goto out;
            }
            if (peek(s) == '(') {
                CadStepValues ignored = {NULL, 0, 0};
                const bool listed = parse_list(s, &ignored);
                cad_step_values_free(&ignored);
                if (!listed) {
                    set_error(error, s);
                    goto out;
                }
            }
            if (!expect(s, ';')) {
                set_error(error, s);
                goto out;
            }
            continue;
        }
        if (sv_eq_cstr(str_view(&word), "ENDSEC")) {
            if (!expect(s, ';')) {
                set_error(error, s);
                goto out;
            }
            continue;
        }
        if (sv_eq_cstr(str_view(&word), "END")) {
            // END-ISO-10303-21;
            while (!done(s) && peek(s) != ';') take(s);
            if (!done(s)) take(s);
            break;
        }
        str_clear(error);
        if (word.len == 0) {
            str_appendf(error, "line %d: unexpected character '", s->line);
            str_push(error, peek(s));
            str_push(error, '\'');
            goto out;
        }
        str_appendf(error, "line %d: unexpected section '", s->line);
        str_append(error, str_view(&word));
        str_push(error, '\'');
        goto out;
    }
    if (!seen_data) {
        str_set(error, SV_LIT("the file has no DATA section"));
        goto out;
    }
    ok = true;
out:
    str_free(&word);
    return ok;
}

static int entity_by_id(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const CadStepEntity *)a)->id, y = ((const CadStepEntity *)b)->id;
    return x < y ? -1 : x > y ? 1 : 0;
}

bool cad_step_parse_file(StrView text, CadStepFile *out, Str *error) {
    str_clear(error);
    memset(out, 0, sizeof *out);
    Scanner s;
    s.text = text.ptr;
    s.size = text.len;
    s.pos = 0;
    s.line = 1;
    str_init(&s.error);
    IntMap ids;
    intmap_init(&ids, 1);
    const bool ok = parse_file(&s, out, &ids, error);
    intmap_free(&ids);
    str_free(&s.error);
    // The ids are unique, so any sort gives the one order.
    sort_stable(out->entities.items, out->entities.len, sizeof(CadStepEntity), entity_by_id, NULL);
    return ok;
}

// --- Writing back out ----------------------------------------------------

static void write_value(const CadStepValue *value, Str *out);

// STEP reals must always carry a '.', and integers must never. Getting
// that wrong produces a file that many readers reject outright, so the
// formatting is done here rather than with a bare printf anywhere it is
// needed.
static void format_real(double value, Str *out) {
    if (!isfinite(value)) {
        str_append_cstr(out, "0.");
        return;
    }
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.17G", value);
    Str text = str_from_cstr(buffer);
    const StrView v = str_view(&text);
    if (sv_find_char(v, '.', 0) == SV_NPOS && sv_find_char(v, 'E', 0) == SV_NPOS &&
        sv_find(v, SV_LIT("INF"), 0) == SV_NPOS && sv_find(v, SV_LIT("NAN"), 0) == SV_NPOS) {
        str_push(&text, '.');
    }
    // 1E-5 is not legal; it has to be 1.E-5.
    const size_t e = sv_find_char(str_view(&text), 'E', 0);
    if (e != SV_NPOS && sv_find_char(str_view(&text), '.', 0) == SV_NPOS) {
        str_insert(&text, e, SV_LIT("."));
    }
    str_append(out, str_view(&text));
    str_free(&text);
}

static void quote_string(StrView text, Str *out) {
    str_push(out, '\'');
    for (size_t i = 0; i < text.len; i++) {
        str_push(out, text.ptr[i]);
        if (text.ptr[i] == '\'') str_push(out, '\'');
    }
    str_push(out, '\'');
}

static void write_list(const CadStepValues *items, Str *out) {
    str_push(out, '(');
    for (size_t i = 0; i < items->len; ++i) {
        if (i != 0) str_push(out, ',');
        write_value(&items->items[i], out);
    }
    str_push(out, ')');
}

static void write_value(const CadStepValue *value, Str *out) {
    switch (value->kind) {
        case CAD_STEP_UNSET: str_push(out, '$'); break;
        case CAD_STEP_DERIVED: str_push(out, '*'); break;
        case CAD_STEP_INTEGER: str_appendf(out, "%lld", value->integer); break;
        case CAD_STEP_REAL: format_real(value->real, out); break;
        case CAD_STEP_STRING: quote_string(str_view(&value->text), out); break;
        case CAD_STEP_ENUMERATION:
            str_push(out, '.');
            str_append(out, str_view(&value->text));
            str_push(out, '.');
            break;
        case CAD_STEP_BINARY:
            str_push(out, '"');
            str_append(out, str_view(&value->text));
            str_push(out, '"');
            break;
        case CAD_STEP_REFERENCE: str_appendf(out, "#%d", value->reference); break;
        case CAD_STEP_LIST: write_list(&value->items, out); break;
        case CAD_STEP_TYPED:
            str_append(out, str_view(&value->text));
            write_list(&value->items, out);
            break;
    }
}

static void write_entity_body(const CadStepEntity *entity, Str *out) {
    if (cad_step_entity_is_complex(entity)) {
        str_push(out, '(');
        for (size_t i = 0; i < entity->parts.len; i++) {
            const CadStepEntity *part = &entity->parts.items[i];
            str_append(out, str_view(&part->type));
            write_list(&part->arguments, out);
        }
        str_push(out, ')');
        return;
    }
    str_append(out, str_view(&entity->type));
    write_list(&entity->arguments, out);
}

Str cad_step_write_file(const CadStepFile *file, StrView schema) {
    Str out = str_from_cstr("ISO-10303-21;\nHEADER;\n");
    bool wrote_schema = false;
    for (size_t i = 0; i < file->header.len; i++) {
        const CadStepEntity *entity = &file->header.items[i];
        write_entity_body(entity, &out);
        str_append_cstr(&out, ";\n");
        if (sv_eq_cstr(str_view(&entity->type), "FILE_SCHEMA")) wrote_schema = true;
    }
    if (!wrote_schema && schema.len != 0) {
        str_append_cstr(&out, "FILE_SCHEMA((");
        quote_string(schema, &out);
        str_append_cstr(&out, "));\n");
    }
    str_append_cstr(&out, "ENDSEC;\nDATA;\n");
    for (size_t i = 0; i < file->entities.len; i++) {
        const CadStepEntity *entity = &file->entities.items[i];
        str_appendf(&out, "#%d=", entity->id);
        write_entity_body(entity, &out);
        str_append_cstr(&out, ";\n");
    }
    str_append_cstr(&out, "ENDSEC;\nEND-ISO-10303-21;\n");
    return out;
}
