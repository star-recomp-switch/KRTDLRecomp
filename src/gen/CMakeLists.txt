# KRTDLRecomp Generator Tool

cmake_minimum_required(VERSION 3.25)

# Static library for generator logic (can be linked by GUI)
add_library(krdtl_gen_lib STATIC)

target_sources(krdtl_gen_lib PRIVATE
    generator.cpp
)

target_include_directories(krdtl_gen_lib PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${KRTDL_GENERATED_DIR}
    ${SR_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_gen_lib SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

target_link_libraries(krdtl_gen_lib PRIVATE
    sr_common
    sr_platform
    sr_ir
    sr_translator
    sr_codegen
    krdtl_nso
    krdtl_shader
    krdtl_kfl
    krdtl_loader
    nlohmann_json::nlohmann_json
    capstone::capstone_static
)

target_compile_features(krdtl_gen_lib PRIVATE cxx_std_20)
target_compile_definitions(krdtl_gen_lib PRIVATE KRTDL_BUILD_GEN)

# Target: krdtl_gen (CLI executable)
add_executable(krdtl_gen)

target_sources(krdtl_gen PRIVATE
    main.cpp
)

target_include_directories(krdtl_gen PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${KRTDL_GENERATED_DIR}
    ${SR_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_gen SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

target_link_libraries(krdtl_gen PRIVATE
    krdtl_gen_lib
)

target_compile_features(krdtl_gen PRIVATE cxx_std_20)
target_compile_definitions(krdtl_gen PRIVATE KRTDL_BUILD_GEN)

install(TARGETS krdtl_gen
    EXPORT KRTDLRecompTargets
    RUNTIME DESTINATION bin
)