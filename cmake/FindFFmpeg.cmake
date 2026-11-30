# FindFFmpeg.cmake - Find FFmpeg libraries

find_path(FFMPEG_INCLUDE_DIR
  NAMES libavcodec/avcodec.h
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/include
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libavcodec
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/include
    ${FFMPEG_ROOT}/include
    ${FFMPEG_DIR}/include
    /usr/include
    /usr/local/include
    /opt/homebrew/include
    /opt/local/include
    /c/msys64/ucrt64/include
    /c/msys64/mingw64/include
    /usr/include/x86_64-linux-gnu
    /usr/include/ffmpeg
    /usr/local/include/ffmpeg
    /usr/include/ffmpeg
    D:/a/_temp/msys64/ucrt64/include
    D:/a/_temp/msys64/mingw64/include
    C:/msys64/ucrt64/include
    C:/msys64/mingw64/include
  DOC "Path to FFmpeg include directory"
)

find_library(FFMPEG_AVCODEC_LIBRARY
  NAMES avcodec
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libavcodec
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libavcodec
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    D:/a/_temp/msys64/ucrt64/lib
    D:/a/_temp/msys64/mingw64/lib
    C:/msys64/ucrt64/lib
    C:/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to FFmpeg avcodec library"
)

find_library(FFMPEG_AVFORMAT_LIBRARY
  NAMES avformat
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libavformat
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libavformat
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    D:/a/_temp/msys64/ucrt64/lib
    D:/a/_temp/msys64/mingw64/lib
    C:/msys64/ucrt64/lib
    C:/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
    /usr/lib/x86_64-linux-gnu
    /usr/lib/aarch64-linux-gnu
  DOC "Path to FFmpeg avformat library"
)

find_library(FFMPEG_AVFILTER_LIBRARY
  NAMES avfilter
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libavfilter
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libavfilter
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to FFmpeg avfilter library"
)

find_library(FFMPEG_AVUTIL_LIBRARY
  NAMES avutil
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libavutil
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libavutil
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to FFmpeg avutil library"
)

find_library(FFMPEG_SWRESAMPLE_LIBRARY
  NAMES swresample
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libswresample
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libswresample
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to FFmpeg swresample library"
)

find_library(FFMPEG_SWSCALE_LIBRARY
  NAMES swscale
  PATHS
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg
    ${CMAKE_SOURCE_DIR}/vendor/ffmpeg/libswscale
    ${CMAKE_SOURCE_DIR}/../ffmpeg
    ${CMAKE_SOURCE_DIR}/../ffmpeg/libswscale
    ${FFMPEG_ROOT}/lib
    ${FFMPEG_DIR}/lib
    /c/msys64/ucrt64/lib
    /c/msys64/mingw64/lib
    /usr/lib
    /usr/local/lib
    /opt/homebrew/lib
    /opt/local/lib
  DOC "Path to FFmpeg swscale library"
)

find_package_handle_standard_args(FFmpeg
  REQUIRED_VARS
    FFMPEG_AVCODEC_LIBRARY
    FFMPEG_AVFORMAT_LIBRARY
    FFMPEG_AVFILTER_LIBRARY
    FFMPEG_AVUTIL_LIBRARY
    FFMPEG_SWRESAMPLE_LIBRARY
    FFMPEG_SWSCALE_LIBRARY
    FFMPEG_INCLUDE_DIR
  VERSION_VAR FFMPEG_VERSION
)

if(FFMPEG_FOUND)
  set(FFMPEG_LIBRARIES
    ${FFMPEG_AVCODEC_LIBRARY}
    ${FFMPEG_AVFORMAT_LIBRARY}
    ${FFMPEG_AVFILTER_LIBRARY}
    ${FFMPEG_AVUTIL_LIBRARY}
    ${FFMPEG_SWRESAMPLE_LIBRARY}
    ${FFMPEG_SWSCALE_LIBRARY}
  )
  set(FFMPEG_INCLUDE_DIRS ${FFMPEG_INCLUDE_DIR})
  
  if(NOT TARGET FFmpeg::FFmpeg)
    add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
    set_target_properties(FFmpeg::FFmpeg PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES "${FFMPEG_LIBRARIES}"
    )
  endif()
endif()

mark_as_advanced(
  FFMPEG_AVCODEC_LIBRARY
  FFMPEG_AVFORMAT_LIBRARY
  FFMPEG_AVFILTER_LIBRARY
  FFMPEG_AVUTIL_LIBRARY
  FFMPEG_SWRESAMPLE_LIBRARY
  FFMPEG_SWSCALE_LIBRARY
  FFMPEG_INCLUDE_DIR
)
