#ifndef MEP_YOUTUBE_PLAYER_H
#define MEP_YOUTUBE_PLAYER_H

// Editor-free helpers for the in-pane YouTube player (Mode::Youtube,
// YoutubeSession in editor.h, DrawYoutubePane in main.cpp).
//
// The player needs no media tool of its own: YouTube's InnerTube API (the
// JSON endpoints its own apps call) resolves a video to direct stream URLs
// and runs searches, `curl` carries the HTTPS (the same way http_client.h
// fetches every https:// page), and mp4_player.h demuxes and decodes the
// streams in-process (mp4_demux.h, h264_decoder.h, aac_decoder.h). This
// header holds the pure pieces of that: request bodies, response parsing,
// format choice and the curl command lines -- unit-tested in
// src/youtube_player_test.cpp without an Editor, a display or a network.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// One video row of a search.
typedef struct YtSearchResult {
    Str id;
    Str url;
    Str title;
    Str channel;
    double duration_sec;  // 0 when unknown (live streams, playlists)
    double view_count;    // 0 when unknown
    bool is_live;
} YtSearchResult;

typedef struct YtResults {
    YtSearchResult *items;
    size_t len, cap;
} YtResults;

void yt_results_free(YtResults *r);
void yt_results_limit(YtResults *r, size_t count);
void yt_results_prefer_unplayed(YtResults *r, const StrList *played);
void yt_remember_played(StrList *played, StrView id, size_t limit);

// Everything the decoder needs for one video. `video_user_agent` /
// `audio_user_agent` are what the stream URLs must be fetched with:
// googlevideo URLs are bound to the client that asked for them.
typedef struct YtStreamInfo {
    Str id;
    Str title;
    Str channel;
    double duration_sec;
    double fps;
    int width, height;
    Str video_url, video_user_agent;
    Str audio_url, audio_user_agent;
    Str video_codec;  // the format's codecs= value, e.g. "avc1.42001E"
    bool has_video;
    bool has_audio;
    // True when one muxed URL carries both tracks (itag 18): the player
    // then reads both from the one download.
    bool muxed;
} YtStreamInfo;

void yt_stream_info_init(YtStreamInfo *s);
void yt_stream_info_free(YtStreamInfo *s);

// An InnerTube client identity: which app the request claims to be. The
// stream URLs a client is handed only work when fetched with its
// `user_agent`.
typedef struct YtClient {
    const char *name;     // context.client.clientName, e.g. "ANDROID_VR"
    const char *version;  // context.client.clientVersion
    const char *user_agent;
    // Only its muxed itag 18 downloads in full: its adaptive URLs want a PO
    // token, without which googlevideo refuses everything past the first
    // few hundred KB.
    bool muxed_only;
} YtClient;

// The clients a resolve tries, in order. None needs a signature or a PO
// token for what it is used for: ANDROID for the muxed itag 18 (the one
// YouTube's bot check passes most often), then ANDROID_VR (itag 18 or the
// adaptive pair, when its bot check passes). IOS is not among them: its
// URLs all want a PO token now, and it no longer lists HLS for ordinary
// videos.
const YtClient *yt_player_clients(size_t *count);
// The client searches go through (WEB: its results carry durations and
// view counts).
const YtClient *yt_search_client(void);

#define YT_PLAYER_ENDPOINT "https://www.youtube.com/youtubei/v1/player?prettyPrint=false"
#define YT_SEARCH_ENDPOINT "https://www.youtube.com/youtubei/v1/search?prettyPrint=false"
// The watch page's "up next" data: what YouTube itself would autoplay
// after a video, plus the rest of its end-screen / related column.
#define YT_NEXT_ENDPOINT "https://www.youtube.com/youtubei/v1/next?prettyPrint=false"

// What a next response says follows one video: `autoplay_id` is the one
// YouTube's own autoplay would start (empty when it offered none), and
// `videos` the up-next column in order -- the autoplay pick first, then
// the end-screen / related videos, each id once.
typedef struct YtUpNext {
    Str autoplay_id;
    YtResults videos;
} YtUpNext;

void yt_up_next_free(YtUpNext *u);

// The video id in a watch URL (watch?v=, youtu.be/, /shorts/, /embed/,
// /live/), or `url_or_id` itself when it already is one; "" when there is
// none.
void yt_video_id(StrView url_or_id, Str *out);
// A watch URL for a bare 11-char video id; anything else untouched.
void yt_canonical_video_url(StrView url_or_id, Str *out);
// Request bodies (JSON) for the player and search endpoints.
void yt_player_request_body(const YtClient *client, StrView video_id, Str *out);
void yt_search_request_body(StrView query, Str *out);
// Request body for the next endpoint (as yt_search_client(): WEB, whose
// response carries durations and view counts), asking what follows
// `video_id`.
void yt_next_request_body(StrView video_id, Str *out);
// Reads a player response into `out`, choosing what to play: the muxed
// itag 18 when it is listed, else (unless `client->muxed_only`) the best
// H.264 video no taller than `max_height` plus the AAC audio (itag 140, or
// any mp4a). `client` is the one that asked (its user agent goes with the
// URLs). False with
// `error` set when the video is unplayable (the response's own reason, e.g.
// "Sign in to confirm you're not a bot") or offers nothing this player
// decodes.
bool yt_parse_player_response(StrView json, const YtClient *client, int max_height, YtStreamInfo *out, Str *error);
// The video rows of a search response, in order (channels, playlists and
// shelves are skipped).
void yt_parse_search_response(StrView json, YtResults *out);
// The up-next data of a next response (see YtUpNext). Reads the autoplay
// set, the end-screen rows (endScreenVideoRenderer) and the related
// column in either of its shapes (compactVideoRenderer, lockupViewModel);
// an autoplay pick that appears in none of them still heads `videos`,
// with its id for a title. Empty on anything unparsable.
void yt_parse_next_response(StrView json, YtUpNext *out);
// curl command lines: a POST of `body` to an InnerTube endpoint as
// `client`, and a plain GET (thumbnails).
void yt_innertube_argv(const char *endpoint, const YtClient *client, StrView body, StrList *out);
void yt_fetch_argv(StrView url, StrList *out);
// "m:ss" / "h:mm:ss" for the transport readout and result rows.
void yt_format_duration(double seconds, Str *out);
// "1.2M views" style.
void yt_format_view_count(double views, Str *out);
// Thumbnail URL for a video id (YouTube's stable mqdefault JPEG).
void yt_thumbnail_url(StrView id, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace yt {

struct SearchResult {
    std::string id;
    std::string url;
    std::string title;
    std::string channel;
    double duration_sec = 0.0;
    double view_count = 0.0;
    bool is_live = false;
};

struct StreamInfo {
    std::string id;
    std::string title;
    std::string channel;
    double duration_sec = 0.0;
    double fps = 30.0;
    int width = 0, height = 0;
    std::string video_url, video_user_agent;
    std::string audio_url, audio_user_agent;
    std::string video_codec;
    bool has_video = false;
    bool has_audio = false;
    bool muxed = false;
};

struct Client {
    std::string name;
    std::string version;
    std::string user_agent;
    bool muxed_only = false;
};

struct UpNext {
    std::string autoplay_id;
    std::vector<SearchResult> videos;
};

constexpr const char *kPlayerEndpoint = YT_PLAYER_ENDPOINT;
constexpr const char *kSearchEndpoint = YT_SEARCH_ENDPOINT;
constexpr const char *kNextEndpoint = YT_NEXT_ENDPOINT;

namespace shim_detail {
inline Client FromC(const YtClient &c) { return Client{c.name, c.version, c.user_agent, c.muxed_only}; }
// A C view of a C++ client (its strings must outlive the view).
inline YtClient ToC(const Client &c) { return YtClient{c.name.c_str(), c.version.c_str(), c.user_agent.c_str(), c.muxed_only}; }
inline std::vector<SearchResult> Take(YtResults &r) {
    std::vector<SearchResult> out;
    for (size_t i = 0; i < r.len; i++) {
        const YtSearchResult &x = r.items[i];
        out.push_back({mepc::to_std(x.id), mepc::to_std(x.url), mepc::to_std(x.title), mepc::to_std(x.channel),
                       x.duration_sec, x.view_count, x.is_live});
    }
    yt_results_free(&r);
    return out;
}
inline std::string Call(void (*fn)(StrView, Str *), const std::string &in) {
    Str s = STR_INIT;
    fn(mepc::sv(in), &s);
    return mepc::take_std(s);
}
}  // namespace shim_detail

inline const std::vector<Client> &PlayerClients() {
    static const std::vector<Client> clients = [] {
        size_t n = 0;
        const YtClient *c = yt_player_clients(&n);
        std::vector<Client> v;
        for (size_t i = 0; i < n; i++) v.push_back(shim_detail::FromC(c[i]));
        return v;
    }();
    return clients;
}
inline const Client &SearchClient() {
    static const Client client = shim_detail::FromC(*yt_search_client());
    return client;
}
inline std::string VideoId(const std::string &url_or_id) { return shim_detail::Call(yt_video_id, url_or_id); }
inline std::string CanonicalVideoUrl(const std::string &url_or_id) {
    return shim_detail::Call(yt_canonical_video_url, url_or_id);
}
inline std::string PlayerRequestBody(const Client &client, const std::string &video_id) {
    const YtClient c = shim_detail::ToC(client);
    Str s = STR_INIT;
    yt_player_request_body(&c, mepc::sv(video_id), &s);
    return mepc::take_std(s);
}
inline std::string SearchRequestBody(const std::string &query) { return shim_detail::Call(yt_search_request_body, query); }
inline std::string NextRequestBody(const std::string &video_id) { return shim_detail::Call(yt_next_request_body, video_id); }
inline bool ParsePlayerResponse(const std::string &json, const Client &client, int max_height, StreamInfo *out,
                                std::string *error) {
    const YtClient c = shim_detail::ToC(client);
    YtStreamInfo s;
    yt_stream_info_init(&s);
    Str e = STR_INIT;
    const bool ok = yt_parse_player_response(mepc::sv(json), &c, max_height, out ? &s : nullptr, &e);
    if (ok) {
        *out = StreamInfo{mepc::to_std(s.id), mepc::to_std(s.title), mepc::to_std(s.channel), s.duration_sec, s.fps,
                          s.width, s.height, mepc::to_std(s.video_url), mepc::to_std(s.video_user_agent),
                          mepc::to_std(s.audio_url), mepc::to_std(s.audio_user_agent), mepc::to_std(s.video_codec),
                          s.has_video, s.has_audio, s.muxed};
    } else if (error) {
        *error = mepc::to_std(e);
    }
    yt_stream_info_free(&s);
    str_free(&e);
    return ok;
}
inline std::vector<SearchResult> ParseSearchResponse(const std::string &json) {
    YtResults r = {nullptr, 0, 0};
    yt_parse_search_response(mepc::sv(json), &r);
    return shim_detail::Take(r);
}
inline UpNext ParseNextResponse(const std::string &json) {
    YtUpNext u = {STR_INIT, {nullptr, 0, 0}};
    yt_parse_next_response(mepc::sv(json), &u);
    UpNext out;
    out.autoplay_id = mepc::to_std(u.autoplay_id);
    out.videos = shim_detail::Take(u.videos);
    yt_up_next_free(&u);
    return out;
}
inline std::vector<std::string> InnertubeArgv(const char *endpoint, const Client &client, const std::string &body) {
    const YtClient c = shim_detail::ToC(client);
    StrList l = STRLIST_INIT;
    yt_innertube_argv(endpoint, &c, mepc::sv(body), &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}
inline std::vector<std::string> FetchArgv(const std::string &url) {
    StrList l = STRLIST_INIT;
    yt_fetch_argv(mepc::sv(url), &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}
inline std::string FormatDuration(double seconds) {
    Str s = STR_INIT;
    yt_format_duration(seconds, &s);
    return mepc::take_std(s);
}
inline std::string FormatViewCount(double views) {
    Str s = STR_INIT;
    yt_format_view_count(views, &s);
    return mepc::take_std(s);
}
inline std::string ThumbnailUrl(const std::string &id) { return shim_detail::Call(yt_thumbnail_url, id); }

}  // namespace yt
#endif

#endif  // MEP_YOUTUBE_PLAYER_H
