# KRTDLRecomp Runtime Library

cmake_minimum_required(VERSION 3.25)

# Target: krdtl_rt
add_library(krdtl_rt STATIC)

target_sources(krdtl_rt PRIVATE
    runtime.cpp
    guest_image.cpp
    memory.cpp
    threading.cpp
    svc_thread.cpp
)

target_include_directories(krdtl_rt PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${SR_INCLUDE_DIR}
)

target_link_libraries(krdtl_rt PUBLIC
    krdtl_codegen
    krdtl_nso
    sr_runtime
    sr_common
    ${SDL_LIBRARY}
    Vulkan::Vulkan
    VMA::VMA
    Opus::opus
    FFmpeg::FFmpeg
)

target_compile_features(krdtl_rt PUBLIC cxx_std_20)
target_compile_definitions(krdtl_rt PUBLIC KRTDL_BUILD_RT KRTDL_RUNTIME_EXPORTS)

# Install headers
install(FILES
    ${CMAKE_SOURCE_DIR}/include/krdtl/runtime.h
    DESTINATION include/krdtl
)

install(TARGETS krdtl_rt
    EXPORT KRTDLRecompTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)