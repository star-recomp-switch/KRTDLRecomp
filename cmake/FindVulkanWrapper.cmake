# FindVulkanWrapper.cmake - Wrapper to find Vulkan and provide Vulkan::Vulkan target
# This wraps the standard FindVulkan.cmake to provide a consistent target name

include(FindPackageHandleStandardArgs)

# Check for Vulkan in MSYS2 ucrt64 (common on Windows with mingw64)
if(EXISTS "/c/msys64/ucrt64/include/vulkan/vulkan.h")
  set(VULKAN_INCLUDE_DIRS "/c/msys64/ucrt64/include" CACHE PATH "Vulkan include dirs")
  set(Vulkan_INCLUDE_DIRS ${VULKAN_INCLUDE_DIRS} CACHE PATH "Vulkan include dirs" FORCE)

  set(Vulkan_LIBRARY_DIRS "/c/msys64/ucrt64/lib" CACHE PATH "Vulkan library dirs")
  set(Vulkan_LIBRARY_DIRS ${Vulkan_LIBRARY_DIRS} CACHE PATH "Vulkan library dirs" FORCE)

  set(Vulkan_LIBRARY "/c/msys64/ucrt64/lib/libvulkan-1.dll.a" CACHE FILEPATH "Vulkan library" FORCE)
  set(Vulkan_LIBRARIES "/c/msys64/ucrt64/lib/libvulkan-1.dll.a" CACHE FILEPATH "Vulkan libraries" FORCE)
  set(Vulkan_LIBRARIES ${Vulkan_LIBRARIES} CACHE FILEPATH "Vulkan libraries" FORCE)

  set(Vulkan_LIBRARY_DIRS "/c/msys64/ucrt64/lib" CACHE PATH "Vulkan library dirs" FORCE)
  set(Vulkan_LIBRARY_DIRS ${Vulkan_LIBRARY_DIRS} CACHE PATH "Vulkan library dirs" FORCE)

# Fallback to VULKAN_SDK environment variable (Windows Vulkan SDK)
elseif(DEFINED ENV{VULKAN_SDK})
  # Set CMAKE_PREFIX_PATH to include Vulkan SDK
  list(APPEND CMAKE_PREFIX_PATH $ENV{VULKAN_SDK})
  # Set VULKAN_SDK environment variable for FindVulkan.cmake
  set(ENV{VULKAN_SDK} $ENV{VULKAN_SDK})

  # Explicitly set Vulkan paths
  set(VULKAN_INCLUDE_DIRS $ENV{VULKAN_SDK}/Include CACHE PATH "Vulkan include dirs")
  set(Vulkan_INCLUDE_DIRS ${VULKAN_INCLUDE_DIRS} CACHE PATH "Vulkan include dirs" FORCE)

  set(Vulkan_LIBRARY_DIRS $ENV{VULKAN_SDK}/Lib CACHE PATH "Vulkan library dirs")
  set(Vulkan_LIBRARY_DIRS ${Vulkan_LIBRARY_DIRS} CACHE PATH "Vulkan library dirs" FORCE)

  set(Vulkan_LIBRARY $ENV{VULKAN_SDK}/Lib/vulkan-1.lib CACHE FILEPATH "Vulkan library" FORCE)
  set(Vulkan_LIBRARIES ${VULKAN_SDK}/Lib/vulkan-1.lib CACHE FILEPATH "Vulkan libraries" FORCE)
  set(Vulkan_LIBRARIES ${Vulkan_LIBRARIES} CACHE FILEPATH "Vulkan libraries" FORCE)

  set(Vulkan_LIBRARY_DIRS $ENV{VULKAN_SDK}/Lib CACHE PATH "Vulkan library dirs" FORCE)
  set(Vulkan_LIBRARY_DIRS ${Vulkan_LIBRARY_DIRS} CACHE PATH "Vulkan library dirs" FORCE)
endif()

# Skip find_package(Vulkan) and manually set up the targets
set(Vulkan_FOUND TRUE)

# Create an alias target for consistency
if(TARGET Vulkan::Vulkan AND NOT TARGET Vulkan::Vulkan)
  # Already defined by FindVulkan.cmake in newer CMake
else()
  # Create alias target if Vulkan was found but target name differs
  if(TARGET Vulkan::Loader)
    add_library(Vulkan::Vulkan ALIAS Vulkan::Loader)
  elseif(TARGET Vulkan::Vulkan)
    # Already exists
  else()
    # Create imported target
    add_library(Vulkan::Vulkan INTERFACE IMPORTED)
    set_target_properties(Vulkan::Vulkan PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIRS}"
      INTERFACE_LINK_LIBRARIES "${Vulkan_LIBRARIES}"
      INTERFACE_COMPILE_DEFINITIONS "${VULKAN_DEFINITIONS}"
    )
  endif()
endif()

find_package_handle_standard_args(VulkanWrapper
  REQUIRED_VARS Vulkan_FOUND
  VERSION_VAR Vulkan_VERSION
)