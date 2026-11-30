# FindCapstone.cmake - Find Capstone disassembly framework

# Include standard CMake module for find_package_handle_standard_args
include(FindPackageHandleStandardArgs)

find_path(CAPSTONE_INCLUDE_DIR
  NAMES capstone/capstone.h
  PATHS
    /usr/include
    /usr/local/include
    /opt/homebrew/include
    /opt/local/include
    /usr/include/capstone
    /c/msys64/ucrt64/include
    /c/msys64/mingw64/include
    D:/a/_temp/msys64/ucrt64/include
    D:/a/_temp/msys64/mingw64/include
    C:/msys64/ucrt64/include
    C:/msys64/mingw64/include
  DOC "Path to Capstone include directory"
)

find_library(CAPSTONE_LIBRARY
  NAMES capstone
  PATHS
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
    /usr/lib/x86_64-linux-gnu
    /usr/lib/aarch64-linux-gnu
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    D:/a/_temp/msys64/ucrt64/lib
    D:/a/_temp/msys64/mingw64/lib
    C:/msys64/ucrt64/lib
    C:/msys64/mingw64/lib
  DOC "Path to Capstone library"
)

find_package_handle_standard_args(Capstone
  REQUIRED_VARS CAPSTONE_INCLUDE_DIR CAPSTONE_LIBRARY
  VERSION_VAR CAPSTONE_VERSION
)

if(CAPSTONE_FOUND)
  set(CAPSTONE_LIBRARIES ${CAPSTONE_LIBRARY})
  set(CAPSTONE_INCLUDE_DIRS ${CAPSTONE_INCLUDE_DIR})

  if(NOT TARGET Capstone::Capstone)
    add_library(Capstone::Capstone INTERFACE IMPORTED)
    set_target_properties(Capstone::Capstone PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${CAPSTONE_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES "${CAPSTONE_LIBRARY}"
    )
  endif()
endif()

mark_as_advanced(CAPSTONE_INCLUDE_DIR CAPSTONE_LIBRARY)