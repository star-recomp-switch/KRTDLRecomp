# Test build configuration for KRTDLRecomp
# Integrates SwitchRecomp's test patterns (ctest, golden fixtures, end-to-end)

cmake_minimum_required(VERSION 3.25)

# Enable testing
enable_testing()

# Find GoogleTest via FetchContent (mirrors vendor/switchrecomp/tests/CMakeLists.txt)
include(FetchContent)
FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
)
# For Windows: prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# Include directories
set(KRTDL_TEST_FIXTURES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/golden/fixtures")
set(SR_TEST_FIXTURES_DIR "${CMAKE_SOURCE_DIR}/vendor/switchrecomp/tests/fixtures")
set(SR_INCLUDE_DIR "${SR_INCLUDE_DIR}")

# -----------------------------------------------------------------------------
# Test target 1: NSO Parser tests (WORKING)
# Tests parsing of real NSO files from game dumps
# -----------------------------------------------------------------------------
add_executable(krdtl_nso_tests
    integration/test_nso.cpp
)

target_include_directories(krdtl_nso_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${SR_INCLUDE_DIR}
)

target_link_libraries(krdtl_nso_tests PRIVATE
    krdtl_nso
    sr_common
    capstone::capstone_static
    GTest::gtest_main
)

target_compile_features(krdtl_nso_tests PRIVATE cxx_std_20)
target_compile_definitions(krdtl_nso_tests PRIVATE
    KRTDL_BUILD_NSO
    SR_INCLUDE_DIR="${SR_INCLUDE_DIR}"
)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_nso_tests SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

# Let tests reach internal headers
target_include_directories(krdtl_nso_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)

include(GoogleTest)
# Don't use gtest_discover_tests at configure time (needs PATH for DLLs)
# Instead add the test executable directly to CTest
add_test(
    NAME krdtl_nso_unit
    COMMAND $<TARGET_FILE:krdtl_nso_tests>
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(krdtl_nso_unit PROPERTIES TIMEOUT 120 LABELS "nso;integration")
# Set TMP/TEMP to build directory for tests that invoke g++ (avoids C:\Windows permission issues)
set_tests_properties(krdtl_nso_unit PROPERTIES
    ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR};TEMP=${CMAKE_CURRENT_BINARY_DIR}"
)


# -----------------------------------------------------------------------------
# Test target: generic game-file loader and game profiles
# -----------------------------------------------------------------------------
add_executable(krdtl_game_loader_tests
    unit/test_game_loader.cpp
)

target_include_directories(krdtl_game_loader_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(krdtl_game_loader_tests PRIVATE
    krdtl_loader
    OpenSSL::Crypto
    GTest::gtest_main
)

target_compile_features(krdtl_game_loader_tests PRIVATE cxx_std_20)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_game_loader_tests SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

add_test(
    NAME krdtl_loader_unit
    COMMAND $<TARGET_FILE:krdtl_game_loader_tests>
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(krdtl_loader_unit PROPERTIES TIMEOUT 120 LABELS "loader;unit")

# -----------------------------------------------------------------------------
# Test target: runtime guest memory mapping and function dispatch
# -----------------------------------------------------------------------------
add_executable(krdtl_runtime_tests
    unit/test_runtime.cpp
)

target_include_directories(krdtl_runtime_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(krdtl_runtime_tests PRIVATE
    krdtl_rt
    krdtl_hle
    krdtl_nso
    OpenSSL::Crypto
    GTest::gtest_main
)

target_compile_features(krdtl_runtime_tests PRIVATE cxx_std_20)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_runtime_tests SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

add_test(
    NAME krdtl_runtime_unit
    COMMAND $<TARGET_FILE:krdtl_runtime_tests>
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(krdtl_runtime_unit PROPERTIES
    TIMEOUT 120
    LABELS "runtime;unit"
    ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR};TEMP=${CMAKE_CURRENT_BINARY_DIR}"
)

# -----------------------------------------------------------------------------
# Test target 2: End-to-end integer instruction tests (DISABLED - Capstone version issues)
# Runs SwitchRecomp's integer instruction tests against our full pipeline
# (decode -> IR -> C -> compile -> execute -> verify)
# -----------------------------------------------------------------------------
# add_executable(krdtl_e2e_integer_tests
#     integration/test_e2e_integer.cpp
# )

# target_include_directories(krdtl_e2e_integer_tests PRIVATE
#     ${CMAKE_SOURCE_DIR}/include
#     ${CMAKE_SOURCE_DIR}/src/translator
#     ${CMAKE_SOURCE_DIR}/src/translator/decoder
#     ${CMAKE_SOURCE_DIR}/src/codegen
#     ${CMAKE_SOURCE_DIR}/src/rt
#     ${SR_INCLUDE_DIR}
# )

# target_link_libraries(krdtl_e2e_integer_tests PRIVATE
#     krdtl_codegen
#     krdtl_rt
#     sr_common
#     sr_ir
#     sr_translator
#     sr_codegen
#     sr_platform
#     sr_runtime
#     nlohmann_json::nlohmann_json
#     capstone::capstone_static
#     GTest::gtest_main
# )

# target_compile_features(krdtl_e2e_integer_tests PRIVATE cxx_std_20)
# target_compile_definitions(krdtl_e2e_integer_tests PRIVATE
#     KRTDL_BUILD_CODEGEN
#     KRTDL_BUILD_RT
#     SR_TEST_FIXTURES_DIR="${SR_TEST_FIXTURES_DIR}"
#     SR_INCLUDE_DIR="${SR_INCLUDE_DIR}"
# )

# Add mingw64 C++ stdlib includes for clang
# if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
#     target_include_directories(krdtl_e2e_integer_tests SYSTEM PRIVATE
#         ${MINGW64_CXX_INCLUDE_DIR}
#         ${MINGW64_CXX_ARCH_INCLUDE_DIR}
#     )
# endif()

# # Let tests reach internal headers
# target_include_directories(krdtl_e2e_integer_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)

# include(GoogleTest)
# gtest_discover_tests(krdtl_e2e_integer_tests)


# -----------------------------------------------------------------------------
# Convenience target to run all tests
# -----------------------------------------------------------------------------
add_custom_target(krdtl_all_tests
    DEPENDS krdtl_nso_tests
)

# Add the main test suites to CTest
add_test(NAME krdtl_nso_all COMMAND $<TARGET_FILE:krdtl_nso_tests>)

set_tests_properties(krdtl_nso_all PROPERTIES TIMEOUT 120 LABELS "nso;integration")
# Set TMP/TEMP to build directory for tests that invoke g++ (avoids C:\Windows permission issues)
set_tests_properties(krdtl_nso_all PROPERTIES
    ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR};TEMP=${CMAKE_CURRENT_BINARY_DIR}"
)

# Include integration tests subdirectory
add_subdirectory(integration)

# The HLE tests are defined in integration/CMakeLists.txt and discovered there
# CTest will automatically pick them up via gtest_discover_tests