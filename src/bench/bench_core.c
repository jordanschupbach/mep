// Benchmarks for regex, deflate, image codecs, JSON, and spell checking.
#include "bench/register.h"
#include "bench/fixtures.h"

#include "deflate.h"
#include "jpeg_codec.h"
#include "json.h"
#include "png_codec.h"
#include "regex.h"
#include "spell.h"

#include <stdio.h>

// 1.8 MB of C: the frozen sample, repeated.
static Str read_source(void) {
    Str path = bench_repo_path(SV_LIT("src/bench/data/sample.c.txt"));
    Str text = bench_read_file_or_empty(str_cstr(&path));
    str_free(&path);
    const size_t once = text.len;
    str_reserve(&text, once * 20);
    for (int i = 1; i < 20; i++) str_append(&text, sv_make(text.ptr, once));
    return text;
}

typedef struct RegexWork {
    const MepRegex *regex;
    StrView text;
    const StrList *lines;
} RegexWork;

static void match_whole_text(void *context) {
    const RegexWork *work = context;
    int from = 0;
    while ((size_t)from <= work->text.len) {
        RegexMatch match;
        bool found = regex_search(work->regex, work->text, from, &match);
        from = match.end > match.start ? match.end : match.start + 1;
        regex_match_free(&match);
        if (!found) break;
    }
}

static void match_per_line(void *context) {
    const RegexWork *work = context;
    for (size_t i = 0; i < work->lines->len; i++) {
        RegexMatch match;
        regex_search(work->regex, str_view(&work->lines->items[i]), 0, &match);
        regex_match_free(&match);
    }
}

static void compile_regex(void *context) {
    (void)context;
    for (int i = 0; i < 1000; i++) {
        MepRegex regex;
        regex_init(&regex, SV_LIT("\\b(foo|bar)[0-9]+\\s*=\\s*\"[^\"]*\""), false);
        regex_free(&regex);
    }
}

static void bench_regex(void *context) {
    static const struct {
        const char *name, *pattern;
        bool ignore_case;
    } cases[] = {
        {"literal", "sv_from_cstr", false},
        {"literal_rare", "ZzNoSuchIdentifierZz", false},
        {"word_boundary", "\\bconst\\b", false},
        {"class_star", "[A-Z][a-z]+[A-Z][A-Za-z]*\\(", false},
        {"alternation", "TODO|FIXME|XXX|HACK", false},
        {"dot_star_anchor", "^\\s*//.*plan", false},
        {"case_insensitive", "buffer", true},
    };
    BenchSession *session = context;
    Str text = read_source();
    StrList lines = bench_split_lines(str_view(&text));
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        MepRegex regex;
        regex_init(&regex, sv_from_cstr(cases[i].pattern), cases[i].ignore_case);
        if (regex.ok) {
            RegexWork work = {&regex, str_view(&text), &lines};
            char scenario[64];
            snprintf(scenario, sizeof scenario, "whole_text_%s", cases[i].name);
            bench_measure(session, scenario, (long long)(text.len / 1024), match_whole_text, &work);
            snprintf(scenario, sizeof scenario, "per_line_%s", cases[i].name);
            bench_measure(session, scenario, (long long)lines.len, match_per_line, &work);
        } else {
            fprintf(stderr, "core/regex: pattern %s did not compile: %s\n", cases[i].pattern, str_cstr(&regex.error));
        }
        regex_free(&regex);
    }
    bench_measure(session, "compile_x1000", 1000, compile_regex, NULL);
    strlist_free(&lines);
    str_free(&text);
}

static void inflate_work(void *context) {
    const Str *bytes = context;
    Str out = STR_INIT;
    deflate_inflate_zlib((const unsigned char *)bytes->ptr, bytes->len, &out);
    str_free(&out);
}

static void deflate_work(void *context) {
    const Str *bytes = context;
    Str out = STR_INIT;
    deflate_zlib((const unsigned char *)str_cstr(bytes), bytes->len, &out);
    str_free(&out);
}

static void crc_work(void *context) {
    const Str *bytes = context;
    volatile uint32_t checksum = deflate_crc32(0, (const unsigned char *)str_cstr(bytes), bytes->len);
    (void)checksum;
}

static void bench_deflate(void *context) {
    Str text = read_source();
    Str packed = STR_INIT;
    deflate_zlib((const unsigned char *)str_cstr(&text), text.len, &packed);
    long long kb = (long long)(text.len / 1024);
    bench_measure(context, "inflate_source_1.8mb", kb, inflate_work, &packed);
    bench_measure(context, "deflate_source_1.8mb", kb, deflate_work, &text);
    bench_measure(context, "crc32_1.8mb", kb, crc_work, &text);
    str_free(&packed);
    str_free(&text);
}

enum { image_width = 1920, image_height = 1080, image_stride = image_width * 3, jpeg_quality = 85 };

static unsigned char channel(int value) {
    if (value < 0) return 0;
    if (value > 255) return 255;
    return (unsigned char)value;
}

static unsigned char *synthetic_image(void) {
    unsigned char *pixels = malloc(image_stride * image_height);
    if (!pixels) abort();
    BenchRng rng = BENCH_RNG_INIT;
    for (int y = 0; y < image_height; y++) {
        for (int x = 0; x < image_width; x++) {
            int i = y * image_stride + x * 3;
            int noise = (int)bench_rng_below(&rng, 9) - 4;
            pixels[i] = channel((x * 255) / image_width + noise);
            pixels[i + 1] = channel((y * 255) / image_height + noise);
            pixels[i + 2] = channel(((x ^ y) & 0xff) / 2 + 64 + noise);
        }
    }
    return pixels;
}

static void encode_png(void *context) {
    Str out = STR_INIT;
    png_encode(image_width, image_height, 3, context, image_stride, &out);
    str_free(&out);
}

static void encode_jpeg(void *context) {
    Str out = STR_INIT;
    jpeg_encode(image_width, image_height, 3, context, image_stride, jpeg_quality, &out);
    str_free(&out);
}

typedef unsigned char *(*DecodeImage)(const unsigned char *, size_t, int *, int *, Str *);

typedef struct ImageDecodeWork {
    const Str *bytes;
    DecodeImage decode;
} ImageDecodeWork;

static void decode_image(void *context) {
    const ImageDecodeWork *work = context;
    int width = 0, height = 0;
    Str error = STR_INIT;
    unsigned char *out = work->decode((const unsigned char *)work->bytes->ptr, work->bytes->len, &width, &height, &error);
    free(out);
    str_free(&error);
}

static void bench_image(void *context) {
    unsigned char *pixels = synthetic_image();
    Str png = STR_INIT, jpeg = STR_INIT;
    png_encode(image_width, image_height, 3, pixels, image_stride, &png);
    jpeg_encode(image_width, image_height, 3, pixels, image_stride, jpeg_quality, &jpeg);
    ImageDecodeWork png_work = {&png, png_decode}, jpeg_work = {&jpeg, jpeg_decode};
    bench_measure(context, "png_decode_1080p", 2, decode_image, &png_work);
    bench_measure(context, "png_encode_1080p", 2, encode_png, pixels);
    bench_measure(context, "jpeg_decode_1080p", 2, decode_image, &jpeg_work);
    bench_measure(context, "jpeg_encode_1080p_q85", 2, encode_jpeg, pixels);
    str_free(&jpeg);
    str_free(&png);
    free(pixels);
}

static void parse_json(void *context) {
    const Str *text = context;
    JsonValue out = {0};
    json_parse(str_view(text), &out);
    json_free(&out);
}

static void dump_json(void *context) {
    Str text = STR_INIT;
    json_dump(&text, context);
    str_free(&text);
}

static void completion_items(JsonValue *items) {
    json_set_array(items);
    for (int i = 0; i < 5000; i++) {
        JsonValue *item = json_array_push(items);
        char label[64], sort[16], replacement[64];
        snprintf(label, sizeof label, "completion_item_%d", i);
        snprintf(sort, sizeof sort, "%d", 100000 + i);
        snprintf(replacement, sizeof replacement, "completion_item_%d()", i);
        json_set_string(json_object_set(item, SV_LIT("label")), sv_from_cstr(label));
        json_set_number(json_object_set(item, SV_LIT("kind")), i % 25);
        json_set_string(json_object_set(item, SV_LIT("detail")),
                        SV_LIT("std::vector<std::string> (const std::string &text, int flags)"));
        json_set_string(json_object_set(item, SV_LIT("sortText")), sv_from_cstr(sort));
        JsonValue *edit = json_object_set(item, SV_LIT("textEdit"));
        JsonValue *range = json_object_set(edit, SV_LIT("range"));
        const StrView endpoints[] = {SV_LIT("start"), SV_LIT("end")};
        for (size_t j = 0; j < 2; j++) {
            JsonValue *point = json_object_set(range, endpoints[j]);
            json_set_number(json_object_set(point, SV_LIT("line")), i);
            json_set_number(json_object_set(point, SV_LIT("character")), 4);
        }
        json_set_string(json_object_set(edit, SV_LIT("newText")), sv_from_cstr(replacement));
    }
}

static void bench_json(void *context) {
    JsonValue root = {0};
    json_set_string(json_object_set(&root, SV_LIT("jsonrpc")), SV_LIT("2.0"));
    json_set_number(json_object_set(&root, SV_LIT("id")), 7);
    JsonValue *result = json_object_set(&root, SV_LIT("result"));
    json_set_bool(json_object_set(result, SV_LIT("isIncomplete")), false);
    completion_items(json_object_set(result, SV_LIT("items")));
    Str text = STR_INIT;
    json_dump(&text, &root);
    long long kb = (long long)(text.len / 1024);
    bench_measure(context, "parse_completion_5000", kb, parse_json, &text);
    bench_measure(context, "dump_completion_5000", kb, dump_json, &root);
    str_free(&text);
    json_free(&root);
}

typedef struct SpellWork {
    const SpellDict *dict;
    StrList words;
} SpellWork;

static void load_dictionary(void *context) {
    const Str *path = context;
    SpellDict dict;
    spell_init(&dict);
    spell_load_dictionary(&dict, str_cstr(path));
    spell_free(&dict);
}

static void check_words(void *context) {
    const SpellWork *work = context;
    size_t count = 0;
    for (size_t i = 0; i < work->words.len; i++)
        count += spell_is_misspelled(work->dict, str_view(&work->words.items[i]));
    volatile size_t misspelled = count;
    (void)misspelled;
}

static void suggest_words(void *context) {
    const SpellDict *dict = context;
    for (int i = 0; i < 20; i++) {
        StrList suggestions = STRLIST_INIT;
        spell_suggest(dict, i % 2 ? SV_LIT("occasionaly") : SV_LIT("speling"), 9, &suggestions);
        strlist_free(&suggestions);
    }
}

static void bench_spell(void *context) {
    Str path = bench_repo_path(SV_LIT("assets/spell/en_US.words"));
    SpellDict dict;
    spell_init(&dict);
    if (spell_load_dictionary(&dict, str_cstr(&path))) {
        bench_measure(context, "load_dictionary", 1, load_dictionary, &path);
        StrList prose = bench_prose_lines(60);
        SpellWork work = {.dict = &dict};
        for (size_t i = 0; i < prose.len; i++) {
            StrView line = str_view(&prose.items[i]), word;
            while (sv_split_next(&line, ' ', &word))
                if (word.len) strlist_push(&work.words, word);
        }
        bench_measure(context, "check_screenful", (long long)work.words.len, check_words, &work);
        bench_measure(context, "suggest_x20", 20, suggest_words, &dict);
        strlist_free(&work.words);
        strlist_free(&prose);
    } else {
        fprintf(stderr, "core/spell: no dictionary at %s, skipped\n", str_cstr(&path));
    }
    spell_free(&dict);
    str_free(&path);
}

void bench_register_core(BenchSession *session) {
    bench_add(session, "core/regex", bench_regex, session);
    bench_add(session, "core/deflate", bench_deflate, session);
    bench_add(session, "core/image", bench_image, session);
    bench_add(session, "core/json", bench_json, session);
    bench_add(session, "core/spell", bench_spell, session);
}
