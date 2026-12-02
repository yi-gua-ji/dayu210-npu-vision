cmake_minimum_required(VERSION 3.16)
project(ohos_rknn_yolov8_example LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OHOS_RKNNRT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../dist/ohos-rknnrt-arm64"
    CACHE PATH "Path to ohos-rknnrt-arm64 install dir")

find_path(RKNN_INCLUDE_DIR NAMES rknn_api.h PATHS "${OHOS_RKNNRT_DIR}/include" NO_DEFAULT_PATH REQUIRED)
find_library(RKNN_LIB NAMES rknnrt PATHS "${OHOS_RKNNRT_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

add_executable(rknn_yolov8_demo main.cpp)
target_include_directories(rknn_yolov8_demo PRIVATE "${RKNN_INCLUDE_DIR}")
target_link_libraries(rknn_yolov8_demo PRIVATE "${RKNN_LIB}" pthread)
set_target_properties(rknn_yolov8_demo PROPERTIES
    BUILD_RPATH "\$ORIGIN;\$ORIGIN/../lib"
    INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../lib"
    BUILD_WITH_INSTALL_RPATH TRUE
)
