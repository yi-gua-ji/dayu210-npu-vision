cmake_minimum_required(VERSION 3.16)
project(ohos_rknnrt VERSION 0.2.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(OHOS_RKNNRT_BUILD_PROXY  "Build OpenHarmony (musl) drop-in librknnrt.so proxy & tools" ON)
option(OHOS_RKNNRT_BUILD_WORKER "Build Linux (glibc) isolated rknn_worker" OFF)
option(OHOS_RKNNRT_BUILD_TESTS  "Build ABI, E2E, and multi-core concurrency test binaries" ON)

set(COMMON_WARN_FLAGS -Wall -Wextra -Wpedantic)

if(OHOS_RKNNRT_BUILD_PROXY)
    add_library(rknnrt SHARED
        src/proxy/proxy_rknnrt.c
    )
    target_include_directories(rknnrt
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/protocol
    )
    target_compile_options(rknnrt PRIVATE ${COMMON_WARN_FLAGS} -fvisibility=hidden)
    set_target_properties(rknnrt PROPERTIES
        OUTPUT_NAME rknnrt
        NO_SONAME OFF
        POSITION_INDEPENDENT_CODE ON
    )
    target_link_options(rknnrt PRIVATE
        "-Wl,-soname,librknnrt.so"
        "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/proxy/librknnrt.map"
    )

    add_executable(rknn_ohos_doctor
        tools/rknn_ohos_doctor/rknn_ohos_doctor.c
    )
    target_link_libraries(rknn_ohos_doctor PRIVATE rknnrt)
    set_target_properties(rknn_ohos_doctor PROPERTIES
        BUILD_RPATH "\$ORIGIN;\$ORIGIN/../lib"
        INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../lib"
        BUILD_WITH_INSTALL_RPATH TRUE
    )

    if(OHOS_RKNNRT_BUILD_TESTS)
        add_executable(test_abi_layout_ohos tests/test_abi_layout.c)
        target_include_directories(test_abi_layout_ohos PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_options(test_abi_layout_ohos PRIVATE ${COMMON_WARN_FLAGS})

        add_executable(test_e2e_bench tests/test_e2e_bench.c)
        target_link_libraries(test_e2e_bench PRIVATE rknnrt m)
        set_target_properties(test_e2e_bench PROPERTIES
            BUILD_RPATH "\$ORIGIN;\$ORIGIN/../lib"
            INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../lib"
            BUILD_WITH_INSTALL_RPATH TRUE
        )

        add_executable(test_multicore_bench tests/test_multicore_bench.c)
        target_link_libraries(test_multicore_bench PRIVATE rknnrt m)
        set_target_properties(test_multicore_bench PROPERTIES
            BUILD_RPATH "\$ORIGIN;\$ORIGIN/../lib"
            INSTALL_RPATH "\$ORIGIN;\$ORIGIN/../lib"
            BUILD_WITH_INSTALL_RPATH TRUE
        )
    endif()

    install(TARGETS rknnrt LIBRARY DESTINATION lib)
    install(TARGETS rknn_ohos_doctor RUNTIME DESTINATION bin)
    install(FILES include/rknn_api.h include/ohos_rknnrt_bridge.h DESTINATION include)
endif()

if(OHOS_RKNNRT_BUILD_WORKER)
    add_executable(rknn_worker
        src/worker/worker_rknnrt.c
    )
    target_include_directories(rknn_worker PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/protocol
    )
    target_compile_options(rknn_worker PRIVATE ${COMMON_WARN_FLAGS})
    target_link_libraries(rknn_worker PRIVATE dl pthread)

    if(OHOS_RKNNRT_BUILD_TESTS)
        add_executable(test_abi_layout_glibc tests/test_abi_layout.c)
        target_include_directories(test_abi_layout_glibc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_options(test_abi_layout_glibc PRIVATE ${COMMON_WARN_FLAGS})
    endif()

    install(TARGETS rknn_worker RUNTIME DESTINATION lib/rknn_runtime)
endif()
