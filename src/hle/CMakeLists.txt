# KRTDLRecomp HLE Services Library

cmake_minimum_required(VERSION 3.25)

# Target: krdtl_hle
add_library(krdtl_hle STATIC)

target_sources(krdtl_hle PRIVATE
    service.cpp
)

target_include_directories(krdtl_hle PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${SR_INCLUDE_DIR}
)

target_link_libraries(krdtl_hle PUBLIC
    sr_common
    krdtl_shader
    krdtl_kfl
    krdtl_nvn
    Vulkan::Vulkan
    ${SDL_LIBRARY}
    Opus::opus
)

target_compile_features(krdtl_hle PUBLIC cxx_std_20)
target_compile_definitions(krdtl_hle PUBLIC KRTDL_BUILD_HLE)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_hle SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

# Install headers
install(FILES
    ${CMAKE_SOURCE_DIR}/include/krdtl/hle/service.h
    DESTINATION include/krdtl/hle
)

install(TARGETS krdtl_hle
    EXPORT KRTDLRecompTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)