cmake_minimum_required(VERSION 3.16)
project(ohos_rknn_napi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# In DevEco Studio, copy dist/ohos-rknnrt-arm64/{include,lib} or pass -DOHOS_RKNNRT_DIR=...
set(OHOS_RKNNRT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../dist/ohos-rknnrt-arm64"
    CACHE PATH "Path to ohos-rknnrt-arm64 install directory")

find_path(RKNN_INC NAMES rknn_api.h PATHS "${OHOS_RKNNRT_DIR}/include" NO_DEFAULT_PATH REQUIRED)
find_library(RKNN_LIB NAMES rknnrt PATHS "${OHOS_RKNNRT_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

add_library(ohos_rknn_napi SHARED rknn_napi.cpp)
target_include_directories(ohos_rknn_napi PRIVATE "${RKNN_INC}")
target_link_libraries(ohos_rknn_napi PUBLIC
    "${RKNN_LIB}"
    libace_napi.z.so
    libhilog_ndk.z.so
)
set_target_properties(ohos_rknn_napi PROPERTIES
    BUILD_RPATH "\$ORIGIN"
    INSTALL_RPATH "\$ORIGIN"
    BUILD_WITH_INSTALL_RPATH TRUE
)
