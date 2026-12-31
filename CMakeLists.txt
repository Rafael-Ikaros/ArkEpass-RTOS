cmake_minimum_required(VERSION 3.16)
project(epass_freertos C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(EPASS_BUILD_HOST_TESTS "Build host unit tests instead of ARM firmware" OFF)
option(EPASS_BUILD_SIMULATOR "Build native PC simulator (SDL2 + FFmpeg + real ArkEpass-RTOS UI/PRTS)" OFF)
option(EPASS_EMBED_CJK_FONTS "Embed CJK OTF fonts inside firmware romfs" ON)
option(EPASS_ENABLE_MICROPYTHON "Build embedded MicroPython runtime and host" ON)
option(EPASS_BIGSCREEN_LITE "Build stripped big-screen firmware (Bambu Panel + USB Cast built-in, no PRTS/MPy/dynamic .epapp)" OFF)
set(EPASS_VERSION_STR "1.5.1" CACHE STRING "ArkEPass RTOS firmware version string")
set(EPASS_FW_TAG "" CACHE STRING "Optional firmware build tag override embedded in EPFW/EPU (empty = auto from variant & EPASS_VERSION_STR)")

if(EPASS_FW_TAG STREQUAL "" OR EPASS_FW_TAG STREQUAL "ArkEPass-RTOS-AB")
    if(EPASS_BIGSCREEN_LITE)
        set(EPASS_EFFECTIVE_FW_TAG "ArkEPass-Lite-v${EPASS_VERSION_STR}")
    else()
        set(EPASS_EFFECTIVE_FW_TAG "ArkEPass-RTOS-v${EPASS_VERSION_STR}")
    endif()
else()
    set(EPASS_EFFECTIVE_FW_TAG "${EPASS_FW_TAG}")
endif()

if(EPASS_BIGSCREEN_LITE)
    set(EPASS_ENABLE_MICROPYTHON OFF CACHE BOOL "Disabled in EPASS_BIGSCREEN_LITE" FORCE)
endif()

if(EPASS_BUILD_HOST_TESTS)
    enable_testing()
    add_executable(test_cli_shell
        tests/test_cli_shell.c
        app/cli_shell.c
    )
    target_compile_definitions(test_cli_shell PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_cli_shell PRIVATE app)
    target_compile_options(test_cli_shell PRIVATE -Wall -Wextra -Werror)
    add_test(NAME test_cli_shell COMMAND test_cli_shell)

    add_executable(test_storage
        tests/test_storage.c
        port/nand_dhara.c
        port/diskio_rtos.c
        port/syscfg.c
        port/vfs_storage.c
        third_party/dhara/dhara/error.c
        third_party/dhara/dhara/journal.c
        third_party/dhara/dhara/map.c
        third_party/fatfs/source/ff.c
        third_party/fatfs/source/ffunicode.c
    )
    target_compile_definitions(test_storage PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_storage PRIVATE
        include
        port
        third_party/dhara/include
        third_party/fatfs/source
    )
    target_compile_options(test_storage PRIVATE
        -Wall -Wextra -Wno-unused-parameter -Werror
        -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h
    )
    set_source_files_properties(
        third_party/dhara/dhara/map.c
        third_party/dhara/dhara/journal.c
        third_party/fatfs/source/ff.c
        third_party/fatfs/source/ffunicode.c
        PROPERTIES COMPILE_OPTIONS "-Wno-sign-compare;-Wno-error"
    )
    add_test(NAME test_storage COMMAND test_storage)

    set(EPASS_ARCH_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass_shared/src")
    add_executable(test_vdec_demux
        tests/test_vdec_demux.c
        port/mp4_demux_rtos.c
        ${EPASS_ARCH_SRC}/vdec/f1base.c
        ${EPASS_ARCH_SRC}/vdec/bitreader.c
        ${EPASS_ARCH_SRC}/vdec/nalu.c
        ${EPASS_ARCH_SRC}/vdec/h264_parser.c
        ${EPASS_ARCH_SRC}/vdec/h264_dpb.c
    )
    target_compile_definitions(test_vdec_demux PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_vdec_demux PRIVATE
        ${EPASS_ARCH_SRC}
    )
    target_compile_options(test_vdec_demux PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_vdec_demux COMMAND test_vdec_demux WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(test_usb_mtp
        tests/test_usb_mtp.c
        port/usb_mtp_responder.c
    )
    target_compile_definitions(test_usb_mtp PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_usb_mtp PRIVATE port)
    target_compile_options(test_usb_mtp PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_usb_mtp COMMAND test_usb_mtp)

    add_executable(test_usb_epm
        tests/test_usb_epm.c
        port/usb_epm_responder.c
    )
    target_compile_definitions(test_usb_epm PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_usb_epm PRIVATE port)
    target_compile_options(test_usb_epm PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_usb_epm COMMAND test_usb_epm)

    file(GLOB_RECURSE MPY_HOST_SRCS CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/py/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/extmod/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/shared/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/port/embed_util.c
    )
    add_executable(test_mpy_embed
        tests/test_mpy_embed.c
        port/mpy_embed/mod_epass.c
        port/mpy_embed/mphalport_epass.c
        ${MPY_HOST_SRCS}
    )
    target_compile_definitions(test_mpy_embed PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_mpy_embed PRIVATE
        port/mpy_embed
        port/mpy_embed/generated
        port/mpy_embed/generated/port
    )
    target_compile_options(test_mpy_embed PRIVATE -O2 -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
    target_link_libraries(test_mpy_embed PRIVATE m)
    add_test(NAME test_mpy_embed COMMAND test_mpy_embed)

    add_executable(test_boot_splash
        tests/test_boot_splash.c
        port/boot_splash.c
    )
    target_compile_definitions(test_boot_splash PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_boot_splash PRIVATE port)
    target_compile_options(test_boot_splash PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_boot_splash COMMAND test_boot_splash)

    add_executable(test_phase_a
        tests/test_phase_a.c
        bsp/suniv/bsp_lradc.c
        bsp/suniv/bsp_disp.c
        bsp/suniv/bsp_cedrus.c
    )
    target_compile_definitions(test_phase_a PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_phase_a PRIVATE bsp/suniv port)
    target_compile_options(test_phase_a PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_phase_a COMMAND test_phase_a)

    add_executable(test_hal_apps
        tests/test_hal_apps.c
        port/epass_apps/app_launcher_rtos.c
        ${EPASS_ARCH_SRC}/utils/cJSON.c
    )
    target_compile_definitions(test_hal_apps PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_hal_apps PRIVATE port/epass_apps ${EPASS_ARCH_SRC})
    target_compile_options(test_hal_apps PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_hal_apps COMMAND test_hal_apps)

    add_executable(test_phase_c
        tests/test_phase_c.c
        port/boot_splash.c
        port/soft_clock.c
        port/operator_catalog.c
        port/screenshot_rtos.c
    )
    target_compile_definitions(test_phase_c PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_phase_c PRIVATE port)
    target_compile_options(test_phase_c PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_phase_c COMMAND test_phase_c)

    add_test(NAME test_pack_images
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pack_images.py)

    add_executable(test_bootctrl
        tests/test_bootctrl.c
        port/bootctrl.c
        port/syscfg.c
    )
    target_compile_definitions(test_bootctrl PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_bootctrl PRIVATE include port)
    target_compile_options(test_bootctrl PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_bootctrl COMMAND test_bootctrl)

    add_executable(test_power_gov
        tests/test_power_gov.c
        port/power_gov.c
    )
    target_compile_definitions(test_power_gov PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_power_gov PRIVATE port)
    target_compile_options(test_power_gov PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_power_gov COMMAND test_power_gov)

    add_test(NAME test_ota_container
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ota_container.py)

    add_executable(test_v110_apps
        tests/test_v110_apps.c
        port/epass_apps/epapp_loader.c
        port/epass_apps/bambu_proto.c
        port/syscfg.c
        ${EPASS_ARCH_SRC}/utils/cJSON.c
    )
    target_compile_definitions(test_v110_apps PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_v110_apps PRIVATE
        port
        port/epass_apps
        ${EPASS_ARCH_SRC}
    )
    target_compile_options(test_v110_apps PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_v110_apps COMMAND test_v110_apps)

    set(NEXT_UI_HOST_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/drm_app_neo/src")
    add_executable(test_next_operators
        tests/test_next_operators.c
        ${NEXT_UI_HOST_SRC}/prts/operators.c
        ${NEXT_UI_HOST_SRC}/utils/misc.c
        ${NEXT_UI_HOST_SRC}/utils/uuid.c
        ${EPASS_ARCH_SRC}/utils/cJSON.c
    )
    target_compile_definitions(test_next_operators PRIVATE
        EPASS_HOST_TEST
        USE_360_640_SCREEN=1
        EPASS_PLATFORM_F1C=1
        PATH_MAX=256
    )
    target_include_directories(test_next_operators PRIVATE
        tests/host_stubs
        port/next_ui/compat
        ${NEXT_UI_HOST_SRC}
        ${EPASS_ARCH_SRC}
        /usr/include/libdrm
    )
    target_compile_options(test_next_operators PRIVATE -Wall -Wextra -Wno-unused-parameter)
    add_test(NAME test_next_operators COMMAND test_next_operators WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    file(GLOB MBEDTLS_HOST_SRCS CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library/*.c
    )
    add_executable(test_fido_key
        tests/test_fido_key.c
        app/cli_shell.c
        port/fido/fido_argon2.c
        port/fido/fido_cbor.c
        port/fido/fido_vault.c
        port/fido/fido_ctap.c
        port/fido/fido_passvault.c
        ${MBEDTLS_HOST_SRCS}
    )
    target_compile_definitions(test_fido_key PRIVATE
        EPASS_HOST_TEST
        "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
    )
    target_include_directories(test_fido_key PRIVATE
        app
        port
        port/fido
        third_party/mbedtls/include
        third_party/mbedtls/library
    )
    target_compile_options(test_fido_key PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    set_source_files_properties(
        ${MBEDTLS_HOST_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-sign-compare;-Wno-unused-function;-Wno-implicit-fallthrough;-Wno-error"
    )
    add_test(NAME test_fido_key COMMAND test_fido_key)

    add_executable(test_nt3h_ndef
        tests/test_nt3h_ndef.c
        port/epass_apps/nt3h_ndef.c
        ${EPASS_ARCH_SRC}/utils/cJSON.c
    )
    target_compile_definitions(test_nt3h_ndef PRIVATE EPASS_HOST_TEST)
    target_include_directories(test_nt3h_ndef PRIVATE
        port/epass_apps
        ${EPASS_ARCH_SRC}
    )
    target_compile_options(test_nt3h_ndef PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    add_test(NAME test_nt3h_ndef COMMAND test_nt3h_ndef)

    add_executable(test_fbdraw_barcode
        tests/test_fbdraw_barcode.c
        ${NEXT_UI_HOST_SRC}/render/fbdraw.c
        ${NEXT_UI_HOST_SRC}/utils/code128.c
    )
    target_compile_definitions(test_fbdraw_barcode PRIVATE
        EPASS_HOST_TEST
        LV_CONF_INCLUDE_SIMPLE=1
        USE_360_640_SCREEN=1
        EPASS_PLATFORM_F1C=1
        PATH_MAX=256
    )
    target_include_directories(test_fbdraw_barcode PRIVATE
        sim/inc
        port
        port/next_ui/compat
        ${NEXT_UI_HOST_SRC}
        ${EPASS_ARCH_SRC}
        third_party
        third_party/lvgl
    )
    target_compile_options(test_fbdraw_barcode PRIVATE -Wall -Wextra -Wno-unused-parameter -Werror)
    set_source_files_properties(
        ${NEXT_UI_HOST_SRC}/utils/code128.c
        PROPERTIES COMPILE_OPTIONS "-Wno-implicit-fallthrough"
    )
    add_test(NAME test_fbdraw_barcode COMMAND test_fbdraw_barcode)
    return()
endif()

if(EPASS_BUILD_SIMULATOR)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SIM_PKGS REQUIRED sdl2 libavformat libavcodec libswscale libavutil)

    set(FT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/freetype")
    set(EPASS_ARCH_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass_shared/src")
    set(EPASS_ARCH_INC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass_shared/include")
    set(NEXT_UI_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/drm_app_neo/src")
    set(EPASS_APPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass-applications")

    add_library(freetype_sim STATIC
        ${FT_DIR}/src/autofit/autofit.c
        ${FT_DIR}/src/base/ftbase.c
        ${FT_DIR}/src/base/ftbbox.c
        ${FT_DIR}/src/base/ftbitmap.c
        ${FT_DIR}/src/base/ftdebug.c
        ${FT_DIR}/src/base/ftgasp.c
        ${FT_DIR}/src/base/ftglyph.c
        ${FT_DIR}/src/base/ftinit.c
        ${FT_DIR}/src/base/ftmm.c
        ${FT_DIR}/src/base/ftstroke.c
        ${FT_DIR}/src/base/ftsynth.c
        ${FT_DIR}/src/cache/ftcache.c
        ${FT_DIR}/src/cff/cff.c
        ${FT_DIR}/src/gzip/ftgzip.c
        ${FT_DIR}/src/psaux/psaux.c
        ${FT_DIR}/src/pshinter/pshinter.c
        ${FT_DIR}/src/psnames/psnames.c
        ${FT_DIR}/src/sfnt/sfnt.c
        ${FT_DIR}/src/smooth/smooth.c
        ${FT_DIR}/src/truetype/truetype.c
    )
    target_include_directories(freetype_sim PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/port/ft_config
        ${FT_DIR}/include
    )
    target_compile_definitions(freetype_sim PRIVATE
        FT2_BUILD_LIBRARY
        "FT_CONFIG_MODULES_H=<ftmodule.h>"
    )
    target_compile_options(freetype_sim PRIVATE
        -O2 -Wno-sign-compare -Wno-unused-function -Wno-unused-but-set-variable
        -Wno-shift-negative-value -Wno-implicit-fallthrough
    )

    set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/sim/lv_conf_sim.h" CACHE PATH "lv_conf.h path" FORCE)
    set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "Build LVGL examples" FORCE)
    set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "Build LVGL demos" FORCE)
    set(CONFIG_LV_USE_FREETYPE OFF CACHE BOOL "Disable LVGL find_package(Freetype)" FORCE)
    set(LV_FETCH_DEPENDENCIES OFF CACHE BOOL "Never fetch deps" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl ${CMAKE_CURRENT_BINARY_DIR}/lvgl-sim-build)
    target_include_directories(lvgl PUBLIC
        ${FT_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/sim/inc
    )
    target_link_libraries(lvgl PUBLIC freetype_sim pthread)
    target_compile_definitions(lvgl PRIVATE FT2_BUILD_LIBRARY)
    target_compile_options(lvgl PRIVATE -O2)

    file(GLOB MBEDTLS_SIM_SRCS CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library/*.c
    )
    add_library(mbedtls_sim STATIC ${MBEDTLS_SIM_SRCS})
    target_include_directories(mbedtls_sim PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library
        ${CMAKE_CURRENT_SOURCE_DIR}/port
    )
    target_compile_definitions(mbedtls_sim PUBLIC
        "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
    )
    target_compile_options(mbedtls_sim PRIVATE
        -O2 -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-implicit-fallthrough
    )

    set(SPLASH_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(SPLASH_LOGO_ZLIB "${SPLASH_GEN_DIR}/boot_logo.zlib")
    set(SPLASH_DEFAULTS_H "${SPLASH_GEN_DIR}/boot_splash_defaults.h")
    add_custom_command(
        OUTPUT ${SPLASH_LOGO_ZLIB} ${SPLASH_DEFAULTS_H}
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_splash_blobs.py
                --logo-bmp ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/logo.bmp
                --splash-txt ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/splash.txt
                --out-dir ${SPLASH_GEN_DIR}
        DEPENDS
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_splash_blobs.py
                ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/logo.bmp
                ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/splash.txt
        COMMENT "Generating compressed Buildroot boot logo blob for simulator"
    )
    add_custom_target(epass_splash_blobs DEPENDS ${SPLASH_LOGO_ZLIB} ${SPLASH_DEFAULTS_H})

    add_executable(arkepass-sim
        sim/sim_main.c
        sim/sim_freertos.c
        sim/sim_bsp_disp.c
        sim/sim_mediaplayer.c
        sim/sim_vfs_fatfs.c
        sim/sim_bsp_stubs.c

        port/bootctrl.c
        port/syscfg.c
        port/romfs_assets.c
        port/romfs_blobs.S
        port/boot_splash.c
        port/soft_clock.c
        port/lv_fs_epass.c
        port/timer_rtos.c
        port/settings_rtos.c
        port/key_rtos.c
        port/operator_catalog.c
        port/drm_warpper_rtos.c
        port/ui_host.c
        port/epass_shims_rtos.c
        port/next_ui/ui_plane_next.c
        port/next_ui/ui_services_next.c
        port/next_ui/ui_backend_next.c
        port/next_ui/filemanager_next.c
        port/next_ui/screen_manager_next.c
        port/next_ui/screen_shell_next.c
        port/next_ui/ui_status_bar_next.c

        port/epass_apps/hal_freertos.c
        port/epass_apps/app_launcher_rtos.c
        port/epass_apps/quick_start_next.c
        port/epass_apps/sysmaint_next.c
        port/epass_apps/firstboot_hw_wizard.c
        port/epass_apps/fido_key_rtos.c
        port/epass_apps/nt3h_ndef.c
        port/epass_apps/nfc_wallet_rtos.c
        port/fido/fido_argon2.c
        port/fido/fido_cbor.c
        port/fido/fido_vault.c
        port/fido/fido_ctap.c
        port/fido/fido_passvault.c

        ${EPASS_ARCH_SRC}/utils/cJSON.c
        ${EPASS_ARCH_SRC}/utils/spsc_queue.c
        ${NEXT_UI_SRC}/utils/misc.c
        ${NEXT_UI_SRC}/utils/uuid.c
        ${NEXT_UI_SRC}/utils/respath.c
        ${NEXT_UI_SRC}/utils/code128.c
        ${NEXT_UI_SRC}/utils/imgscale.c
        ${NEXT_UI_SRC}/utils/cacheassets.c
        ${NEXT_UI_SRC}/ui/ui_theme.c
        ${NEXT_UI_SRC}/ui/font_registry.c
        ${NEXT_UI_SRC}/ui_screens/handoff.c
        ${NEXT_UI_SRC}/ui_screens/styles.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_common.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_mainmenu.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_oplist.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_applist.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_filemanager.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_settings.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_sysinfo.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_displayimg.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_spinner.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_warning.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_confirm.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_usbselect.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_maintain.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_clock.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_lockhint.c
        ${NEXT_UI_SRC}/render/layer_animation.c
        ${NEXT_UI_SRC}/render/fbdraw.c
        ${NEXT_UI_SRC}/overlay/overlay.c
        ${NEXT_UI_SRC}/overlay/opinfo.c
        ${NEXT_UI_SRC}/overlay/transitions.c
        ${NEXT_UI_SRC}/overlay/pass_cards.c
        ${NEXT_UI_SRC}/overlay/pass_theme.c
        ${NEXT_UI_SRC}/overlay/pass_stage.c
        ${NEXT_UI_SRC}/overlay/pass_signal.c
        ${NEXT_UI_SRC}/overlay/pass_celestial.c
        ${NEXT_UI_SRC}/overlay/pass_verdict.c
        ${NEXT_UI_SRC}/overlay/pass_eva.c
        ${NEXT_UI_SRC}/prts/operators.c
        ${NEXT_UI_SRC}/prts/prts.c
    )
    add_dependencies(arkepass-sim epass_splash_blobs)
    target_include_directories(arkepass-sim PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/sim
        ${CMAKE_CURRENT_SOURCE_DIR}/sim/inc
        ${SPLASH_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
        ${CMAKE_CURRENT_SOURCE_DIR}/port
        ${CMAKE_CURRENT_SOURCE_DIR}/port/fido
        ${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps
        ${EPASS_APPS_DIR}
        ${EPASS_APPS_DIR}/hal/include
        ${CMAKE_CURRENT_SOURCE_DIR}/port/wifi
        ${CMAKE_CURRENT_SOURCE_DIR}/app
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dhara/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fatfs/source
        ${CMAKE_CURRENT_SOURCE_DIR}/port/next_ui/compat
        ${NEXT_UI_SRC}
        ${NEXT_UI_SRC}/ui_screens
        ${EPASS_ARCH_SRC}
        ${EPASS_ARCH_SRC}/ui_screens
        ${EPASS_ARCH_INC}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${SIM_PKGS_INCLUDE_DIRS}
    )
    target_compile_definitions(arkepass-sim PRIVATE
        EPASS_SIMULATOR=1
        EPASS_EMBED_CJK_FONTS=1
        PATH_MAX=256
        FONT_REGISTRY_DIR="A:/usr/share/fonts/epass"
        FONT_BODY_PATH="A:/usr/share/fonts/epass/SourceHanSansSC-Regular.otf"
        FONT_TITLE_PATH="A:/usr/share/fonts/epass/SourceHanSerifSC-Heavy.otf"
        HAVE_V4L2_VDEC=1
        USE_360_640_SCREEN=1
        EPASS_PLATFORM_F1C=1
        EPASS_MENU_ROW_CACHE=0
        EPASS_GIT_TAG="Simulator"
        EPASS_GIT_VERSION="SIM"
        EPASS_VERSION_STR="${EPASS_VERSION_STR}"
        RES_SUBDIR="res"
        STBI_NO_THREAD_LOCALS
    )
    set_source_files_properties(
        port/next_ui/screen_manager_next.c
        port/next_ui/screen_shell_next.c
        port/next_ui/ui_status_bar_next.c
        ${NEXT_UI_SRC}/ui/ui_theme.c
        ${NEXT_UI_SRC}/ui_screens/handoff.c
        ${NEXT_UI_SRC}/ui_screens/styles.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_common.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_mainmenu.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_oplist.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_applist.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_filemanager.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_settings.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_sysinfo.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_displayimg.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_spinner.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_warning.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_confirm.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_usbselect.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_maintain.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_clock.c
        ${NEXT_UI_SRC}/ui_screens/screens/screen_lockhint.c
        PROPERTIES COMPILE_DEFINITIONS EPASS_RUNTIME_UI_SCALE=1
    )
    target_compile_options(arkepass-sim PRIVATE
        $<$<COMPILE_LANGUAGE:C>:-O2;-g;-Wall;-Wno-unused-parameter;-Wno-sign-compare;-Wno-unused-function;-Wno-format-truncation;-include;${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h>
        $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${CMAKE_CURRENT_SOURCE_DIR};-Wa,-I${CMAKE_CURRENT_BINARY_DIR}>
    )
    target_link_libraries(arkepass-sim PRIVATE
        lvgl
        freetype_sim
        mbedtls_sim
        ${SIM_PKGS_LIBRARIES}
        pthread
        m
        dl
    )
    target_link_options(arkepass-sim PRIVATE
        -Wl,--wrap=fopen
        -Wl,--wrap=open
        -Wl,--wrap=open64
        -Wl,--wrap=opendir
        -Wl,--wrap=stat
        -Wl,--wrap=access
    )
    return()
endif()

set(FREERTOS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/FreeRTOS-Kernel")
set(FT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/freetype")
set(EPASS_ARCH_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass_shared/src")
set(EPASS_ARCH_INC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass_shared/include")
set(NEXT_UI_SRC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/drm_app_neo/src")

add_library(freetype_rtos STATIC
    ${FT_DIR}/src/autofit/autofit.c
    ${FT_DIR}/src/base/ftbase.c
    ${FT_DIR}/src/base/ftbbox.c
    ${FT_DIR}/src/base/ftbitmap.c
    ${FT_DIR}/src/base/ftdebug.c
    ${FT_DIR}/src/base/ftgasp.c
    ${FT_DIR}/src/base/ftglyph.c
    ${FT_DIR}/src/base/ftinit.c
    ${FT_DIR}/src/base/ftmm.c
    ${FT_DIR}/src/base/ftstroke.c
    ${FT_DIR}/src/base/ftsynth.c
    ${FT_DIR}/src/cache/ftcache.c
    ${FT_DIR}/src/cff/cff.c
    ${FT_DIR}/src/gzip/ftgzip.c
    ${FT_DIR}/src/psaux/psaux.c
    ${FT_DIR}/src/pshinter/pshinter.c
    ${FT_DIR}/src/psnames/psnames.c
    ${FT_DIR}/src/sfnt/sfnt.c
    ${FT_DIR}/src/smooth/smooth.c
    ${FT_DIR}/src/truetype/truetype.c
)
target_include_directories(freetype_rtos PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/port/ft_config
    ${FT_DIR}/include
)
target_compile_definitions(freetype_rtos PRIVATE
    FT2_BUILD_LIBRARY
    "FT_CONFIG_MODULES_H=<ftmodule.h>"
)
target_compile_options(freetype_rtos PRIVATE
    -Os -ffunction-sections -fdata-sections
    -Wno-sign-compare -Wno-unused-function -Wno-unused-but-set-variable
    -Wno-shift-negative-value -Wno-implicit-fallthrough
)

set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/port/lv_conf.h" CACHE PATH "lv_conf.h path" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "Build LVGL examples" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "Build LVGL demos" FORCE)
set(CONFIG_LV_USE_FREETYPE OFF CACHE BOOL "Disable LVGL find_package(Freetype)" FORCE)
set(LV_FETCH_DEPENDENCIES OFF CACHE BOOL "Never fetch deps" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl ${CMAKE_CURRENT_BINARY_DIR}/lvgl-build)
target_include_directories(lvgl PUBLIC
    ${FT_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926
    ${FREERTOS_DIR}/include
)
target_link_libraries(lvgl PUBLIC freetype_rtos)
target_compile_definitions(lvgl PRIVATE FT2_BUILD_LIBRARY)
target_compile_options(lvgl PRIVATE -Os -ffunction-sections -fdata-sections)

# ---- LwIP 2.2.1 (NO_SYS=1) static library ----
set(LWIP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lwip")
add_library(lwip_rtos STATIC
    ${LWIP_DIR}/src/core/altcp.c
    ${LWIP_DIR}/src/core/altcp_alloc.c
    ${LWIP_DIR}/src/core/altcp_tcp.c
    ${LWIP_DIR}/src/core/def.c
    ${LWIP_DIR}/src/core/dns.c
    ${LWIP_DIR}/src/core/inet_chksum.c
    ${LWIP_DIR}/src/core/init.c
    ${LWIP_DIR}/src/core/ip.c
    ${LWIP_DIR}/src/core/mem.c
    ${LWIP_DIR}/src/core/memp.c
    ${LWIP_DIR}/src/core/netif.c
    ${LWIP_DIR}/src/core/pbuf.c
    ${LWIP_DIR}/src/core/raw.c
    ${LWIP_DIR}/src/core/stats.c
    ${LWIP_DIR}/src/core/sys.c
    ${LWIP_DIR}/src/core/tcp.c
    ${LWIP_DIR}/src/core/tcp_in.c
    ${LWIP_DIR}/src/core/tcp_out.c
    ${LWIP_DIR}/src/core/timeouts.c
    ${LWIP_DIR}/src/core/udp.c
    ${LWIP_DIR}/src/core/ipv4/dhcp.c
    ${LWIP_DIR}/src/core/ipv4/etharp.c
    ${LWIP_DIR}/src/core/ipv4/icmp.c
    ${LWIP_DIR}/src/core/ipv4/ip4.c
    ${LWIP_DIR}/src/core/ipv4/ip4_addr.c
    ${LWIP_DIR}/src/core/ipv4/ip4_frag.c
    ${LWIP_DIR}/src/netif/ethernet.c
)
target_include_directories(lwip_rtos PUBLIC
    ${LWIP_DIR}/src/include
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
)
target_compile_definitions(lwip_rtos PUBLIC
    $<$<BOOL:${EPASS_BIGSCREEN_LITE}>:EPASS_BIGSCREEN_LITE=1>
)
target_compile_options(lwip_rtos PRIVATE -Os -ffunction-sections -fdata-sections -Wno-unused-parameter -Wno-sign-compare -Wno-address)

# ---- CherryUSB v1.6.1 (MUSB suniv + CDC + HID + RNDIS + MSC + DHCP server) ----
set(CUSB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/CherryUSB")
add_library(cherryusb_rtos STATIC
    ${CUSB_DIR}/core/usbd_core.c
    port/usb_dc_musb_suniv.c
    ${CUSB_DIR}/osal/usb_osal_freertos.c
    ${CUSB_DIR}/class/cdc/usbd_cdc_acm.c
    ${CUSB_DIR}/class/hid/usbd_hid.c
    ${CUSB_DIR}/class/msc/usbd_msc.c
    ${CUSB_DIR}/class/wireless/usbd_rndis.c
)
target_include_directories(cherryusb_rtos PUBLIC
    ${CUSB_DIR}/common
    ${CUSB_DIR}/core
    ${CUSB_DIR}/osal
    ${CUSB_DIR}/class/cdc
    ${CUSB_DIR}/class/hid
    ${CUSB_DIR}/class/msc
    ${CUSB_DIR}/class/mtp
    ${CUSB_DIR}/class/wireless
    ${CUSB_DIR}/port/musb
    ${CUSB_DIR}/third_party/dhcp-server
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926
    ${FREERTOS_DIR}/include
)
target_link_libraries(cherryusb_rtos PUBLIC lwip_rtos)
target_compile_options(cherryusb_rtos PRIVATE -Os -ffunction-sections -fdata-sections -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-discarded-qualifiers)

# ---- Slim mbedTLS 2.28 LTS (TLS 1.2 client for on-device Bilibili) ----
file(GLOB MBEDTLS_ARM_SRCS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library/*.c
)
add_library(mbedtls_rtos STATIC ${MBEDTLS_ARM_SRCS})
target_include_directories(mbedtls_rtos PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library
    ${CMAKE_CURRENT_SOURCE_DIR}/port
)
target_compile_definitions(mbedtls_rtos PUBLIC
    "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
)
target_compile_options(mbedtls_rtos PRIVATE
    -Os -ffunction-sections -fdata-sections -mlong-calls -fno-common
    -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-implicit-fallthrough
)

# ---- MicroPython v1.24.1 embed + epass module (optional) ----
if(EPASS_ENABLE_MICROPYTHON)
    file(GLOB_RECURSE MPY_ARM_SRCS CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/py/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/extmod/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/shared/*.c
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/port/embed_util.c
    )
    add_library(mpy_rtos STATIC
        ${MPY_ARM_SRCS}
        port/mpy_embed/mod_epass.c
        port/mpy_embed/mphalport_epass.c
    )
    target_include_directories(mpy_rtos PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated
        ${CMAKE_CURRENT_SOURCE_DIR}/port/mpy_embed/generated/port
    )
    target_compile_options(mpy_rtos PRIVATE -Os -ffunction-sections -fdata-sections -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-function)
endif()

# ---- Phase B: 5 Selected Upstream epass-applications (isolated static libs) ----
set(EPASS_APPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/epass-applications")
set(EPASS_APPS_COMMON_INC
    ${EPASS_APPS_DIR}
    ${EPASS_APPS_DIR}/hal/include
    ${EPASS_APPS_DIR}/applications/common/epass_game/include
    ${CMAKE_CURRENT_SOURCE_DIR}/port/compat_inc
    ${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dhara/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fatfs/source
    ${FREERTOS_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lvgl
    ${CMAKE_CURRENT_SOURCE_DIR}/port/next_ui/compat
    ${NEXT_UI_SRC}
    ${NEXT_UI_SRC}/ui_screens
    ${EPASS_ARCH_SRC}
)
if(EPASS_BIGSCREEN_LITE)
    set(EPASS_APPS_COMMON_DEFS
        EPASS_BIGSCREEN_LITE=1
        PATH_MAX=256
        FONT_REGISTRY_DIR="A:/usr/share/fonts/epass"
        FONT_BODY_PATH="A:/usr/share/fonts/epass/SourceHanSansSC-Regular.otf"
        FONT_TITLE_PATH="A:/usr/share/fonts/epass/SourceHanSansSC-Regular.otf"
    )
else()
    set(EPASS_APPS_COMMON_DEFS
        PATH_MAX=256
        FONT_REGISTRY_DIR="A:/usr/share/fonts/epass"
        FONT_BODY_PATH="A:/usr/share/fonts/epass/SourceHanSansSC-Regular.otf"
        FONT_TITLE_PATH="A:/usr/share/fonts/epass/SourceHanSerifSC-Heavy.otf"
    )
endif()
set(EPASS_APPS_COMMON_OPTS -Os -ffunction-sections -fdata-sections -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-format-truncation)

if(EPASS_BIGSCREEN_LITE)
    add_library(epass_apps_platform STATIC
        port/epass_apps/hal_freertos.c
    )
else()
    add_library(epass_apps_platform STATIC
        port/epass_apps/hal_freertos.c
        port/epass_apps/vp_mediaplayer_rtos.c
        port/epass_apps/game_platform_rtos.c
        ${EPASS_APPS_DIR}/applications/common/epass_game/src/game_draw.c
    )
    set_source_files_properties(
        ${EPASS_APPS_DIR}/applications/common/epass_game/src/game_draw.c
        PROPERTIES COMPILE_DEFINITIONS game_monotonic_ms=epass_game_draw_monotonic_ms_unused
    )
endif()
target_compile_definitions(epass_apps_platform PRIVATE ${EPASS_APPS_COMMON_DEFS})
target_include_directories(epass_apps_platform PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_options(epass_apps_platform PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_apps_platform PRIVATE lvgl)

set(EPASS_DYN_APP_OPTS ${EPASS_APPS_COMMON_OPTS} -mlong-calls -fno-common)

# ---- Built-in Essential Core Apps ----
add_library(epass_app_system_maintenance STATIC
    port/epass_apps/sysmaint_next.c
    port/epass_apps/firstboot_hw_wizard.c
)
target_include_directories(epass_app_system_maintenance PRIVATE
    ${EPASS_APPS_COMMON_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/port/next_ui/compat
    ${NEXT_UI_SRC}
    ${EPASS_ARCH_SRC}
    ${EPASS_ARCH_INC}
)
target_compile_definitions(epass_app_system_maintenance PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    PATH_MAX=256
    USE_360_640_SCREEN=1
    EPASS_PLATFORM_F1C=1
)
target_compile_options(epass_app_system_maintenance PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_system_maintenance PRIVATE lvgl epass_apps_platform)

if(EPASS_BIGSCREEN_LITE)
    add_library(epass_app_usb_cast STATIC
        port/epass_apps/usb_cast_rtos.c
    )
    target_include_directories(epass_app_usb_cast PRIVATE ${EPASS_APPS_COMMON_INC})
    target_compile_definitions(epass_app_usb_cast PRIVATE
        ${EPASS_APPS_COMMON_DEFS}
        USE_360_640_SCREEN=1
        EPASS_PLATFORM_F1C=1
    )
    target_compile_options(epass_app_usb_cast PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
    target_link_libraries(epass_app_usb_cast PRIVATE lvgl epass_apps_platform)

    add_library(epass_app_bambu_panel STATIC
        port/epass_apps/bambu_proto.c
        port/epass_apps/bambu_panel_rtos.c
    )
    target_include_directories(epass_app_bambu_panel PRIVATE
        ${EPASS_APPS_COMMON_INC}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include
    )
    target_compile_definitions(epass_app_bambu_panel PRIVATE
        ${EPASS_APPS_COMMON_DEFS}
        USE_360_640_SCREEN=1
        EPASS_PLATFORM_F1C=1
        "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
    )
    target_compile_options(epass_app_bambu_panel PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
    target_link_libraries(epass_app_bambu_panel PRIVATE lvgl epass_apps_platform mbedtls_rtos)

    add_library(epass_apps_hal STATIC
        port/epass_apps/app_launcher_rtos.c
    )
    target_compile_definitions(epass_apps_hal PRIVATE ${EPASS_APPS_COMMON_DEFS})
    target_include_directories(epass_apps_hal PRIVATE ${EPASS_APPS_COMMON_INC})
    target_compile_options(epass_apps_hal PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
    target_link_libraries(epass_apps_hal PUBLIC
        lvgl
        epass_app_system_maintenance
        epass_app_bambu_panel
        epass_app_usb_cast
        epass_apps_platform
    )
else()
add_library(epass_app_quick_start STATIC
    port/epass_apps/quick_start_next.c
)
target_include_directories(epass_app_quick_start PRIVATE
    ${EPASS_APPS_COMMON_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/port/next_ui/compat
    ${NEXT_UI_SRC}
    ${EPASS_ARCH_SRC}
    ${EPASS_ARCH_INC}
)
target_compile_definitions(epass_app_quick_start PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    PATH_MAX=256
    USE_360_640_SCREEN=1
    EPASS_PLATFORM_F1C=1
)
target_compile_options(epass_app_quick_start PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_quick_start PRIVATE lvgl epass_apps_platform)

# ---- 6 Decoupled Dynamic ".epapp" Optional Native App Modules ----
set(EPAPP_OUT_ROOT "${CMAKE_CURRENT_BINARY_DIR}/images/apps")
set(EPAPP_REL_ELFS "")
set(EPAPP_PKG_OUTPUTS "")

add_library(epass_app_image_viewer_obj OBJECT
    ${EPASS_APPS_DIR}/applications/image_viewer/src/main.c
    ${EPASS_APPS_DIR}/applications/image_viewer/src/ui/ui.c
    ${EPASS_APPS_DIR}/applications/image_viewer/src/viewer/gallery.c
)
target_include_directories(epass_app_image_viewer_obj PRIVATE ${EPASS_APPS_DIR}/applications/image_viewer/src ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_image_viewer_obj PRIVATE ${EPASS_APPS_COMMON_DEFS} main=app_image_viewer_main)
target_compile_options(epass_app_image_viewer_obj PRIVATE ${EPASS_DYN_APP_OPTS})
target_link_libraries(epass_app_image_viewer_obj PRIVATE lvgl)

add_library(epass_app_ebook_reader_obj OBJECT
    ${EPASS_APPS_DIR}/applications/ebook_reader/src/main.c
    ${EPASS_APPS_DIR}/applications/ebook_reader/src/reader/reader.c
    ${EPASS_APPS_DIR}/applications/ebook_reader/src/ui/ui.c
)
target_include_directories(epass_app_ebook_reader_obj PRIVATE ${EPASS_APPS_DIR}/applications/ebook_reader/src ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_ebook_reader_obj PRIVATE ${EPASS_APPS_COMMON_DEFS} main=app_ebook_reader_main)
target_compile_options(epass_app_ebook_reader_obj PRIVATE ${EPASS_DYN_APP_OPTS})
target_link_libraries(epass_app_ebook_reader_obj PRIVATE lvgl)

add_library(epass_app_video_player_obj OBJECT
    ${EPASS_APPS_DIR}/applications/video_player/src/main.c
    ${EPASS_APPS_DIR}/applications/video_player/src/ui/ui.c
)
target_include_directories(epass_app_video_player_obj PRIVATE ${EPASS_APPS_DIR}/applications/video_player/src ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_video_player_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    main=app_video_player_main
    mediaplayer_init=vp_mp_init
    mediaplayer_destroy=vp_mp_destroy
    mediaplayer_play_video=vp_mp_play_video
    mediaplayer_stop=vp_mp_stop
    mediaplayer_get_status=vp_mp_get_status
    mediaplayer_set_paused=vp_mp_set_paused
    mediaplayer_get_paused=vp_mp_get_paused
    mediaplayer_seek_ms=vp_mp_seek_ms
    mediaplayer_set_rotation=vp_mp_set_rotation
    mediaplayer_get_rotation=vp_mp_get_rotation
    mediaplayer_get_position_ms=vp_mp_get_position_ms
    mediaplayer_get_duration_ms=vp_mp_get_duration_ms
)
target_compile_options(epass_app_video_player_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_video_player_obj PRIVATE lvgl)

add_library(epass_app_pc_monitor_obj OBJECT
    port/epass_apps/pc_monitor_rtos.c
)
target_include_directories(epass_app_pc_monitor_obj PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_pc_monitor_obj PRIVATE ${EPASS_APPS_COMMON_DEFS} USE_360_640_SCREEN=1 EPASS_PLATFORM_F1C=1)
target_compile_options(epass_app_pc_monitor_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_pc_monitor_obj PRIVATE lvgl)

add_library(epass_app_usb_cast_obj OBJECT
    port/epass_apps/usb_cast_rtos.c
)
target_include_directories(epass_app_usb_cast_obj PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_usb_cast_obj PRIVATE ${EPASS_APPS_COMMON_DEFS} USE_360_640_SCREEN=1 EPASS_PLATFORM_F1C=1)
target_compile_options(epass_app_usb_cast_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_usb_cast_obj PRIVATE lvgl)

add_library(epass_app_lilith_pet_obj OBJECT
    port/epass_apps/lilith_pet_rtos.c
)
target_include_directories(epass_app_lilith_pet_obj PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_lilith_pet_obj PRIVATE ${EPASS_APPS_COMMON_DEFS} USE_360_640_SCREEN=1 EPASS_PLATFORM_F1C=1)
target_compile_options(epass_app_lilith_pet_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_lilith_pet_obj PRIVATE lvgl)

add_library(epass_app_gal_launcher_obj OBJECT
    port/epass_apps/gal_launcher/gal_launcher.c
    port/epass_apps/gal_launcher/gal_engine.c
    port/epass_apps/gal_launcher/gal_vfs.c
    port/epass_apps/gal_launcher/gal_enc.c
    port/epass_apps/gal_launcher/gal_fs.c
    port/epass_apps/gal_launcher/xp3.c
    port/epass_apps/gal_launcher/vendor/miniz/miniz_tinfl.c
)
target_include_directories(epass_app_gal_launcher_obj PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps/gal_launcher
    ${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps/gal_launcher/vendor/miniz
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_gal_launcher_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    PATH_MAX=256
    GAL_LAUNCHER_VERSION="1.7.3"
)
target_compile_options(epass_app_gal_launcher_obj PRIVATE
    ${EPASS_DYN_APP_OPTS}
    -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h
    -Wno-unused-function
    -Wno-format-truncation
)
target_link_libraries(epass_app_gal_launcher_obj PRIVATE lvgl)

add_library(epass_app_bilibili_obj OBJECT
    port/epass_apps/bilibili_rtos.c
)
target_include_directories(epass_app_bilibili_obj PRIVATE
    ${EPASS_APPS_COMMON_INC}
    ${EPASS_APPS_DIR}/applications/video_player/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include
)
target_compile_definitions(epass_app_bilibili_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    USE_360_640_SCREEN=1
    EPASS_PLATFORM_F1C=1
    "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
)
target_compile_options(epass_app_bilibili_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_bilibili_obj PRIVATE lvgl)

add_library(epass_app_bambu_panel_obj OBJECT
    port/epass_apps/bambu_proto.c
    port/epass_apps/bambu_panel_rtos.c
)
target_include_directories(epass_app_bambu_panel_obj PRIVATE
    ${EPASS_APPS_COMMON_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include
)
target_compile_definitions(epass_app_bambu_panel_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    USE_360_640_SCREEN=1
    EPASS_PLATFORM_F1C=1
    "MBEDTLS_CONFIG_FILE=\"mbedtls_config_epass.h\""
)
target_compile_options(epass_app_bambu_panel_obj PRIVATE ${EPASS_DYN_APP_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_app_bambu_panel_obj PRIVATE lvgl)

add_library(epass_app_flappy_bird_obj OBJECT
    ${EPASS_APPS_DIR}/applications/flappy_bird/main.c
)
target_include_directories(epass_app_flappy_bird_obj PRIVATE
    ${EPASS_APPS_DIR}/applications/flappy_bird
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_flappy_bird_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_flappy_bird_main
)
target_compile_options(epass_app_flappy_bird_obj PRIVATE ${EPASS_DYN_APP_OPTS})

add_library(epass_app_game_2048_obj OBJECT
    ${EPASS_APPS_DIR}/applications/game_2048/src/main.c
    ${EPASS_APPS_DIR}/applications/game_2048/src/logic.c
)
target_include_directories(epass_app_game_2048_obj PRIVATE
    ${EPASS_APPS_DIR}/applications/game_2048/src
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_game_2048_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_game_2048_main
)
target_compile_options(epass_app_game_2048_obj PRIVATE ${EPASS_DYN_APP_OPTS})

add_library(epass_app_snake_obj OBJECT
    ${EPASS_APPS_DIR}/applications/snake/src/main.c
    ${EPASS_APPS_DIR}/applications/snake/src/logic.c
)
target_include_directories(epass_app_snake_obj PRIVATE
    ${EPASS_APPS_DIR}/applications/snake/src
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_snake_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_snake_main
)
target_compile_options(epass_app_snake_obj PRIVATE ${EPASS_DYN_APP_OPTS})

add_library(epass_app_tetris_obj OBJECT
    ${EPASS_APPS_DIR}/applications/tetris/src/main.c
    ${EPASS_APPS_DIR}/applications/tetris/src/logic.c
)
target_include_directories(epass_app_tetris_obj PRIVATE
    ${EPASS_APPS_DIR}/applications/tetris/src
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_tetris_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_tetris_main
)
target_compile_options(epass_app_tetris_obj PRIVATE ${EPASS_DYN_APP_OPTS})

add_library(epass_app_epniccc_obj OBJECT
    ${EPASS_APPS_DIR}/applications/epniccc/main.c
    ${EPASS_APPS_DIR}/applications/epniccc/niccc.c
    port/epass_apps/epniccc_scene_embed.S
)
target_include_directories(epass_app_epniccc_obj PRIVATE
    ${EPASS_APPS_DIR}/applications/epniccc
    ${EPASS_APPS_COMMON_INC}
)
target_compile_definitions(epass_app_epniccc_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_epniccc_main
)
target_compile_options(epass_app_epniccc_obj PRIVATE
    $<$<COMPILE_LANGUAGE:C>:${EPASS_DYN_APP_OPTS}>
    $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${CMAKE_CURRENT_SOURCE_DIR}>
)
set_source_files_properties(port/epass_apps/epniccc_scene_embed.S PROPERTIES
    OBJECT_DEPENDS "${EPASS_APPS_DIR}/applications/epniccc/scene1.bin"
)

function(epass_pack_epapp SLUG OBJ_TARGET ENTRY NAME DESC ICON EXTS DEF_FILE ARGV_FLAG EXTRA_LIBS NEEDS_DMA_FLAG)
    set(REL_ELF "${CMAKE_CURRENT_BINARY_DIR}/generated/${SLUG}.rel.elf")
    set(OUT_DIR "${EPAPP_OUT_ROOT}/${SLUG}")
    set(OUT_BIN "${OUT_DIR}/app.epapp")
    set(MK_EXTRA_ARGS "")
    if(ARGV_FLAG)
        list(APPEND MK_EXTRA_ARGS "--argv")
    endif()
    if(NEEDS_DMA_FLAG)
        list(APPEND MK_EXTRA_ARGS "--needs-dma")
    endif()
    if(NOT "${EXTS}" STREQUAL "")
        list(APPEND MK_EXTRA_ARGS "--exts" "${EXTS}")
    endif()
    if(NOT "${DEF_FILE}" STREQUAL "")
        list(APPEND MK_EXTRA_ARGS "--default-file" "${DEF_FILE}")
    endif()
    set(EXTRA_META_DEP "")
    set(STORE_META_FILE "${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps/${SLUG}_store_meta.json")
    if(EXISTS "${STORE_META_FILE}")
        list(APPEND MK_EXTRA_ARGS "--extra-manifest" "${STORE_META_FILE}")
        set(EXTRA_META_DEP "${STORE_META_FILE}")
    endif()
    add_custom_command(
        OUTPUT ${REL_ELF} ${OUT_BIN}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
        COMMAND arm-none-eabi-ld -r -o ${REL_ELF} $<TARGET_OBJECTS:${OBJ_TARGET}> ${EXTRA_LIBS}
        COMMAND arm-none-eabi-strip --strip-debug ${REL_ELF}
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/mk_epapp.py
                --elf ${REL_ELF}
                --slug "${SLUG}"
                --name "${NAME}"
                --desc "${DESC}"
                --version "${EPASS_VERSION_STR}"
                --entry "${ENTRY}"
                --icon "${ICON}"
                ${MK_EXTRA_ARGS}
                --out-dir "${OUT_DIR}"
        DEPENDS ${OBJ_TARGET} $<TARGET_OBJECTS:${OBJ_TARGET}> ${EXTRA_LIBS} ${ICON} ${EXTRA_META_DEP} ${CMAKE_CURRENT_SOURCE_DIR}/tools/mk_epapp.py
        COMMAND_EXPAND_LISTS
        COMMENT "Packaging dynamic ARM926 app: ${SLUG}.epapp"
    )
    list(APPEND EPAPP_REL_ELFS ${REL_ELF})
    list(APPEND EPAPP_PKG_OUTPUTS ${OUT_BIN})
    set(EPAPP_REL_ELFS "${EPAPP_REL_ELFS}" PARENT_SCOPE)
    set(EPAPP_PKG_OUTPUTS "${EPAPP_PKG_OUTPUTS}" PARENT_SCOPE)
endfunction()

epass_pack_epapp("video_player" epass_app_video_player_obj "app_video_player_main"
    "视频播放器" "MP4/H.264 硬解播放器，支持暂停、拖动与 SDROT 旋转"
    "${EPASS_APPS_DIR}/applications/video_player/icon.png" ".mp4" "/root/res/fallback/loop_1.mp4" TRUE "" TRUE)
epass_pack_epapp("image_viewer" epass_app_image_viewer_obj "app_image_viewer_main"
    "图片查看器" "支持 JPG/PNG/BMP/GIF，同目录四键翻页查看"
    "${EPASS_APPS_DIR}/applications/image_viewer/icon.png" ".jpg,.jpeg,.png,.bmp,.gif" "/root/res/fallback/pr_glitch.jpg" TRUE "" FALSE)
epass_pack_epapp("ebook_reader" epass_app_ebook_reader_obj "app_ebook_reader_main"
    "电子书阅读器" "支持 UTF-8 与 GBK 编码 TXT/LOG/JSON/MD 阅读"
    "${EPASS_APPS_DIR}/applications/ebook_reader/icon.png" ".txt,.log,.json,.md" "/mnt/epass-data/boot-animation/README.txt" TRUE "" FALSE)
epass_pack_epapp("usb_cast" epass_app_usb_cast_obj "app_usb_cast_main"
    "USB 副屏投屏" "60FPS H.264 硬解与免驱 RLE565 桌面副屏，自动切换 RNDIS"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/usb_cast.png" "" "" FALSE "" TRUE)
epass_pack_epapp("pc_monitor" epass_app_pc_monitor_obj "app_pc_monitor_main"
    "电脑性能监控" "实时显示电脑 CPU/GPU/温度/内存/网速，支持横竖屏切换"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/pc_monitor.png" "" "" FALSE "" FALSE)
epass_pack_epapp("bilibili" epass_app_bilibili_obj "app_bilibili_main"
    "bilibili" "手机风双列封面瀑布流、扫码登录、硬解播放与滚动弹幕"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/bilibili.png" "" "" FALSE "$<TARGET_FILE:mbedtls_rtos>" TRUE)
epass_pack_epapp("bambu_panel" epass_app_bambu_panel_obj "app_bambu_panel_main"
    "拓竹副屏" "Bambu Lab 打印机实时状态/相机监控，支持竖屏面板与横屏悬浮窗"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/bambu_panel.png" "" "" FALSE "$<TARGET_FILE:mbedtls_rtos>" TRUE)
epass_pack_epapp("flappy_bird" epass_app_flappy_bird_obj "app_flappy_bird_main"
    "Flappy Bird" "使用 360x640 逻辑坐标、自动适配屏幕的经典像素小鸟游戏"
    "${EPASS_APPS_DIR}/applications/flappy_bird/icon.png" "" "" FALSE "" FALSE)
epass_pack_epapp("game_2048" epass_app_game_2048_obj "app_game_2048_main"
    "2048" "适配四键操作的经典 2048 数字合并益智游戏"
    "${EPASS_APPS_DIR}/applications/game_2048/icon.png" "" "" FALSE "" FALSE)
epass_pack_epapp("snake" epass_app_snake_obj "app_snake_main"
    "贪吃蛇" "四键控制的经典贪吃蛇游戏，随分数逐步加速"
    "${EPASS_APPS_DIR}/applications/snake/icon.png" "" "" FALSE "" FALSE)
epass_pack_epapp("tetris" epass_app_tetris_obj "app_tetris_main"
    "俄罗斯方块" "经典俄罗斯方块，支持左右移动、旋转、长按软降、消行与计分"
    "${EPASS_APPS_DIR}/applications/tetris/icon.png" "" "" FALSE "" FALSE)
epass_pack_epapp("epniccc" epass_app_epniccc_obj "app_epniccc_main"
    "EP-NICCC" "Atari ST ST-NICCC 2000 经典 3D 多边形流式动画演示"
    "${EPASS_APPS_DIR}/applications/epniccc/icon.png" "" "" FALSE "" FALSE)
epass_pack_epapp("lilith_pet" epass_app_lilith_pet_obj "app_lilith_pet_main"
    "莉莉丝桌宠" "60FPS SSAA-2× 互动桌宠（默认含基础版 60MB，支持 5 档作息与 13 套选装服装扩展包，扩展包推荐存 SD 卡）"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/lilith_pet.png" "" "" FALSE "" TRUE)
epass_pack_epapp("gal_launcher" epass_app_gal_launcher_obj "app_gal_launcher_main"
    "gal启动器" "KAG3 / XP3 视觉小说引擎，支持横屏阅读、50槽存档、CG鉴赏与后日谈"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/gal_launcher.png" ".xp3" "" TRUE "" FALSE)

set(EPAPP_SYMTAB_C "${CMAKE_CURRENT_BINARY_DIR}/generated/epapp_symtab.c")
add_custom_command(
    OUTPUT ${EPAPP_SYMTAB_C}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_epapp_symtab.py
            --nm arm-none-eabi-nm
            --out ${EPAPP_SYMTAB_C}
            ${EPAPP_REL_ELFS}
    DEPENDS ${EPAPP_REL_ELFS} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_epapp_symtab.py
    COMMENT "Generating sorted firmware symbol export table for .epapp loader"
)
add_custom_target(epass_dynamic_apps DEPENDS ${EPAPP_PKG_OUTPUTS} ${EPAPP_SYMTAB_C})

add_library(epass_apps_hal STATIC
    port/epass_apps/app_launcher_rtos.c
    port/epass_apps/epapp_loader.c
    ${EPAPP_SYMTAB_C}
)
add_dependencies(epass_apps_hal epass_dynamic_apps)
target_include_directories(epass_apps_hal PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_options(epass_apps_hal PRIVATE ${EPASS_APPS_COMMON_OPTS} -include ${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h)
target_link_libraries(epass_apps_hal PUBLIC
    lvgl
    epass_app_system_maintenance
    epass_app_quick_start
    epass_apps_platform
)
endif()

# ---- Build-time compressed Buildroot boot logo blob (9.8 KiB) ----
set(SPLASH_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(SPLASH_LOGO_ZLIB "${SPLASH_GEN_DIR}/boot_logo.zlib")
set(SPLASH_DEFAULTS_H "${SPLASH_GEN_DIR}/boot_splash_defaults.h")
add_custom_command(
    OUTPUT ${SPLASH_LOGO_ZLIB} ${SPLASH_DEFAULTS_H}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_splash_blobs.py
            --logo-bmp ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/logo.bmp
            --splash-txt ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/splash.txt
            --out-dir ${SPLASH_GEN_DIR}
    DEPENDS
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_splash_blobs.py
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/logo.bmp
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/splash/splash.txt
    COMMENT "Generating compressed Buildroot boot logo blob"
)
add_custom_target(epass_splash_blobs DEPENDS ${SPLASH_LOGO_ZLIB} ${SPLASH_DEFAULTS_H})

add_executable(epass-rtos.elf
    arch/arm926/start.S
    arch/arm926/mmu.c
    arch/arm926/port_suniv.c
    arch/arm926/syscalls.c

    bsp/suniv/bsp_ccu.c
    bsp/suniv/bsp_intc.c
    bsp/suniv/bsp_timer.c
    bsp/suniv/bsp_uart.c
    bsp/suniv/bsp_wdt.c
    bsp/suniv/bsp_spi.c
    bsp/suniv/bsp_spinand.c
    bsp/suniv/bsp_mmc.c
    bsp/suniv/bsp_sdio.c
    bsp/suniv/bsp_dma_pool.c
    bsp/suniv/bsp_pwm.c
    bsp/suniv/bsp_lradc.c
    bsp/suniv/bsp_disp.c
    bsp/suniv/bsp_panic_screen.c
    bsp/suniv/bsp_cedrus.c
    bsp/suniv/bsp_usb.c
    bsp/suniv/bsp_i2c.c
    bsp/suniv/plat_soc_suniv.c

    port/bootctrl.c
    port/ota_updater.c
    port/nand_dhara.c
    port/diskio_rtos.c
    port/syscfg.c
    port/vfs_storage.c
    port/romfs_assets.c
    port/romfs_blobs.S
    port/boot_splash.c
    port/soft_clock.c
    port/power_gov.c
    port/screenshot_rtos.c
    port/lv_fs_epass.c
    port/arm926_atomics.c
    port/posix_vfs_fatfs_bridge.c
    port/posix_vfs_rtos.c
    port/pthread_rtos.c
    port/timer_rtos.c
    port/settings_rtos.c
    port/next_ui/ui_plane_next.c
    port/next_ui/ui_services_next.c
    port/next_ui/ui_backend_next.c
    port/next_ui/filemanager_next.c
    port/next_ui/screen_manager_next.c
    port/next_ui/screen_shell_next.c
    port/next_ui/ui_status_bar_next.c
    port/epass_shims_rtos.c
    port/key_rtos.c
    port/usb_epm_responder.c
    port/usb_mtp_responder.c
    port/usb_service.c
    port/fido/fido_argon2.c
    port/fido/fido_cbor.c
    port/fido/fido_vault.c
    port/fido/fido_ctap.c
    port/net_service.c
    port/wifi/xr819_hif.c
    port/wifi/wifi_sta.c
    port/mpy_app_host.c
    port/ui_host.c

    ${EPASS_ARCH_SRC}/vdec/f1base.c
    ${EPASS_ARCH_SRC}/vdec/bitreader.c
    ${EPASS_ARCH_SRC}/vdec/nalu.c
    ${EPASS_ARCH_SRC}/vdec/h264_parser.c
    ${EPASS_ARCH_SRC}/vdec/h264_dpb.c
    ${EPASS_ARCH_SRC}/utils/cJSON.c
    ${NEXT_UI_SRC}/utils/misc.c
    ${EPASS_ARCH_SRC}/utils/spsc_queue.c
    ${NEXT_UI_SRC}/utils/uuid.c
    ${NEXT_UI_SRC}/utils/respath.c
    ${NEXT_UI_SRC}/ui/ui_theme.c
    ${NEXT_UI_SRC}/ui/font_registry.c
    ${NEXT_UI_SRC}/ui_screens/handoff.c
    ${NEXT_UI_SRC}/ui_screens/styles.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_common.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_mainmenu.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_oplist.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_applist.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_filemanager.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_settings.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_sysinfo.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_displayimg.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_spinner.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_warning.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_confirm.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_usbselect.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_maintain.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_clock.c
)
if(NOT EPASS_BIGSCREEN_LITE)
    target_sources(epass-rtos.elf PRIVATE
        ${NEXT_UI_SRC}/ui_screens/screens/screen_lockhint.c
        port/fido/fido_passvault.c
        port/epass_apps/fido_key_rtos.c
        port/epass_apps/nt3h_ndef.c
        port/epass_apps/nfc_wallet_rtos.c
        port/operator_catalog.c
        port/mp4_demux_rtos.c
        port/drm_warpper_rtos.c
        port/mediaplayer_rtos.c
        ${NEXT_UI_SRC}/render/layer_animation.c
        ${NEXT_UI_SRC}/render/fbdraw.c
        ${NEXT_UI_SRC}/overlay/overlay.c
        ${NEXT_UI_SRC}/overlay/opinfo.c
        ${NEXT_UI_SRC}/overlay/transitions.c
        ${NEXT_UI_SRC}/overlay/pass_cards.c
        ${NEXT_UI_SRC}/overlay/pass_theme.c
        ${NEXT_UI_SRC}/overlay/pass_stage.c
        ${NEXT_UI_SRC}/overlay/pass_signal.c
        ${NEXT_UI_SRC}/overlay/pass_celestial.c
        ${NEXT_UI_SRC}/overlay/pass_verdict.c
        ${NEXT_UI_SRC}/overlay/pass_eva.c
        ${NEXT_UI_SRC}/prts/operators.c
        ${NEXT_UI_SRC}/prts/prts.c
        ${NEXT_UI_SRC}/utils/code128.c
        ${NEXT_UI_SRC}/utils/imgscale.c
        ${NEXT_UI_SRC}/utils/cacheassets.c
    )
endif()
set_source_files_properties(
    port/next_ui/screen_manager_next.c
    port/next_ui/screen_shell_next.c
    port/next_ui/ui_status_bar_next.c
    ${NEXT_UI_SRC}/ui/ui_theme.c
    ${NEXT_UI_SRC}/ui_screens/handoff.c
    ${NEXT_UI_SRC}/ui_screens/styles.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_common.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_mainmenu.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_oplist.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_applist.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_filemanager.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_settings.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_sysinfo.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_displayimg.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_spinner.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_warning.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_confirm.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_usbselect.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_maintain.c
    ${NEXT_UI_SRC}/ui_screens/screens/screen_clock.c
    PROPERTIES COMPILE_DEFINITIONS EPASS_RUNTIME_UI_SCALE=1
)
if(NOT EPASS_BIGSCREEN_LITE)
    set_source_files_properties(
        ${NEXT_UI_SRC}/ui_screens/screens/screen_lockhint.c
        PROPERTIES COMPILE_DEFINITIONS EPASS_RUNTIME_UI_SCALE=1
    )
endif()
target_sources(epass-rtos.elf PRIVATE

    third_party/dhara/dhara/error.c
    third_party/dhara/dhara/journal.c
    third_party/dhara/dhara/map.c
    third_party/fatfs/source/ff.c
    third_party/fatfs/source/ffunicode.c

    app/main.c
    app/cli_shell.c

    ${FREERTOS_DIR}/list.c
    ${FREERTOS_DIR}/queue.c
    ${FREERTOS_DIR}/tasks.c
    ${FREERTOS_DIR}/timers.c
    ${FREERTOS_DIR}/event_groups.c
    ${FREERTOS_DIR}/stream_buffer.c
    ${FREERTOS_DIR}/portable/MemMang/heap_3.c
)

target_include_directories(epass-rtos.elf PRIVATE
    ${SPLASH_GEN_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/port/fido
    ${CMAKE_CURRENT_SOURCE_DIR}/port/epass_apps
    ${EPASS_APPS_DIR}/hal/include
    ${CMAKE_CURRENT_SOURCE_DIR}/port/wifi
    ${CMAKE_CURRENT_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dhara/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fatfs/source
    ${FREERTOS_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/port/compat_inc
    ${CMAKE_CURRENT_SOURCE_DIR}/port/next_ui/compat
    ${NEXT_UI_SRC}
    ${NEXT_UI_SRC}/ui_screens
    ${EPASS_ARCH_SRC}
    ${EPASS_ARCH_SRC}/ui_screens
    ${EPASS_ARCH_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_compile_definitions(epass-rtos.elf PRIVATE
    $<$<BOOL:${EPASS_EMBED_CJK_FONTS}>:EPASS_EMBED_CJK_FONTS>
    $<$<BOOL:${EPASS_ENABLE_MICROPYTHON}>:EPASS_ENABLE_MICROPYTHON=1>
    $<$<BOOL:${EPASS_BIGSCREEN_LITE}>:EPASS_BIGSCREEN_LITE=1>
    PATH_MAX=256
    FONT_REGISTRY_DIR="A:/usr/share/fonts/epass"
    HAVE_V4L2_VDEC=1
    USE_360_640_SCREEN=1
    EPASS_PLATFORM_F1C=1
    EPASS_MENU_ROW_CACHE=0
    EPASS_GIT_TAG="FreeRTOS"
    EPASS_GIT_VERSION="RTOS"
    EPASS_VERSION_STR="${EPASS_VERSION_STR}"
    RES_SUBDIR="res"
    STBI_NO_THREAD_LOCALS
)

add_dependencies(epass-rtos.elf epass_splash_blobs)

target_compile_options(epass-rtos.elf PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wno-unused-parameter;-Os;-ffunction-sections;-fdata-sections;-g;-include;${CMAKE_CURRENT_SOURCE_DIR}/port/ffconf.h>
    $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${CMAKE_CURRENT_SOURCE_DIR};-Wa,-I${CMAKE_CURRENT_BINARY_DIR}>
)

target_link_libraries(epass-rtos.elf PRIVATE lvgl freetype_rtos cherryusb_rtos lwip_rtos mbedtls_rtos $<$<BOOL:${EPASS_ENABLE_MICROPYTHON}>:mpy_rtos> epass_apps_hal m)

target_link_options(epass-rtos.elf PRIVATE
    -nostartfiles
    -T${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926/epass_ram.ld
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/epass-rtos.map
    -Wl,--wrap=_svfprintf_r
    -Wl,--wrap=_vfprintf_r
)

add_custom_command(TARGET epass-rtos.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:epass-rtos.elf> ${CMAKE_CURRENT_BINARY_DIR}/epass-rtos.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:epass-rtos.elf>
    COMMENT "Generating epass-rtos.bin"
)

# ---- Bare-metal eGON.BT0 SPL (32 KiB SRAM A1 @ 0x00000000) ----
add_executable(epass-spl.elf
    spl/spl_start.S
    spl/spl_dram.c
    spl/spl_main.c
    port/bootctrl.c
    bsp/suniv/bsp_ccu.c
    bsp/suniv/bsp_timer.c
    bsp/suniv/bsp_wdt.c
    bsp/suniv/bsp_spi.c
    bsp/suniv/bsp_spinand.c
    bsp/suniv/bsp_mmc.c
)
target_include_directories(epass-spl.elf PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
)
target_compile_definitions(epass-spl.elf PRIVATE EPASS_SPL_BUILD)
target_compile_options(epass-spl.elf PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wno-unused-parameter;-Os;-ffunction-sections;-fdata-sections>
)
target_link_options(epass-spl.elf PRIVATE
    -nostartfiles
    -Wl,--gc-sections
    -T${CMAKE_CURRENT_SOURCE_DIR}/spl/spl.ld
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/epass-spl.map
)
add_custom_command(TARGET epass-spl.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:epass-spl.elf> ${CMAKE_CURRENT_BINARY_DIR}/epass-spl.raw
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:epass-spl.elf>
    COMMENT "Generating epass-spl.raw"
)

# ---- Standalone Resident Bootloader (Stage 1.5 @ 0x81008000, ~180 KiB with CJK font) ----
set(BL_FONT_DATA_C "${CMAKE_CURRENT_BINARY_DIR}/generated/bl_font_data.c")
add_custom_command(
    OUTPUT ${BL_FONT_DATA_C}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_bl_font.py
            --font ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/SourceHanSansSC-Regular-opt.otf
            --sources ${CMAKE_CURRENT_SOURCE_DIR}/bootloader/bl_ui.c
                      ${CMAKE_CURRENT_SOURCE_DIR}/bootloader/bl_main.c
            --out-c ${BL_FONT_DATA_C}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_bl_font.py
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/SourceHanSansSC-Regular-opt.otf
            ${CMAKE_CURRENT_SOURCE_DIR}/bootloader/bl_ui.c
            ${CMAKE_CURRENT_SOURCE_DIR}/bootloader/bl_main.c
    COMMENT "Generating anti-aliased Chinese/ASCII bitmap font for Stage-1.5 Bootloader"
)

add_executable(epass-bootloader.elf
    arch/arm926/start.S
    arch/arm926/mmu.c
    arch/arm926/port_suniv.c
    arch/arm926/syscalls.c

    bootloader/bl_jump.S
    bootloader/bl_ui.c
    ${BL_FONT_DATA_C}
    bootloader/bl_diskio.c
    bootloader/bl_usb_msc.c
    bootloader/bl_main.c

    bsp/suniv/bsp_ccu.c
    bsp/suniv/bsp_intc.c
    bsp/suniv/bsp_timer.c
    bsp/suniv/bsp_uart.c
    bsp/suniv/bsp_wdt.c
    bsp/suniv/bsp_spi.c
    bsp/suniv/bsp_spinand.c
    bsp/suniv/bsp_mmc.c
    bsp/suniv/bsp_dma_pool.c
    bsp/suniv/bsp_pwm.c
    bsp/suniv/bsp_lradc.c
    bsp/suniv/bsp_disp.c
    bsp/suniv/bsp_usb.c
    bsp/suniv/plat_soc_suniv.c

    port/bootctrl.c
    port/nand_dhara.c
    port/syscfg.c

    third_party/dhara/dhara/error.c
    third_party/dhara/dhara/journal.c
    third_party/dhara/dhara/map.c
    third_party/fatfs/source/ff.c
    third_party/fatfs/source/ffunicode.c

    ${CUSB_DIR}/core/usbd_core.c
    port/usb_dc_musb_suniv.c
    ${CUSB_DIR}/osal/usb_osal_freertos.c
    ${CUSB_DIR}/class/msc/usbd_msc.c

    ${FREERTOS_DIR}/list.c
    ${FREERTOS_DIR}/queue.c
    ${FREERTOS_DIR}/tasks.c
    ${FREERTOS_DIR}/timers.c
    ${FREERTOS_DIR}/portable/MemMang/heap_3.c
)
target_include_directories(epass-bootloader.elf PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/bootloader
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/arch/arm926
    ${CMAKE_CURRENT_SOURCE_DIR}/bsp/suniv
    ${CMAKE_CURRENT_SOURCE_DIR}/port
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dhara/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fatfs/source
    ${FREERTOS_DIR}/include
    ${CUSB_DIR}/common
    ${CUSB_DIR}/core
    ${CUSB_DIR}/osal
    ${CUSB_DIR}/class/msc
    ${CUSB_DIR}/port/musb
)
target_compile_definitions(epass-bootloader.elf PRIVATE EPASS_BOOTLOADER_BUILD)
target_compile_options(epass-bootloader.elf PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-sign-compare;-Wno-unused-function;-Os;-ffunction-sections;-fdata-sections;-include;${CMAKE_CURRENT_SOURCE_DIR}/bootloader/ffconf_bl.h>
    $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${CMAKE_CURRENT_SOURCE_DIR}>
)
target_link_options(epass-bootloader.elf PRIVATE
    -nostartfiles
    -T${CMAKE_CURRENT_SOURCE_DIR}/bootloader/epass_bl.ld
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/epass-bootloader.map
)
add_custom_command(TARGET epass-bootloader.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:epass-bootloader.elf> ${CMAKE_CURRENT_BINARY_DIR}/epass-bootloader.bin
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:epass-bootloader.elf>
    COMMAND python3 -c "import os,sys; p=sys.argv[1]; sz=os.path.getsize(p); lim=393216; print(f'[bl-size] {p}: {sz} / {lim} B'); sys.exit(0 if sz <= lim else f'ERROR: {p} ({sz} B) exceeds EPASS_BL_MAX_SIZE ({lim} B)!')" ${CMAKE_CURRENT_BINARY_DIR}/epass-bootloader.bin
    VERBATIM
    COMMENT "Generating and size-checking epass-bootloader.bin (< 384 KiB)"
)

add_custom_target(epass_images ALL
    DEPENDS epass-spl.elf epass-bootloader.elf epass-rtos.elf
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/pack_images.py
            --spl-raw ${CMAKE_CURRENT_BINARY_DIR}/epass-spl.raw
            --bl-bin ${CMAKE_CURRENT_BINARY_DIR}/epass-bootloader.bin
            --rtos-bin ${CMAKE_CURRENT_BINARY_DIR}/epass-rtos.bin
            --out-dir ${CMAKE_CURRENT_BINARY_DIR}/images
            --tag "${EPASS_EFFECTIVE_FW_TAG}"
    COMMENT "Packaging eGON.BT0 SPL, Bootloader, EPFW, SPI-NAND & SD cold-boot images"
)
