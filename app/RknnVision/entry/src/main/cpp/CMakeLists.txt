cmake_minimum_required(VERSION 3.16)
project(rknn_vision_napi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OHOS_RKNNRT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../ohos-rknnrt"
    CACHE PATH "Path to ohos-rknnrt install directory (inside app project)")

set(RKNN_INC "${OHOS_RKNNRT_DIR}/include")
set(RKNN_LIB_PATH "${OHOS_RKNNRT_DIR}/lib/librknnrt.so")
message(STATUS "OHOS_RKNNRT_DIR = ${OHOS_RKNNRT_DIR}")
message(STATUS "looking for ${RKNN_INC}/rknn_api.h")
if(NOT EXISTS "${RKNN_INC}/rknn_api.h")
    message(FATAL_ERROR "rknn_api.h not found at ${RKNN_INC}")
endif()
if(NOT EXISTS "${RKNN_LIB_PATH}")
    message(FATAL_ERROR "librknnrt.so not found at ${RKNN_LIB_PATH}")
endif()

add_library(ohos_rknn_napi SHARED app_napi.cpp vision_core.cpp)
add_library(rknnrt SHARED IMPORTED GLOBAL)
set_target_properties(rknnrt PROPERTIES IMPORTED_LOCATION "${RKNN_LIB_PATH}")
target_include_directories(ohos_rknn_napi PRIVATE "${RKNN_INC}" "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ohos_rknn_napi PUBLIC
    rknnrt
    libace_napi.z.so
    libhilog_ndk.z.so
)
set_target_properties(ohos_rknn_napi PROPERTIES
    BUILD_RPATH "\$ORIGIN"
    INSTALL_RPATH "\$ORIGIN"
    BUILD_WITH_INSTALL_RPATH TRUE
)
