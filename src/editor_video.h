#ifndef MEP_EDITOR_VIDEO_H
#define MEP_EDITOR_VIDEO_H

#include "mov_container.h"

typedef struct VideoFrame {
    unsigned char *rgba;
    int index, w, h;
} VideoFrame;

typedef struct VideoSession {
    int buffer_id;
    Str path;
    MovInfo mov;
    int current_frame;
    bool playing;
    double play_started_wall_time;
    int play_started_frame;
    VideoFrame frames[4];
} VideoSession;

typedef enum VideoInputAction {
    VIDEO_INPUT_NONE,
    VIDEO_INPUT_COMMAND,
    VIDEO_INPUT_LEADER
} VideoInputAction;

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

VideoSession *editor_video_find(const struct EditorState *editor, int buffer_id);
void editor_video_store(struct EditorState *editor, int buffer_id, StrView path, MovInfo *mov);
void editor_video_free_all(struct EditorState *editor);
bool editor_video_is_playing(const struct EditorState *editor);
const VideoFrame *editor_video_frame(const VideoSession *session, int index);
void editor_video_update(VideoSession *session, double now);
void editor_video_toggle(VideoSession *session, double now);
void editor_video_scrub(VideoSession *session, float fraction);
VideoInputAction editor_video_input(VideoSession *session, int leader, bool has_bindings);

#ifdef __cplusplus
}
#endif
#endif
