#ifndef EPASS_DISPLAY_PROFILE_H
#define EPASS_DISPLAY_PROFILE_H

/*
 * Display geometry for the two hardware targets. They are an exact 2x apart
 * and both 9:16, which is what lets the UI scale by an integer (see
 * drm_arch_app/src/ui_metrics.h).
 *
 * The video plane is slightly wider than the safe area: the panel's visible
 * window is centred inside it.
 *
 * Selection comes from the build system (-DUSE_720_1280_SCREEN), so this header
 * must be readable before config.h picks a screen. Anything that does not pass
 * a screen macro -- notably deploy/usr/local/bin/epass-firstboot-select.c --
 * gets the 360 baseline, which is the panel it actually renders on.
 */
#if defined(USE_720_1280_SCREEN)

#define EPASS_DISPLAY_SAFE_WIDTH 720
#define EPASS_DISPLAY_SAFE_HEIGHT 1280

#define EPASS_DISPLAY_VIDEO_WIDTH 736
#define EPASS_DISPLAY_VIDEO_HEIGHT 1280

/* Integer scale from the 360x640 design baseline. */
#define EPASS_DISPLAY_UI_SCALE 2

#else /* 360x640 baseline */

#define EPASS_DISPLAY_SAFE_WIDTH 360
#define EPASS_DISPLAY_SAFE_HEIGHT 640

#define EPASS_DISPLAY_VIDEO_WIDTH 384
#define EPASS_DISPLAY_VIDEO_HEIGHT 640

#define EPASS_DISPLAY_UI_SCALE 1

#endif

#define EPASS_FIRSTBOOT_SAFE_WIDTH EPASS_DISPLAY_SAFE_WIDTH
#define EPASS_FIRSTBOOT_SAFE_HEIGHT EPASS_DISPLAY_SAFE_HEIGHT

/*
 * First-boot follows the same centered 360x640 safe-area contract that the
 * rest of the 384x640 display stack uses. Any panel-specific visible-window
 * compensation stays local to the firstboot renderer.
 */
#define EPASS_FIRSTBOOT_PANEL_INSET_X 4
#define EPASS_FIRSTBOOT_PANEL_INSET_Y 8
#define EPASS_FIRSTBOOT_CONTENT_MARGIN_X_WIDE 8
#define EPASS_FIRSTBOOT_CONTENT_MARGIN_X_NARROW 6

#endif
