#ifndef MEP_EDITOR_YOUTUBE_STATE_H
#define MEP_EDITOR_YOUTUBE_STATE_H

#include "base/map.h"
#include "editor_youtube_playback.h"
#include "youtube_player.h"

struct EditorState;
struct YoutubeSession;
typedef enum YoutubeEvent {
    YOUTUBE_EVENT_ACTIVITY,
    YOUTUBE_EVENT_ERROR,
    YOUTUBE_EVENT_TRACK,
    YOUTUBE_EVENT_TRACK_TOAST,
} YoutubeEvent;
typedef void (*YoutubeEventFn)(struct EditorState *editor, const struct YoutubeSession *session, YoutubeEvent event);

typedef struct YoutubeThumb {
    uint8_t *rgba;
    int w, h;
    bool failed;
} YoutubeThumb;

typedef struct YoutubeSession {
    YoutubePlayback playback;
    struct EditorState *editor;
    YoutubeEventFn on_event;
    int buffer_id;
    Str query;
    YtResults results;
    int selected;
    float scroll;
    bool searching;
    int search_job;
    IntMap thumbs;
    int thumb_generation, thumb_job, thumb_index;
    YtResults up_next;
    int next_generation, next_job, up_next_thumb_job;
    YoutubeThumb up_next_thumb;
    StrList played_ids;
    YtStreamInfo info;
    bool info_valid;
    Str now_url, now_title, now_channel;
    int now_result;
    YoutubeThumb now_thumb;
    bool resolving;
    int resolve_job;
    size_t resolve_client;
    Str resolve_err, status;
    int generation;
    bool show_results, show_help;
} YoutubeSession;

typedef enum YoutubeInputAction {
    YOUTUBE_INPUT_PAUSE, YOUTUBE_INPUT_PREVIOUS, YOUTUBE_INPUT_NEXT, YOUTUBE_INPUT_PLAY_SELECTED,
    YOUTUBE_INPUT_SEEK_BY, YOUTUBE_INPUT_SEEK_TO, YOUTUBE_INPUT_STOP, YOUTUBE_INPUT_COMMAND,
    YOUTUBE_INPUT_LEADER, YOUTUBE_INPUT_HIDE, YOUTUBE_INPUT_SEARCH, YOUTUBE_INPUT_OPEN, YOUTUBE_INPUT_CLOSE
} YoutubeInputAction;

typedef void (*YoutubeInputFn)(void *context, YoutubeSession *session, YoutubeInputAction action, double value);

typedef void (*YoutubeResponseFn)(void *context, int buffer_id, int generation, int code, StrView response);

#ifdef __cplusplus
extern "C" {
#endif

struct YoutubeSession *editor_youtube_find(const struct EditorState *editor, int buffer_id);
struct YoutubeSession *editor_youtube_at(const struct EditorState *editor, size_t index);
size_t editor_youtube_count(const struct EditorState *editor);
YoutubeSession *editor_youtube_create(struct EditorState *editor, int buffer_id);
void editor_youtube_session_free(YoutubeSession *session);
struct YoutubeSession *editor_youtube_remove(struct EditorState *editor, int buffer_id);
void editor_youtube_free_map(struct EditorState *editor);

void editor_youtube_close(YoutubeSession *session);
void editor_youtube_stop(YoutubeSession *session);
void editor_youtube_search(YoutubeSession *session, StrView query);
void editor_youtube_play_url(YoutubeSession *session, StrView url, int index);
void editor_youtube_play_result(YoutubeSession *session, int index);
void editor_youtube_next(YoutubeSession *session);
void editor_youtube_prev(YoutubeSession *session);
void editor_youtube_poll(YoutubeSession *session);
void editor_youtube_toggle_pause(YoutubeSession *session);
void editor_youtube_seek(YoutubeSession *session, double time);

double editor_youtube_duration(const YoutubeSession *session);
void editor_youtube_input(YoutubeSession *session, int leader, bool has_leader, YoutubeInputFn action, void *context);

const YoutubeThumb *editor_youtube_thumb(const YoutubeSession *session, int index);
void editor_youtube_clear_thumbs(YoutubeSession *session);
void editor_youtube_set_thumb(YoutubeSession *session, int index, int code, StrView bytes);
void editor_youtube_decode_thumb(YoutubeThumb *thumb, int code, StrView bytes);
void editor_youtube_clear_thumb(YoutubeThumb *thumb);

int editor_youtube_search_job(StrView query, YoutubeResponseFn callback, void *context, int buffer_id, int generation);
int editor_youtube_resolve_job(StrView id, const YtClient *client, YoutubeResponseFn callback, void *context,
                               int buffer_id, int generation);
int editor_youtube_next_job(StrView id, YoutubeResponseFn callback, void *context, int buffer_id, int generation);
int editor_youtube_thumbnail_job(StrView id, YoutubeResponseFn callback, void *context, int buffer_id, int generation);
void editor_youtube_cancel_job(int *id);

#ifdef __cplusplus
}
#endif
#endif
