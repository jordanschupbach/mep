#ifndef MEP_MP4_DEMUX_H
#define MEP_MP4_DEMUX_H

// An in-house MP4 (ISO base media file) demuxer for the YouTube player
// (mp4_player.h): it reads a file *as a stream* -- front to back, through
// an Mp4Source that may be an HTTP download -- and hands out its samples
// one at a time in file order, each with its presentation time. Both
// layouts YouTube serves are covered:
//   - progressive (itag 18): one moov with every track's whole sample
//     table (stts/ctts/stsc/stsz/stco/stss), then one interleaved mdat;
//   - fragmented (the adaptive streams): a moov holding only the tracks'
//     setup (and mvex defaults), a sidx indexing the fragments, then
//     moof+mdat pairs whose trun boxes list the samples.
// A moov placed after the mdat is fetched by seeking the source past it
// and back. Seeking (mp4_reader_seek) moves the source to the byte where the
// data for a time starts: the video sync sample at or before it (and the
// audio sample at it) for a progressive file, the sidx fragment holding it
// for a fragmented one. Only what the player needs is parsed: the first
// video (avc1/avc3) and audio (mp4a) sample descriptions, edit lists'
// leading offset, and nothing encrypted.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum Mp4TrackKind { MP4_TRACK_VIDEO, MP4_TRACK_AUDIO, MP4_TRACK_OTHER } Mp4TrackKind;

typedef struct Mp4Sample {
    uint64_t offset;  // absolute file offset
    uint32_t size;
    int64_t dts;  // decode time, track timescale
    int32_t cto;  // composition offset: pts = dts + cto
    uint32_t duration;
    bool sync;
} Mp4Sample;

typedef struct Mp4Track {
    uint32_t id;
    Mp4TrackKind kind;
    char codec[5];  // the sample entry's four-cc: "avc1", "mp4a", ... ("" when none)
    uint32_t timescale;
    uint64_t duration;  // media duration, track timescale
    // Edit list: the media time shown at presentation time 0 (an
    // encoder's priming, typically), and an empty leading edit's delay.
    int64_t media_time;
    double delay_sec;
    int width, height;          // video
    int channels, sample_rate;  // audio
    uint8_t *config;            // avcC payload (video) / AudioSpecificConfig (audio)
    size_t config_len;
    Mp4Sample *samples;  // progressive files: the whole table
    size_t nsamples;
    // Fragmented files: the mvex/trex defaults a trun falls back on.
    uint32_t default_duration, default_size, default_flags;
} Mp4Track;

/** @brief Track time `t` (its timescale) as presentation seconds, after the edit list. */
double mp4_track_seconds(const Mp4Track *t, int64_t time);

// One sidx reference: a fragment's place in the file and in time.
typedef struct Mp4Segment {
    uint64_t offset;
    uint64_t size;
    double start_sec;
    double duration_sec;
} Mp4Segment;

typedef struct Mp4Movie {
    Mp4Track *tracks;
    size_t ntracks;
    bool fragmented;
    Mp4Segment *segments;  // fragmented files with a sidx
    size_t nsegments;
    double duration_sec;
} Mp4Movie;

void mp4_movie_init(Mp4Movie *m);
void mp4_movie_free(Mp4Movie *m);
/** @brief The index of the first H.264 (avc1/avc3) video track, or -1. */
int mp4_movie_video_track(const Mp4Movie *m);
/** @brief The index of the first AAC (mp4a) audio track, or -1. */
int mp4_movie_audio_track(const Mp4Movie *m);

/** @brief Parses a moov payload into `*out` (replaced on success). */
bool mp4_parse_moov(const uint8_t *data, size_t len, Mp4Movie *out, Str *error);
/** @brief Parses a sidx payload (`box_end`: the file offset just past it) into the movie's segments. */
bool mp4_parse_sidx(const uint8_t *data, size_t len, uint64_t box_end, Mp4Movie *movie, Str *error);

// One sample of a fragment: the index of its track in the movie's tracks.
typedef struct Mp4FragmentSample {
    int track;
    Mp4Sample sample;
} Mp4FragmentSample;

typedef struct Mp4FragmentSamples {
    Mp4FragmentSample *items;
    size_t len, cap;
} Mp4FragmentSamples;

/** @brief Appends a moof payload's samples (it started at file offset `moof_offset`) in file order. */
bool mp4_parse_moof(const uint8_t *data, size_t len, uint64_t moof_offset, const Mp4Movie *movie, Mp4FragmentSamples *out,
                    Str *error);

// Where the bytes come from: a file, or an HTTP download that seek_to
// restarts at an offset. An implementation embeds Mp4Source first and
// points `ops` at its functions.
typedef struct Mp4Source Mp4Source;
typedef struct Mp4SourceOps {
    bool (*read)(Mp4Source *s, uint8_t *dst, size_t n);
    bool (*seek_to)(Mp4Source *s, uint64_t offset);
    uint64_t (*offset)(const Mp4Source *s);
    // Optional: NULL reads and discards (seeking past a long gap instead).
    bool (*skip)(Mp4Source *s, uint64_t n);
    // Optional: why the source failed, "" when it didn't.
    void (*last_error)(const Mp4Source *s, Str *out);
    // Optional: releases the source (mp4_source_free).
    void (*destroy)(Mp4Source *s);
} Mp4SourceOps;
struct Mp4Source {
    const Mp4SourceOps *ops;
};

bool mp4_source_skip(Mp4Source *s, uint64_t n);
/** @brief The default skip: reads and discards, seeking instead past 1MB. */
bool mp4_source_skip_by_reading(Mp4Source *s, uint64_t n);
void mp4_source_last_error(const Mp4Source *s, Str *out);
void mp4_source_free(Mp4Source *s);

// A sample with its bytes, as mp4_reader_next hands it out.
typedef struct Mp4Packet {
    int track;  // index into the movie's tracks
    double pts_sec;
    double duration_sec;
    bool sync;
    uint8_t *data;
    size_t len, cap;
} Mp4Packet;

void mp4_packet_init(Mp4Packet *p);
void mp4_packet_free(Mp4Packet *p);

typedef struct Mp4Reader Mp4Reader;

Mp4Reader *mp4_reader_new(void);
void mp4_reader_free(Mp4Reader *r);
/** @brief Reads the setup boxes (moov, sidx) through `src` (borrowed: it must outlive the reader's use). */
bool mp4_reader_open(Mp4Reader *r, Mp4Source *src, Str *error);
const Mp4Movie *mp4_reader_movie(const Mp4Reader *r);
bool mp4_reader_seek(Mp4Reader *r, double sec, Str *error);
/** @brief The next sample in file order. False at the end (with `*error` "") or on a failure. */
bool mp4_reader_next(Mp4Reader *r, Mp4Packet *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace mp4 {

enum class TrackKind { Video, Audio, Other };

struct Sample {
    uint64_t offset = 0;
    uint32_t size = 0;
    int64_t dts = 0;
    int32_t cto = 0;
    uint32_t duration = 0;
    bool sync = false;
};

struct Track {
    uint32_t id = 0;
    TrackKind kind = TrackKind::Other;
    std::string codec;
    uint32_t timescale = 0;
    uint64_t duration = 0;
    int64_t media_time = 0;
    double delay_sec = 0.0;
    int width = 0, height = 0;
    int channels = 0, sample_rate = 0;
    std::vector<uint8_t> config;
    std::vector<Sample> samples;
    uint32_t default_duration = 0, default_size = 0, default_flags = 0;
    double Seconds(int64_t t) const {
        if (timescale == 0) return 0.0;
        return static_cast<double>(t - media_time) / timescale + delay_sec;
    }
};

struct Segment {
    uint64_t offset = 0;
    uint64_t size = 0;
    double start_sec = 0.0;
    double duration_sec = 0.0;
};

struct Movie {
    std::vector<Track> tracks;
    bool fragmented = false;
    std::vector<Segment> segments;
    double duration_sec = 0.0;
    int VideoTrack() const {
        for (size_t i = 0; i < tracks.size(); i++)
            if (tracks[i].kind == TrackKind::Video && (tracks[i].codec == "avc1" || tracks[i].codec == "avc3")) return static_cast<int>(i);
        return -1;
    }
    int AudioTrack() const {
        for (size_t i = 0; i < tracks.size(); i++)
            if (tracks[i].kind == TrackKind::Audio && tracks[i].codec == "mp4a") return static_cast<int>(i);
        return -1;
    }
};

// Where the bytes come from (a C++ subclass bridges to an Mp4Source).
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual bool Read(uint8_t *dst, size_t n) = 0;
    virtual bool SeekTo(uint64_t offset) = 0;
    virtual uint64_t Offset() const = 0;
    virtual bool Skip(uint64_t n) {
        if (n > (1u << 20)) return SeekTo(Offset() + n);
        uint8_t buf[16384];
        while (n > 0) {
            const size_t take = static_cast<size_t>(n < sizeof buf ? n : sizeof buf);
            if (!Read(buf, take)) return false;
            n -= take;
        }
        return true;
    }
    virtual std::string LastError() const { return ""; }
};

namespace shim_detail {
// An Mp4Source whose calls go to a C++ ByteSource (not owned unless `owned`).
struct SourceBridge {
    Mp4Source base;
    ByteSource *cxx;
    bool owned;
};
inline SourceBridge *Bridge(Mp4Source *s) { return reinterpret_cast<SourceBridge *>(s); }
inline const SourceBridge *Bridge(const Mp4Source *s) { return reinterpret_cast<const SourceBridge *>(s); }
inline const Mp4SourceOps *BridgeOps() {
    static const Mp4SourceOps ops = {
        [](Mp4Source *s, uint8_t *dst, size_t n) { return Bridge(s)->cxx->Read(dst, n); },
        [](Mp4Source *s, uint64_t offset) { return Bridge(s)->cxx->SeekTo(offset); },
        [](const Mp4Source *s) { return Bridge(s)->cxx->Offset(); },
        [](Mp4Source *s, uint64_t n) { return Bridge(s)->cxx->Skip(n); },
        [](const Mp4Source *s, Str *out) { str_set(out, mepc::sv(Bridge(s)->cxx->LastError())); },
        [](Mp4Source *s) {
            SourceBridge *b = Bridge(s);
            if (b->owned) delete b->cxx;
            delete b;
        },
    };
    return &ops;
}
inline Mp4Source *MakeBridge(ByteSource *cxx, bool owned) {
    auto *b = new SourceBridge{{BridgeOps()}, cxx, owned};
    return &b->base;
}
inline Track ToTrack(const Mp4Track &t) {
    Track out;
    out.id = t.id;
    out.kind = t.kind == MP4_TRACK_VIDEO ? TrackKind::Video : t.kind == MP4_TRACK_AUDIO ? TrackKind::Audio : TrackKind::Other;
    out.codec = t.codec;
    out.timescale = t.timescale;
    out.duration = t.duration;
    out.media_time = t.media_time;
    out.delay_sec = t.delay_sec;
    out.width = t.width;
    out.height = t.height;
    out.channels = t.channels;
    out.sample_rate = t.sample_rate;
    out.config.assign(t.config, t.config + t.config_len);
    out.samples.reserve(t.nsamples);
    for (size_t i = 0; i < t.nsamples; i++) {
        const Mp4Sample &s = t.samples[i];
        out.samples.push_back(Sample{s.offset, s.size, s.dts, s.cto, s.duration, s.sync});
    }
    out.default_duration = t.default_duration;
    out.default_size = t.default_size;
    out.default_flags = t.default_flags;
    return out;
}
inline Movie ToMovie(const Mp4Movie &m) {
    Movie out;
    for (size_t i = 0; i < m.ntracks; i++) out.tracks.push_back(ToTrack(m.tracks[i]));
    out.fragmented = m.fragmented;
    for (size_t i = 0; i < m.nsegments; i++) {
        const Mp4Segment &s = m.segments[i];
        out.segments.push_back(Segment{s.offset, s.size, s.start_sec, s.duration_sec});
    }
    out.duration_sec = m.duration_sec;
    return out;
}
}  // namespace shim_detail

struct Packet {
    int track = -1;
    double pts_sec = 0.0;
    double duration_sec = 0.0;
    bool sync = false;
    std::vector<uint8_t> data;
};

class Reader {
public:
    Reader() : r_(mp4_reader_new()) {}
    ~Reader() {
        mp4_reader_free(r_);
        mp4_source_free(bridge_);
    }
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;
    // The C side writes the error exactly where the C++ did (set, cleared
    // or left alone), so it starts from the caller's value.
    bool Open(ByteSource *src, std::string *error) {
        mp4_source_free(bridge_);
        bridge_ = shim_detail::MakeBridge(src, false);
        Str e = Seed(error);
        const bool ok = mp4_reader_open(r_, bridge_, &e);
        Back(e, error);
        movie_ = shim_detail::ToMovie(*mp4_reader_movie(r_));
        return ok;
    }
    const Movie &movie() const { return movie_; }
    bool Seek(double sec, std::string *error) {
        Str e = Seed(error);
        const bool ok = mp4_reader_seek(r_, sec, &e);
        Back(e, error);
        return ok;
    }
    bool Next(Packet *out, std::string *error) {
        Mp4Packet p;
        mp4_packet_init(&p);
        Str e = Seed(error);
        const bool ok = mp4_reader_next(r_, &p, &e);
        Back(e, error);
        if (ok) {
            out->track = p.track;
            out->pts_sec = p.pts_sec;
            out->duration_sec = p.duration_sec;
            out->sync = p.sync;
            out->data.assign(p.data, p.data + p.len);
        }
        mp4_packet_free(&p);
        return ok;
    }

private:
    static Str Seed(const std::string *error) { return error ? str_from(mepc::sv(*error)) : Str STR_INIT; }
    static void Back(Str &e, std::string *error) {
        if (error) *error = mepc::to_std(e);
        str_free(&e);
    }
    Mp4Reader *r_;
    Mp4Source *bridge_ = nullptr;
    Movie movie_;
};

}  // namespace mp4
#endif

#endif  // MEP_MP4_DEMUX_H
