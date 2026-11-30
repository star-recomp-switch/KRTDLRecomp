# ImGui CMakeLists.txt
# Build ImGui from source

cmake_minimum_required(VERSION 3.25)

# ImGui source files - use SDL2 on Windows, SDL3 on Linux
if(WIN32)
    set(IMGUI_SOURCES
        imgui.cpp
        imgui_demo.cpp
        imgui_draw.cpp
        imgui_tables.cpp
        imgui_widgets.cpp
        backends/imgui_impl_sdl2.cpp
        backends/imgui_impl_vulkan.cpp
    )
    set(IMGUI_HEADERS
        imgui.h
        imconfig.h
        imgui_internal.h
        backends/imgui_impl_sdl2.h
        backends/imgui_impl_vulkan.h
    )
else()
    set(IMGUI_SOURCES
        imgui.cpp
        imgui_demo.cpp
        imgui_draw.cpp
        imgui_tables.cpp
        imgui_widgets.cpp
        backends/imgui_impl_sdl3.cpp
        backends/imgui_impl_vulkan.cpp
    )
    set(IMGUI_HEADERS
        imgui.h
        imconfig.h
        imgui_internal.h
        backends/imgui_impl_sdl3.h
        backends/imgui_impl_vulkan.h
    )
endif()

# ImGui library
add_library(imgui STATIC ${IMGUI_SOURCES})

target_include_directories(imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/backends
)

target_compile_features(imgui PUBLIC cxx_std_20)

# Link with SDL (2 or 3 depending on platform) and Vulkan for backends
target_link_libraries(imgui PUBLIC
    ${SDL_LIBRARY}
    Vulkan::Vulkan
)

# Install
install(TARGETS imgui
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(FILES ${IMGUI_HEADERS} DESTINATION include/imgui)
install(DIRECTORY backends/ DESTINATION include/imgui/backends FILES_MATCHING PATTERN "*.h")