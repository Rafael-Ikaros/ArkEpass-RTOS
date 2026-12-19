#include <xf86drm.h>
#include <xf86drmMode.h>
#include <stdint.h>
#include <semaphore.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>

#include "utils/spsc_queue.h"
#include "driver/srgn_drm.h"

#pragma once


#define DRM_FORMAT_MOD_VENDOR_ALLWINNER 0x09
#define DRM_FORMAT_MOD_ALLWINNER_TILED fourcc_mod_code(ALLWINNER, 1)

typedef enum {
    DRM_WARPPER_LAYER_MODE_RGB565,
    DRM_WARPPER_LAYER_MODE_ARGB8888,
    DRM_WARPPER_LAYER_MODE_MB32_NV12, //allwinner specific format
} drm_warpper_layer_mode_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t handle;
    uint32_t size;
    uint8_t *vaddr;
    uint32_t fb_id;
} buffer_object_t;

typedef struct {
    struct drm_srgn_atomic_commit_data mount;
    void* userdata;
    bool on_heap;
    bool is_real_content_frame;
} drm_warpper_queue_item_t;

typedef void (*drm_warpper_boot_handoff_ready_callback_t)(void *userdata);
typedef void (*drm_warpper_startup_overlay_transition_promotion_complete_callback_t)(
    void *userdata);

typedef struct{
    bool used;
    /*
     * FB 提交闸门。关闭期间显示线程会**丢弃**该图层排队中的 fb item,而不是提交
     * 它们。用于会话拆除:mediaplayer 停止播放前先关闸,保证"上一会话的 CAPTURE
     * 缓冲地址不可能再被写进 DE 寄存器",随后才敢 munmap/释放那批缓冲。
     *
     * 只挡住 display_queue 的排队提交。同步停靠视频层的接口独立于此闸门。
     */
    atomic_bool fb_gate_closed;
    spsc_bq_t display_queue;
    spsc_bq_t free_queue;
    pthread_mutex_t lock;
    bool lock_inited;
    pthread_cond_t curr_item_cv;
    bool curr_item_cv_inited;
    drm_warpper_layer_mode_t mode;
    int width;
    int height;
    drm_warpper_queue_item_t* curr_item;
} layer_t;


typedef struct {
  int fd;
  drmModeConnector *conn;
  drmModeRes *res;
  drmModePlaneRes *plane_res;
  uint32_t crtc_id;
  uint32_t conn_id;
  layer_t layer[4]; // 4 layers
  drmVBlank blank;
  pthread_t display_thread;
  atomic_int thread_running;
  atomic_uint display_cycle;
  bool display_thread_started;
  atomic_int ui_ready_signal_sent;
  atomic_int ui_ready_request_pending;
  atomic_int prts_first_content_ready_signal_sent;
  atomic_int prts_first_content_ready_request_pending;
  atomic_int startup_cover_visible;
  atomic_int startup_cover_release_pending;
  atomic_int startup_fallback_visibility_watch_active;
  atomic_int startup_fallback_content_pending;
  atomic_int startup_fallback_first_frame_visible;
  atomic_uint startup_fallback_first_frame_visible_time_us;
  atomic_int boot_handoff_signal_sent;
  atomic_int boot_animation_safe_stop_signal_sent;
  atomic_int drm_visible_ready_signal_sent;
  atomic_int boot_handoff_commit_seen;
  atomic_int startup_ui_promotion_complete;
  atomic_int startup_overlay_handoff_promotion_complete;
  atomic_uint prts_first_content_ready_time_us;
  atomic_uint boot_handoff_conditions_met_time_us;
  atomic_uint boot_handoff_ready_time_us;
  atomic_int boot_non_spinner_screen_loaded;
  atomic_int boot_intro_transition_started_logged;
  atomic_int boot_intro_transition_complete;
  atomic_int boot_intro_transition_complete_logged;
  atomic_int startup_overlay_transition_promotion_wait_enabled;
  atomic_int startup_overlay_transition_promotion_started;
  atomic_int startup_overlay_transition_promotion_complete;
  atomic_int boot_handoff_last_wait_mask;
  drm_warpper_boot_handoff_ready_callback_t boot_handoff_ready_callback;
  void *boot_handoff_ready_callback_userdata;
  drm_warpper_startup_overlay_transition_promotion_complete_callback_t
      startup_overlay_transition_promotion_complete_callback;
  void *startup_overlay_transition_promotion_complete_callback_userdata;
} drm_warpper_t;



int drm_warpper_init(drm_warpper_t *drm_warpper);
int drm_warpper_destroy(drm_warpper_t *drm_warpper);
int drm_warpper_stop_display_thread(drm_warpper_t *drm_warpper);

int drm_warpper_init_layer(drm_warpper_t *drm_warpper,int layer_id,int width,int height,drm_warpper_layer_mode_t mode);
int drm_warpper_destroy_layer(drm_warpper_t *drm_warpper,int layer_id);
int drm_warpper_mount_layer(drm_warpper_t *drm_warpper,int layer_id,int x,int y,buffer_object_t *buf);
int drm_warpper_park_video_buffer(drm_warpper_t *drm, const buffer_object_t *buf);

/*
 * FB 提交闸门(见 layer_t::fb_gate_closed)。
 *
 * 拆会话的正确用法(缺一不可,顺序不能换):
 *     drm_warpper_close_layer_fb_gate(w, VIDEO);   // 1. 关闸:此后排队的 fb 一律丢弃
 *     ...等待在途显示批次并排空队列...              // 2. 排除旧的解码地址
 *     drm_warpper_park_video_buffer(w, &g_video_buf); // 3. 换到常驻缓冲并等待垂直同步
 *     ...此时才可以 munmap / 释放上一会话的解码缓冲...
 *     drm_warpper_open_layer_fb_gate(w, VIDEO);    // 4. 新会话开始前开闸
 *
 * 不变式:**平面当前指向的内存,其生命周期必须 >= 任何释放动作**。
 */
void drm_warpper_close_layer_fb_gate(drm_warpper_t *drm_warpper,int layer_id);
void drm_warpper_open_layer_fb_gate(drm_warpper_t *drm_warpper,int layer_id);


int drm_warpper_allocate_buffer(drm_warpper_t *drm_warpper,int layer_id,buffer_object_t *buf);
int drm_warpper_free_buffer(drm_warpper_t *drm_warpper,int layer_id,buffer_object_t *buf);

int drm_warpper_enqueue_display_item(drm_warpper_t *drm_warpper,int layer_id,drm_warpper_queue_item_t* item);
int drm_warpper_try_enqueue_display_item(drm_warpper_t *drm_warpper,int layer_id,drm_warpper_queue_item_t* item);
int drm_warpper_dequeue_free_item(drm_warpper_t *drm_warpper,int layer_id,drm_warpper_queue_item_t** out_item);
int drm_warpper_try_dequeue_free_item(drm_warpper_t *drm_warpper,int layer_id,drm_warpper_queue_item_t** out_item);

int drm_warpper_set_layer_coord(drm_warpper_t *drm_warpper,int layer_id,int x,int y);
int drm_warpper_set_layer_alpha(drm_warpper_t *drm_warpper,int layer_id,int alpha);

void drm_warpper_reset_cache_ioctl(drm_warpper_t *drm_warpper);
void drm_warpper_arm_startup_cover(drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_cover_released(drm_warpper_t *drm_warpper,
                                             const char *reason);
void drm_warpper_arm_startup_fallback_visibility(drm_warpper_t *drm_warpper);
void drm_warpper_disarm_startup_fallback_visibility(drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_fallback_video_ready(drm_warpper_t *drm_warpper);
void drm_warpper_request_gui_ready(drm_warpper_t *drm_warpper);
int drm_warpper_mark_gui_ready(drm_warpper_t *drm_warpper);
void drm_warpper_request_prts_first_content_ready(drm_warpper_t *drm_warpper);
int drm_warpper_mark_prts_first_content_ready(drm_warpper_t *drm_warpper);
int drm_warpper_mark_boot_handoff_ready(drm_warpper_t *drm_warpper);
int drm_warpper_force_drm_visible_ready(drm_warpper_t *drm_warpper,
                                        const char *reason);
void drm_warpper_note_boot_non_spinner_screen_loaded(drm_warpper_t *drm_warpper);
void drm_warpper_note_boot_intro_transition_started(drm_warpper_t *drm_warpper);
void drm_warpper_note_boot_intro_transition_complete(drm_warpper_t *drm_warpper);
void drm_warpper_expect_startup_overlay_transition_promotion(
    drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_overlay_transition_promotion_started(
    drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_overlay_transition_promotion_complete(
    drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_ui_promotion_complete(
    drm_warpper_t *drm_warpper);
void drm_warpper_note_startup_overlay_handoff_promotion_complete(
    drm_warpper_t *drm_warpper);
void drm_warpper_cancel_startup_overlay_transition_promotion_wait(
    drm_warpper_t *drm_warpper,
    const char *reason);
bool drm_warpper_is_prts_first_content_ready(drm_warpper_t *drm_warpper);
bool drm_warpper_is_startup_fallback_first_frame_visible(drm_warpper_t *drm_warpper);
bool drm_warpper_is_startup_overlay_transition_promotion_complete(
    drm_warpper_t *drm_warpper);
bool drm_warpper_is_startup_overlay_transition_promotion_wait_enabled(
    drm_warpper_t *drm_warpper);
bool drm_warpper_is_boot_handoff_ready(drm_warpper_t *drm_warpper);
uint64_t drm_warpper_get_boot_handoff_ready_time_us(drm_warpper_t *drm_warpper);
void drm_warpper_set_boot_handoff_ready_callback(
    drm_warpper_t *drm_warpper,
    drm_warpper_boot_handoff_ready_callback_t callback,
    void *userdata
);
void drm_warpper_set_startup_overlay_transition_promotion_complete_callback(
    drm_warpper_t *drm_warpper,
    drm_warpper_startup_overlay_transition_promotion_complete_callback_t
        callback,
    void *userdata);
