#include "youtube_player.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "json.h"

// --- Small helpers -------------------------------------------------------------------

static bool is_video_id(StrView s) {
    if (s.len != 11) return false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

static StrView trim(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && (s.ptr[a] == ' ' || s.ptr[a] == '\t' || s.ptr[a] == '\r' || s.ptr[a] == '\n')) a++;
    while (b > a && (s.ptr[b - 1] == ' ' || s.ptr[b - 1] == '\t' || s.ptr[b - 1] == '\r' || s.ptr[b - 1] == '\n')) b--;
    return sv_make(s.ptr + a, b - a);
}

// JSON access with the C++ Json's forgiving semantics: a missing member or
// the wrong type reads as null / its fallback.
static const JsonValue *get(const JsonValue *v, const char *key) {
    return v && v->type == JSON_OBJECT ? json_object_get(v, sv_from_cstr(key)) : NULL;
}
static bool is_string(const JsonValue *v) { return v && v->type == JSON_STRING; }
static StrView as_string(const JsonValue *v) { return is_string(v) ? str_view(&v->string) : SV_LIT(""); }
static StrView as_string_or(const JsonValue *v, const char *fallback) {
    return is_string(v) ? str_view(&v->string) : sv_from_cstr(fallback);
}
static double as_double(const JsonValue *v) { return v && v->type == JSON_NUMBER ? v->number : 0.0; }
static bool as_bool(const JsonValue *v) { return v && v->type == JSON_BOOL && v->boolean; }
// as_int(fallback): the number cast to int (saturated where the C++'s cast was UB).
static int as_int_or(const JsonValue *v, int fallback) {
    if (!v || v->type != JSON_NUMBER) return fallback;
    const double d = v->number;
    if (d != d) return 0;
    if (d >= 2147483647.0) return INT_MAX;
    if (d <= -2147483648.0) return INT_MIN;
    return (int)d;
}
static size_t array_len(const JsonValue *v) { return v && v->type == JSON_ARRAY ? v->len : 0; }
static const JsonValue *at(const JsonValue *v, size_t i) { return &v->items[i]; }

// InnerTube's text objects: {"simpleText": "..."} or {"runs": [{"text": ...}, ...]}.
static void text_of(const JsonValue *t, Str *out) {
    str_clear(out);
    const JsonValue *simple = get(t, "simpleText");
    if (is_string(simple)) {
        str_set(out, str_view(&simple->string));
        return;
    }
    const JsonValue *runs = get(t, "runs");
    for (size_t i = 0; i < array_len(runs); i++) str_append(out, as_string(get(at(runs, i), "text")));
}

// "3:45" / "1:02:03" -> seconds; 0 when it isn't one.
static double clock_seconds(StrView s) {
    double total = 0.0, part = 0.0;
    bool any = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c >= '0' && c <= '9') {
            part = part * 10.0 + (c - '0');
            any = true;
        } else if (c == ':') {
            total = (total + part) * 60.0;
            part = 0.0;
        } else {
            return 0.0;
        }
    }
    return any ? total + part : 0.0;
}

// The digits of "14,141,464 views" as a number; 0 when there are none.
static double digits_value(StrView s) {
    double v = 0.0;
    bool any = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c >= '0' && c <= '9') {
            v = v * 10.0 + (c - '0');
            any = true;
        } else if (c != ',' && c != '.' && c != ' ') {
            if (any) break;
        }
    }
    return v;
}

// mimeType 'video/mp4; codecs="avc1.42001E, mp4a.40.2"' -> its codecs value.
static StrView codecs(StrView mime) {
    const size_t found = sv_find(mime, SV_LIT("codecs=\""), 0);
    if (found == SV_NPOS) return SV_LIT("");
    const size_t from = found + 8;
    const size_t to = sv_find_char(mime, '"', from);
    return to == SV_NPOS ? sv_tail(mime, from) : sv_make(mime.ptr + from, to - from);
}

typedef struct Refs {
    const JsonValue **items;
    size_t len, cap;
} Refs;

// Every renderer object under `j` named `key`, depth first.
static void collect(const JsonValue *j, const char *key, Refs *out) {
    if (!j) return;
    if (j->type == JSON_OBJECT) {
        for (size_t i = 0; i < j->nmembers; i++) {
            const JsonMember *m = &j->members[i];
            if (sv_eq_cstr(str_view(&m->key), key) && m->value.type == JSON_OBJECT) array_push(out, &m->value);
            else collect(&m->value, key, out);
        }
    } else if (j->type == JSON_ARRAY) {
        for (size_t i = 0; i < j->len; i++) collect(&j->items[i], key, out);
    }
}

static bool parse_trimmed(StrView json, JsonValue *out) {
    json_init(out);
    return json_parse(trim(json), out);
}

// --- Clients and requests -------------------------------------------------------------------

static const YtClient kPlayerClients[] = {
    {"ANDROID", "20.10.38", "com.google.android.youtube/20.10.38 (Linux; U; Android 11) gzip", true},
    {"ANDROID_VR", "1.62.27",
     "com.google.android.apps.youtube.vr.oculus/1.62.27 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip",
     false},
};

static const YtClient kSearchClient = {"WEB", "2.20250101.00.00",
                                       "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like "
                                       "Gecko) Chrome/131.0.0.0 Safari/537.36",
                                       false};

const YtClient *yt_player_clients(size_t *count) {
    *count = sizeof kPlayerClients / sizeof kPlayerClients[0];
    return kPlayerClients;
}

const YtClient *yt_search_client(void) { return &kSearchClient; }

void yt_video_id(StrView url_or_id, Str *out) {
    str_clear(out);
    const StrView s = trim(url_or_id);
    if (is_video_id(s)) {
        str_set(out, s);
        return;
    }
    static const char *const kMarkers[] = {"?v=", "&v=", "youtu.be/", "/shorts/", "/embed/", "/live/", "/v/"};
    for (size_t i = 0; i < sizeof kMarkers / sizeof kMarkers[0]; i++) {
        const size_t found = sv_find(s, sv_from_cstr(kMarkers[i]), 0);
        if (found == SV_NPOS) continue;
        const size_t from = found + strlen(kMarkers[i]);
        StrView id = sv_tail(s, from);
        if (id.len > 11) id.len = 11;
        if (is_video_id(id)) {
            str_set(out, id);
            return;
        }
    }
}

void yt_canonical_video_url(StrView url_or_id, Str *out) {
    const StrView s = trim(url_or_id);
    if (is_video_id(s)) {
        str_set(out, SV_LIT("https://www.youtube.com/watch?v="));
        str_append(out, s);
    } else {
        str_set(out, s);
    }
}

static JsonValue *set(JsonValue *obj, const char *key) { return json_object_set(obj, sv_from_cstr(key)); }

static JsonValue *client_context(JsonValue *body, const YtClient *client) {
    json_set_object(body);
    JsonValue *context = set(body, "context");
    json_set_object(context);
    JsonValue *c = set(context, "client");
    json_set_object(c);
    json_set_string(set(c, "clientName"), sv_from_cstr(client->name));
    json_set_string(set(c, "clientVersion"), sv_from_cstr(client->version));
    json_set_string(set(c, "hl"), SV_LIT("en"));
    json_set_string(set(c, "gl"), SV_LIT("US"));
    return c;
}

static void dump_free(JsonValue *body, Str *out) {
    str_clear(out);
    json_dump(out, body);
    json_free(body);
}

void yt_player_request_body(const YtClient *client, StrView video_id, Str *out) {
    JsonValue body;
    json_init(&body);
    JsonValue *c = client_context(&body, client);
    if (strcmp(client->name, "ANDROID_VR") == 0) {
        json_set_string(set(c, "deviceMake"), SV_LIT("Oculus"));
        json_set_string(set(c, "deviceModel"), SV_LIT("Quest 3"));
        json_set_number(set(c, "androidSdkVersion"), 32);
        json_set_string(set(c, "osName"), SV_LIT("Android"));
        json_set_string(set(c, "osVersion"), SV_LIT("12L"));
    } else if (strcmp(client->name, "ANDROID") == 0) {
        json_set_number(set(c, "androidSdkVersion"), 30);
        json_set_string(set(c, "osName"), SV_LIT("Android"));
        json_set_string(set(c, "osVersion"), SV_LIT("11"));
    }
    json_set_string(set(&body, "videoId"), video_id);
    json_set_bool(set(&body, "contentCheckOk"), true);
    json_set_bool(set(&body, "racyCheckOk"), true);
    dump_free(&body, out);
}

void yt_search_request_body(StrView query, Str *out) {
    JsonValue body;
    json_init(&body);
    client_context(&body, &kSearchClient);
    json_set_string(set(&body, "query"), query);
    json_set_string(set(&body, "params"), SV_LIT("EgIQAQ%3D%3D"));  // the "Videos" filter: no channels or playlists
    dump_free(&body, out);
}

void yt_next_request_body(StrView video_id, Str *out) {
    JsonValue body;
    json_init(&body);
    client_context(&body, &kSearchClient);
    json_set_string(set(&body, "videoId"), video_id);
    json_set_bool(set(&body, "contentCheckOk"), true);
    json_set_bool(set(&body, "racyCheckOk"), true);
    dump_free(&body, out);
}

// --- Responses -------------------------------------------------------------------------------

void yt_stream_info_init(YtStreamInfo *s) {
    memset(s, 0, sizeof *s);
    s->fps = 30.0;
}

void yt_stream_info_free(YtStreamInfo *s) {
    str_free(&s->id);
    str_free(&s->title);
    str_free(&s->channel);
    str_free(&s->video_url);
    str_free(&s->video_user_agent);
    str_free(&s->audio_url);
    str_free(&s->audio_user_agent);
    str_free(&s->video_codec);
    yt_stream_info_init(s);
}

static void result_free(YtSearchResult *r) {
    str_free(&r->id);
    str_free(&r->url);
    str_free(&r->title);
    str_free(&r->channel);
}

void yt_results_free(YtResults *r) {
    for (size_t i = 0; i < r->len; i++) result_free(&r->items[i]);
    array_free(r);
}

void yt_results_limit(YtResults *r, size_t count) {
    while (r->len > count) result_free(&r->items[--r->len]);
}

static bool was_played(const StrList *played, StrView id) {
    for (size_t i = 0; i < played->len; ++i)
        if (sv_eq(str_view(&played->items[i]), id)) return true;
    return false;
}

void yt_results_prefer_unplayed(YtResults *r, const StrList *played) {
    // Keep the original list when every candidate has already played.
    size_t first = 0;
    while (first < r->len && was_played(played, str_view(&r->items[first].id))) ++first;
    if (first == r->len) return;
    size_t write = 0;
    for (size_t i = 0; i < r->len; ++i) {
        if (was_played(played, str_view(&r->items[i].id))) result_free(&r->items[i]);
        else r->items[write++] = r->items[i];
    }
    r->len = write;
}

void yt_remember_played(StrList *played, StrView id, size_t limit) {
    for (size_t i = 0; i < played->len; ++i) {
        if (!sv_eq(str_view(&played->items[i]), id)) continue;
        str_free(&played->items[i]);
        array_remove(played, i);
        break;
    }
    strlist_push(played, id);
    if (played->len > limit) {
        str_free(&played->items[0]);
        array_remove(played, 0);
    }
}

void yt_up_next_free(YtUpNext *u) {
    str_free(&u->autoplay_id);
    yt_results_free(&u->videos);
}

static bool player_fail(Str *error, StrView msg) {
    if (error) str_set(error, msg);
    return false;
}

bool yt_parse_player_response(StrView json, const YtClient *client, int max_height, YtStreamInfo *out, Str *error) {
    if (out == NULL) return player_fail(error, SV_LIT("no output"));
    JsonValue j;
    if (!parse_trimmed(json, &j) || j.type != JSON_OBJECT) {
        json_free(&j);
        return player_fail(error, SV_LIT("YouTube sent no usable answer"));
    }
    bool ok = false;
    YtStreamInfo info;
    yt_stream_info_init(&info);
    Str reason = STR_INIT;
    const JsonValue *status = get(&j, "playabilityStatus");
    if (!sv_eq_cstr(as_string(get(status, "status")), "OK")) {
        str_set(&reason, as_string(get(status, "reason")));
        const JsonValue *messages = get(status, "messages");
        // (The C++ also indexed an object here -- out of bounds; only an array has a first message.)
        if (reason.len == 0 && array_len(messages) > 0) str_set(&reason, as_string(at(messages, 0)));
        if (reason.len == 0) {
            str_set(&reason, SV_LIT("this video can't be played ("));
            str_append(&reason, as_string_or(get(status, "status"), "no status"));
            str_push(&reason, ')');
        }
        player_fail(error, str_view(&reason));
        goto done;
    }
    {
        const JsonValue *details = get(&j, "videoDetails");
        str_set(&info.id, as_string(get(details, "videoId")));
        str_set(&info.title, as_string(get(details, "title")));
        str_set(&info.channel, as_string(get(details, "author")));
        Str length = str_from(as_string_or(get(details, "lengthSeconds"), "0"));
        info.duration_sec = atof(str_cstr(&length));
        str_free(&length);
        if (as_bool(get(details, "isLive"))) {
            player_fail(error, SV_LIT("live streams aren't supported yet"));
            goto done;
        }
    }
    const JsonValue *streaming = get(&j, "streamingData");
    // The muxed 360p mp4: one download carries both tracks.
    const JsonValue *formats = get(streaming, "formats");
    for (size_t i = 0; i < array_len(formats); i++) {
        const JsonValue *f = at(formats, i);
        if (as_int_or(get(f, "itag"), 0) != 18 || !is_string(get(f, "url"))) continue;
        str_set(&info.video_url, as_string(get(f, "url")));
        str_set(&info.audio_url, str_view(&info.video_url));
        str_set(&info.video_user_agent, sv_from_cstr(client->user_agent));
        str_set(&info.audio_user_agent, sv_from_cstr(client->user_agent));
        str_set(&info.video_codec, codecs(as_string(get(f, "mimeType"))));
        info.width = as_int_or(get(f, "width"), 640);
        info.height = as_int_or(get(f, "height"), 360);
        if (as_double(get(f, "fps")) > 0.0) info.fps = as_double(get(f, "fps"));
        info.has_video = info.has_audio = info.muxed = true;
        ok = true;
        goto done;
    }
    if (client->muxed_only) {
        str_set(&reason, SV_LIT("no muxed 360p format for "));
        str_append_cstr(&reason, client->name);
        player_fail(error, str_view(&reason));
        goto done;
    }
    {
        // Otherwise a video-only H.264 mp4 and an AAC-LC audio mp4.
        const JsonValue *video = NULL, *audio = NULL;
        const int cap = max_height > 0 ? max_height : 480;
        const JsonValue *adaptive = get(streaming, "adaptiveFormats");
        for (size_t i = 0; i < array_len(adaptive); i++) {
            const JsonValue *f = at(adaptive, i);
            if (!is_string(get(f, "url"))) continue;  // a ciphered URL: not for these clients
            const StrView mime = as_string(get(f, "mimeType"));
            const StrView c = codecs(mime);
            if (sv_starts_with(mime, SV_LIT("video/mp4")) && sv_starts_with(c, SV_LIT("avc1"))) {
                const int h = as_int_or(get(f, "height"), 0);
                if (h <= 0 || h > cap) continue;
                if (!video || h > as_int_or(get(video, "height"), 0)) video = f;
            } else if (sv_starts_with(mime, SV_LIT("audio/mp4")) && sv_eq_cstr(c, "mp4a.40.2")) {
                if (!audio || as_int_or(get(f, "itag"), 0) == 140) audio = f;
            }
        }
        if (!video && !audio) {
            player_fail(error, SV_LIT("no format this player can decode (it plays H.264 + AAC)"));
            goto done;
        }
        if (video) {
            str_set(&info.video_url, as_string(get(video, "url")));
            str_set(&info.video_user_agent, sv_from_cstr(client->user_agent));
            str_set(&info.video_codec, codecs(as_string(get(video, "mimeType"))));
            info.width = as_int_or(get(video, "width"), 0);
            info.height = as_int_or(get(video, "height"), 0);
            if (as_double(get(video, "fps")) > 0.0) info.fps = as_double(get(video, "fps"));
            info.has_video = true;
        }
        if (audio) {
            str_set(&info.audio_url, as_string(get(audio, "url")));
            str_set(&info.audio_user_agent, sv_from_cstr(client->user_agent));
            info.has_audio = true;
        }
        if (info.fps <= 0.0 || info.fps > 120.0) info.fps = 30.0;
        ok = true;
    }
done:
    if (ok) {
        yt_stream_info_free(out);
        *out = info;
    } else {
        yt_stream_info_free(&info);
    }
    str_free(&reason);
    json_free(&j);
    return ok;
}

static void set_watch_url(YtSearchResult *r) {
    str_set(&r->url, SV_LIT("https://www.youtube.com/watch?v="));
    str_append(&r->url, str_view(&r->id));
}

void yt_parse_search_response(StrView json, YtResults *out) {
    JsonValue j;
    if (!parse_trimmed(json, &j)) {
        json_free(&j);
        return;
    }
    Refs rows = {NULL, 0, 0};
    collect(&j, "videoRenderer", &rows);
    Str views = STR_INIT, length = STR_INIT;
    for (size_t i = 0; i < rows.len; i++) {
        const JsonValue *row = rows.items[i];
        YtSearchResult r;
        memset(&r, 0, sizeof r);
        str_set(&r.id, as_string(get(row, "videoId")));
        if (!is_video_id(str_view(&r.id))) {
            result_free(&r);
            continue;
        }
        set_watch_url(&r);
        text_of(get(row, "title"), &r.title);
        if (r.title.len == 0) str_set(&r.title, str_view(&r.id));
        text_of(get(row, "ownerText"), &r.channel);
        if (r.channel.len == 0) text_of(get(row, "longBylineText"), &r.channel);
        text_of(get(row, "lengthText"), &length);
        r.duration_sec = clock_seconds(str_view(&length));
        text_of(get(row, "viewCountText"), &views);
        r.view_count = digits_value(str_view(&views));
        const JsonValue *lt = get(row, "lengthText");
        r.is_live = !(lt && lt->type == JSON_OBJECT) && sv_find(str_view(&views), SV_LIT("watching"), 0) != SV_NPOS;
        array_push(out, r);
    }
    str_free(&views);
    str_free(&length);
    array_free(&rows);
    json_free(&j);
}

// Adds `r` (taking it) unless its id is invalid or already listed.
static void add_video(YtUpNext *out, YtSearchResult *r) {
    bool keep = is_video_id(str_view(&r->id));
    for (size_t i = 0; keep && i < out->videos.len; i++)
        if (sv_eq(str_view(&out->videos.items[i].id), str_view(&r->id))) keep = false;
    if (!keep) {
        result_free(r);
        return;
    }
    set_watch_url(r);
    if (r->title.len == 0) str_set(&r->title, str_view(&r->id));
    array_push(&out->videos, *r);
}

void yt_parse_next_response(StrView json, YtUpNext *out) {
    JsonValue j;
    if (!parse_trimmed(json, &j)) {
        json_free(&j);
        return;
    }
    // The autoplay set: contents...autoplay.autoplay.sets[0].autoplayVideo
    // .watchEndpoint.videoId (two- or single-column, so found by name).
    Refs refs = {NULL, 0, 0};
    collect(&j, "autoplayVideo", &refs);
    for (size_t i = 0; i < refs.len; i++) {
        const StrView id = as_string(get(get(refs.items[i], "watchEndpoint"), "videoId"));
        if (is_video_id(id)) {
            str_set(&out->autoplay_id, id);
            break;
        }
    }
    Str views = STR_INIT, length = STR_INIT, count = STR_INIT;
    // End-screen rows and the older related column share the classic
    // renderer fields.
    static const char *const kKeys[] = {"endScreenVideoRenderer", "compactVideoRenderer"};
    for (size_t k = 0; k < 2; k++) {
        refs.len = 0;
        collect(&j, kKeys[k], &refs);
        for (size_t i = 0; i < refs.len; i++) {
            const JsonValue *row = refs.items[i];
            YtSearchResult r;
            memset(&r, 0, sizeof r);
            str_set(&r.id, as_string(get(row, "videoId")));
            text_of(get(row, "title"), &r.title);
            text_of(get(row, "shortBylineText"), &r.channel);
            if (r.channel.len == 0) text_of(get(row, "longBylineText"), &r.channel);
            r.duration_sec = as_double(get(row, "lengthInSeconds"));
            if (r.duration_sec <= 0.0) {
                text_of(get(row, "lengthText"), &length);
                r.duration_sec = clock_seconds(str_view(&length));
            }
            text_of(get(row, "shortViewCountText"), &views);
            text_of(get(row, "viewCountText"), &count);
            r.view_count = digits_value(str_view(&count));
            r.is_live = r.duration_sec <= 0.0 && sv_find(str_view(&views), SV_LIT("watching"), 0) != SV_NPOS;
            add_video(out, &r);
        }
    }
    // The current related column: lockupViewModel {contentId, contentType,
    // metadata.lockupMetadataViewModel.title.content, ...metadataRows[0]
    // .metadataParts[0].text.content (the channel)}, its duration in the
    // thumbnail's bottom-overlay badge text.
    refs.len = 0;
    collect(&j, "lockupViewModel", &refs);
    Refs badges = {NULL, 0, 0};
    for (size_t i = 0; i < refs.len; i++) {
        const JsonValue *l = refs.items[i];
        if (!sv_eq_cstr(as_string(get(l, "contentType")), "LOCKUP_CONTENT_TYPE_VIDEO")) continue;
        YtSearchResult r;
        memset(&r, 0, sizeof r);
        str_set(&r.id, as_string(get(l, "contentId")));
        const JsonValue *md = get(get(l, "metadata"), "lockupMetadataViewModel");
        str_set(&r.title, as_string(get(get(md, "title"), "content")));
        const JsonValue *rows = get(get(get(md, "metadata"), "contentMetadataViewModel"), "metadataRows");
        if (array_len(rows) > 0) {
            const JsonValue *parts = get(at(rows, 0), "metadataParts");
            if (array_len(parts) > 0) str_set(&r.channel, as_string(get(get(at(parts, 0), "text"), "content")));
        }
        badges.len = 0;
        collect(get(l, "contentImage"), "thumbnailBadgeViewModel", &badges);
        for (size_t b = 0; b < badges.len; b++) {
            const StrView text = as_string(get(badges.items[b], "text"));
            if (sv_eq_cstr(text, "LIVE")) r.is_live = true;
            if (r.duration_sec <= 0.0) r.duration_sec = clock_seconds(text);
        }
        add_video(out, &r);
    }
    // YouTube's own pick heads the list, even when it sits in no column.
    if (out->autoplay_id.len) {
        size_t found = out->videos.len;
        for (size_t i = 0; i < out->videos.len; i++)
            if (sv_eq(str_view(&out->videos.items[i].id), str_view(&out->autoplay_id))) found = i;
        if (found == out->videos.len) {
            YtSearchResult r;
            memset(&r, 0, sizeof r);
            str_set(&r.id, str_view(&out->autoplay_id));
            add_video(out, &r);
        }
        if (found < out->videos.len) {
            const YtSearchResult pick = out->videos.items[found];
            memmove(out->videos.items + 1, out->videos.items, found * sizeof *out->videos.items);
            out->videos.items[0] = pick;
        }
    }
    str_free(&views);
    str_free(&length);
    str_free(&count);
    array_free(&refs);
    array_free(&badges);
    json_free(&j);
}

// --- Commands and formatting -------------------------------------------------------------------

void yt_innertube_argv(const char *endpoint, const YtClient *client, StrView body, StrList *out) {
    static const char *const kHead[] = {"curl", "-s", "--max-time", "20", "-X", "POST", "-H", "Content-Type: application/json", "-A"};
    for (size_t i = 0; i < sizeof kHead / sizeof kHead[0]; i++) strlist_push_cstr(out, kHead[i]);
    strlist_push_cstr(out, client->user_agent);
    strlist_push_cstr(out, "--data-binary");
    strlist_push(out, body);
    strlist_push_cstr(out, endpoint);
}

void yt_fetch_argv(StrView url, StrList *out) {
    strlist_push_cstr(out, "curl");
    strlist_push_cstr(out, "-sL");
    strlist_push_cstr(out, "--max-time");
    strlist_push_cstr(out, "15");
    strlist_push(out, url);
}

void yt_format_duration(double seconds, Str *out) {
    str_clear(out);
    if (!(seconds > 0.0)) {
        str_set(out, SV_LIT("--:--"));
        return;
    }
    const long long total = llround(seconds);
    const long long h = total / 3600, m = (total % 3600) / 60, s = total % 60;
    if (h > 0) str_appendf(out, "%lld:%02lld:%02lld", h, m, s);
    else str_appendf(out, "%lld:%02lld", m, s);
}

void yt_format_view_count(double views, Str *out) {
    str_clear(out);
    if (!(views > 0.0)) return;
    if (views >= 1e9) str_appendf(out, "%.1fB views", views / 1e9);
    else if (views >= 1e6) str_appendf(out, "%.1fM views", views / 1e6);
    else if (views >= 1e3) str_appendf(out, "%.0fK views", views / 1e3);
    else str_appendf(out, "%.0f views", views);
}

void yt_thumbnail_url(StrView id, Str *out) {
    str_set(out, SV_LIT("https://i.ytimg.com/vi/"));
    str_append(out, id);
    str_append(out, SV_LIT("/mqdefault.jpg"));
}
