cmake_minimum_required(VERSION 3.16)
project(ohos_rknn_cli_example LANGUAGES C)

# Point OHOS_RKNNRT_DIR to dist/ohos-rknnrt-arm64
set(OHOS_RKNNRT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../dist/ohos-rknnrt-arm64" CACHE PATH "Path to ohos-rknnrt install dir")

find_path(RKNN_INCLUDE_DIR NAMES rknn_api.h PATHS "${OHOS_RKNNRT_DIR}/include" NO_DEFAULT_PATH REQUIRED)
find_library(RKNN_LIB NAMES rknnrt PATHS "${OHOS_RKNNRT_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

add_executable(rknn_version_demo main.c)
target_include_directories(rknn_version_demo PRIVATE "${RKNN_INCLUDE_DIR}")
target_link_libraries(rknn_version_demo PRIVATE "${RKNN_LIB}")
set_target_properties(rknn_version_demo PROPERTIES
    BUILD_RPATH "\$ORIGIN;\$ORIGIN/../lib"
    INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../lib"
    BUILD_WITH_INSTALL_RPATH TRUE
)
