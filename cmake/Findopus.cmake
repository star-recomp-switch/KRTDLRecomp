# FindOpus.cmake - Find Opus audio codec library

find_path(OPUS_INCLUDE_DIR
  NAMES opus/opus.h
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/opus/include
    ${CMAKE_SOURCE_DIR}/vendor/opus
    ${CMAKE_SOURCE_DIR}/../opus/include
    ${CMAKE_SOURCE_DIR}/../opus/include
    ${OPUS_ROOT}/include
    ${OPUS_DIR}/include
    /usr/include
    /usr/local/include
    /opt/homebrew/include
    /opt/local/include
  DOC "Path to Opus include directory"
)

find_library(OPUS_LIBRARY
  NAMES opus
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/opus
    ${CMAKE_SOURCE_DIR}/vendor/opus/.libs
    ${CMAKE_SOURCE_DIR}/../opus
    ${OPUS_ROOT}/lib
    ${OPUS_DIR}/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to Opus library"
)

find_package_handle_standard_args(opus
  REQUIRED_VARS OPUS_INCLUDE_DIR OPUS_LIBRARY
  VERSION_VAR OPUS_VERSION
)

if(OPUS_FOUND)
  set(OPUS_LIBRARIES ${OPUS_LIBRARY})
  set(OPUS_INCLUDE_DIRS ${OPUS_INCLUDE_DIR})

  # Create imported target
  if(NOT TARGET Opus::Opus)
    add_library(Opus::Opus INTERFACE IMPORTED)
    set_target_properties(Opus::Opus PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${OPUS_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES "${OPUS_LIBRARY}"
    )
  endif()
endif()

mark_as_advanced(OPUS_INCLUDE_DIR OPUS_LIBRARY)
