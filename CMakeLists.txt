cmake_minimum_required(VERSION 3.16)
project(AudioMuxora LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

set(COMMON_SOURCES
    engine/main.cpp
    engine/http_server.cpp
)

if(WIN32)
    list(APPEND COMMON_SOURCES engine/wasapi_backend.cpp)
else()
    list(APPEND COMMON_SOURCES engine/pipewire_backend.cpp)
endif()

if(WIN32)
    set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(EMBEDDED_WEB_HEADER "${GENERATED_DIR}/embedded_web.hpp")
    add_custom_command(
        OUTPUT "${EMBEDDED_WEB_HEADER}"
        COMMAND "${CMAKE_COMMAND}"
            "-DWEB_DIR=${CMAKE_CURRENT_SOURCE_DIR}/web"
            "-DOUT_HEADER=${EMBEDDED_WEB_HEADER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web.cmake"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/web/index.html"
            "${CMAKE_CURRENT_SOURCE_DIR}/web/style.css"
            "${CMAKE_CURRENT_SOURCE_DIR}/web/app.js"
        COMMENT "Embedding web UI assets into standalone binary"
        VERBATIM
    )

    add_executable(Audio-Muxora WIN32
        engine/main.cpp
        engine/http_server.cpp
        engine/wasapi_backend.cpp
        engine/desktop_app_win.cpp
        windows/app.rc
        "${EMBEDDED_WEB_HEADER}"
    )
    target_compile_definitions(Audio-Muxora PRIVATE
        AUDIO_MUXORA_EMBED_WEB
        AUDIO_MUXORA_DESKTOP_APP
    )
    target_include_directories(Audio-Muxora PRIVATE
        engine
        "${GENERATED_DIR}"
        third_party/webview
        third_party/webview2
    )
    target_link_libraries(Audio-Muxora PRIVATE
        Threads::Threads
        ws2_32
        ole32
        oleaut32
        uuid
        avrt
        ksuser
        cfgmgr32
        dwmapi
        shlwapi
        version
        shell32
        comctl32
        user32
        gdi32
    )
    if(MSVC)
        target_compile_options(Audio-Muxora PRIVATE /W4 /O2 /EHsc)
    else()
        target_compile_options(Audio-Muxora PRIVATE -Wall -Wextra -Wpedantic -O3)
        target_link_options(Audio-Muxora PRIVATE -static -static-libgcc -static-libstdc++ -mwindows)
    endif()
else()
    add_executable(multiaudio_engine ${COMMON_SOURCES})
    target_include_directories(multiaudio_engine PRIVATE engine)
    target_link_libraries(multiaudio_engine PRIVATE Threads::Threads)
    target_compile_options(multiaudio_engine PRIVATE -Wall -Wextra -Wpedantic -O3)
endif()

enable_testing()
set(TEST_SOURCES tests/test_dsp.cpp)
if(NOT WIN32)
    list(APPEND TEST_SOURCES engine/pipewire_backend.cpp)
endif()
add_executable(test_dsp ${TEST_SOURCES})
target_include_directories(test_dsp PRIVATE engine)
target_link_libraries(test_dsp PRIVATE Threads::Threads)
if(MSVC)
    target_compile_options(test_dsp PRIVATE /W4 /O2 /EHsc)
else()
    target_compile_options(test_dsp PRIVATE -Wall -Wextra -Wpedantic -O3)
    if(WIN32)
        target_link_options(test_dsp PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
add_test(NAME dsp_tests COMMAND test_dsp)
