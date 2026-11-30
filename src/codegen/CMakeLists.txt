# KRTDLRecomp Codegen Library

cmake_minimum_required(VERSION 3.25)

# Target: krdtl_codegen
add_library(krdtl_codegen STATIC)

target_sources(krdtl_codegen PRIVATE
    codegen.cpp
)

target_include_directories(krdtl_codegen PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../translator
    ${CMAKE_SOURCE_DIR}/include
    ${SR_INCLUDE_DIR}
)

target_link_libraries(krdtl_codegen PUBLIC
    sr_common
    sr_ir
    nlohmann_json::nlohmann_json
)

target_compile_features(krdtl_codegen PUBLIC cxx_std_20)
target_compile_definitions(krdtl_codegen PUBLIC KRTDL_BUILD_CODEGEN)

# Install headers
install(FILES
    codegen.h
    DESTINATION include/krdtl/codegen
)

install(TARGETS krdtl_codegen
    EXPORT KRTDLRecompTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)