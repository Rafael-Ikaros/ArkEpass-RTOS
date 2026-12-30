#include "driver/drm_warpper.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_timer.h"
#include "config.h"
#include "utils/log.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

extern bool ui_plane_is_acquired(void);
extern bool ui_host_is_rgb565(void);
extern bool ui_host_is_boot_splash_active(void);
extern bool epass_apps_is_running(void);

static inline bool video_layer_suppressed(void)
{
    extern bool epass_theme_launch_anim_is_active(void);
    if (epass_theme_launch_anim_is_active()) {
        return false;
    }
    if (epass_apps_is_running()) {
        return true;
    }
    if (ui_host_is_rgb565() && (ui_plane_is_acquired() || ui_host_is_boot_splash_active())) {
        return true;
    }
    return false;
}

static inline bool overlay_layer_suppressed(int layer_id)
{
    if (layer_id != DRM_WARPPER_LAYER_OVERLAY) {
        return false;
    }
    /* On 800x1280 B0.1, Layer 0 DEFE + Layer 1 ARGB8888 simultaneously exceeds DDR1 DEBE budget */
    return ui_plane_is_acquired() || ui_host_is_rgb565();
}

#define DRM_WARPPER_QUEUE_DEPTH 32U

typedef struct {
    int32_t x;
    int32_t y;
    uint8_t alpha;
    uint32_t pitch;
    bool enabled;
    uint32_t *argb32_fb;
    uint32_t fb_w;
    uint32_t fb_h;
} layer_hw_state_t;

static layer_hw_state_t s_hw_state[4];
/* Deferred 1-VSync retirement slot per layer: DEFE latches a new YUV address on the
 * NEXT VSync after REG_RDY_EN, so the previous frame must stay pinned until then. */
static drm_warpper_queue_item_t *s_retiring_item[4];

static inline void pin_hw_layer_argb32(const layer_hw_state_t *hs)
{
    if (hs && hs->argb32_fb && hs->fb_w > 0U && hs->fb_h > 0U) {
        bsp_disp_pin_debe_lastline_argb32(hs->argb32_fb, hs->fb_w, hs->fb_h);
    }
}

static void recycle_item(layer_t *l, drm_warpper_queue_item_t *item)
{
    if (!item) {
        return;
    }
    if (item->on_heap) {
        free(item);
    } else if (spsc_bq_try_push(&l->free_queue, item) != 0) {
        log_warn("drm_warpper: free_queue full, retrying recycle");
        (void)spsc_bq_push(&l->free_queue, item);
    }
}

static void apply_layer_fb(drm_warpper_t *w, int layer_id, drm_warpper_queue_item_t *item)
{
    (void)w;
    layer_t *l = &w->layer[layer_id];
    layer_hw_state_t *hs = &s_hw_state[layer_id];

    if (item->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_FB_YUV) {
        if (video_layer_suppressed()) {
            hs->enabled = false;
            return;
        }
        uint32_t buf_w = item->mount.arg2 ? (item->mount.arg2 & 0xFFFFU) : VIDEO_WIDTH;
        uint32_t buf_h = item->mount.arg2 ? (item->mount.arg2 >> 16) : VIDEO_HEIGHT;
        uint32_t stride = (buf_w + 31U) & ~31U;
        uint32_t active_w = (item->mount.layer_id >= 32U && item->mount.layer_id <= buf_w)
                            ? item->mount.layer_id : buf_w;
        uint32_t safe_w = DISP_SAFE_WIDTH, safe_h = DISP_SAFE_HEIGHT;
        uint32_t panel_w = DISP_PANEL_WIDTH, panel_h = DISP_PANEL_HEIGHT;
        bsp_disp_get_safe_size(&safe_w, &safe_h);
        bsp_disp_get_panel_size(&panel_w, &panel_h);
        bool use_overscan = (active_w == DISP_PANEL_WIDTH && panel_w >= DISP_PANEL_WIDTH &&
                             safe_w == DISP_SAFE_WIDTH);
        uint32_t dst_w = use_overscan ? DISP_PANEL_WIDTH : safe_w;
        uint32_t dst_x = use_overscan ? 0U : bsp_disp_get_safe_offset_x();
        uint32_t crop_x = 0U, crop_y = 0U, crop_w = active_w, crop_h = buf_h;
        /* If active content is still wider than destination aspect (e.g. full-content 384x640
         * on 360x640 HG4274), center-crop horizontally via DEFE to avoid horizontal squishing. */
        if ((uint64_t)active_w * (uint64_t)safe_h > (uint64_t)dst_w * (uint64_t)buf_h) {
            bsp_disp_calc_cover_crop(active_w, buf_h, dst_w, safe_h,
                                     &crop_x, &crop_y, &crop_w, &crop_h);
        }

        bsp_disp_video_set_fb_crop(buf_w, buf_h,
                                   crop_x, crop_y, crop_w, crop_h,
                                   dst_x, 0U, dst_w, safe_h,
                                   stride,
                                   (const void *)(uintptr_t)item->mount.arg0,
                                   (const void *)(uintptr_t)item->mount.arg1);
        hs->enabled = true;
    } else if (item->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_FB_NORMAL) {
        disp_pixfmt_t fmt = (l->mode == DRM_WARPPER_LAYER_MODE_ARGB8888)
                            ? DISP_FMT_ARGB8888 : DISP_FMT_RGB565;
        uint32_t bpp = (l->mode == DRM_WARPPER_LAYER_MODE_ARGB8888) ? 4U : 2U;
        uint32_t pitch = (uint32_t)l->width * bpp;
        int zpos = (layer_id == DRM_WARPPER_LAYER_OVERLAY) ? 1 :
                   (layer_id == DRM_WARPPER_LAYER_UI)      ? 2 : 0;

        if (fmt == DISP_FMT_ARGB8888) {
            hs->argb32_fb = (uint32_t *)(uintptr_t)item->mount.arg0;
            hs->fb_w = (uint32_t)l->width;
            hs->fb_h = (uint32_t)l->height;
            pin_hw_layer_argb32(hs);
        } else {
            hs->argb32_fb = NULL;
            hs->fb_w = 0U;
            hs->fb_h = 0U;
        }

        bsp_disp_layer_config(layer_id, zpos, fmt,
                              bsp_disp_get_safe_offset_x() + (uint32_t)hs->x, (uint32_t)hs->y,
                              (uint32_t)l->width, (uint32_t)l->height,
                              pitch,
                              (const void *)(uintptr_t)item->mount.arg0,
                              hs->alpha, hs->alpha < 255U);
        if (!overlay_layer_suppressed(layer_id)) {
            bsp_disp_layer_enable(layer_id, true);
        }
        bsp_disp_commit();
        hs->enabled = true;
    } else if (item->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_SET_COORD) {
        int16_t cx = (int16_t)(item->mount.arg0 & 0xFFFFU);
        int16_t cy = (int16_t)(item->mount.arg0 >> 16);
        hs->x = cx;
        hs->y = cy;
        pin_hw_layer_argb32(hs);
        bsp_disp_layer_set_pos(layer_id, (int32_t)bsp_disp_get_safe_offset_x() + cx, cy);
        bsp_disp_commit();
    } else if (item->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_SET_ALPHA) {
        hs->alpha = (uint8_t)(item->mount.arg0 & 0xFFU);
        pin_hw_layer_argb32(hs);
        bsp_disp_layer_set_alpha(layer_id, hs->alpha);
        bsp_disp_commit();
    }
}

static void *display_thread_fn(void *param)
{
    drm_warpper_t *w = (drm_warpper_t *)param;

    while (atomic_load(&w->thread_running)) {
        (void)bsp_disp_wait_vsync(25U);

        for (int lid = 0; lid < 4; lid++) {
            layer_t *l = &w->layer[lid];
            if (!l->used) {
                continue;
            }

            /* A VSync has now passed since the previous flip: DEFE has finished scanning
             * s_retiring_item[lid] and latched curr_item, so retiring_item is safe to recycle. */
            pthread_mutex_lock(&l->lock);
            drm_warpper_queue_item_t *retired = s_retiring_item[lid];
            s_retiring_item[lid] = NULL;
            pthread_mutex_unlock(&l->lock);
            if (retired) {
                recycle_item(l, retired);
            }

            drm_warpper_queue_item_t *pending_fb = NULL;
            drm_warpper_queue_item_t *it = NULL;

            bool gate_closed = atomic_load(&l->fb_gate_closed);
            while (spsc_bq_try_pop(&l->display_queue, (void **)&it) == 0 && it != NULL) {
                bool is_fb = (it->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_FB_NORMAL ||
                              it->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_FB_YUV);
                if (is_fb) {
                    if (pending_fb) {
                        recycle_item(l, pending_fb);
                    }
                    pending_fb = it;
                    /* Video layer: consume at most 1 frame per VSync when gate is open
                     * so slight decode/timer jitter never coalesces and drops frames. */
                    if (lid == DRM_WARPPER_LAYER_VIDEO && !gate_closed) {
                        break;
                    }
                } else {
                    apply_layer_fb(w, lid, it);
                    recycle_item(l, it);
                }
            }

            if (pending_fb) {
                if (atomic_load(&l->fb_gate_closed)) {
                    recycle_item(l, pending_fb);
                } else {
                    apply_layer_fb(w, lid, pending_fb);
                    drm_warpper_queue_item_t *to_recycle = NULL;
                    pthread_mutex_lock(&l->lock);
                    drm_warpper_queue_item_t *old = l->curr_item;
                    l->curr_item = pending_fb;
                    if (lid == DRM_WARPPER_LAYER_VIDEO && old != NULL) {
                        to_recycle = s_retiring_item[lid];
                        s_retiring_item[lid] = old;
                    } else {
                        to_recycle = old;
                    }
                    pthread_cond_broadcast(&l->curr_item_cv);
                    pthread_mutex_unlock(&l->lock);
                    if (to_recycle) {
                        recycle_item(l, to_recycle);
                    }
                    if (pending_fb->is_real_content_frame && lid == DRM_WARPPER_LAYER_VIDEO) {
                        atomic_store(&w->startup_fallback_first_frame_visible, 1);
                    }
                }
            }
        }
        atomic_fetch_add(&w->display_cycle, 1U);
    }

    return NULL;
}

static void maybe_fire_boot_handoff(drm_warpper_t *w)
{
    if (!w) return;
    if (atomic_load(&w->ui_ready_signal_sent) &&
        atomic_load(&w->prts_first_content_ready_signal_sent) &&
        !atomic_exchange(&w->boot_handoff_signal_sent, 1)) {
        atomic_store(&w->boot_handoff_ready_time_us, (unsigned int)bsp_timer_get_us64());
        if (w->boot_handoff_ready_callback) {
            w->boot_handoff_ready_callback(w->boot_handoff_ready_callback_userdata);
        }
    }
}

int drm_warpper_init(drm_warpper_t *w)
{
    if (!w) return -1;
    memset(w, 0, sizeof(*w));
    memset(s_hw_state, 0, sizeof(s_hw_state));
    memset(s_retiring_item, 0, sizeof(s_retiring_item));
    for (int i = 0; i < 4; i++) {
        s_hw_state[i].alpha = 255U;
    }

    atomic_store(&w->thread_running, 1);
    if (pthread_create(&w->display_thread, NULL, display_thread_fn, w) != 0) {
        atomic_store(&w->thread_running, 0);
        return -1;
    }
    w->display_thread_started = true;
    return 0;
}

int drm_warpper_stop_display_thread(drm_warpper_t *w)
{
    if (!w || !w->display_thread_started) return 0;
    atomic_store(&w->thread_running, 0);
    pthread_join(w->display_thread, NULL);
    w->display_thread_started = false;
    return 0;
}

int drm_warpper_destroy(drm_warpper_t *w)
{
    if (!w) return 0;
    drm_warpper_stop_display_thread(w);
    for (int i = 0; i < 4; i++) {
        if (w->layer[i].used) {
            drm_warpper_destroy_layer(w, i);
        }
    }
    return 0;
}

int drm_warpper_init_layer(drm_warpper_t *w, int layer_id, int width, int height,
                           drm_warpper_layer_mode_t mode)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    layer_t *l = &w->layer[layer_id];
    memset(l, 0, sizeof(*l));
    l->used = true;
    l->mode = mode;
    l->width = width;
    l->height = height;
    atomic_store(&l->fb_gate_closed, false);
    spsc_bq_init(&l->display_queue, DRM_WARPPER_QUEUE_DEPTH);
    spsc_bq_init(&l->free_queue, DRM_WARPPER_QUEUE_DEPTH);
    pthread_mutex_init(&l->lock, NULL);
    l->lock_inited = true;
    pthread_cond_init(&l->curr_item_cv, NULL);
    l->curr_item_cv_inited = true;

    s_hw_state[layer_id].x = 0;
    s_hw_state[layer_id].y = 0;
    s_hw_state[layer_id].alpha = 255U;
    return 0;
}

int drm_warpper_destroy_layer(drm_warpper_t *w, int layer_id)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    layer_t *l = &w->layer[layer_id];
    if (!l->used) return 0;

    spsc_bq_close(&l->display_queue);
    spsc_bq_close(&l->free_queue);

    drm_warpper_queue_item_t *it = NULL;
    while (spsc_bq_try_pop(&l->display_queue, (void **)&it) == 0 && it) {
        if (it->on_heap) free(it);
    }
    while (spsc_bq_try_pop(&l->free_queue, (void **)&it) == 0 && it) {
        if (it->on_heap) free(it);
    }
    if (l->curr_item) {
        if (l->curr_item->on_heap) free(l->curr_item);
        l->curr_item = NULL;
    }
    if (s_retiring_item[layer_id]) {
        if (s_retiring_item[layer_id]->on_heap) free(s_retiring_item[layer_id]);
        s_retiring_item[layer_id] = NULL;
    }

    spsc_bq_destroy(&l->display_queue);
    spsc_bq_destroy(&l->free_queue);
    if (l->curr_item_cv_inited) pthread_cond_destroy(&l->curr_item_cv);
    if (l->lock_inited) pthread_mutex_destroy(&l->lock);
    l->used = false;
    return 0;
}

int drm_warpper_allocate_buffer(drm_warpper_t *w, int layer_id, buffer_object_t *buf)
{
    if (!w || !buf || layer_id < 0 || layer_id >= 4 || !w->layer[layer_id].used) return -1;
    layer_t *l = &w->layer[layer_id];
    memset(buf, 0, sizeof(*buf));
    buf->width = (uint32_t)l->width;
    buf->height = (uint32_t)l->height;
    if (l->mode == DRM_WARPPER_LAYER_MODE_MB32_NV12) {
        if (video_layer_suppressed()) {
            return 0;
        }
        uint32_t aw = (buf->width + 31U) & ~31U;
        uint32_t ah = (buf->height + 31U) & ~31U;
        buf->pitch = aw;
        buf->size = aw * ah + (aw * ((ah + 63U) & ~63U)) / 2U;
    } else if (l->mode == DRM_WARPPER_LAYER_MODE_ARGB8888) {
        buf->pitch = buf->width * 4U;
        buf->size = buf->pitch * buf->height;
    } else {
        buf->pitch = buf->width * 2U;
        buf->size = buf->pitch * buf->height;
    }
    buf->vaddr = (uint8_t *)bsp_dma_pool_alloc(buf->size, 4096U);
    if (!buf->vaddr) {
        return -1;
    }
    memset(buf->vaddr, 0, buf->size);
    return 0;
}

int drm_warpper_free_buffer(drm_warpper_t *w, int layer_id, buffer_object_t *buf)
{
    (void)w;
    if (layer_id >= 0 && layer_id < 4 && buf && buf->vaddr &&
        (void *)s_hw_state[layer_id].argb32_fb == (void *)buf->vaddr) {
        s_hw_state[layer_id].argb32_fb = NULL;
        s_hw_state[layer_id].fb_w = 0U;
        s_hw_state[layer_id].fb_h = 0U;
    }
    if (buf && buf->vaddr) {
        bsp_dma_pool_free(buf->vaddr);
        memset(buf, 0, sizeof(*buf));
    }
    return 0;
}

int drm_warpper_mount_layer(drm_warpper_t *w, int layer_id, int x, int y, buffer_object_t *buf)
{
    if (!w || !buf || !buf->vaddr || layer_id < 0 || layer_id >= 4) return -1;
    layer_t *l = &w->layer[layer_id];
    s_hw_state[layer_id].x = x;
    s_hw_state[layer_id].y = y;

    if (l->mode == DRM_WARPPER_LAYER_MODE_MB32_NV12) {
        if (video_layer_suppressed()) {
            return 0;
        }
        uint32_t aw = (buf->width + 31U) & ~31U;
        uint32_t ah = (buf->height + 31U) & ~31U;
        uint32_t safe_w = DISP_SAFE_WIDTH, safe_h = DISP_SAFE_HEIGHT;
        bsp_disp_get_safe_size(&safe_w, &safe_h);
        uint32_t dst_w = (buf->width == DISP_PANEL_WIDTH && safe_w == DISP_SAFE_WIDTH) ? DISP_PANEL_WIDTH : safe_w;
        uint32_t dst_x = (dst_w == DISP_PANEL_WIDTH) ? 0U : bsp_disp_get_safe_offset_x();
        bsp_disp_video_set_fb(buf->width, buf->height, dst_x, (uint32_t)y,
                              dst_w, safe_h, aw,
                              buf->vaddr, buf->vaddr + (aw * ah));
    } else {
        disp_pixfmt_t fmt = (l->mode == DRM_WARPPER_LAYER_MODE_ARGB8888)
                            ? DISP_FMT_ARGB8888 : DISP_FMT_RGB565;
        int zpos = (layer_id == DRM_WARPPER_LAYER_OVERLAY) ? 1 :
                   (layer_id == DRM_WARPPER_LAYER_UI)      ? 2 : 0;
        if (fmt == DISP_FMT_ARGB8888) {
            s_hw_state[layer_id].argb32_fb = (uint32_t *)buf->vaddr;
            s_hw_state[layer_id].fb_w = buf->width;
            s_hw_state[layer_id].fb_h = buf->height;
            pin_hw_layer_argb32(&s_hw_state[layer_id]);
        } else {
            s_hw_state[layer_id].argb32_fb = NULL;
            s_hw_state[layer_id].fb_w = 0U;
            s_hw_state[layer_id].fb_h = 0U;
        }
        bsp_disp_layer_config(layer_id, zpos, fmt,
                              bsp_disp_get_safe_offset_x() + (uint32_t)x, (uint32_t)y,
                              buf->width, buf->height, buf->pitch,
                              buf->vaddr, s_hw_state[layer_id].alpha,
                              s_hw_state[layer_id].alpha < 255U);
        if (!overlay_layer_suppressed(layer_id)) {
            bsp_disp_layer_enable(layer_id, true);
        }
        bsp_disp_commit();
    }
    return 0;
}

int drm_warpper_park_video_buffer(drm_warpper_t *w, const buffer_object_t *buf)
{
    if (!w || !buf || !buf->vaddr) return -1;
    uint32_t aw = (buf->width + 31U) & ~31U;
    uint32_t ah = (buf->height + 31U) & ~31U;
    uint32_t safe_w = DISP_SAFE_WIDTH, safe_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&safe_w, &safe_h);
    uint32_t dst_w = (buf->width == DISP_PANEL_WIDTH && safe_w == DISP_SAFE_WIDTH) ? DISP_PANEL_WIDTH : safe_w;
    uint32_t dst_x = (dst_w == DISP_PANEL_WIDTH) ? 0U : bsp_disp_get_safe_offset_x();

    if (video_layer_suppressed()) {
        bsp_disp_video_enable(false);
    } else {
        bsp_disp_video_set_fb(buf->width, buf->height, dst_x, 0U,
                              dst_w, safe_h, aw,
                              buf->vaddr, buf->vaddr + (aw * ah));
    }
    (void)bsp_disp_wait_vsync(30U);

    layer_t *l = &w->layer[DRM_WARPPER_LAYER_VIDEO];
    drm_warpper_queue_item_t *queued = NULL;
    while (spsc_bq_try_pop(&l->display_queue, (void **)&queued) == 0 && queued != NULL) {
        recycle_item(l, queued);
    }
    pthread_mutex_lock(&l->lock);
    drm_warpper_queue_item_t *old = l->curr_item;
    drm_warpper_queue_item_t *ret = s_retiring_item[DRM_WARPPER_LAYER_VIDEO];
    l->curr_item = NULL;
    s_retiring_item[DRM_WARPPER_LAYER_VIDEO] = NULL;
    pthread_mutex_unlock(&l->lock);
    if (ret) {
        recycle_item(l, ret);
    }
    if (old) {
        recycle_item(l, old);
    }
    return 0;
}

void drm_warpper_close_layer_fb_gate(drm_warpper_t *w, int layer_id)
{
    if (w && layer_id >= 0 && layer_id < 4) {
        atomic_store(&w->layer[layer_id].fb_gate_closed, true);
    }
}

void drm_warpper_open_layer_fb_gate(drm_warpper_t *w, int layer_id)
{
    if (w && layer_id >= 0 && layer_id < 4) {
        atomic_store(&w->layer[layer_id].fb_gate_closed, false);
    }
}

int drm_warpper_enqueue_display_item(drm_warpper_t *w, int layer_id, drm_warpper_queue_item_t *item)
{
    if (!w || !item || layer_id < 0 || layer_id >= 4) return -1;
    if (layer_id == DRM_WARPPER_LAYER_UI && item->mount.type == DRM_SRGN_ATOMIC_COMMIT_MOUNT_SET_COORD) {
        int16_t cx = (int16_t)(item->mount.arg0 & 0xFFFFU);
        int16_t cy = (int16_t)(item->mount.arg0 >> 16);
        bsp_disp_layer_set_pos(DRM_WARPPER_LAYER_UI, (int32_t)bsp_disp_get_safe_offset_x() + cx, cy);
        bsp_disp_commit();
        if (item->on_heap) free(item);
        return 0;
    }
    return spsc_bq_push(&w->layer[layer_id].display_queue, item);
}

int drm_warpper_try_enqueue_display_item(drm_warpper_t *w, int layer_id, drm_warpper_queue_item_t *item)
{
    if (!w || !item || layer_id < 0 || layer_id >= 4) return -1;
    return spsc_bq_try_push(&w->layer[layer_id].display_queue, item);
}

int drm_warpper_dequeue_free_item(drm_warpper_t *w, int layer_id, drm_warpper_queue_item_t **out_item)
{
    if (!w || !out_item || layer_id < 0 || layer_id >= 4) return -1;
    return spsc_bq_pop(&w->layer[layer_id].free_queue, (void **)out_item);
}

int drm_warpper_try_dequeue_free_item(drm_warpper_t *w, int layer_id, drm_warpper_queue_item_t **out_item)
{
    if (!w || !out_item || layer_id < 0 || layer_id >= 4) return -1;
    return spsc_bq_try_pop(&w->layer[layer_id].free_queue, (void **)out_item);
}

int drm_warpper_set_layer_coord(drm_warpper_t *w, int layer_id, int x, int y)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    s_hw_state[layer_id].x = x;
    s_hw_state[layer_id].y = y;
    pin_hw_layer_argb32(&s_hw_state[layer_id]);
    bsp_disp_layer_set_pos(layer_id, (int32_t)bsp_disp_get_safe_offset_x() + x, y);
    bsp_disp_commit();
    return 0;
}

int drm_warpper_set_layer_alpha(drm_warpper_t *w, int layer_id, int alpha)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    s_hw_state[layer_id].alpha = (uint8_t)alpha;
    if (layer_id == DRM_WARPPER_LAYER_OVERLAY && ui_plane_is_acquired()) {
        return 0;
    }
    if (alpha == 0) {
        bsp_disp_layer_enable(layer_id, false);
    } else {
        pin_hw_layer_argb32(&s_hw_state[layer_id]);
        bsp_disp_layer_set_alpha(layer_id, (uint8_t)alpha);
        bsp_disp_layer_enable(layer_id, true);
    }
    bsp_disp_commit();
    return 0;
}

int drm_warpper_flush_layer(drm_warpper_t *w, int layer_id)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    (void)bsp_disp_wait_vsync(25U);
    return 0;
}

int drm_warpper_get_layer_pose(drm_warpper_t *w, int layer_id, int *x, int *y, int *alpha)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    if (x)     *x = (int)s_hw_state[layer_id].x;
    if (y)     *y = (int)s_hw_state[layer_id].y;
    if (alpha) *alpha = (int)s_hw_state[layer_id].alpha;
    return 0;
}

int drm_warpper_set_layer_pose(drm_warpper_t *w, int layer_id, int x, int y, int alpha, bool wait)
{
    if (!w || layer_id < 0 || layer_id >= 4) return -1;
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    s_hw_state[layer_id].x = x;
    s_hw_state[layer_id].y = y;
    s_hw_state[layer_id].alpha = (uint8_t)alpha;

    if (layer_id == DRM_WARPPER_LAYER_OVERLAY && ui_plane_is_acquired()) {
        return 0;
    }

    bsp_disp_layer_set_pos(layer_id, (int32_t)bsp_disp_get_safe_offset_x() + x, y);
    if (alpha == 0) {
        bsp_disp_layer_enable(layer_id, false);
    } else {
        pin_hw_layer_argb32(&s_hw_state[layer_id]);
        /* On suniv DEBE ARGB8888 overlay, global alpha < 255 turns transparent A=0 pixels
         * into a translucent black box; keep per-pixel alpha (255) while sliding x/y smoothly! */
        uint8_t hw_alpha = (layer_id == DRM_WARPPER_LAYER_OVERLAY) ? 255U : (uint8_t)alpha;
        bsp_disp_layer_set_alpha(layer_id, hw_alpha);
        bsp_disp_layer_enable(layer_id, true);
    }
    bsp_disp_commit();
    if (wait) {
        (void)bsp_disp_wait_vsync(20U);
    }
    return 0;
}

void drm_warpper_reset_cache_ioctl(drm_warpper_t *w) { (void)w; }
void drm_warpper_arm_startup_cover(drm_warpper_t *w) { if (w) atomic_store(&w->startup_cover_visible, 1); }
void drm_warpper_note_startup_cover_released(drm_warpper_t *w, const char *reason) {
    (void)reason;
    if (w) atomic_store(&w->startup_cover_visible, 0);
}
void drm_warpper_arm_startup_fallback_visibility(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_fallback_visibility_watch_active, 1);
}
void drm_warpper_disarm_startup_fallback_visibility(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_fallback_visibility_watch_active, 0);
}
void drm_warpper_note_startup_fallback_video_ready(drm_warpper_t *w) {
    if (w) {
        atomic_store(&w->startup_fallback_content_pending, 0);
        atomic_store(&w->startup_fallback_first_frame_visible, 1);
    }
}
void drm_warpper_request_gui_ready(drm_warpper_t *w) {
    if (w) atomic_store(&w->ui_ready_request_pending, 1);
}
int drm_warpper_mark_gui_ready(drm_warpper_t *w) {
    if (!w) return -1;
    atomic_store(&w->ui_ready_signal_sent, 1);
    maybe_fire_boot_handoff(w);
    return 0;
}
void drm_warpper_request_prts_first_content_ready(drm_warpper_t *w) {
    if (w) atomic_store(&w->prts_first_content_ready_request_pending, 1);
}
int drm_warpper_mark_prts_first_content_ready(drm_warpper_t *w) {
    if (!w) return -1;
    atomic_store(&w->prts_first_content_ready_signal_sent, 1);
    maybe_fire_boot_handoff(w);
    return 0;
}
int drm_warpper_mark_boot_handoff_ready(drm_warpper_t *w) {
    if (!w) return -1;
    atomic_store(&w->ui_ready_signal_sent, 1);
    atomic_store(&w->prts_first_content_ready_signal_sent, 1);
    maybe_fire_boot_handoff(w);
    return 0;
}
int drm_warpper_force_drm_visible_ready(drm_warpper_t *w, const char *reason) {
    (void)reason;
    if (w) atomic_store(&w->drm_visible_ready_signal_sent, 1);
    return drm_warpper_mark_boot_handoff_ready(w);
}
void drm_warpper_note_boot_non_spinner_screen_loaded(drm_warpper_t *w) {
    if (w) atomic_store(&w->boot_non_spinner_screen_loaded, 1);
}
void drm_warpper_note_boot_intro_transition_started(drm_warpper_t *w) { (void)w; }
void drm_warpper_note_boot_intro_transition_complete(drm_warpper_t *w) {
    if (w) atomic_store(&w->boot_intro_transition_complete, 1);
}
void drm_warpper_expect_startup_overlay_transition_promotion(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_overlay_transition_promotion_wait_enabled, 1);
}
void drm_warpper_note_startup_overlay_transition_promotion_started(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_overlay_transition_promotion_started, 1);
}
void drm_warpper_note_startup_overlay_transition_promotion_complete(drm_warpper_t *w) {
    if (!w) return;
    if (!atomic_exchange(&w->startup_overlay_transition_promotion_complete, 1)) {
        if (w->startup_overlay_transition_promotion_complete_callback) {
            w->startup_overlay_transition_promotion_complete_callback(
                w->startup_overlay_transition_promotion_complete_callback_userdata);
        }
    }
}
void drm_warpper_note_startup_ui_promotion_complete(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_ui_promotion_complete, 1);
}
void drm_warpper_note_startup_overlay_handoff_promotion_complete(drm_warpper_t *w) {
    if (w) atomic_store(&w->startup_overlay_handoff_promotion_complete, 1);
}
void drm_warpper_cancel_startup_overlay_transition_promotion_wait(drm_warpper_t *w, const char *reason) {
    (void)reason;
    if (w) atomic_store(&w->startup_overlay_transition_promotion_wait_enabled, 0);
}
bool drm_warpper_is_prts_first_content_ready(drm_warpper_t *w) {
    return w && atomic_load(&w->prts_first_content_ready_signal_sent) != 0;
}
bool drm_warpper_is_startup_fallback_first_frame_visible(drm_warpper_t *w) {
    return w && atomic_load(&w->startup_fallback_first_frame_visible) != 0;
}
bool drm_warpper_is_startup_overlay_transition_promotion_complete(drm_warpper_t *w) {
    return w && atomic_load(&w->startup_overlay_transition_promotion_complete) != 0;
}
bool drm_warpper_is_startup_overlay_transition_promotion_wait_enabled(drm_warpper_t *w) {
    return w && atomic_load(&w->startup_overlay_transition_promotion_wait_enabled) != 0;
}
bool drm_warpper_is_boot_handoff_ready(drm_warpper_t *w) {
    return w && atomic_load(&w->boot_handoff_signal_sent) != 0;
}
uint64_t drm_warpper_get_boot_handoff_ready_time_us(drm_warpper_t *w) {
    return w ? (uint64_t)atomic_load(&w->boot_handoff_ready_time_us) : 0ULL;
}
void drm_warpper_set_boot_handoff_ready_callback(drm_warpper_t *w,
                                                 drm_warpper_boot_handoff_ready_callback_t cb,
                                                 void *ud)
{
    if (!w) return;
    w->boot_handoff_ready_callback = cb;
    w->boot_handoff_ready_callback_userdata = ud;
}
void drm_warpper_set_startup_overlay_transition_promotion_complete_callback(
    drm_warpper_t *w,
    drm_warpper_startup_overlay_transition_promotion_complete_callback_t cb,
    void *ud)
{
    if (!w) return;
    w->startup_overlay_transition_promotion_complete_callback = cb;
    w->startup_overlay_transition_promotion_complete_callback_userdata = ud;
}
