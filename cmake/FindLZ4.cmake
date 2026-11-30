# FindLZ4.cmake - Find LZ4 compression library

find_path(LZ4_INCLUDE_DIR
  NAMES lz4.h
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/lz4
    ${CMAKE_SOURCE_DIR}/vendor/lz4/lib
    ${CMAKE_SOURCE_DIR}/../lz4
    ${CMAKE_SOURCE_DIR}/../lz4/lib
    ${LZ4_ROOT}/include
    ${LZ4_DIR}/include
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
  DOC "Path to LZ4 include directory"
)

find_library(LZ4_LIBRARY
  NAMES lz4
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/lz4
    ${CMAKE_SOURCE_DIR}/vendor/lz4/lib
    ${CMAKE_BINARY_DIR}/vendor/lz4
    ${CMAKE_SOURCE_DIR}/../lz4
    ${CMAKE_SOURCE_DIR}/../lz4/lib
    ${LZ4_ROOT}/lib
    ${LZ4_DIR}/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    D:/a/_temp/msys64/ucrt64/lib
    D:/a/_temp/msys64/mingw64/lib
    C:/msys64/ucrt64/lib
    C:/msys64/mingw64/lib
    /usr/lib/x86_64-linux-gnu
    /usr/lib/aarch64-linux-gnu
  DOC "Path to LZ4 library"
)

find_package_handle_standard_args(LZ4
  REQUIRED_VARS LZ4_INCLUDE_DIR LZ4_LIBRARY
  VERSION_VAR LZ4_VERSION
)

if(LZ4_FOUND)
  set(LZ4_LIBRARIES ${LZ4_LIBRARY})
  set(LZ4_INCLUDE_DIRS ${LZ4_INCLUDE_DIR})

  # Create imported target
  if(NOT TARGET LZ4::LZ4)
    add_library(LZ4::LZ4 INTERFACE IMPORTED)
    set_target_properties(LZ4::LZ4 PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${LZ4_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES "${LZ4_LIBRARY}"
    )
  endif()
endif()

mark_as_advanced(LZ4_INCLUDE_DIR LZ4_LIBRARY)
