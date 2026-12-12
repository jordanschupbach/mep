#ifndef MEP_MP4_PLAYER_H
#define MEP_MP4_PLAYER_H

// In-process MP4 playback for the YouTube pane: downloads a stream over
// HTTP (a `curl` range request per position -- the HTTP source below), demuxes
// it as it arrives (mp4_demux.h) and decodes it on background threads with
// mep's own decoders (h264_decoder.h, aac_decoder.h). What comes out is
// what the pane's clock consumes: RGBA frames with their presentation
// times, and interleaved PCM16 starting exactly at the start position.
//
// One thread per distinct URL: a muxed file (YouTube's itag 18) is read
// once and feeds both queues; a separate video and audio URL (the adaptive
// formats) get a thread each. Each queue has a cap -- about a second of
// frames, a few seconds of audio -- and a thread waits when the queue its
// next sample belongs to is full, which pauses the download behind it (the
// pipe from curl fills and curl stops reading). A muxed thread may run a
// queue past its cap while the other one is starving, so a coarse
// interleave can't wedge both.
//
// Seeking is a fresh start at the new position: the demuxer starts at the
// video sync sample before it, and frames/samples before the position are
// decoded but dropped.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "base/thread.h"
#include "mp4_demux.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Mp4PlayerSource {
    const char *url;  // NULL or "": no such track
    const char *user_agent;
} Mp4PlayerSource;

/** @brief An HTTP source (curl range requests) for `url`; `cancel` (may be NULL) stops a wait for data. */
Mp4Source *mp4_http_source_new(const char *url, const char *user_agent, const AtomicInt *cancel);

/** @brief Opens a source for one track (NULL when it cannot); `cancel` turns nonzero when the player stops. */
typedef Mp4Source *(*Mp4SourceFactory)(void *ctx, const Mp4PlayerSource *source, const AtomicInt *cancel);

typedef struct Mp4Player Mp4Player;

Mp4Player *mp4_player_new(void);
/** @brief Stops (see mp4_player_stop) and releases. */
void mp4_player_free(Mp4Player *p);
/** @brief Starts playing from `start_sec`; `factory` NULL means HTTP downloads. Stops whatever was playing first. */
void mp4_player_start(Mp4Player *p, const Mp4PlayerSource *video, const Mp4PlayerSource *audio, double start_sec,
                      Mp4SourceFactory factory, void *factory_ctx);
/** @brief Stops the threads and empties the queues. */
void mp4_player_stop(Mp4Player *p);
/** @brief True once a stream failed; `*error` (if given) gets why. */
bool mp4_player_failed(Mp4Player *p, Str *error);
int mp4_player_audio_rate(Mp4Player *p);
int mp4_player_audio_channels(Mp4Player *p);
/** @brief The next frame's presentation time, without taking it. */
bool mp4_player_peek_frame(Mp4Player *p, double *pts);
/** @brief Takes the next frame: `*rgba` (malloc'd; the caller frees) of width * height * 4 bytes. */
bool mp4_player_pop_frame(Mp4Player *p, uint8_t **rgba, int *width, int *height, double *pts);
size_t mp4_player_queued_frames(Mp4Player *p);
/** @brief Moves up to `max_frames` frames of interleaved PCM16 into `out` (room for max_frames * channels); returns the frames moved. */
size_t mp4_player_take_audio(Mp4Player *p, int16_t *out, size_t max_frames);
size_t mp4_player_queued_audio_frames(Mp4Player *p);
/** @brief The video stream ended and every frame was taken. */
bool mp4_player_video_done(Mp4Player *p);
/** @brief The audio stream ended and every sample was taken. */
bool mp4_player_audio_done(Mp4Player *p);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace mp4 {

struct PlayerSource {
    std::string url;  // empty: no such track
    std::string user_agent;
};

namespace shim_detail {
// A C++ ByteSource over a C Mp4Source (owned).
class CSource final : public ByteSource {
public:
    explicit CSource(Mp4Source *s) : s_(s) {}
    ~CSource() override { mp4_source_free(s_); }
    CSource(const CSource &) = delete;
    CSource &operator=(const CSource &) = delete;
    bool Read(uint8_t *dst, size_t n) override { return s_->ops->read(s_, dst, n); }
    bool SeekTo(uint64_t offset) override { return s_->ops->seek_to(s_, offset); }
    uint64_t Offset() const override { return s_->ops->offset(s_); }
    bool Skip(uint64_t n) override { return mp4_source_skip(s_, n); }
    std::string LastError() const override {
        Str e = STR_INIT;
        mp4_source_last_error(s_, &e);
        return mepc::take_std(e);
    }

private:
    Mp4Source *s_;
};
}  // namespace shim_detail

// (The C source's cancel flag is the player's; a C++ caller gets none here.)
inline std::unique_ptr<ByteSource> MakeHttpSource(const std::string &url, const std::string &user_agent,
                                                  const std::atomic<bool> *cancel) {
    (void)cancel;
    return std::make_unique<shim_detail::CSource>(mp4_http_source_new(url.c_str(), user_agent.c_str(), nullptr));
}

class Player {
public:
    Player() : p_(mp4_player_new()) {}
    ~Player() { mp4_player_free(p_); }
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;
    // A C++ factory is handed no cancel flag (nullptr): the C side's flag
    // is not a std::atomic. (The one in use, the editor's file source,
    // ignored it.)
    using SourceFactory = std::unique_ptr<ByteSource> (*)(const PlayerSource &, const std::atomic<bool> *);
    void Start(const PlayerSource &video, const PlayerSource &audio, double start_sec, SourceFactory source_factory = nullptr) {
        mp4_player_stop(p_);  // (no thread may still be using the old factory)
        factory_ = source_factory;
        const Mp4PlayerSource v = {video.url.c_str(), video.user_agent.c_str()};
        const Mp4PlayerSource a = {audio.url.c_str(), audio.user_agent.c_str()};
        mp4_player_start(p_, &v, &a, start_sec, factory_ ? &Player::Thunk : nullptr, this);
    }
    void Stop() { mp4_player_stop(p_); }
    bool Failed(std::string *error) const {
        Str e = STR_INIT;
        const bool failed = mp4_player_failed(p_, &e);
        if (failed && error) *error = mepc::to_std(e);
        str_free(&e);
        return failed;
    }
    int AudioRate() const { return mp4_player_audio_rate(p_); }
    int AudioChannels() const { return mp4_player_audio_channels(p_); }
    bool PeekFrame(double *pts) const { return mp4_player_peek_frame(p_, pts); }
    bool PopFrame(std::vector<uint8_t> *rgba, int *width, int *height, double *pts) {
        uint8_t *px = nullptr;
        int w = 0, h = 0;
        double t = 0.0;
        if (!mp4_player_pop_frame(p_, &px, &w, &h, &t)) return false;
        if (rgba) rgba->assign(px, px + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        std::free(px);
        if (width) *width = w;
        if (height) *height = h;
        if (pts) *pts = t;
        return true;
    }
    size_t QueuedFrames() const { return mp4_player_queued_frames(p_); }
    size_t TakeAudio(std::vector<int16_t> *out, size_t max_frames) {
        const int channels = mp4_player_audio_channels(p_) > 1 ? mp4_player_audio_channels(p_) : 1;
        const size_t base = out->size();
        out->resize(base + max_frames * static_cast<size_t>(channels));
        const size_t frames = mp4_player_take_audio(p_, out->data() + base, max_frames);
        out->resize(base + frames * static_cast<size_t>(channels));
        return frames;
    }
    size_t QueuedAudioFrames() const { return mp4_player_queued_audio_frames(p_); }
    bool VideoDone() const { return mp4_player_video_done(p_); }
    bool AudioDone() const { return mp4_player_audio_done(p_); }

private:
    static Mp4Source *Thunk(void *ctx, const Mp4PlayerSource *source, const AtomicInt *cancel) {
        (void)cancel;
        Player *self = static_cast<Player *>(ctx);
        std::unique_ptr<ByteSource> s = self->factory_(PlayerSource{source->url ? source->url : "", source->user_agent ? source->user_agent : ""}, nullptr);
        return s ? shim_detail::MakeBridge(s.release(), true) : nullptr;
    }
    Mp4Player *p_;
    SourceFactory factory_ = nullptr;
};

}  // namespace mp4
#endif

#endif  // MEP_MP4_PLAYER_H
