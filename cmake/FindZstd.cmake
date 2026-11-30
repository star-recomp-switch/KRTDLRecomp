# FindZstd.cmake - Cross-platform Zstd detection
# Creates consistent target alias 'Zstd::Zstd' across platforms

# First try standard find_package with CONFIG mode (uses system-provided config file, not our Find module)
# This avoids infinite recursion when our own FindZstd.cmake is in CMAKE_MODULE_PATH
find_package(Zstd CONFIG QUIET)

if(NOT Zstd_FOUND)
    # Fallback: try pkg-config (Linux)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PC_Zstd QUIET zstd)
    endif()

    # Set variables from pkg-config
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
endif()

# Create consistent target alias 'Zstd::Zstd' if standard target doesn't exist
if(Zstd_FOUND AND NOT TARGET Zstd::Zstd)
    if(TARGET zstd::libzstd_static)
        add_library(Zstd::Zstd ALIAS zstd::libzstd_static)
    elseif(TARGET zstd::libzstd)
        add_library(Zstd::Zstd ALIAS zstd::libzstd)
    elseif(TARGET zstd::zstd)
        add_library(Zstd::Zstd ALIAS zstd::zstd)
    elseif(Zstd_LIBRARIES)
        # Create imported target from found variables
        add_library(Zstd::Zstd UNKNOWN IMPORTED)
        set_target_properties(Zstd::Zstd PROPERTIES
            IMPORTED_LOCATION "${Zstd_LIBRARIES}"
            INTERFACE_INCLUDE_DIRECTORIES "${Zstd_INCLUDE_DIRS}"
            INTERFACE_COMPILE_DEFINITIONS "${Zstd_DEFINITIONS}"
        )
    endif()
endif()

mark_as_advanced(Zstd_INCLUDE_DIR Zstd_LIBRARY)