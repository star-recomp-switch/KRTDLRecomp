# KRTDLRecomp Release Package Configuration
# This file configures the installation of static libraries and headers for distribution
# Users link their generated code against these static libraries

cmake_minimum_required(VERSION 3.25)

# Create a package target that bundles all static libraries and headers for distribution
# This is not a build target - it's for packaging only

# List of all static libraries to include in the release package
# Only include libraries that actually exist
set(KRTDL_RELEASE_LIBS
    krdtl_rt
    krdtl_nvn
    krdtl_shader
    krdtl_bfres
    krdtl_kfl
    krdtl_nso
    krdtl_codegen
    krdtl_translator
    krdtl_hle
    sr_runtime
    sr_ir
    sr_translator
    sr_codegen
    sr_platform
)

# List of all public headers
set(KRTDL_RELEASE_HEADERS
    ${CMAKE_SOURCE_DIR}/include/krdtl/runtime.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/resource_manager.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/command_translator.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/command_buffer.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/fsr_smaa.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/bc7_encoder.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/nvn/astc_decoder.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/hle/service.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/shader/shader.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/shader/maxwell_decoder.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/shader/spirv_generator.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/bfres/bfres.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/bfres/cmp_decompress.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/krdtl.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/types.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/export.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/numeric.h
)

# Custom target to create release package structure
add_custom_target(krdtl_release_package
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/lib
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/nvn
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/hle
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/shader
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/bfres
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/nso
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/kfl
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/codegen
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/release/include/krdtl/translator
)

# Copy static libraries - use absolute paths with lib prefix
foreach(lib ${KRTDL_RELEASE_LIBS})
    if(TARGET ${lib})
        add_custom_command(TARGET krdtl_release_package POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_BINARY_DIR}/lib/lib${lib}.a
                ${CMAKE_BINARY_DIR}/release/lib/lib${lib}.a
            COMMENT "Copying ${lib} to release package"
        )
    endif()
endforeach()

# Copy headers
foreach(header ${KRTDL_RELEASE_HEADERS})
    if(EXISTS ${header})
        get_filename_component(header_name ${header} NAME)
        get_filename_component(header_dir ${header} DIRECTORY)
        get_filename_component(dir_name ${header_dir} NAME)
        add_custom_command(TARGET krdtl_release_package POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${header}
                ${CMAKE_BINARY_DIR}/release/include/krdtl/${dir_name}/${header_name}
            COMMENT "Copying header ${header_name}"
        )
    endif()
endforeach()

# Custom target to create .zip package
add_custom_target(krdtl_release_zip
    DEPENDS krdtl_release_package
    COMMAND ${CMAKE_COMMAND} -E tar cfvz ${CMAKE_BINARY_DIR}/krdtl-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}.tar.gz
        -C ${CMAKE_BINARY_DIR}/release .
    COMMENT "Creating release package"
)

# Install is handled by individual library targets