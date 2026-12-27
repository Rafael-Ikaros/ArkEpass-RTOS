    .section .rodata.romfs, "a"

.macro ROMFS_BLOB name, filepath
    .balign 4
    .global \name\()_start
    .global \name\()_end
\name\()_start:
    .incbin "\filepath"
\name\()_end:
.endm

    ROMFS_BLOB blob_defaulticon,     "third_party/drm_app_neo/assets/res/defaulticon.png"
#ifndef EPASS_BIGSCREEN_LITE
    ROMFS_BLOB blob_prts_64_inv,     "third_party/drm_app_neo/assets/res/prts_64_inv.png"
    ROMFS_BLOB blob_ak_bar,          "third_party/drm_app_neo/assets/res/ak_bar.png"
    ROMFS_BLOB blob_btm_left_bar,    "third_party/drm_app_neo/assets/res/btm_left_bar.png"
    ROMFS_BLOB blob_top_left_rect,   "third_party/drm_app_neo/assets/res/top_left_rect.png"
    ROMFS_BLOB blob_top_left_rhodes, "third_party/drm_app_neo/assets/res/top_left_rhodes.png"
    ROMFS_BLOB blob_top_right_arrow, "third_party/drm_app_neo/assets/res/top_right_arrow.png"
    ROMFS_BLOB blob_top_right_bar,   "third_party/drm_app_neo/assets/res/top_right_bar.png"
    ROMFS_BLOB blob_fb_rhine_epconfig,    "assets/fallback/rhine/epconfig.json"
    ROMFS_BLOB blob_fb_rhine_intro_png,   "assets/fallback/rhine/intro.png"
    ROMFS_BLOB blob_fb_rhine_loop_mp4,    "assets/fallback/rhine/loop.mp4"
    ROMFS_BLOB blob_fb_prts_epconfig,     "assets/fallback/prts/epconfig.json"
    ROMFS_BLOB blob_fb_prts_intro_png,    "assets/fallback/prts/intro.png"
    ROMFS_BLOB blob_fb_prts_loop_mp4,     "assets/fallback/prts/loop.mp4"
    ROMFS_BLOB blob_fb_endfield_epconfig, "assets/fallback/endfield/epconfig.json"
    ROMFS_BLOB blob_fb_endfield_intro_png,"assets/fallback/endfield/intro.png"
    ROMFS_BLOB blob_fb_endfield_loop_mp4, "assets/fallback/endfield/loop.mp4"

    ROMFS_BLOB blob_font_bebas,      "assets/fonts/BebasNeue.otf"
#endif
    ROMFS_BLOB blob_font_fa,         "assets/fonts/Font-Awesome-7-Free-Solid-900.otf"
#ifdef EPASS_EMBED_CJK_FONTS
    ROMFS_BLOB blob_font_sans,       "assets/fonts/SourceHanSansSC-Regular-opt.otf"
#ifndef EPASS_BIGSCREEN_LITE
    ROMFS_BLOB blob_font_serif,      "assets/fonts/SourceHanSerifSC-Heavy-sub.otf"
#endif
#endif

    ROMFS_BLOB blob_boot_logo_zlib,      "generated/boot_logo.zlib"

    /* Built-in core app icons */
    ROMFS_BLOB blob_app_icon_sm,         "third_party/epass-applications/applications/system_maintenance/icon.png"
#ifdef EPASS_BIGSCREEN_LITE
    ROMFS_BLOB blob_app_icon_bambu,      "assets/icons/bambu_panel.png"
    ROMFS_BLOB blob_app_icon_cast,       "assets/icons/usb_cast.png"
#else
    ROMFS_BLOB blob_app_icon_qs,         "third_party/epass-applications/applications/quick_start/icon.png"
    ROMFS_BLOB blob_app_icon_fido,       "assets/icons/fido_key.png"
#endif

    /* ArkEPass Next (drm_app_neo) UI assets (17.7 KiB) */
    ROMFS_BLOB blob_next_logo_1x,        "third_party/drm_app_neo/assets/epass-logo-1x.png"
    ROMFS_BLOB blob_next_sable_tile_1x,  "third_party/drm_app_neo/assets/sable-tile-1x.png"
    ROMFS_BLOB blob_next_lone_tile_1x,   "third_party/drm_app_neo/assets/lone-tile-1x.png"

    /* B0.1 XR819 SDIO Wi-Fi firmware blobs (133.5 KiB total) */
    ROMFS_BLOB blob_xr819_boot,          "assets/wifi/boot_xr819.bin"
    ROMFS_BLOB blob_xr819_fw,            "assets/wifi/fw_xr819.bin"
    ROMFS_BLOB blob_xr819_sdd,           "assets/wifi/sdd_xr819.bin"
