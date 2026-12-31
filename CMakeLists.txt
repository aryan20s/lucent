cmake_minimum_required(VERSION 3.24)
project(lucent VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(core)

if(WIN32)
    add_executable(lucent WIN32
        desktop/src/main.cpp
        desktop/src/audio_win.cpp
        desktop/src/audio_mute_win.cpp
        desktop/src/platform_win.cpp
        desktop/src/reopen_win.cpp
        desktop/src/startup_win.cpp
        desktop/src/telemetry_win.cpp
        desktop/src/activity_watcher_win.cpp
        desktop/src/terminals_win.cpp
        desktop/src/gemini_winhttp.cpp
        desktop/src/layered_overlay_win.cpp
        desktop/src/qa_capture_win.cpp
        desktop/src/sightline_pill_win.cpp
        desktop/src/reminder_overlay_win.cpp
        desktop/src/guard_overlay_win.cpp
        desktop/src/app_window.cpp
        desktop/src/app_window_gpu.cpp
        desktop/src/app_window_qa.cpp
        desktop/src/app_window_input.cpp
        desktop/src/app_window_widgets.cpp
        desktop/src/app_window_pages.cpp
        desktop/src/app_window_calendar.cpp
        desktop/src/app_window_plan.cpp
        desktop/src/app_window_steps.cpp
        desktop/src/app_window_modals.cpp
        desktop/src/app_window_rules.cpp
        desktop/src/app_window_categories.cpp
        desktop/assets/app.manifest
    )

    target_include_directories(lucent PRIVATE
        desktop/src
    )

    # So a new version can be built while Lucent runs
    add_custom_command(TARGET lucent PRE_LINK
        COMMAND "${CMAKE_COMMAND}" "-DEXE=$<TARGET_FILE:lucent>" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/free_exe.cmake")

    target_compile_definitions(lucent PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )

    target_link_libraries(lucent PRIVATE
        lucent_core
        user32
        gdi32
        dwmapi
        d3d11
        dxgi
        d2d1
        dwrite
        windowscodecs
        winmm
        shcore
        shell32
        wtsapi32
        comdlg32
        ws2_32
        iphlpapi
        winhttp
        ole32
        oleaut32
        taskschd
    )

    if(MSVC)
        target_compile_options(lucent PRIVATE
            /W4
            /permissive-
            /utf-8
            $<$<CONFIG:Release>:/O2 /Oi /GL /Gw>
        )
        target_link_options(lucent PRIVATE
            $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
        )
    endif()
endif()

enable_testing()

add_executable(lucent_tests
    tests/core_tests.cpp
)
# lucent_sqlite: the migration test builds a pre-repeat-rule database in memory
target_link_libraries(lucent_tests PRIVATE lucent_core lucent_sqlite)
if(MSVC)
    target_compile_options(lucent_tests PRIVATE /W4 /permissive- /utf-8)
endif()

add_test(NAME lucent_tests COMMAND lucent_tests)
