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

add_executable(multiaudio_engine ${COMMON_SOURCES})
target_include_directories(multiaudio_engine PRIVATE engine)
target_link_libraries(multiaudio_engine PRIVATE Threads::Threads)

if(WIN32)
    target_link_libraries(multiaudio_engine PRIVATE
        ws2_32
        ole32
        uuid
        avrt
    )
    if(MSVC)
        target_compile_options(multiaudio_engine PRIVATE /W4 /O2 /EHsc)
    else()
        target_compile_options(multiaudio_engine PRIVATE -Wall -Wextra -Wpedantic -O3)
    endif()
else()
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
endif()
add_test(NAME dsp_tests COMMAND test_dsp)
