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

#endif  // MEP_MP4_PLAYER_H
