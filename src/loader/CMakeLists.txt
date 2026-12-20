# Generic game-file loader and per-game profile library

cmake_minimum_required(VERSION 3.25)

add_library(krdtl_loader STATIC
    keys.cpp
    container.cpp
    crypto.cpp
    nca.cpp
    npdm.cpp
    nso_entry.cpp
    profile.cpp
    game_loader.cpp
)

target_include_directories(krdtl_loader PUBLIC
    ${CMAKE_SOURCE_DIR}/include
)

target_include_directories(krdtl_loader PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(krdtl_loader PUBLIC
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
)

target_compile_features(krdtl_loader PUBLIC cxx_std_20)
target_compile_definitions(krdtl_loader PUBLIC KRTDL_BUILD_LOADER)

add_mingw64_cxx_includes(krdtl_loader)

install(FILES
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/keys.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/container.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/nca.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/npdm.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/nso_entry.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/profile.h
    ${CMAKE_SOURCE_DIR}/include/krdtl/game/game_loader.h
    DESTINATION include/krdtl/game
)
