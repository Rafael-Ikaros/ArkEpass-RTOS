#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "epass_apps_rtos.h"

int main(void)
{
    /* Verify exact 5 selected apps (no games, no epniccc) */
    assert(epass_apps_native_count() == 5);

    epass_app_meta_t m;
    for (int i = 0; i < epass_apps_native_count(); i++) {
        assert(epass_apps_get_meta(i, &m));
        assert(m.name && m.name[0]);
        assert(m.slug && m.slug[0]);
        assert(m.icon_lvgl_path && strncmp(m.icon_lvgl_path, "A:/root/apps/", 13) == 0);
        assert(epass_apps_find_by_slug(m.slug) == m.id);
    }
    assert(!epass_apps_get_meta(-1, &m));
    assert(!epass_apps_get_meta(5, &m));
    assert(epass_apps_find_by_slug("epniccc") == EPASS_APP_NONE);
    assert(epass_apps_find_by_slug("snake") == EPASS_APP_NONE);

    /* Extension associations (case-insensitive) */
    assert(epass_apps_match_extension("/sd/demo.mp4") == EPASS_APP_VIDEO_PLAYER);
    assert(epass_apps_match_extension("MOVIE.MP4") == EPASS_APP_VIDEO_PLAYER);

    assert(epass_apps_match_extension("/sd/pic.jpg") == EPASS_APP_IMAGE_VIEWER);
    assert(epass_apps_match_extension("/sd/pic.JPEG") == EPASS_APP_IMAGE_VIEWER);
    assert(epass_apps_match_extension("icon.PNG") == EPASS_APP_IMAGE_VIEWER);
    assert(epass_apps_match_extension("splash.bmp") == EPASS_APP_IMAGE_VIEWER);
    assert(epass_apps_match_extension("anim.GiF") == EPASS_APP_IMAGE_VIEWER);

    assert(epass_apps_match_extension("novel.txt") == EPASS_APP_EBOOK_READER);
    assert(epass_apps_match_extension("boot.LOG") == EPASS_APP_EBOOK_READER);
    assert(epass_apps_match_extension("epconfig.json") == EPASS_APP_EBOOK_READER);
    assert(epass_apps_match_extension("README.md") == EPASS_APP_EBOOK_READER);

    /* Unmatched extensions */
    assert(epass_apps_match_extension("script.py") == EPASS_APP_NONE);
    assert(epass_apps_match_extension("README") == EPASS_APP_NONE);
    assert(epass_apps_match_extension("") == EPASS_APP_NONE);
    assert(epass_apps_match_extension(NULL) == EPASS_APP_NONE);

    printf("ALL PHASE B APP REGISTRY & EXTENSION TESTS PASSED\n");
    return 0;
}
