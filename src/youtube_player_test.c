// Coverage for youtube_player.h's pure helpers: InnerTube request bodies,
// player responses (the muxed itag 18, the adaptive H.264 + AAC pair, an
// unplayable video, a live one, ciphered formats), search responses,
// video-id extraction, the curl command lines and the readout formatting.
// The JSON here is trimmed from real responses. No network, no display.
#include "youtube_player.h"

#include "json.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static bool str_is(const Str *s, const char *c) { return sv_eq_cstr(str_view(s), c); }
static bool str_eq(const Str *a, const Str *b) { return sv_eq(str_view(a), str_view(b)); }
static bool str_eq_c(const Str *a, const char *b) { return b ? sv_eq_cstr(str_view(a), b) : a->len == 0; }
static bool str_contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static int index_of(const StrList *argv, const char *needle) {
    for (size_t i = 0; i < argv->len; i++)
        if (str_is(&argv->items[i], needle)) return (int)i;
    return -1;
}

static const YtClient *android(void) {
    size_t n = 0;
    return &yt_player_clients(&n)[0];
}
static const YtClient *vr(void) {
    size_t n = 0;
    return &yt_player_clients(&n)[1];
}

static void test_clients(void) {
    size_t n = 0;
    yt_player_clients(&n);
    CHECK(n >= 2);
    CHECK(strcmp(android()->name, "ANDROID") == 0 && android()->muxed_only && android()->user_agent[0] != '\0');
    CHECK(strcmp(vr()->name, "ANDROID_VR") == 0 && !vr()->muxed_only && vr()->user_agent[0] != '\0');
    CHECK(strcmp(yt_search_client()->name, "WEB") == 0);
}

// yt_video_id(in) == expected.
static bool video_id_is(const char *in, const char *expected) {
    Str s = STR_INIT;
    yt_video_id(sv_from_cstr(in), &s);
    const bool eq = str_is(&s, expected);
    str_free(&s);
    return eq;
}
static bool canonical_is(const char *in, const char *expected) {
    Str s = STR_INIT;
    yt_canonical_video_url(sv_from_cstr(in), &s);
    const bool eq = str_is(&s, expected);
    str_free(&s);
    return eq;
}

static void test_video_id(void) {
    CHECK(video_id_is("dQw4w9WgXcQ", "dQw4w9WgXcQ"));
    CHECK(video_id_is(" dQw4w9WgXcQ ", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=42s", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://www.youtube.com/watch?feature=share&v=dQw4w9WgXcQ", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://youtu.be/dQw4w9WgXcQ?si=abc", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://www.youtube.com/shorts/dQw4w9WgXcQ", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://www.youtube.com/embed/dQw4w9WgXcQ", "dQw4w9WgXcQ"));
    CHECK(video_id_is("https://example.com/", ""));
    CHECK(video_id_is("not an id", ""));
    CHECK(canonical_is("dQw4w9WgXcQ", "https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
    CHECK(canonical_is("https://youtu.be/x", "https://youtu.be/x"));
}

// JSON lookups as the old Json class read them: a missing member is null.
static const JsonValue kJsonNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
static const JsonValue *jget(const JsonValue *v, const char *key) {
    const JsonValue *m = json_object_get(v, sv_from_cstr(key));
    return m ? m : &kJsonNull;
}
static bool jstring_is(const JsonValue *v, const char *expected) {
    return sv_eq_cstr(v->type == JSON_STRING ? str_view(&v->string) : SV_LIT(""), expected);
}
static int jint(const JsonValue *v) { return v->type == JSON_NUMBER ? (int)v->number : 0; }

// Parses `text` (consumed) into *body; false leaves *body untouched.
static bool parse_take(Str *text, JsonValue *body) {
    const bool ok = json_parse(str_view(text), body);
    str_free(text);
    return ok;
}

static void test_request_bodies(void) {
    JsonValue body;
    json_init(&body);
    Str text = STR_INIT;
    yt_player_request_body(vr(), SV_LIT("dQw4w9WgXcQ"), &text);
    CHECK(parse_take(&text, &body));
    CHECK(jstring_is(jget(&body, "videoId"), "dQw4w9WgXcQ"));
    CHECK(jstring_is(jget(jget(jget(&body, "context"), "client"), "clientName"), "ANDROID_VR"));
    CHECK(jint(jget(jget(jget(&body, "context"), "client"), "androidSdkVersion")) == 32);
    CHECK(jstring_is(jget(jget(jget(&body, "context"), "client"), "deviceMake"), "Oculus"));
    yt_player_request_body(android(), SV_LIT("dQw4w9WgXcQ"), &text);
    CHECK(parse_take(&text, &body));
    CHECK(jstring_is(jget(jget(jget(&body, "context"), "client"), "clientName"), "ANDROID"));
    CHECK(jint(jget(jget(jget(&body, "context"), "client"), "androidSdkVersion")) == 30);
    yt_search_request_body(SV_LIT("lofi \"hip\" hop"), &text);
    CHECK(parse_take(&text, &body));
    CHECK(jstring_is(jget(&body, "query"), "lofi \"hip\" hop"));
    CHECK(jstring_is(jget(jget(jget(&body, "context"), "client"), "clientName"), "WEB"));
    json_free(&body);
}

// yt_parse_player_response into *info, replacing it only on success; on
// failure *err gets the reason and *info is left as it was.
static bool parse_player(const char *json, const YtClient *client, int max_height, YtStreamInfo *info, Str *err) {
    YtStreamInfo s;
    yt_stream_info_init(&s);
    Str e = STR_INIT;
    const bool ok = yt_parse_player_response(sv_from_cstr(json), client, max_height, &s, &e);
    if (ok) {
        yt_stream_info_free(info);
        *info = s;
    } else {
        str_set(err, str_view(&e));
        yt_stream_info_free(&s);
    }
    str_free(&e);
    return ok;
}

static const char *kMuxed = "{\"playabilityStatus\":{\"status\":\"OK\"},\n"
                            " \"streamingData\":{\"formats\":[{\"itag\":18,\"url\":\"https://rr1.googlevideo.com/videoplayback?itag=18\",\n"
                            "   \"mimeType\":\"video/mp4; codecs=\\\"avc1.42001E, mp4a.40.2\\\"\",\"width\":640,\"height\":360,\"fps\":25}],\n"
                            "  \"adaptiveFormats\":[{\"itag\":137,\"url\":\"https://x/137\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.640028\\\"\",\"width\":1920,\"height\":1080}]},\n"
                            " \"videoDetails\":{\"videoId\":\"dQw4w9WgXcQ\",\"title\":\"Never Gonna Give You Up\",\"author\":\"Rick Astley\",\"lengthSeconds\":\"213\",\"isLive\":false}}";

static void test_player_muxed(void) {
    YtStreamInfo info;
    yt_stream_info_init(&info);
    Str err = STR_INIT;
    CHECK(parse_player(kMuxed, vr(), 480, &info, &err));
    CHECK(info.muxed && info.has_video && info.has_audio);
    CHECK(str_is(&info.video_url, "https://rr1.googlevideo.com/videoplayback?itag=18") && str_eq(&info.audio_url, &info.video_url));
    CHECK(str_eq_c(&info.video_user_agent, vr()->user_agent));
    CHECK(info.width == 640 && info.height == 360 && info.fps == 25.0);
    CHECK(str_is(&info.video_codec, "avc1.42001E, mp4a.40.2"));
    CHECK(str_is(&info.title, "Never Gonna Give You Up") && str_is(&info.channel, "Rick Astley"));
    CHECK(info.duration_sec == 213.0 && str_is(&info.id, "dQw4w9WgXcQ"));
    // A muxed-only client takes itag 18 just the same.
    CHECK(parse_player(kMuxed, android(), 480, &info, &err) && info.muxed);
    CHECK(str_eq_c(&info.video_user_agent, android()->user_agent));
    yt_stream_info_free(&info);
    str_free(&err);
}

static const char *kAdaptive =
    "{\"playabilityStatus\":{\"status\":\"OK\"},\n"
    " \"streamingData\":{\"adaptiveFormats\":[\n"
    "   {\"itag\":313,\"url\":\"https://x/313\",\"mimeType\":\"video/webm; codecs=\\\"vp09.00.50.08\\\"\",\"width\":3840,\"height\":2160},\n"
    "   {\"itag\":137,\"url\":\"https://x/137\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.640028\\\"\",\"width\":1920,\"height\":1080,\"fps\":25},\n"
    "   {\"itag\":135,\"url\":\"https://x/135\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.4D401E\\\"\",\"width\":854,\"height\":480,\"fps\":25},\n"
    "   {\"itag\":134,\"url\":\"https://x/134\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.4D401E\\\"\",\"width\":640,\"height\":360,\"fps\":25},\n"
    "   {\"itag\":398,\"url\":\"https://x/398\",\"mimeType\":\"video/mp4; codecs=\\\"av01.0.05M.08\\\"\",\"width\":1280,\"height\":720},\n"
    "   {\"itag\":139,\"url\":\"https://x/139\",\"mimeType\":\"audio/mp4; codecs=\\\"mp4a.40.5\\\"\"},\n"
    "   {\"itag\":140,\"url\":\"https://x/140\",\"mimeType\":\"audio/mp4; codecs=\\\"mp4a.40.2\\\"\"},\n"
    "   {\"itag\":251,\"url\":\"https://x/251\",\"mimeType\":\"audio/webm; codecs=\\\"opus\\\"\"}]},\n"
    " \"videoDetails\":{\"videoId\":\"abcdefghijk\",\"title\":\"t\",\"author\":\"a\",\"lengthSeconds\":\"60\"}}";

static void test_player_adaptive(void) {
    YtStreamInfo info;
    yt_stream_info_init(&info);
    Str err = STR_INIT;
    CHECK(parse_player(kAdaptive, vr(), 480, &info, &err));
    CHECK(!info.muxed && info.has_video && info.has_audio);
    CHECK(str_is(&info.video_url, "https://x/135") && info.height == 480);  // the tallest H.264 within the cap
    CHECK(str_is(&info.audio_url, "https://x/140"));                         // AAC-LC, not HE-AAC or Opus
    CHECK(str_eq_c(&info.video_user_agent, vr()->user_agent) && str_eq_c(&info.audio_user_agent, vr()->user_agent));
    CHECK(str_is(&info.video_codec, "avc1.4D401E"));
    CHECK(parse_player(kAdaptive, vr(), 360, &info, &err) && str_is(&info.video_url, "https://x/134"));
    // A muxed-only client's adaptive URLs are PO-token gated: refused, so the resolve moves on.
    CHECK(!parse_player(kAdaptive, android(), 480, &info, &err));
    CHECK(str_contains(&err, "muxed"));
    yt_stream_info_free(&info);
    str_free(&err);
}

static void test_player_refusals(void) {
    YtStreamInfo info;
    yt_stream_info_init(&info);
    Str err = STR_INIT;
    CHECK(!parse_player("{\"playabilityStatus\":{\"status\":\"LOGIN_REQUIRED\",\"reason\":\"Sign in to confirm you're not a bot\"}}",
                        vr(), 480, &info, &err));
    CHECK(str_is(&err, "Sign in to confirm you're not a bot"));
    CHECK(!parse_player("{\"playabilityStatus\":{\"status\":\"ERROR\"}}", vr(), 480, &info, &err));
    CHECK(str_contains(&err, "ERROR"));
    CHECK(!parse_player("not json", vr(), 480, &info, &err) && err.len != 0);
    CHECK(!parse_player("{\"playabilityStatus\":{\"status\":\"OK\"},\"videoDetails\":{\"isLive\":true}}", vr(), 480, &info, &err));
    CHECK(str_contains(&err, "live"));
    // Only ciphered or undecodable formats.
    CHECK(!parse_player("{\"playabilityStatus\":{\"status\":\"OK\"},\"streamingData\":{\"adaptiveFormats\":[\n"
                        "        {\"itag\":137,\"signatureCipher\":\"s=x\",\"mimeType\":\"video/mp4; codecs=\\\"avc1.640028\\\"\",\"height\":1080},\n"
                        "        {\"itag\":251,\"url\":\"https://x\",\"mimeType\":\"audio/webm; codecs=\\\"opus\\\"\"}]}}",
                        vr(), 1080, &info, &err));
    CHECK(str_contains(&err, "decode"));
    yt_stream_info_free(&info);
    str_free(&err);
}

static const char *kSearch =
    "{\"contents\":{\"twoColumnSearchResultsRenderer\":{\"primaryContents\":{\"sectionListRenderer\":{\"contents\":[\n"
    " {\"itemSectionRenderer\":{\"contents\":[\n"
    "  {\"videoRenderer\":{\"videoId\":\"n61ULEU7CO0\",\"title\":{\"runs\":[{\"text\":\"Best of lofi\"},{\"text\":\" 2021\"}]},\n"
    "    \"ownerText\":{\"runs\":[{\"text\":\"Lofi Girl\"}]},\"lengthText\":{\"simpleText\":\"6:10:58\"},\"viewCountText\":{\"simpleText\":\"58,000,859 views\"}}},\n"
    "  {\"channelRenderer\":{\"channelId\":\"UCx\"}},\n"
    "  {\"videoRenderer\":{\"videoId\":\"rFZHOHl-L8A\",\"title\":{\"simpleText\":\"lofi radio\"},\"longBylineText\":{\"runs\":[{\"text\":\"Lofi Girl\"}]},\n"
    "    \"viewCountText\":{\"runs\":[{\"text\":\"31K\"},{\"text\":\" watching\"}]}}},\n"
    "  {\"videoRenderer\":{\"videoId\":\"short\"}}]}}]}}}}}";

static size_t search_count(const char *json) {
    YtResults r = {NULL, 0, 0};
    yt_parse_search_response(sv_from_cstr(json), &r);
    const size_t n = r.len;
    yt_results_free(&r);
    return n;
}

static void test_search(void) {
    YtResults rows = {NULL, 0, 0};
    yt_parse_search_response(sv_from_cstr(kSearch), &rows);
    CHECK(rows.len == 2);  // the channel and the malformed id are skipped
    CHECK(str_is(&rows.items[0].id, "n61ULEU7CO0") && str_is(&rows.items[0].title, "Best of lofi 2021") &&
          str_is(&rows.items[0].channel, "Lofi Girl"));
    CHECK(rows.items[0].duration_sec == 6 * 3600 + 10 * 60 + 58 && rows.items[0].view_count == 58000859.0 &&
          !rows.items[0].is_live);
    CHECK(str_is(&rows.items[0].url, "https://www.youtube.com/watch?v=n61ULEU7CO0"));
    CHECK(str_is(&rows.items[1].channel, "Lofi Girl") && rows.items[1].duration_sec == 0.0 && rows.items[1].is_live);
    CHECK(search_count("") == 0);
    CHECK(search_count("{}") == 0);
    yt_results_free(&rows);
}

// A next response trimmed to the three places the parser reads: the
// autoplay set, one end-screen row and the current related column's
// lockupViewModel (plus a non-video lockup that must be skipped).
static const char *kNext =
    "{\n"
    " \"contents\": {\"twoColumnWatchNextResults\": {\n"
    "  \"autoplay\": {\"autoplay\": {\"sets\": [{\"mode\": \"NORMAL\", \"autoplayVideo\": {\n"
    "    \"watchEndpoint\": {\"videoId\": \"djV11Xbc914\", \"params\": \"EAE\"}}}], \"countDownSecs\": 5}},\n"
    "  \"secondaryResults\": {\"secondaryResults\": {\"results\": [\n"
    "   {\"lockupViewModel\": {\"contentId\": \"kQX7PbXPzpY\", \"contentType\": \"LOCKUP_CONTENT_TYPE_VIDEO\",\n"
    "     \"contentImage\": {\"thumbnailViewModel\": {\"overlays\": [{\"thumbnailBottomOverlayViewModel\": {\"badges\": [\n"
    "       {\"thumbnailBadgeViewModel\": {\"text\": \"7:11\", \"badgeStyle\": \"THUMBNAIL_OVERLAY_BADGE_STYLE_DEFAULT\"}}]}}]}},\n"
    "     \"metadata\": {\"lockupMetadataViewModel\": {\"title\": {\"content\": \"Funny video\"},\n"
    "       \"metadata\": {\"contentMetadataViewModel\": {\"metadataRows\": [\n"
    "         {\"metadataParts\": [{\"text\": {\"content\": \"HiderX\"}}]},\n"
    "         {\"metadataParts\": [{\"text\": {\"content\": \"4.4M\"}}, {\"text\": {\"content\": \"1mo ago\"}}]}]}}}}}},\n"
    "   {\"lockupViewModel\": {\"contentId\": \"PLxyz\", \"contentType\": \"LOCKUP_CONTENT_TYPE_PLAYLIST\",\n"
    "     \"metadata\": {\"lockupMetadataViewModel\": {\"title\": {\"content\": \"A playlist\"}}}}}\n"
    "  ]}}}},\n"
    " \"playerOverlays\": {\"playerOverlayRenderer\": {\"endScreen\": {\"watchNextEndScreenRenderer\": {\"results\": [\n"
    "   {\"endScreenVideoRenderer\": {\"videoId\": \"kQX7PbXPzpY\", \"title\": {\"simpleText\": \"Funny video\"},\n"
    "     \"shortBylineText\": {\"runs\": [{\"text\": \"HiderX\"}]}, \"lengthText\": {\"simpleText\": \"7:11\"}, \"lengthInSeconds\": 431,\n"
    "     \"shortViewCountText\": {\"simpleText\": \"4.4M views\"}}},\n"
    "   {\"endScreenVideoRenderer\": {\"videoId\": \"n61ULEU7CO0\", \"title\": {\"simpleText\": \"Best of lofi 2021\"},\n"
    "     \"shortBylineText\": {\"runs\": [{\"text\": \"Lofi Girl\"}]}, \"lengthText\": {\"simpleText\": \"6:10:58\"}}}\n"
    " ]}}}}\n"
    "}";

// `text` with its first occurrence of `from` (which must occur) replaced by `to`.
static Str replace_first(const char *text, const char *from, const char *to) {
    Str s = str_from_cstr(text);
    const size_t at = sv_find(str_view(&s), sv_from_cstr(from), 0);
    str_erase(&s, at, strlen(from));
    str_insert(&s, at, sv_from_cstr(to));
    return s;
}

static size_t next_video_count(const char *json) {
    YtUpNext u = {STR_INIT, {NULL, 0, 0}};
    yt_parse_next_response(sv_from_cstr(json), &u);
    const size_t n = u.videos.len;
    yt_up_next_free(&u);
    return n;
}

static void test_next(void) {
    YtUpNext next = {STR_INIT, {NULL, 0, 0}};
    yt_parse_next_response(sv_from_cstr(kNext), &next);
    CHECK(str_is(&next.autoplay_id, "djV11Xbc914"));
    // The autoplay pick heads the list even though no column lists it;
    // the two end-screen rows follow, the duplicate lockup and the
    // playlist lockup are dropped.
    const YtSearchResult *v = next.videos.items;
    CHECK(next.videos.len == 3);
    CHECK(str_is(&v[0].id, "djV11Xbc914") && str_is(&v[0].title, "djV11Xbc914"));
    CHECK(str_is(&v[0].url, "https://www.youtube.com/watch?v=djV11Xbc914"));
    CHECK(str_is(&v[1].id, "kQX7PbXPzpY") && str_is(&v[1].title, "Funny video") && str_is(&v[1].channel, "HiderX"));
    CHECK(v[1].duration_sec == 431.0);
    CHECK(str_is(&v[2].id, "n61ULEU7CO0") && str_is(&v[2].channel, "Lofi Girl") && v[2].duration_sec == 6 * 3600 + 10 * 60 + 58);
    yt_up_next_free(&next);
    // The pick already in a column moves to the front rather than doubling.
    Str moved = replace_first(kNext, "\"videoId\": \"djV11Xbc914\"", "\"videoId\": \"n61ULEU7CO0\"");
    YtUpNext again = {STR_INIT, {NULL, 0, 0}};
    yt_parse_next_response(str_view(&moved), &again);
    CHECK(str_is(&again.autoplay_id, "n61ULEU7CO0") && again.videos.len == 2);
    CHECK(str_is(&again.videos.items[0].id, "n61ULEU7CO0") && str_is(&again.videos.items[0].title, "Best of lofi 2021") &&
          str_is(&again.videos.items[1].id, "kQX7PbXPzpY"));
    yt_up_next_free(&again);
    str_free(&moved);
    // No autoplay set: the column order stands.
    Str no_autoplay = replace_first(kNext, "autoplayVideo", "x");
    YtUpNext column = {STR_INIT, {NULL, 0, 0}};
    yt_parse_next_response(str_view(&no_autoplay), &column);
    CHECK(column.autoplay_id.len == 0 && column.videos.len == 2 && str_is(&column.videos.items[0].id, "kQX7PbXPzpY"));
    yt_up_next_free(&column);
    str_free(&no_autoplay);
    CHECK(next_video_count("") == 0 && next_video_count("{}") == 0);
    Str body = STR_INIT;
    yt_next_request_body(SV_LIT("dQw4w9WgXcQ"), &body);
    CHECK(str_contains(&body, "\"videoId\":\"dQw4w9WgXcQ\"") && str_contains(&body, "\"clientName\":\"WEB\""));
    str_free(&body);
}

static void test_argv(void) {
    StrList a = STRLIST_INIT;
    yt_innertube_argv(YT_PLAYER_ENDPOINT, vr(), SV_LIT("{\"x\":1}"), &a);
    CHECK(str_is(&a.items[0], "curl") && str_is(&a.items[a.len - 1], YT_PLAYER_ENDPOINT));
    const int ua = index_of(&a, "-A");
    CHECK(ua >= 0 && str_eq_c(&a.items[(size_t)ua + 1], vr()->user_agent));
    const int data = index_of(&a, "--data-binary");
    CHECK(data >= 0 && str_is(&a.items[(size_t)data + 1], "{\"x\":1}"));
    CHECK(index_of(&a, "Content-Type: application/json") >= 0);
    StrList f = STRLIST_INIT;
    yt_fetch_argv(SV_LIT("https://i.ytimg.com/vi/x/mqdefault.jpg"), &f);
    CHECK(str_is(&f.items[0], "curl") && str_is(&f.items[f.len - 1], "https://i.ytimg.com/vi/x/mqdefault.jpg"));
    strlist_free(&a);
    strlist_free(&f);
}

static bool duration_is(double seconds, const char *expected) {
    Str s = STR_INIT;
    yt_format_duration(seconds, &s);
    const bool eq = str_is(&s, expected);
    str_free(&s);
    return eq;
}
static bool views_is(double views, const char *expected) {
    Str s = STR_INIT;
    yt_format_view_count(views, &s);
    const bool eq = str_is(&s, expected);
    str_free(&s);
    return eq;
}
static bool thumbnail_is(const char *id, const char *expected) {
    Str s = STR_INIT;
    yt_thumbnail_url(sv_from_cstr(id), &s);
    const bool eq = str_is(&s, expected);
    str_free(&s);
    return eq;
}

static void test_formatting(void) {
    CHECK(duration_is(0.0, "--:--"));
    CHECK(duration_is(5.0, "0:05"));
    CHECK(duration_is(635.0, "10:35"));
    CHECK(duration_is(3725.0, "1:02:05"));
    CHECK(views_is(0.0, ""));
    CHECK(views_is(950.0, "950 views"));
    CHECK(views_is(12600.0, "13K views"));
    CHECK(views_is(1234567.0, "1.2M views"));
    CHECK(views_is(2.5e9, "2.5B views"));
    CHECK(thumbnail_is("abc", "https://i.ytimg.com/vi/abc/mqdefault.jpg"));
}

int main(void) {
    test_clients();
    test_video_id();
    test_request_bodies();
    test_player_muxed();
    test_player_adaptive();
    test_player_refusals();
    test_search();
    test_next();
    test_argv();
    test_formatting();
    printf("youtube_player_test: all checks passed\n");
    return 0;
}
