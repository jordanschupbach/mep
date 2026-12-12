#ifndef MEP_MOV_CONTAINER_H
#define MEP_MOV_CONTAINER_H

// mep's own in-house, minimal QuickTime (.mov) muxer/demuxer --
// ANIMATION_VIDEO_PLAN.md Phase 3. Writes/reads a single Motion-JPEG
// video track: fixed frame rate, one JPEG sample (frame, see
// jpeg_codec.h's Encode) per chunk -- the minimal legal ISO-base-media-
// family box structure for that (ftyp/mdat/moov -> mvhd/trak ->
// tkhd/mdia -> mdhd+hdlr/minf -> vmhd+dinf+stbl -> stsd('jpeg')+stts+
// stsc+stsz+stco). No audio track, no editing lists, no B-frames.
//
// mov_write_file produces a real, standard, externally-playable file (any
// spec-compliant reader can open it, not just mov_open_file below) --
// confirmed independently of mep's own demuxer, same verification
// approach as jpeg_codec.h's Encode. mov_open_file/mov_read_frame_jpeg only
// need to handle what mov_write_file itself produces (single video track,
// one sample per chunk) -- general arbitrary .mov/.mp4 import is out of
// scope (see ANIMATION_VIDEO_PLAN.md's Non-goals).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Extension-based sniff (".mov", case-insensitive), matching every other
// format's own is-path convention -- used to route a `.mov` open to
// Editor::OpenVideoInPlace.
bool mov_is_path(StrView path);

// Muxes `frames[0..nframes)` (each already a complete JPEG bitstream, see
// jpeg_encode) into a Motion-JPEG .mov file at `path`. Every frame lasts
// `fps_den`/`fps_num` seconds (constant frame rate); pass fps_den=1 for a
// plain integer fps. Returns false (with `*out_error` set) on an empty
// frame list or a write failure.
bool mov_write_file(const char *path, int width, int height, int fps_num, int fps_den, const StrView *frames,
                    size_t nframes, Str *out_error);

// Where one frame's raw JPEG bytes live in the file.
typedef struct MovFrameRef {
    uint64_t offset;  // absolute file byte offset
    uint32_t size;    // in bytes
} MovFrameRef;

// Parsed handle to an opened .mov file: enough to know its dimensions/
// frame rate and where each frame's JPEG bytes live in the file, without
// having read any of `mdat` (the actual frame data) into memory --
// mov_read_frame_jpeg below does that lazily, one frame at a time, which
// is what lets VideoSession (ANIMATION_VIDEO_PLAN.md Phase 5) decode only
// the frames it's actually about to display.
typedef struct MovInfo {
    int width, height;
    double fps;
    MovFrameRef *frames;  // owned
    size_t nframes;
} MovInfo;

void mov_info_free(MovInfo *mov);

// Parses `path`'s box structure (moov and its descendants) into `out`
// (left untouched on failure), without reading `mdat`'s (potentially
// large) frame payload. Returns false (with `*out_error` set) if the file
// isn't a .mov this demuxer understands (see the scope note above).
bool mov_open_file(const char *path, MovInfo *out, Str *out_error);

// Replaces `*out` with `size` bytes read from `path` at `offset`; false
// (and `*out` empty) if the read fails.
bool mov_read_range(const char *path, uint64_t offset, uint32_t size, Str *out);

// Reads one frame's raw JPEG bytes (ready to pass to jpeg_decode)
// directly from `path` via a seek + bounded read, never touching any
// other frame's bytes. False (and `*out` empty) if `frame_index` is out
// of range or the read fails.
bool mov_read_frame_jpeg(const char *path, const MovInfo *mov, int frame_index, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

inline bool IsMovPath(const std::string &path) { return mov_is_path(mepc::sv(path)); }

namespace mov {
inline bool WriteMovFile(const std::string &path, int width, int height, int fps_num, int fps_den,
                         const std::vector<std::string> &jpeg_frames, std::string *out_error) {
    std::vector<StrView> frames;
    frames.reserve(jpeg_frames.size());
    for (const std::string &f : jpeg_frames) frames.push_back(mepc::sv(f));
    Str e = STR_INIT;
    const bool ok = mov_write_file(path.c_str(), width, height, fps_num, fps_den, frames.data(), frames.size(), &e);
    if (!ok && out_error) *out_error = mepc::to_std(e);
    str_free(&e);
    return ok;
}

struct MovFile {
    int width = 0;
    int height = 0;
    double fps = 0.0;
    // frame_index[i] = {absolute file byte offset, size in bytes} of
    // frame i's raw JPEG bytes.
    std::vector<std::pair<uint64_t, uint32_t>> frame_index;
};

inline bool OpenMovFile(const std::string &path, MovFile *out, std::string *out_error) {
    MovInfo info = {0, 0, 0.0, nullptr, 0};
    Str e = STR_INIT;
    const bool ok = mov_open_file(path.c_str(), &info, &e);
    if (ok) {
        out->width = info.width;
        out->height = info.height;
        out->fps = info.fps;
        out->frame_index.resize(info.nframes);
        for (size_t i = 0; i < info.nframes; i++) out->frame_index[i] = {info.frames[i].offset, info.frames[i].size};
    } else if (out_error) {
        *out_error = mepc::to_std(e);
    }
    str_free(&e);
    mov_info_free(&info);
    return ok;
}

inline std::vector<unsigned char> ReadMovFrameJpeg(const std::string &path, const MovFile &mov, int frame_index) {
    if (frame_index < 0 || frame_index >= static_cast<int>(mov.frame_index.size())) return {};
    const auto &[offset, size] = mov.frame_index[static_cast<size_t>(frame_index)];
    Str s = STR_INIT;
    std::vector<unsigned char> buf;
    if (mov_read_range(path.c_str(), offset, size, &s))
        buf.assign(reinterpret_cast<const unsigned char *>(str_cstr(&s)),
                   reinterpret_cast<const unsigned char *>(str_cstr(&s)) + s.len);
    str_free(&s);
    return buf;
}
}  // namespace mov
#endif

#endif  // MEP_MOV_CONTAINER_H
