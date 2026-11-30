# LZ4 CMake build configuration
cmake_minimum_required(VERSION 3.10)
project(LZ4 LANGUAGES C)

# LZ4 source files
set(LZ4_SOURCES
    lib/lz4.c
    lib/lz4hc.c
    lib/lz4frame.c
    lib/xxhash.c
)

# Include directories
include_directories(lib)

# Library target
add_library(lz4 STATIC
    lib/lz4.c
    lib/lz4hc.c
    lib/lz4frame.c
    lib/xxhash.c
)

target_include_directories(lz4 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib>
    $<INSTALL_INTERFACE:include>
)

set_target_properties(lz4 PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# Install targets
install(TARGETS lz4
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(FILES lib/lz4.h lib/lz4frame.h lib/lz4frame_static.h lib/lz4hc.h
        DESTINATION include)