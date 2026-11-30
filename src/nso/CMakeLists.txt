# KRTDLRecomp NSO Parser Library

cmake_minimum_required(VERSION 3.25)

# Target: krdtl_nso
add_library(krdtl_nso STATIC)

target_sources(krdtl_nso PRIVATE
    nso_parser.cpp
)

target_include_directories(krdtl_nso PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(krdtl_nso PUBLIC
    sr_common
)

target_compile_features(krdtl_nso PUBLIC cxx_std_20)
target_compile_definitions(krdtl_nso PUBLIC KRTDL_BUILD_NSO)

# Link OpenSSL for SHA-256 (already found in parent CMakeLists.txt)
# Link LZ4 for decompression (built from vendor/lz4)
# Use target_link_libraries with the imported targets
target_link_libraries(krdtl_nso PUBLIC
    OpenSSL::SSL
    OpenSSL::Crypto
    lz4
)

# Add mingw64 C++ standard library includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_nso SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

# Install headers
install(FILES
    ${CMAKE_SOURCE_DIR}/include/krdtl/nso/nso.h
    DESTINATION include/krdtl/nso
)

install(TARGETS krdtl_nso
    EXPORT KRTDLRecompTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)