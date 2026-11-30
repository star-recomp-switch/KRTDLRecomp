# FindZstd.cmake - Find Zstd library using pkg-config
# This is needed because libzstd-dev on Ubuntu doesn't provide a CMake config file

include(FindPackageHandleStandardArgs)

# Try pkg-config first
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(PC_Zstd QUIET zstd)
endif()

# Set variables
if(PC_Zstd_FOUND)
    set(Zstd_INCLUDE_DIRS ${PC_Zstd_INCLUDE_DIRS})
    set(Zstd_LIBRARIES ${PC_Zstd_LIBRARIES})
    set(Zstd_DEFINITIONS ${PC_Zstd_CFLAGS_OTHER})
    set(Zstd_FOUND TRUE)
else()
    # Fallback: try to find manually
    find_path(Zstd_INCLUDE_DIR zstd.h
        PATHS /usr/include /usr/local/include
    )
    find_library(Zstd_LIBRARY zstd
        PATHS /usr/lib /usr/local/lib
    )
    if(Zstd_INCLUDE_DIR AND Zstd_LIBRARY)
        set(Zstd_INCLUDE_DIRS ${Zstd_INCLUDE_DIR})
        set(Zstd_LIBRARIES ${Zstd_LIBRARY})
        set(Zstd_FOUND TRUE)
    endif()
endif()

find_package_handle_standard_args(Zstd
    REQUIRED_VARS Zstd_LIBRARIES Zstd_INCLUDE_DIRS
    VERSION_VAR Zstd_VERSION
)