#ifndef MEP_YOUTUBE_PLAYER_H
#define MEP_YOUTUBE_PLAYER_H

// Editor-free helpers for the in-pane YouTube player (Mode::Youtube,
// YoutubeSession, DrawYoutubePane in the UI).
//
// The player needs no media tool of its own: YouTube's InnerTube API (the
// JSON endpoints its own apps call) resolves a video to direct stream URLs
// and runs searches, `curl` carries the HTTPS (the same way http_client.h
// fetches every https:// page), and mp4_player.h demuxes and decodes the
// streams in-process (mp4_demux.h, h264_decoder.h, aac_decoder.h). This
// header holds the pure pieces of that: request bodies, response parsing,
// format choice and the curl command lines -- unit-tested in
// src/youtube_player_test.c without an Editor, a display or a network.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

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

#endif  // MEP_YOUTUBE_PLAYER_H
