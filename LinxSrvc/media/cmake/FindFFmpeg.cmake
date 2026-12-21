# -------------- FindFFmpeg.cmake --------------
find_package(PkgConfig QUIET)

pkg_check_modules(PC_FFMPEG QUIET libavcodec libavformat libavutil libswscale libswresample)

find_path(FFmpeg_INCLUDE_DIR
    NAMES libavcodec/avcodec.h
    HINTS ${PC_FFMPEG_INCLUDE_DIRS}
)

find_library(FFmpeg_avcodec_LIBRARY
    NAMES avcodec
    HINTS ${PC_FFMPEG_LIBRARY_DIRS}
)
find_library(FFmpeg_avformat_LIBRARY
    NAMES avformat
    HINTS ${PC_FFMPEG_LIBRARY_DIRS}
)
find_library(FFmpeg_avutil_LIBRARY
    NAMES avutil
    HINTS ${PC_FFMPEG_LIBRARY_DIRS}
)
find_library(FFmpeg_swscale_LIBRARY
    NAMES swscale
    HINTS ${PC_FFMPEG_LIBRARY_DIRS}
)
find_library(FFmpeg_swresample_LIBRARY
    NAMES swresample
    HINTS ${PC_FFMPEG_LIBRARY_DIRS}
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(FFmpeg
    REQUIRED_VARS
        FFmpeg_INCLUDE_DIR
        FFmpeg_avcodec_LIBRARY
        FFmpeg_avformat_LIBRARY
        FFmpeg_avutil_LIBRARY
        FFmpeg_swscale_LIBRARY
)

if(PC_FFMPEG_INCLUDE_DIRS)
    set(FFmpeg_INCLUDE_DIRS "${PC_FFMPEG_INCLUDE_DIRS}")
else()
    set(FFmpeg_INCLUDE_DIRS "${FFmpeg_INCLUDE_DIR}")
endif()

if(PC_FFMPEG_LINK_LIBRARIES)
    # pkg-config provides full paths plus transitive dependencies (va, drm, X11, ...)
    set(FFmpeg_LIBRARIES "${PC_FFMPEG_LINK_LIBRARIES}")
else()
    # No .pc files on the runner: use the libraries found above, dependents first
    set(FFmpeg_LIBRARIES
        "${FFmpeg_avformat_LIBRARY}"
        "${FFmpeg_avcodec_LIBRARY}"
        "${FFmpeg_swscale_LIBRARY}"
    )
    if(FFmpeg_swresample_LIBRARY)
        list(APPEND FFmpeg_LIBRARIES "${FFmpeg_swresample_LIBRARY}")
    endif()
    list(APPEND FFmpeg_LIBRARIES "${FFmpeg_avutil_LIBRARY}")
endif()

if(FFmpeg_FOUND AND NOT TARGET FFmpeg::FFmpeg)
    add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
    set_target_properties(FFmpeg::FFmpeg PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${FFmpeg_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${FFmpeg_LIBRARIES}"
    )
endif()
# -----------------------------------------------
