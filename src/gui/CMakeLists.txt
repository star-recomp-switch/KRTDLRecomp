# KRTDLRecomp GUI Frontend
# ImGui-based GUI with SDL3 + Vulkan

cmake_minimum_required(VERSION 3.25)

project(krdtl_gui)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# GUI frontend executable
add_executable(krdtl_gui
    gui_main.cpp
    gui_app.cpp
    gui_main_window.cpp
    gui_file_dialog.cpp
    gui_log_panel.cpp
    gui_progress_panel.cpp
    gui_settings_panel.cpp
)

target_include_directories(krdtl_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src/gen
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)

# gui_main.cpp defines main(); stop SDL2 from renaming it to SDL_main.
target_compile_definitions(krdtl_gui PRIVATE SDL_MAIN_HANDLED)

# Link project libraries first - no ucrtbase to avoid strtod conflicts
# Static libraries provide their own strtod
target_link_libraries(krdtl_gui PRIVATE
    krdtl_gen_lib
    krdtl_nvn
    krdtl_shader
    krdtl_bfres
    ${SDL_LIBRARY}
    Vulkan::Vulkan
    imgui
    nlohmann_json::nlohmann_json
    shell32
)

# Set Windows subsystem to console (clang on Windows) - known issue with clang/mingw
# if(WIN32)
#     target_link_options(krdtl_gui PRIVATE "-fuse-ld=lld-link" "-Wl,--subsystem=console" "-Wl,--entry=mainCRTStartup")
# endif()

target_compile_features(krdtl_gui PRIVATE cxx_std_20)

# Add mingw64 C++ stdlib includes for clang
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MINGW64_CXX_INCLUDE_DIR)
    target_include_directories(krdtl_gui SYSTEM PRIVATE
        ${MINGW64_CXX_INCLUDE_DIR}
        ${MINGW64_CXX_ARCH_INCLUDE_DIR}
    )
endif()

# Install
install(TARGETS krdtl_gui
    RUNTIME DESTINATION bin
)