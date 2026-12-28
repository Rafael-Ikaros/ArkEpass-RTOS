#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "epass_apps_rtos.h"

int main(void)
{
    epass_apps_clear_dynamic();

    /* Base firmware keeps 4 essential built-in apps (quick_start, system_maintenance, fido_key, nfc_wallet) */
    assert(epass_apps_native_count() == 4);

    epass_app_meta_t m;
    for (int i = 0; i < 4; i++) {
        assert(epass_apps_get_meta(i, &m));
        assert(m.name && m.name[0]);
        assert(m.slug && m.slug[0]);
        assert(!m.is_dynamic);
        assert(strncmp(m.icon_lvgl_path, "A:/root/apps/", 13) == 0);
        assert(epass_apps_find_by_slug(m.slug) == m.id);
    }
    assert(!epass_apps_get_meta(-1, &m));
    assert(!epass_apps_get_meta(4, &m));
    assert(epass_apps_find_by_slug("quick_start") == EPASS_APP_QUICK_START);
    assert(epass_apps_find_by_slug("system_maintenance") == EPASS_APP_SYSTEM_MAINTENANCE);
    assert(epass_apps_find_by_slug("fido_key") == EPASS_APP_FIDO_KEY);
    assert(epass_apps_find_by_slug("nfc_wallet") == EPASS_APP_NFC_WALLET);
    assert(epass_apps_find_by_slug("bilibili") == EPASS_APP_NONE);
    assert(epass_apps_match_extension("/sd/demo.mp4") == EPASS_APP_NONE);

    /* Dynamically register optional .epapp manifests (simulating EPM hot-install) */
    assert(epass_apps_register_dynamic_json(
        "video_player",
        "{\"slug\":\"video_player\",\"name\":\"视频播放器\",\"desc\":\"H.264\",\"version\":\"1.1.0\",\"needs_file\":true,\"exts\":[\".mp4\"]}",
        "1:/apps/video_player/app.epapp", "A:/mnt/epass-data/apps/video_player/icon.png", false));
    assert(epass_apps_register_dynamic_json(
        "image_viewer",
        "{\"slug\":\"image_viewer\",\"name\":\"图片查看器\",\"version\":\"1.1.0\",\"needs_file\":true,\"exts\":[\".jpg\",\".jpeg\",\".png\",\".bmp\",\".gif\"]}",
        "1:/apps/image_viewer/app.epapp", "A:/mnt/epass-data/apps/image_viewer/icon.png", false));
    assert(epass_apps_register_dynamic_json(
        "bilibili",
        "{\"slug\":\"bilibili\",\"name\":\"bilibili\",\"version\":\"1.1.0\",\"needs_file\":false}",
        "0:/apps/bilibili/app.epapp", "A:/sd/apps/bilibili/icon.png", true));

    /* Deduplication: re-registering same slug or builtin slug (including fido_key) must be rejected */
    assert(!epass_apps_register_dynamic_json("bilibili", "{\"slug\":\"bilibili\"}", "1:/apps/bilibili/app.epapp", "", false));
    assert(!epass_apps_register_dynamic_json("quick_start", "{\"slug\":\"quick_start\"}", "1:/apps/qs/app.epapp", "", false));
    assert(!epass_apps_register_dynamic_json("fido_key", "{\"slug\":\"fido_key\"}", "1:/apps/fido_key/app.epapp", "", false));
    assert(!epass_apps_register_dynamic_json("nfc_wallet", "{\"slug\":\"nfc_wallet\"}", "1:/apps/nfc_wallet/app.epapp", "", false));

    assert(epass_apps_native_count() == 7);
    int vp_id = epass_apps_find_by_slug("video_player");
    int iv_id = epass_apps_find_by_slug("image_viewer");
    int bl_id = epass_apps_find_by_slug("bilibili");
    assert(vp_id == 4 && iv_id == 5 && bl_id == 6);
    assert(epass_apps_get_meta(bl_id, &m) && m.is_dynamic && m.from_sd);

    /* Extension associations route to dynamically installed .epapp apps */
    assert(epass_apps_match_extension("/sd/demo.mp4") == vp_id);
    assert(epass_apps_match_extension("MOVIE.MP4") == vp_id);
    assert(epass_apps_match_extension("/sd/pic.JPEG") == iv_id);
    assert(epass_apps_match_extension("anim.GiF") == iv_id);
    assert(epass_apps_match_extension("script.py") == EPASS_APP_NONE);
    assert(epass_apps_match_extension(NULL) == EPASS_APP_NONE);

    epass_apps_clear_dynamic();
    assert(epass_apps_native_count() == 4);

    /* Capacity check: EPASS_APP_MAX_DYNAMIC >= 32 and 12+ dynamic apps register cleanly */
    assert(EPASS_APP_MAX_DYNAMIC >= 32);
    for (int i = 0; i < 16; i++) {
        char slug[32], json[160], path[96], icon[96];
        snprintf(slug, sizeof(slug), "dyn_game_%02d", i);
        snprintf(json, sizeof(json),
                 "{\"slug\":\"%s\",\"name\":\"Game %02d\",\"version\":\"1.3.1\",\"needs_file\":false}",
                 slug, i);
        snprintf(path, sizeof(path), "1:/apps/%s/app.epapp", slug);
        snprintf(icon, sizeof(icon), "A:/mnt/epass-data/apps/%s/icon.png", slug);
        assert(epass_apps_register_dynamic_json(slug, json, path, icon, false));
        assert(epass_apps_find_by_slug(slug) == 4 + i);
    }
    assert(epass_apps_native_count() == 4 + 16);
    assert(epass_apps_get_meta(4 + 15, &m) && m.is_dynamic && strcmp(m.slug, "dyn_game_15") == 0);

    epass_apps_clear_dynamic();
    assert(epass_apps_native_count() == 4);

    printf("ALL DECOUPLED DYNAMIC APP REGISTRY & EXTENSION TESTS PASSED\n");
    return 0;
}
