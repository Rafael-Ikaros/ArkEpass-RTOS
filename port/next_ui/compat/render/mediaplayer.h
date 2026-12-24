#pragma once

#include "config.h"

#include <stdbool.h>
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>
#include "driver/drm_warpper.h"

#define MEDIAPLAYER_FRAME_WIDTH   VIDEO_WIDTH
#define MEDIAPLAYER_FRAME_HEIGHT  VIDEO_HEIGHT

#define MEDIAPLAYER_DECODER_ERROR  (1 << 1)
#define MEDIAPLAYER_DECODER_EXIT   (1 << 4)
#define MEDIAPLAYER_SOURCE_LOST    (1 << 5)
#define MEDIAPLAYER_PACER_EXIT     (1 << 6)

typedef enum {
    MEDIAPLAYER_ERROR_NONE = 0,
    MEDIAPLAYER_ERROR_FATAL = 1,
} mediaplayer_error_level_t;

typedef enum {
    MP_STATUS_PLAYING,
    MP_STATUS_STOPPED,
    MP_STATUS_ERROR,
} mp_status_t;

enum mp_play_result {
    MP_PLAY_ERROR = -1,
    MP_PLAY_UNSUPPORTED = -2,
    MP_PLAY_LIMIT = -3,
    MP_PLAY_SOURCE_LOST = -4,
    MP_PLAY_BUSY = -5,
    MP_PLAY_UNAVAILABLE = -6,
};

typedef struct MultiThreadCtx {
    pthread_rwlock_t rwlock;
    int state;
    int requested_stop;
} MultiThreadCtx;

typedef struct {
    void                *priv;
    bool                 session_open;

    pthread_t            decode_thread;
    int                  decode_thread_started;
    pthread_t            pacer_thread;
    int                  pacer_thread_started;
    pthread_mutex_t      state_mutex;
    MultiThreadCtx       thread;

    char                 input_path[256];
    char                 video_path[256];
    bool                 prts_owned;
    atomic_int           running;
    atomic_int           held;
    atomic_uint          capture_nv12_budget;
    atomic_int           fatal_error;
    atomic_int           error_level;
    atomic_int           error_code;
    atomic_int           startup_first_frame_notified;
    atomic_uint          presented_frames;
    uint32_t             frame_duration_us;

    int                  items_in_flight;
    uint32_t             session_gen;

    drm_warpper_t       *drm_warpper;
} mediaplayer_t;

int mediaplayer_init(mediaplayer_t *mediaplayer, drm_warpper_t *drm_warpper);
int mediaplayer_destroy(mediaplayer_t *mediaplayer);
int mediaplayer_play_video(mediaplayer_t *mediaplayer, const char *file, bool prts_owned);
int mediaplayer_switch_video(mediaplayer_t *mediaplayer, const char *file);
int mediaplayer_has_fatal_error(mediaplayer_t *mediaplayer);
void mediaplayer_clear_error(mediaplayer_t *mediaplayer);
void mediaplayer_set_error(mediaplayer_t *mediaplayer, mediaplayer_error_level_t level, int code);
mediaplayer_error_level_t mediaplayer_get_error_level(mediaplayer_t *mediaplayer);
int mediaplayer_stop(mediaplayer_t *mediaplayer);
int mediaplayer_hold(mediaplayer_t *mediaplayer);
void mediaplayer_release(mediaplayer_t *mediaplayer);
bool mediaplayer_playback_held(const mediaplayer_t *mediaplayer);
int mediaplayer_reap_decode_error(mediaplayer_t *mediaplayer, char *prts_path, size_t path_size);
void mediaplayer_set_background_covered(mediaplayer_t *mediaplayer, bool covered);
void mediaplayer_update_background(mediaplayer_t *mediaplayer);
void mediaplayer_wait_for_background_change(mediaplayer_t *mediaplayer, unsigned int timeout_ms);
int mediaplayer_set_video(mediaplayer_t *mediaplayer, const char *path);
int mediaplayer_start(mediaplayer_t *mediaplayer);
void mediaplayer_start_startup_cma_quiet(mediaplayer_t *mediaplayer, const char *reason);
void mediaplayer_end_startup_cma_quiet(mediaplayer_t *mediaplayer, const char *reason);
mp_status_t mediaplayer_get_status(mediaplayer_t *mediaplayer);
bool mediaplayer_source_lost(mediaplayer_t *mediaplayer);
uint32_t mediaplayer_get_presented_frames(const mediaplayer_t *mediaplayer);
bool mediaplayer_is_high_load(const mediaplayer_t *mediaplayer);
