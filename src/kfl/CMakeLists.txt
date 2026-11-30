# KFL (Kirby's Return to Dream Land Deluxe) Module Loader
# Handles KFL-specific NSO modules and ExeFS parsing

cmake_minimum_required(VERSION 3.20)

project(krdtl_kfl)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# KFL runtime library
add_library(krdtl_kfl STATIC
    kfl_nso.cpp
    kfl_save.cpp
    kfl_profiling.cpp
)

target_include_directories(krdtl_kfl PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(krdtl_kfl PUBLIC
    krdtl_nso
    krdtl_shader
    krdtl_nvn
    OpenSSL::SSL
    OpenSSL::Crypto
    lz4
    Opus::opus
)

# Add mingw64 C++ standard library includes for clang
add_mingw64_cxx_includes(krdtl_kfl)

# Compiler options
target_compile_options(krdtl_kfl PRIVATE
    -Wall -Wextra -Wpedantic
    -Wno-unused-parameter
    -Wno-character-conversion
)

# Install headers
install(FILES
    ${CMAKE_SOURCE_DIR}/include/krdtl/kfl/kfl_nso.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/kfl/kfl_save.h
    DESTINATION include/krdtl/kfl
)