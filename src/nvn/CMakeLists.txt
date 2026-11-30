# NVN Runtime Module
# Implements Maxwell FIFO command buffer parsing and Vulkan translation

cmake_minimum_required(VERSION 3.20)

project(krdtl_nvn)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# NVN runtime library
add_library(krdtl_nvn STATIC
    command_buffer.cpp
    resource_manager.cpp
    command_translator.cpp
    fsr_smaa.cpp
    bc7_encoder.cpp
)

# Find VMA
find_package(VMA REQUIRED)

# Find BFRES (for texture loading integration)
find_package(Zstd REQUIRED)

target_include_directories(krdtl_nvn PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(krdtl_nvn PUBLIC
    krdtl_shader
    krdtl_bfres
    Vulkan::Vulkan
    VMA::VMA
    zstd::libzstd_static
)

# Add shader module include directory
target_include_directories(krdtl_nvn PUBLIC
    ${CMAKE_SOURCE_DIR}/src/shader
)

# Compiler options
target_compile_options(krdtl_nvn PRIVATE
    -Wall -Wextra -Wpedantic
    -Wno-unused-parameter
    -Wno-character-conversion
)

# Install headers
install(FILES
    command_buffer.h
    resource_manager.h
    bc7_encoder.h
    DESTINATION include/krdtl/nvn
)