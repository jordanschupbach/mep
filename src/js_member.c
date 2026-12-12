// Property reads on any value -- primitives' builtin methods, arrays,
// promises, DOM wrappers, plain objects -- shared by the Member expression
// and by the X.prototype method shims (which re-enter it with `this`).

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "js_engine_internal.h"

// std::string::find / rfind, including their empty-needle and out-of-range answers.
static size_t std_find(StrView hay, StrView needle, size_t pos) {
    if (pos > hay.len) return SV_NPOS;
    if (needle.len == 0) return pos;
    if (needle.len > hay.len) return SV_NPOS;
    for (size_t i = pos; i + needle.len <= hay.len; i++)
        if (memcmp(hay.ptr + i, needle.ptr, needle.len) == 0) return i;
    return SV_NPOS;
}

static size_t std_rfind(StrView hay, StrView needle, size_t pos) {
    if (needle.len > hay.len) return SV_NPOS;
    size_t start = hay.len - needle.len;
    if (pos < start) start = pos;
    for (size_t i = start + 1; i-- > 0;)
        if (needle.len == 0 || memcmp(hay.ptr + i, needle.ptr, needle.len) == 0) return i;
    return SV_NPOS;
}

static StrView sv_substr(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static JsValue arg0(const JsVals *args) { return args->len ? args->items[0] : js_undef(); }
static bool is_fn(JsValue v) { return v.type == JS_OBJECT && v.obj && v.obj->is_function; }
static void err_set(Str *err, const char *msg) { str_set(err, sv_from_cstr(msg)); }
static void err_display(Str *err, JsValue v) {
    str_clear(err);
    js_display_append(err, v);
}

static JsValue set_receiver(JsInterp *interp, JsValue receiver, JsValue inherited) {
    if (inherited.type == JS_OBJECT && inherited.obj && inherited.obj->is_function) {
        interp->member_receiver = receiver;
        interp->member_receiver_fn = inherited.obj;
    }
    return inherited;
}

// ---- Number ------------------------------------------------------------------

typedef struct NumCap {
    double source;
    int which;
} NumCap;

enum { NUM_TO_STRING, NUM_VALUE_OF, NUM_TO_LOCALE, NUM_TO_FIXED, NUM_TO_PRECISION };

static JsValue number_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    NumCap *cap = (NumCap *)cap_;
    const double source = cap->source;
    switch (cap->which) {
        case NUM_TO_STRING: {
            const int radix = args->len == 0 || args->items[0].type == JS_UNDEFINED ? 10 : js_d2i(js_to_number(args->items[0]));
            if (radix == 10 || radix < 2 || radix > 36 || !isfinite(source)) return js_str_val(js_number_to_jsstr(source));
            const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
            double whole = floor(fabs(source)), fraction = fabs(source) - whole;
            Str text = STR_INIT;
            do {
                str_insert(&text, 0, sv_make(digits + (int)fmod(whole, radix), 1));
                whole = floor(whole / radix);
            } while (whole >= 1);
            if (fraction > 0) {
                str_push(&text, '.');
                for (int i = 0; i < 12 && fraction > 0; ++i) {
                    fraction *= radix;
                    const int digit = (int)fraction;
                    str_push(&text, digits[digit]);
                    fraction -= digit;
                }
            }
            if (source < 0) str_insert(&text, 0, SV_LIT("-"));
            return js_str_take(&text);
        }
        case NUM_VALUE_OF:
            return js_num(source);
        case NUM_TO_LOCALE:
            return js_str_val(js_number_to_jsstr(source));
        case NUM_TO_FIXED: {
            int digits = args->len == 0 ? 0 : js_d2i(js_to_number(args->items[0]));
            if (digits > 100) digits = 100;
            if (digits < 0) digits = 0;
            Str out = STR_INIT;
            str_appendf(&out, "%.*f", digits, source);
            return js_str_take(&out);
        }
        default: {
            if (args->len == 0) return js_str_val(js_number_to_jsstr(source));
            int digits = js_d2i(js_to_number(args->items[0]));
            if (digits > 100) digits = 100;
            if (digits < 1) digits = 1;
            Str out = STR_INIT;
            str_appendf(&out, "%.*g", digits, source);
            return js_str_take(&out);
        }
    }
}

typedef struct BoolCap {
    bool source;
    bool value_of;
} BoolCap;

static JsValue bool_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    BoolCap *cap = (BoolCap *)cap_;
    if (cap->value_of) return js_bool(cap->source);
    return js_strc(cap->source ? "true" : "false");
}

// ---- String ------------------------------------------------------------------

enum {
    S_INDEX_OF,
    S_LAST_INDEX_OF,
    S_CHAR_AT,
    S_CHAR_CODE_AT,
    S_CODE_POINT_AT,
    S_AT,
    S_SUBSTR,
    S_CONCAT,
    S_TRIM_START,
    S_TRIM_END,
    S_LOCALE_COMPARE,
    S_IDENTITY,
    S_ITERATOR,
    S_UPPER,
    S_LOWER,
    S_INCLUDES,
    S_STARTS_WITH,
    S_ENDS_WITH,
    S_SLICE,
    S_SUBSTRING,
    S_TRIM,
    S_REPEAT,
    S_PAD_START,
    S_PAD_END,
    S_SPLIT,
    S_REPLACE,
    S_REPLACE_ALL,
    S_MATCH,
    S_SEARCH,
};

typedef struct StrCap {
    JsInterp *interp;
    JsStr *source;
    int which;
} StrCap;

static JsValue make_string_array(const StrView *parts, size_t n) {
    JsObject *result = js_obj_new();
    result->is_array = true;
    for (size_t i = 0; i < n; ++i) {
        char buf[24];
        js_props_set(&result->props, js_index_key((long)i, buf), js_strv(parts[i]));
    }
    js_put(result, "length", js_num((double)n));
    return js_obj_val(result);
}

static JsValue string_replace(StrCap *cap, JsVals *args, bool *threw, Str *err) {
    JsInterp *interp = cap->interp;
    JsStr *source_str = cap->source;
    if (args->len < 2) return js_str_val(source_str);
    if (args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_regexp && !args->items[0].obj->regexp) {
        *threw = true;
        str_set(err, js_sv(args->items[0].obj->regexp_error));
        return js_undef();
    }
    JsObject *regex_obj = args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_regexp && args->items[0].obj->regexp ? args->items[0].obj : NULL;
    const bool by_regex = regex_obj != NULL;
    const bool all = cap->which == S_REPLACE_ALL || (by_regex && regex_obj->regexp_global);
    JsObject *callback = is_fn(args->items[1]) ? args->items[1].obj : NULL;
    JsStr *needle = by_regex ? NULL : js_display(args->items[0]);
    JsStr *templ = callback ? NULL : js_display(args->items[1]);
    StrView source = js_sv(source_str);
    Str out = STR_INIT;
    size_t pos = 0;
    int *groups = NULL;  // start, end pairs
    size_t ngroups = 0;
    while (pos <= source.len) {
        if (by_regex) {
            RegexMatch found;
            regex_search(&regex_obj->regexp->re, source, (int)pos, &found);
            if (found.start < 0) {
                regex_match_free(&found);
                break;
            }
            ngroups = found.ngroups;
            groups = (int *)xrealloc(groups, (ngroups ? ngroups : 1) * 2 * sizeof(int));
            memcpy(groups, found.groups, ngroups * 2 * sizeof(int));
            regex_match_free(&found);
        } else {
            const size_t at = std_find(source, js_sv(needle), pos);
            if (at == SV_NPOS) break;
            ngroups = 1;
            groups = (int *)xrealloc(groups, 2 * sizeof(int));
            groups[0] = (int)at;
            groups[1] = (int)(at + js_str_len(needle));
        }
        const size_t start = (size_t)groups[0], end = (size_t)groups[1];
        str_append(&out, sv_substr(source, pos, start - pos));
        if (callback) {
            JsVals call_args = {NULL, 0, 0};
            for (size_t g = 0; g < ngroups; ++g)
                js_vals_push(&call_args, groups[2 * g] < 0 ? js_undef() : js_strv(sv_substr(source, (size_t)groups[2 * g], (size_t)(groups[2 * g + 1] - groups[2 * g]))));
            js_vals_push(&call_args, js_num((double)start));
            js_vals_push(&call_args, js_str_val(source_str));
            JsCompletion called = js_call_function(interp, callback, &call_args, NULL);
            if (js_c_abrupt(called)) {
                *threw = true;
                err_display(err, called.value);
                str_free(&out);
                free(groups);
                return js_undef();
            }
            js_display_append(&out, called.value);
            source = js_sv(source_str);
        } else {
            StrView t = js_sv(templ);
            for (size_t i = 0; i < t.len; ++i) {
                if (t.ptr[i] == '$' && i + 1 < t.len) {
                    const char next = t.ptr[i + 1];
                    if (next == '$') {
                        str_push(&out, '$');
                        ++i;
                        continue;
                    }
                    if (next == '&') {
                        if (ngroups > 0 && groups[0] >= 0) str_append(&out, sv_substr(source, (size_t)groups[0], (size_t)(groups[1] - groups[0])));
                        ++i;
                        continue;
                    }
                    if (next >= '1' && next <= '9' && (size_t)(next - '0') < ngroups) {
                        size_t g = (size_t)(next - '0');
                        if (groups[2 * g] >= 0) str_append(&out, sv_substr(source, (size_t)groups[2 * g], (size_t)(groups[2 * g + 1] - groups[2 * g])));
                        ++i;
                        continue;
                    }
                }
                str_push(&out, t.ptr[i]);
            }
        }
        if (end == start) {  // empty match: copy one char and move on
            if (start < source.len) str_push(&out, source.ptr[start]);
            pos = start + 1;
        } else
            pos = end;
        if (!all) break;
    }
    if (pos < source.len) str_append(&out, sv_substr(source, pos, SIZE_MAX));
    free(groups);
    return js_str_take(&out);
}

static JsValue string_match(StrCap *cap, JsVals *args, bool *threw, Str *err) {
    JsStr *source_str = cap->source;
    StrView source = js_sv(source_str);
    if (args->len && args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_regexp && !args->items[0].obj->regexp) {
        *threw = true;
        str_set(err, js_sv(args->items[0].obj->regexp_error));
        return js_undef();
    }
    JsObject *regex_obj = args->len && args->items[0].type == JS_OBJECT && args->items[0].obj && args->items[0].obj->is_regexp && args->items[0].obj->regexp
                              ? args->items[0].obj
                              : NULL;
    const bool by_regex = regex_obj != NULL;
    MepRegex own;
    bool own_used = false;
    const MepRegex *regex;
    if (by_regex) regex = &regex_obj->regexp->re;
    else {
        JsStr *pattern = args->len == 0 ? NULL : js_display(args->items[0]);
        regex_init(&own, js_sv(pattern), false);
        own_used = true;
        regex = &own;
    }
    JsValue result_value = js_null();
    RegexMatch found;
    memset(&found, 0, sizeof found);
    if (!regex->ok) goto done;
    regex_search(regex, source, 0, &found);
    if (cap->which == S_SEARCH) {
        result_value = js_num(found.start >= 0 ? found.groups[0] : -1);
        goto done;
    }
    if (found.start < 0) goto done;
    if (by_regex && !regex_obj->regexp_global) {
        JsVals exec_args = {NULL, 0, 0};
        js_vals_push(&exec_args, js_str_val(source_str));
        bool exec_threw = false;
        Str exec_error = STR_INIT;
        JsObject *exec = js_get(regex_obj, "exec").obj;
        result_value = exec->native(exec->native_cap, &exec_args, &exec_threw, &exec_error);
        str_free(&exec_error);
        goto done;
    }
    {
        JsObject *result = js_obj_new();
        result->is_array = true;
        if (by_regex && regex_obj->regexp_global) {
            long count = 0;
            size_t pos = 0;
            while (found.start >= 0) {
                const size_t start = (size_t)found.groups[0], end = (size_t)found.groups[1];
                char buf[24];
                js_props_set(&result->props, js_index_key(count++, buf), js_strv(sv_substr(source, start, end - start)));
                pos = end == start ? end + 1 : end;
                if (pos > source.len) break;
                regex_match_free(&found);
                regex_search(regex, source, (int)pos, &found);
            }
            js_put(result, "length", js_num((double)count));
            result_value = js_obj_val(result);
            goto done;
        }
        for (size_t i = 0; i < found.ngroups; ++i) {
            const int first = found.groups[2 * i], second = found.groups[2 * i + 1];
            char buf[24];
            js_props_set(&result->props, js_index_key((long)i, buf), first < 0 ? js_undef() : js_strv(sv_substr(source, (size_t)first, (size_t)(second - first))));
        }
        js_put(result, "length", js_num((double)found.ngroups));
        js_put(result, "index", js_num(found.groups[0]));
        js_put(result, "input", js_str_val(source_str));
        result_value = js_obj_val(result);
    }
done:
    regex_match_free(&found);
    if (own_used) regex_free(&own);
    return result_value;
}

static JsValue string_method(void *cap_, JsVals *args, bool *threw, Str *err) {
    StrCap *cap = (StrCap *)cap_;
    JsStr *source_str = cap->source;
    StrView source = js_sv(source_str);
    const int which = cap->which;
    switch (which) {
        case S_INDEX_OF:
        case S_LAST_INDEX_OF: {
            JsStr *needle = args->len == 0 ? js_str_from_cstr("undefined") : js_display(args->items[0]);
            source = js_sv(source_str);
            size_t at;
            if (which == S_INDEX_OF) {
                const double from = args->len > 1 ? js_to_number(args->items[1]) : 0;
                at = std_find(source, js_sv(needle), from > 0 ? js_d2size(from) : 0);
            } else {
                const double from = args->len > 1 && !isnan(js_to_number(args->items[1])) ? js_to_number(args->items[1]) : (double)source.len;
                at = std_rfind(source, js_sv(needle), from > 0 ? js_d2size(from) : 0);
            }
            return js_num(at == SV_NPOS ? -1.0 : (double)at);
        }
        case S_CHAR_AT:
        case S_CHAR_CODE_AT:
        case S_CODE_POINT_AT:
        case S_AT: {
            double wanted = args->len == 0 ? 0 : js_to_number(args->items[0]);
            if (isnan(wanted)) wanted = 0;
            if (which == S_AT && wanted < 0) wanted += (double)source.len;
            const bool inside = wanted >= 0 && wanted < (double)source.len;
            if (which == S_CHAR_AT) return inside ? js_strv(sv_substr(source, (size_t)wanted, 1)) : js_strc("");
            if (which == S_AT) return inside ? js_strv(sv_substr(source, (size_t)wanted, 1)) : js_undef();
            if (!inside) return which == S_CHAR_CODE_AT ? js_num(nan("")) : js_undef();
            // Decode the UTF-8 sequence that starts here into its code point.
            const size_t i = (size_t)wanted;
            const unsigned char lead = (unsigned char)source.ptr[i];
            uint32_t cp = lead;
            const size_t width = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
            if (width > 1 && i + width <= source.len) {
                cp = lead & (0xFFu >> (width + 1));
                for (size_t k = 1; k < width; ++k) cp = (cp << 6) | ((unsigned char)source.ptr[i + k] & 0x3Fu);
            }
            return js_num((double)cp);
        }
        case S_SUBSTR: {
            double start = args->len == 0 ? 0 : js_to_number(args->items[0]);
            const double size = (double)source.len;
            if (start < 0) start = js_maxd(0.0, size + start);
            if (start >= size) return js_strc("");
            const double count = args->len > 1 && args->items[1].type != JS_UNDEFINED ? js_maxd(0.0, js_to_number(args->items[1])) : size - start;
            source = js_sv(source_str);
            return js_strv(sv_substr(source, js_d2size(start), js_d2size(js_mind(count, size - start))));
        }
        case S_CONCAT: {
            Str out = str_from(source);
            for (size_t i = 0; i < args->len; i++) js_display_append(&out, args->items[i]);
            return js_str_take(&out);
        }
        case S_TRIM_START:
        case S_TRIM_END:
        case S_TRIM: {
            size_t begin = 0, end = source.len;
            if (which == S_TRIM_START || which == S_TRIM)
                while (begin < end && isspace((unsigned char)source.ptr[begin])) ++begin;
            if (which == S_TRIM_END || which == S_TRIM)
                while (end > begin && isspace((unsigned char)source.ptr[end - 1])) --end;
            return js_strv(sv_substr(source, begin, end - begin));
        }
        case S_LOCALE_COMPARE: {
            JsStr *other = args->len == 0 ? js_str_from_cstr("undefined") : js_display(args->items[0]);
            source = js_sv(source_str);
            StrView o = js_sv(other);
            size_t n = source.len < o.len ? source.len : o.len;
            int order = n ? memcmp(source.ptr, o.ptr, n) : 0;
            if (!order) order = source.len < o.len ? -1 : source.len > o.len ? 1 : 0;
            return js_num(order < 0 ? -1 : order > 0 ? 1 : 0);
        }
        case S_IDENTITY:
            return js_str_val(source_str);
        case S_ITERATOR: {
            JsVals chars = {NULL, 0, 0};
            Str ignored = STR_INIT;
            js_iterate_values(cap->interp, js_str_val(source_str), &chars, &ignored);
            str_free(&ignored);
            return js_make_list_iterator(&chars);
        }
        case S_UPPER:
        case S_LOWER: {
            Str out = str_from(source);
            for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)(which == S_UPPER ? toupper((unsigned char)out.ptr[i]) : tolower((unsigned char)out.ptr[i]));
            return js_str_take(&out);
        }
        case S_INCLUDES:
        case S_STARTS_WITH:
        case S_ENDS_WITH: {
            JsStr *needle_str = args->len == 0 ? js_str_from_cstr("undefined") : js_display(args->items[0]);
            source = js_sv(source_str);
            StrView needle = js_sv(needle_str);
            if (which == S_INCLUDES) return js_bool(std_find(source, needle, 0) != SV_NPOS);
            if (which == S_STARTS_WITH) return js_bool(std_rfind(source, needle, 0) == 0);
            return js_bool(source.len >= needle.len && memcmp(source.ptr + source.len - needle.len, needle.ptr, needle.len) == 0);
        }
        case S_SLICE:
        case S_SUBSTRING: {
            long size = (long)source.len;
            long start = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            long end = args->len < 2 ? size : js_d2l(js_to_number(args->items[1]));
            if (which == S_SLICE) {
                if (start < 0) start = size + start > 0 ? size + start : 0;
                if (end < 0) end = size + end > 0 ? size + end : 0;
            } else {
                if (start < 0) start = 0;
                if (end < 0) end = 0;
                if (start > end) {
                    long t = start;
                    start = end;
                    end = t;
                }
            }
            if (start > size) start = size;
            if (end > size) end = size;
            source = js_sv(source_str);
            return js_strv(sv_substr(source, (size_t)start, (size_t)(end - start > 0 ? end - start : 0)));
        }
        case S_REPEAT: {
            long count = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            if (count < 0) count = 0;
            Str out = STR_INIT;
            for (long i = 0; i < count; ++i) str_append(&out, source);
            return js_str_take(&out);
        }
        case S_PAD_START:
        case S_PAD_END: {
            long width = args->len == 0 ? 0 : js_d2l(js_to_number(args->items[0]));
            JsStr *fill_str = args->len < 2 ? js_str_from_cstr(" ") : js_display(args->items[1]);
            source = js_sv(source_str);
            StrView fill = js_sv(fill_str);
            if (width <= (long)source.len || fill.len == 0) return js_str_val(source_str);
            Str padding = STR_INIT;
            while ((long)padding.len < width - (long)source.len) str_append(&padding, fill);
            str_truncate(&padding, (size_t)(width - (long)source.len));
            Str out = STR_INIT;
            if (which == S_PAD_START) {
                str_append(&out, str_view(&padding));
                str_append(&out, source);
            } else {
                str_append(&out, source);
                str_append(&out, str_view(&padding));
            }
            str_free(&padding);
            return js_str_take(&out);
        }
        case S_SPLIT: {
            if (args->len == 0) return make_string_array(&source, 1);
            JsStr *separator_str = js_display(args->items[0]);
            source = js_sv(source_str);
            StrView separator = js_sv(separator_str);
            StrView *parts = NULL;
            size_t nparts = 0;
            if (separator.len == 0) {
                parts = (StrView *)xmalloc((source.len ? source.len : 1) * sizeof(StrView));
                for (size_t i = 0; i < source.len; i++) parts[nparts++] = sv_make(source.ptr + i, 1);
            } else {
                size_t from = 0, at;
                while ((at = std_find(source, separator, from)) != SV_NPOS) {
                    parts = (StrView *)xrealloc(parts, (nparts + 1) * sizeof(StrView));
                    parts[nparts++] = sv_substr(source, from, at - from);
                    from = at + separator.len;
                }
                parts = (StrView *)xrealloc(parts, (nparts + 1) * sizeof(StrView));
                parts[nparts++] = sv_substr(source, from, SIZE_MAX);
            }
            JsValue result = make_string_array(parts, nparts);
            free(parts);
            return result;
        }
        case S_REPLACE:
        case S_REPLACE_ALL:
            return string_replace(cap, args, threw, err);
        default:
            return string_match(cap, args, threw, err);
    }
}

static JsValue str_native(JsInterp *interp, JsStr *source, int which) {
    StrCap *cap = JS_CAP(StrCap);
    cap->interp = interp;
    cap->source = source;
    cap->which = which;
    return js_make_native(string_method, cap);
}

// ---- collections ----------------------------------------------------------------

typedef struct CollCap {
    JsInterp *interp;
    JsObject *collection;
    JsStr *key;
    bool keyed;
} CollCap;

static JsValue collection_iterator(void *cap_, JsVals *args, bool *threw, Str *error) {
    (void)args;
    CollCap *cap = (CollCap *)cap_;
    JsObject *collection = cap->collection;
    StrView key = js_sv(cap->key);
    JsVals items = {NULL, 0, 0};
    if (!js_iterate_values(cap->interp, js_obj_val(collection), &items, error)) {
        *threw = true;
        return js_undef();
    }
    key = js_sv(cap->key);
    const bool want_entries = sv_eq_cstr(key, "entries") || (sv_eq_cstr(key, "@@iterator") && cap->keyed);
    JsVals out = {NULL, 0, 0};
    for (size_t i = 0; i < items.len; ++i) {
        if (collection->is_array) {
            if (sv_eq_cstr(key, "keys")) js_vals_push(&out, js_num((double)i));
            else if (want_entries) {
                JsValue pair[2] = {js_num((double)i), items.items[i]};
                js_vals_push(&out, js_make_array(pair, 2));
            } else
                js_vals_push(&out, items.items[i]);
        } else if (cap->keyed) {
            if (want_entries) js_vals_push(&out, items.items[i]);
            else js_vals_push(&out, js_get(items.items[i].obj, sv_eq_cstr(key, "keys") ? "0" : "1"));
        } else {
            if (want_entries) {
                JsValue pair[2] = {items.items[i], items.items[i]};
                js_vals_push(&out, js_make_array(pair, 2));
            } else
                js_vals_push(&out, items.items[i]);
        }
        key = js_sv(cap->key);
    }
    return js_make_list_iterator(&out);
}

static JsValue array_to_string(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    CollCap *cap = (CollCap *)cap_;
    return js_str_val(js_display(js_obj_val(cap->collection)));
}

static JsValue collection_for_each(void *cap_, JsVals *args, bool *threw, Str *error) {
    CollCap *cap = (CollCap *)cap_;
    JsObject *collection = cap->collection;
    if (args->len == 0 || !is_fn(args->items[0])) {
        *threw = true;
        err_set(error, "forEach requires a callback");
        return js_undef();
    }
    JsObject *callback = args->items[0].obj;
    JsVals snapshot;
    js_vals_copy(&snapshot, &collection->collection_entries);
    for (size_t i = 0; i + 1 < snapshot.len; i += 2) {
        JsVals call_args = {NULL, 0, 0};
        js_vals_push(&call_args, collection->is_map ? snapshot.items[i + 1] : snapshot.items[i]);
        js_vals_push(&call_args, snapshot.items[i]);
        js_vals_push(&call_args, js_obj_val(collection));
        JsCompletion called = js_call_function(cap->interp, callback, &call_args, NULL);
        if (js_c_abrupt(called)) {
            *threw = true;
            err_display(error, called.value);
            return js_undef();
        }
    }
    return js_undef();
}

// ---- DOM dispatchEvent, promises ---------------------------------------------------

typedef struct DispatchCap {
    JsInterp *interp;
    HtmlDoc *doc;
    DomNode *target;
} DispatchCap;

static JsValue dispatch_event_native(void *cap_, JsVals *args, bool *threw, Str *error) {
    DispatchCap *cap = (DispatchCap *)cap_;
    return js_dispatch_dom_event(cap->interp, cap->doc, cap->target, args, threw, error);
}

typedef struct FinallyCap {
    JsInterp *interp;
    JsObject *callback;
} FinallyCap;

static JsValue finally_fulfilled(void *cap_, JsVals *values, bool *threw, Str *error) {
    FinallyCap *cap = (FinallyCap *)cap_;
    JsVals no_args = {NULL, 0, 0};
    JsCompletion finalizer = js_call_function(cap->interp, cap->callback, &no_args, NULL);
    if (js_c_abrupt(finalizer)) {
        *threw = true;
        err_display(error, finalizer.value);
        return js_undef();
    }
    return values->len == 0 ? js_undef() : values->items[0];
}

static JsValue finally_rejected(void *cap_, JsVals *values, bool *threw, Str *error) {
    FinallyCap *cap = (FinallyCap *)cap_;
    JsVals no_args = {NULL, 0, 0};
    JsCompletion finalizer = js_call_function(cap->interp, cap->callback, &no_args, NULL);
    if (js_c_abrupt(finalizer)) {
        *threw = true;
        err_display(error, finalizer.value);
        return js_undef();
    }
    *threw = true;
    if (values->len == 0) err_set(error, "undefined");
    else err_display(error, values->items[0]);
    return js_undef();
}

typedef struct ThenCap {
    JsInterp *interp;
    JsObject *source;
    int which;  // 0 then, 1 catch, 2 finally
} ThenCap;

static JsValue promise_then(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)threw;
    (void)err;
    ThenCap *cap = (ThenCap *)cap_;
    JsInterp *interp = cap->interp;
    JsObject *next = js_obj_new();
    next->is_promise = true;
    JsObject *on_fulfilled = NULL, *on_rejected = NULL;
    if (cap->which == 0) {
        if (args->len && is_fn(args->items[0])) on_fulfilled = args->items[0].obj;
        if (args->len > 1 && is_fn(args->items[1])) on_rejected = args->items[1].obj;
    } else if (cap->which == 1) {
        if (args->len && is_fn(args->items[0])) on_rejected = args->items[0].obj;
    } else {
        JsObject *callback = args->len && is_fn(args->items[0]) ? args->items[0].obj : NULL;
        if (callback) {
            FinallyCap *f = JS_CAP(FinallyCap);
            f->interp = interp;
            f->callback = callback;
            on_fulfilled = js_make_native(finally_fulfilled, f).obj;
            on_rejected = js_make_native(finally_rejected, f).obj;
        }
    }
    JsObject *source = cap->source;
    if (source->promise_state) js_schedule_promise_reaction(interp, source, on_fulfilled, on_rejected, next);
    else {
        js_ptrs_push(&source->promise_reactions, on_fulfilled);
        js_ptrs_push(&source->promise_reactions, on_rejected);
        js_ptrs_push(&source->promise_reactions, next);
    }
    return js_obj_val(next);
}

// ---- Array higher-order methods ---------------------------------------------------

enum { A_MAP, A_FILTER, A_FOR_EACH, A_SOME, A_EVERY, A_FIND, A_FIND_INDEX, A_REDUCE, A_FLAT_MAP };
static const char *const kArrayHof[] = {"map", "filter", "forEach", "some", "every", "find", "findIndex", "reduce", "flatMap"};

typedef struct HofCap {
    JsInterp *interp;
    JsObject *source;
    int which;
} HofCap;

static bool hof_call(JsInterp *interp, JsObject *callback, const JsValue *values, size_t n, JsValue *out, bool *threw, Str *err) {
    JsVals mutable_values = {NULL, 0, 0};
    js_vals_reserve(&mutable_values, n);
    for (size_t i = 0; i < n; i++) js_vals_push(&mutable_values, values[i]);
    JsCompletion result = js_call_function(interp, callback, &mutable_values, NULL);
    if (js_c_abrupt(result)) {
        js_rethrow_from_native(interp, result, threw, err);
        return false;
    }
    *out = result.value;
    return true;
}

static JsValue array_hof(void *cap_, JsVals *args, bool *threw, Str *err) {
    HofCap *cap = (HofCap *)cap_;
    JsInterp *interp = cap->interp;
    JsObject *source = cap->source;
    const int which = cap->which;
    if (args->len == 0 || !is_fn(args->items[0])) {
        *threw = true;
        str_clear(err);
        str_append_cstr(err, kArrayHof[which]);
        str_append_cstr(err, " requires a callback");
        return js_undef();
    }
    JsObject *callback = args->items[0].obj;
    const long length = js_array_length(source);
    char buf[24];
    if (which == A_REDUCE) {
        long index = 0;
        JsValue accumulator = js_undef();
        if (args->len > 1) accumulator = args->items[1];
        else {
            if (length == 0) {
                *threw = true;
                err_set(err, "reduce of empty array");
                return js_undef();
            }
            accumulator = js_get(source, "0");
            index = 1;
        }
        for (; index < length; ++index) {
            JsValue next = js_undef();
            JsValue values[4] = {accumulator, js_get_prop(source, js_index_key(index, buf)), js_num((double)index), js_obj_val(source)};
            if (!hof_call(interp, callback, values, 4, &next, threw, err)) return js_undef();
            accumulator = next;
        }
        return accumulator;
    }
    JsObject *result = js_obj_new();
    result->is_array = true;
    long output_index = 0;
    for (long index = 0; index < length; ++index) {
        JsValue returned = js_undef();
        JsValue values[3] = {js_get_prop(source, js_index_key(index, buf)), js_num((double)index), js_obj_val(source)};
        if (!hof_call(interp, callback, values, 3, &returned, threw, err)) return js_undef();
        if (which == A_FOR_EACH) continue;
        if (which == A_SOME && js_truthy(returned)) return js_bool(true);
        if (which == A_EVERY && !js_truthy(returned)) return js_bool(false);
        if (which == A_FIND && js_truthy(returned)) return js_get_prop(source, js_index_key(index, buf));
        if (which == A_FIND_INDEX && js_truthy(returned)) return js_num((double)index);
        if (which == A_FILTER && !js_truthy(returned)) continue;
        if (which == A_FLAT_MAP && returned.type == JS_OBJECT && returned.obj && returned.obj->is_array) {
            for (long nested = 0; nested < js_array_length(returned.obj); ++nested) {
                JsValue v = js_get_prop(returned.obj, js_index_key(nested, buf));
                js_props_set(&result->props, js_index_key(output_index++, buf), v);
            }
        } else {
            JsValue v = which == A_FILTER ? js_get_prop(source, js_index_key(index, buf)) : returned;
            js_props_set(&result->props, js_index_key(output_index++, buf), v);
        }
    }
    if (which == A_FOR_EACH) return js_undef();
    if (which == A_SOME) return js_bool(false);
    if (which == A_EVERY) return js_bool(true);
    if (which == A_FIND) return js_undef();
    if (which == A_FIND_INDEX) return js_num(-1);
    js_put(result, "length", js_num((double)output_index));
    return js_obj_val(result);
}

// ---- call / apply / bind ------------------------------------------------------------

typedef struct BindCap {
    JsInterp *interp;
    JsObject *target;
    int which;  // 0 call, 1 apply, 2 bind
    JsValue receiver;
    JsVals call_args;
} BindCap;

static JsValue bound_call(void *cap_, JsVals *later, bool *bound_threw, Str *bound_err) {
    BindCap *cap = (BindCap *)cap_;
    JsVals combined;
    js_vals_copy(&combined, &cap->call_args);
    for (size_t i = 0; i < later->len; i++) js_vals_push(&combined, later->items[i]);
    JsCompletion called = js_call_function(cap->interp, cap->target, &combined, &cap->receiver);
    if (js_c_abrupt(called)) {
        js_rethrow_from_native(cap->interp, called, bound_threw, bound_err);
        return js_undef();
    }
    return called.value;
}

static JsValue call_apply_bind(void *cap_, JsVals *args, bool *threw, Str *err) {
    BindCap *cap = (BindCap *)cap_;
    JsValue receiver = arg0(args);
    JsVals call_args = {NULL, 0, 0};
    if (cap->which == 1) {
        if (args->len > 1 && args->items[1].type != JS_NULL && args->items[1].type != JS_UNDEFINED) {
            if (args->items[1].type != JS_OBJECT || !args->items[1].obj || !args->items[1].obj->is_array) {
                *threw = true;
                err_set(err, "apply requires an array");
                return js_undef();
            }
            JsObject *list = args->items[1].obj;
            for (long i = 0; i < js_array_length(list); ++i) {
                char buf[24];
                js_vals_push(&call_args, js_get_prop(list, js_index_key(i, buf)));
            }
        }
    } else {
        for (size_t i = 1; i < args->len; ++i) js_vals_push(&call_args, args->items[i]);
    }
    if (cap->which == 2) {
        BindCap *bound = JS_CAP(BindCap);
        bound->interp = cap->interp;
        bound->target = cap->target;
        bound->receiver = receiver;
        bound->call_args = call_args;
        return js_make_native(bound_call, bound);
    }
    JsCompletion called = js_call_function(cap->interp, cap->target, &call_args, &receiver);
    if (js_c_abrupt(called)) {
        js_rethrow_from_native(cap->interp, called, threw, err);
        return js_undef();
    }
    return called.value;
}

typedef struct ValueCap {
    JsValue value;
    bool display;
} ValueCap;

static JsValue value_native(void *cap_, JsVals *args, bool *threw, Str *err) {
    (void)args;
    (void)threw;
    (void)err;
    ValueCap *cap = (ValueCap *)cap_;
    if (cap->display) return js_str_val(js_display(cap->value));
    return cap->value;
}

static JsValue value_fn(JsValue v, bool display) {
    ValueCap *cap = JS_CAP(ValueCap);
    cap->value = v;
    cap->display = display;
    return js_make_native(value_native, cap);
}

// ---- js_member_get ---------------------------------------------------------------------

typedef struct NamedCode {
    const char *name;
    int code;
} NamedCode;

static int code_of(const NamedCode *table, size_t n, StrView key) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq_cstr(key, table[i].name)) return table[i].code;
    return -1;
}

static const NamedCode kStringMethods[] = {
    {"indexOf", S_INDEX_OF},
    {"lastIndexOf", S_LAST_INDEX_OF},
    {"charAt", S_CHAR_AT},
    {"charCodeAt", S_CHAR_CODE_AT},
    {"codePointAt", S_CODE_POINT_AT},
    {"at", S_AT},
    {"substr", S_SUBSTR},
    {"concat", S_CONCAT},
    {"trimStart", S_TRIM_START},
    {"trimLeft", S_TRIM_START},
    {"trimEnd", S_TRIM_END},
    {"trimRight", S_TRIM_END},
    {"localeCompare", S_LOCALE_COMPARE},
    {"toString", S_IDENTITY},
    {"valueOf", S_IDENTITY},
    {"normalize", S_IDENTITY},
    {"@@iterator", S_ITERATOR},
    {"toUpperCase", S_UPPER},
    {"toLowerCase", S_LOWER},
    {"includes", S_INCLUDES},
    {"startsWith", S_STARTS_WITH},
    {"endsWith", S_ENDS_WITH},
    {"slice", S_SLICE},
    {"substring", S_SUBSTRING},
    {"trim", S_TRIM},
    {"repeat", S_REPEAT},
    {"padStart", S_PAD_START},
    {"padEnd", S_PAD_END},
    {"split", S_SPLIT},
    {"replace", S_REPLACE},
    {"replaceAll", S_REPLACE_ALL},
    {"match", S_MATCH},
    {"search", S_SEARCH},
};

JsCompletion js_member_get(JsInterp *interp, JsValue base, StrView key) {
    JsValue value = base;
    if (value.type == JS_NUMBER) {
        static const NamedCode kNumber[] = {
            {"toString", NUM_TO_STRING}, {"valueOf", NUM_VALUE_OF}, {"toLocaleString", NUM_TO_LOCALE}, {"toFixed", NUM_TO_FIXED}, {"toPrecision", NUM_TO_PRECISION}};
        int which = code_of(kNumber, sizeof kNumber / sizeof kNumber[0], key);
        if (which >= 0) {
            NumCap *cap = JS_CAP(NumCap);
            cap->source = value.num;
            cap->which = which;
            return js_c_norm(js_make_native(number_method, cap));
        }
        return js_c_norm(set_receiver(interp, value, js_builtin_proto_lookup(interp, "Number", key)));
    }
    if (value.type == JS_BOOLEAN) {
        if (sv_eq_cstr(key, "toString") || sv_eq_cstr(key, "valueOf")) {
            BoolCap *cap = JS_CAP(BoolCap);
            cap->source = value.boolean;
            cap->value_of = sv_eq_cstr(key, "valueOf");
            return js_c_norm(js_make_native(bool_method, cap));
        }
        return js_c_norm0();
    }
    if (value.type == JS_STRING) {
        JsStr *source = value.str ? value.str : js_str_new(NULL, 0);
        StrView s = js_sv(source);
        if (sv_eq_cstr(key, "length")) return js_c_norm(js_num((double)s.len));
        {
            long char_index = 0;
            if (js_is_array_index_key(key, &char_index)) return js_c_norm((size_t)char_index < s.len ? js_strv(sv_substr(s, (size_t)char_index, 1)) : js_undef());
        }
        if (sv_eq_cstr(key, "toLocaleLowerCase") || sv_eq_cstr(key, "toLocaleUpperCase"))
            return js_member_get(interp, base, sv_eq_cstr(key, "toLocaleLowerCase") ? SV_LIT("toLowerCase") : SV_LIT("toUpperCase"));
        int which = code_of(kStringMethods, sizeof kStringMethods / sizeof kStringMethods[0], key);
        if (which >= 0) return js_c_norm(str_native(interp, source, which));
        return js_c_norm(set_receiver(interp, value, js_builtin_proto_lookup(interp, "String", key)));
    }
    if (value.type != JS_OBJECT || !value.obj) return js_c_norm0();
    // Iteration surface of the builtin collections.
    if (value.obj->is_array || value.obj->is_map || value.obj->is_set) {
        JsObject *collection = value.obj;
        const bool keyed = collection->is_map;
        if ((sv_eq_cstr(key, "@@iterator") || sv_eq_cstr(key, "values") || sv_eq_cstr(key, "keys") || sv_eq_cstr(key, "entries")) &&
            !js_props_has(&collection->props, key)) {
            CollCap *cap = JS_CAP(CollCap);
            cap->interp = interp;
            cap->collection = collection;
            cap->key = js_str_from_sv(key);
            cap->keyed = keyed;
            return js_c_norm(js_make_native(collection_iterator, cap));
        }
        if (collection->is_array && (sv_eq_cstr(key, "toString") || sv_eq_cstr(key, "toLocaleString")) && !js_props_has(&collection->props, key)) {
            CollCap *cap = JS_CAP(CollCap);
            cap->collection = collection;
            return js_c_norm(js_make_native(array_to_string, cap));
        }
        if (sv_eq_cstr(key, "forEach") && !collection->is_array) {
            CollCap *cap = JS_CAP(CollCap);
            cap->interp = interp;
            cap->collection = collection;
            return js_c_norm(js_make_native(collection_for_each, cap));
        }
    }
    if (value.obj->proxy_target) {
        JsValue trap = value.obj->proxy_handler ? js_get(value.obj->proxy_handler, "get") : js_undef();
        if (is_fn(trap)) {
            JsVals trap_args = {NULL, 0, 0};
            js_vals_push(&trap_args, js_obj_val(value.obj->proxy_target));
            js_vals_push(&trap_args, js_strv(key));
            js_vals_push(&trap_args, value);
            return js_call_function(interp, trap.obj, &trap_args, NULL);
        }
        value.obj = value.obj->proxy_target;
    }
    JsObject *getter = js_find_accessor(value.obj, key, false);
    if (getter) {
        JsVals args = {NULL, 0, 0};
        return js_call_function(interp, getter, &args, &value);
    }
    if (value.obj->dom_node && value.obj->owner_doc && sv_eq_cstr(key, "dispatchEvent")) {
        DispatchCap *cap = JS_CAP(DispatchCap);
        cap->interp = interp;
        cap->doc = value.obj->owner_doc;
        cap->target = value.obj->dom_node;
        return js_c_norm(js_make_native(dispatch_event_native, cap));
    }
    if (value.obj->is_promise && (sv_eq_cstr(key, "then") || sv_eq_cstr(key, "catch") || sv_eq_cstr(key, "finally"))) {
        ThenCap *cap = JS_CAP(ThenCap);
        cap->interp = interp;
        cap->source = value.obj;
        cap->which = sv_eq_cstr(key, "then") ? 0 : sv_eq_cstr(key, "catch") ? 1 : 2;
        return js_c_norm(js_make_native(promise_then, cap));
    }
    if (value.obj == interp->window_object) {
        JsValue *global_slot = js_env_vars_get(interp->global, key);
        if (global_slot) return js_c_norm(*global_slot);
    }
    if (value.obj->is_date) {
        JsValue date_method;
        if (js_date_member(value.obj, key, &date_method)) return js_c_norm(date_method);
    }
    JsValue ordinary = js_get_prop(value.obj, key);
    if (ordinary.type != JS_UNDEFINED) {
        // Hand back the function itself (identity and its own
        // properties must survive `obj.f === f`, `F.prototype`,
        // removeEventListener); a Call node picks the receiver up
        // from here instead of evaluating the base twice.
        if (is_fn(ordinary)) {
            interp->member_receiver = value;
            interp->member_receiver_fn = ordinary.obj;
        }
        return js_c_norm(ordinary);
    }
    if (value.obj->is_array) {
        int which = -1;
        for (int i = 0; i < (int)(sizeof kArrayHof / sizeof kArrayHof[0]); i++)
            if (sv_eq_cstr(key, kArrayHof[i])) which = i;
        if (which >= 0) {
            HofCap *cap = JS_CAP(HofCap);
            cap->interp = interp;
            cap->source = value.obj;
            cap->which = which;
            return js_c_norm(js_make_native(array_hof, cap));
        }
    }
    if (value.obj->is_function && (sv_eq_cstr(key, "call") || sv_eq_cstr(key, "apply") || sv_eq_cstr(key, "bind"))) {
        BindCap *cap = JS_CAP(BindCap);
        cap->interp = interp;
        cap->target = value.obj;
        cap->which = sv_eq_cstr(key, "call") ? 0 : sv_eq_cstr(key, "apply") ? 1 : 2;
        return js_c_norm(js_make_native(call_apply_bind, cap));
    }
    if (sv_eq_cstr(key, "valueOf")) return js_c_norm(value_fn(value, false));
    {
        JsValue inherited = js_undef();
        if (value.obj->is_array) inherited = js_builtin_proto_lookup(interp, "Array", key);
        if (inherited.type == JS_UNDEFINED && (value.obj->is_function || value.obj->is_class)) inherited = js_builtin_proto_lookup(interp, "Function", key);
        if (inherited.type == JS_UNDEFINED) inherited = js_builtin_proto_lookup(interp, "Object", key);
        if (inherited.type != JS_UNDEFINED) return js_c_norm(set_receiver(interp, value, inherited));
    }
    if (sv_eq_cstr(key, "toString")) return js_c_norm(value_fn(value, true));
    return js_c_norm(ordinary);
}
