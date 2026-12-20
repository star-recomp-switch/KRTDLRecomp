# FindVMA.cmake - Find Vulkan Memory Allocator (VMA)
# VMA is a header-only library, so we just need to find the headers

include(FindPackageHandleStandardArgs)

# Check local vendor directory first
find_path(VMA_INCLUDE_DIR
  NAMES vk_mem_alloc.h
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/vma/include
    ${CMAKE_SOURCE_DIR}/vendor/vma
    ${CMAKE_SOURCE_DIR}/../vma/include
    ${KRTDL_RUNTIME_DIR}/../vendor/vma/include
    ${KRTDL_RUNTIME_DIR}/../vendor/vma
    ${CMAKE_SOURCE_DIR}/../vendor/vma/include
    ${CMAKE_SOURCE_DIR}/../vendor/vma
    ${VMA_ROOT}/include
    ${VMA_DIR}/include
    /usr/include
    /usr/local/include
    /opt/homebrew/include
    /opt/local/include
    /c/msys64/ucrt64/include
    /c/msys64/mingw64/include
    D:/a/_temp/msys64/ucrt64/include
    D:/a/_temp/msys64/mingw64/include
    C:/msys64/ucrt64/include
    C:/msys64/mingw64/include
  DOC "Path to VMA include directory"
)

find_package_handle_standard_args(VMA
  REQUIRED_VARS VMA_INCLUDE_DIR
  VERSION_VAR VMA_VERSION
)

if(VMA_FOUND)
  set(VMA_LIBRARIES "")
  set(VMA_LIBRARIES ${VMA_LIBRARIES} CACHE INTERNAL "")
  set(VMA_INCLUDE_DIRS ${VMA_INCLUDE_DIR} CACHE INTERNAL "")
  
  # Create imported target
  if(NOT TARGET VMA::VMA)
    add_library(VMA::VMA INTERFACE IMPORTED)
    set_target_properties(VMA::VMA PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${VMA_INCLUDE_DIR}"
    )
  endif()
endif()

mark_as_advanced(VMA_INCLUDE_DIR)
