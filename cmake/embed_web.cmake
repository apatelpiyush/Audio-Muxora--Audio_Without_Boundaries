# Generates a header embedding web/ assets as unsigned char arrays so
# the standalone executable requires zero external web files at runtime.
# Usage:
#   cmake -DWEB_DIR=<path/to/web> -DOUT_HEADER=<path/to/embedded_web.hpp> -P embed_web.cmake

if(NOT DEFINED WEB_DIR OR NOT DEFINED OUT_HEADER)
    message(FATAL_ERROR "WEB_DIR and OUT_HEADER must be defined")
endif()

set(ASSETS
    "/index.html|${WEB_DIR}/index.html"
    "/style.css|${WEB_DIR}/style.css"
    "/app.js|${WEB_DIR}/app.js"
)

set(HEADER_CONTENT "#pragma once\n#include <cstddef>\n#include <string>\n\nnamespace multiaudio::embedded {\n\n")
set(LOOKUP_ENTRIES "")

set(IDX 0)
foreach(ENTRY IN LISTS ASSETS)
    string(REPLACE "|" ";" PAIR "${ENTRY}")
    list(GET PAIR 0 URL_PATH)
    list(GET PAIR 1 FILE_PATH)

    if(NOT EXISTS "${FILE_PATH}")
        message(FATAL_ERROR "Missing web asset: ${FILE_PATH}")
    endif()

    file(READ "${FILE_PATH}" HEX_DATA HEX)
    string(LENGTH "${HEX_DATA}" HEX_LEN)
    math(EXPR BYTE_LEN "${HEX_LEN} / 2")

    # Format hex string into comma-separated 0xNN bytes wrapped neatly.
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," C_BYTES "${HEX_DATA}")
    string(REGEX REPLACE "(0x[0-9a-f][0-9a-f],){16}" "\\0\n    " C_BYTES_WRAPPED "${C_BYTES}")

    string(APPEND HEADER_CONTENT "inline constexpr unsigned char kAsset_${IDX}[] = {\n    ${C_BYTES_WRAPPED}\n};\n")
    string(APPEND HEADER_CONTENT "inline constexpr size_t kAssetSize_${IDX} = ${BYTE_LEN};\n\n")
    string(APPEND LOOKUP_ENTRIES "    if (path == \"${URL_PATH}\") { data = reinterpret_cast<const char*>(kAsset_${IDX}); size = kAssetSize_${IDX}; return true; }\n")

    math(EXPR IDX "${IDX} + 1")
endforeach()

string(APPEND HEADER_CONTENT "inline bool get_web_asset(const std::string& path, const char*& data, size_t& size) {\n")
string(APPEND HEADER_CONTENT "${LOOKUP_ENTRIES}")
string(APPEND HEADER_CONTENT "    return false;\n}\n\n} // namespace multiaudio::embedded\n")

get_filename_component(OUT_DIR "${OUT_HEADER}" DIRECTORY)
file(MAKE_DIRECTORY "${OUT_DIR}")
file(WRITE "${OUT_HEADER}" "${HEADER_CONTENT}")
