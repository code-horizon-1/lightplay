cmake_minimum_required(VERSION 3.25)

project(LightPlay
    VERSION 0.1.0
    DESCRIPTION "Fast, lightweight Windows 10 video player with precise audio control"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LIGHTPLAY_BUILD_UI "Build the Qt Widgets application" ON)
option(LIGHTPLAY_BUILD_TESTS "Build unit tests" ON)
option(LIGHTPLAY_WITH_LIBMPV "Enable libmpv playback backend (runtime-loaded DLL)" ON)

include(cmake/LightPlayWarnings.cmake)
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Audio/analysis/waveform core: engine-independent, zero Qt/libmpv dependency.
# This is the part that carries the never-exceed ceiling guarantee, so it is
# testable on any platform with no downloads.
# ---------------------------------------------------------------------------
add_library(lightplay_core STATIC
    src/audio/biquad.cpp
    src/audio/equalizer.cpp
    src/audio/limiter.cpp
    src/audio/loudness.cpp
    src/audio/downmix.cpp
    src/audio/audio_chain.cpp
    src/analysis/event_map.cpp
    src/analysis/realtime.cpp
    src/net/ytdlp_resolver.cpp
    src/subtitles/opensubtitles.cpp
    src/subtitles/gemini_translate.cpp
    src/net/update_check.cpp
    src/waveform/peaks.cpp
    src/archive/zip_listing.cpp
    src/tools/encode_job.cpp
    src/extras/extras.cpp
    src/security/security.cpp
    src/resource/budgets.cpp
    src/device/device_policy.cpp
)
add_library(LightPlay::core ALIAS lightplay_core)
target_include_directories(lightplay_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
lightplay_enable_warnings(lightplay_core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
# Sanitizers on Linux CI (ASan+UBSan): the security/fuzz suite must run
# instrumented. Default ON for GNU/Clang non-Windows; MSVC/Windows and
# the shipped app are unaffected. Workflow file untouched: the Linux
# job configures core+tests, so it picks this up automatically.
if(NOT MSVC AND NOT WIN32)
    option(LIGHTPLAY_ENABLE_SANITIZERS "ASan+UBSan for core+tests" ON)
else()
    option(LIGHTPLAY_ENABLE_SANITIZERS "ASan+UBSan for core+tests" OFF)
endif()
if(LIGHTPLAY_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(lightplay_core PRIVATE
        -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(lightplay_core INTERFACE
        -fsanitize=address,undefined)
endif()

if(LIGHTPLAY_BUILD_TESTS)
    enable_testing()
    # One STATIC library per test translation unit, chained in order.
    # This keeps each suite independently compilable (a failure names
    # its suite in CI stage annotations instead of hiding inside one
    # parallel target) and lets future suites slot in without growing
    # a single TU. WHOLE_ARCHIVE linking keeps the harness's static
    # registrars from being dropped by the linker.
    add_library(lightplay_test_audio STATIC tests/test_audio_core.cpp)
    add_library(lightplay_test_security STATIC tests/test_security.cpp)
    add_library(lightplay_test_round2 STATIC tests/test_round2.cpp)
    foreach(suite audio security round2)
        target_link_libraries(lightplay_test_${suite} PRIVATE LightPlay::core)
        lightplay_enable_warnings(lightplay_test_${suite})
    endforeach()
    add_dependencies(lightplay_test_security lightplay_test_audio)
    add_dependencies(lightplay_test_round2 lightplay_test_security)
    add_executable(lightplay_core_tests tests/test_main.cpp)
    target_link_libraries(lightplay_core_tests PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,lightplay_test_audio>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,lightplay_test_security>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,lightplay_test_round2>"
        LightPlay::core)
    lightplay_enable_warnings(lightplay_core_tests)
    add_test(NAME lightplay_core_tests COMMAND lightplay_core_tests)
endif()

# ---------------------------------------------------------------------------
# Qt Widgets application (Windows target; also builds on Linux for dev)
# ---------------------------------------------------------------------------
if(LIGHTPLAY_BUILD_UI)
    find_package(Qt6 6.5 COMPONENTS Widgets Network QUIET)
    if(Qt6_FOUND)
        add_executable(LightPlay WIN32
            src/app/main.cpp
            src/ui/main_window.cpp
            src/ui/waveform_widget.cpp
            src/ui/audio_settings_panel.cpp
            src/ui/arabic_translator.cpp
            src/ui/theme.cpp
            src/player/mpv_player.cpp
            src/app/crash_handler.cpp
        )
        # AUTOMOC only on the app target (it owns the Q_OBJECT headers);
        # a global CMAKE_AUTOMOC would also make LightPlayThumbnail run
        # moc scans it does not need.
        set_target_properties(LightPlay PROPERTIES AUTOMOC ON)
        target_include_directories(LightPlay PRIVATE src)
        target_link_libraries(LightPlay PRIVATE LightPlay::core Qt6::Widgets Qt6::Network)
        if(LIGHTPLAY_WITH_LIBMPV)
            target_compile_definitions(LightPlay PRIVATE LIGHTPLAY_WITH_LIBMPV=1)
        endif()
        lightplay_enable_warnings(LightPlay)
        # The Windows CI workflow verifies and unpacks its bundled libmpv
        # before configure. Test real decode and event delivery without
        # requiring a desktop, GPU, or physical audio device on the runner.
        if(WIN32 AND LIGHTPLAY_BUILD_TESTS AND LIGHTPLAY_WITH_LIBMPV)
            set(LIGHTPLAY_SMOKE_MPV_DLL "" CACHE FILEPATH
                "Path to a verified, standalone libmpv-2.dll for playback smoke testing")
            set(_lightplay_smoke_dll "${LIGHTPLAY_SMOKE_MPV_DLL}")
            if(NOT _lightplay_smoke_dll AND "$ENV{GITHUB_ACTIONS}" STREQUAL "true")
                file(GLOB_RECURSE _lightplay_ci_mpv LIST_DIRECTORIES FALSE
                    "$ENV{GITHUB_WORKSPACE}/mpv-dev/libmpv-2.dll")
                list(LENGTH _lightplay_ci_mpv _lightplay_ci_mpv_count)
                if(NOT _lightplay_ci_mpv_count EQUAL 1)
                    message(FATAL_ERROR "Expected exactly one verified CI libmpv-2.dll")
                endif()
                list(GET _lightplay_ci_mpv 0 _lightplay_smoke_dll)
            endif()
            if(_lightplay_smoke_dll)
                add_executable(lightplay_playback_smoke
                    tests/test_mpv_playback.cpp
                    src/player/mpv_player.cpp)
                set_target_properties(lightplay_playback_smoke PROPERTIES
                    AUTOMOC ON
                    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/playback-smoke")
                target_include_directories(lightplay_playback_smoke PRIVATE src)
                target_compile_definitions(lightplay_playback_smoke PRIVATE
                    LIGHTPLAY_WITH_LIBMPV=1 LIGHTPLAY_HEADLESS_SMOKE=1)
                target_link_libraries(lightplay_playback_smoke PRIVATE
                    LightPlay::core Qt6::Core)
                lightplay_enable_warnings(lightplay_playback_smoke)
                add_dependencies(lightplay_playback_smoke LightPlay)
                add_custom_command(TARGET lightplay_playback_smoke POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${_lightplay_smoke_dll}"
                        "$<TARGET_FILE_DIR:lightplay_playback_smoke>/libmpv-2.dll"
                    VERBATIM)
                add_test(NAME lightplay_mpv_local_playback
                    COMMAND lightplay_playback_smoke)
                set_tests_properties(lightplay_mpv_local_playback PROPERTIES TIMEOUT 25)
                foreach(ceiling 30 24 12)
                    add_test(NAME lightplay_mpv_ceiling_${ceiling}
                        COMMAND lightplay_playback_smoke --measure-ceiling -${ceiling})
                    set_tests_properties(lightplay_mpv_ceiling_${ceiling} PROPERTIES TIMEOUT 25)
                endforeach()
                foreach(ceiling 30 12)
                    add_test(NAME lightplay_mpv_ceiling_${ceiling}_boosted
                        COMMAND lightplay_playback_smoke --measure-ceiling -${ceiling} 130)
                    set_tests_properties(lightplay_mpv_ceiling_${ceiling}_boosted PROPERTIES TIMEOUT 25)
                endforeach()
            endif()
        endif()
        if(WIN32)
            target_link_libraries(LightPlay PRIVATE dbghelp)
            # Explorer thumbnail provider: separate COM DLL, loaded by
            # Explorer on demand only (nothing resident). Registration is
            # per-user via the installer task / DllRegisterServer.
            option(LIGHTPLAY_BUILD_THUMBNAIL "Build Explorer thumbnail provider DLL" ON)
            if(LIGHTPLAY_BUILD_THUMBNAIL)
                add_library(LightPlayThumbnail SHARED
                    src/shell/thumbnail_provider.cpp
                    src/shell/thumbnail_provider.def)
                target_link_libraries(LightPlayThumbnail PRIVATE
                    ole32 shell32 shlwapi mfplat mfreadwrite mfuuid
                    gdi32 advapi32 uuid)
                lightplay_enable_warnings(LightPlayThumbnail)
                install(TARGETS LightPlayThumbnail RUNTIME DESTINATION .)
            endif()
        endif()
        install(TARGETS LightPlay RUNTIME DESTINATION .)
    else()
        message(WARNING
            "Qt6 Widgets not found: building core library and tests only. "
            "Install Qt 6.12.x to build the application.")
    endif()
endif()

install(TARGETS lightplay_core ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

# CI stage annotations (2026-12-11): Windows job fails with logs behind
# sign-in; these notices pinpoint the last stage reached on the run page.
message(STATUS "::notice::LightPlay configure reached end of CMakeLists")
# Serialize Windows targets so annotations show the failing stage in order.
if(TARGET LightPlay AND TARGET lightplay_core_tests)
    add_dependencies(LightPlay lightplay_core_tests)
endif()
if(TARGET LightPlayThumbnail AND TARGET LightPlay)
    add_dependencies(LightPlayThumbnail LightPlay)
endif()
add_custom_command(TARGET lightplay_core PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -E echo "::notice::stage core start")
add_custom_command(TARGET lightplay_core POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E echo "::notice::stage core built")
foreach(suite audio security round2)
    if(TARGET lightplay_test_${suite})
        add_custom_command(TARGET lightplay_test_${suite} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E echo
                    "::notice::test suite ${suite} built")
    endif()
endforeach()
if(TARGET lightplay_core_tests)
    add_custom_command(TARGET lightplay_core_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "::notice::core tests built")
endif()
if(TARGET LightPlay)
    add_custom_command(TARGET LightPlay PRE_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "::notice::stage app start")
    add_custom_command(TARGET LightPlay POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "::notice::LightPlay app built")
endif()
if(TARGET LightPlayThumbnail)
    add_custom_command(TARGET LightPlayThumbnail PRE_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "::notice::stage thumbnail start")
    add_custom_command(TARGET LightPlayThumbnail POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E echo "::notice::LightPlay thumbnail built")
endif()
