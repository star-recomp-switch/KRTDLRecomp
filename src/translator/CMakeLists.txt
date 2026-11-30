# KRTDLRecomp Translator Library

cmake_minimum_required(VERSION 3.25)

# Target: krdtl_translator
add_library(krdtl_translator STATIC)

target_sources(krdtl_translator PRIVATE
    decoder/capstone_wrapper.cpp
    decoder/aarch64_decoder.cpp
)

target_include_directories(krdtl_translator PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/decoder
    ${CMAKE_SOURCE_DIR}/include
    ${SR_INCLUDE_DIR}
    /c/msys64/ucrt64/include
)

target_link_libraries(krdtl_translator PUBLIC
    sr_common
    capstone::capstone_static
)

target_compile_features(krdtl_translator PUBLIC cxx_std_20)
target_compile_definitions(krdtl_translator PUBLIC KRTDL_BUILD_TRANSLATOR)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_translator SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

# Install headers
install(FILES
    ir.h
    decoder/aarch64_decoder.h
    decoder/capstone_wrapper.h
    DESTINATION include/krdtl/translator
)

install(TARGETS krdtl_translator
    EXPORT KRTDLRecompTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)