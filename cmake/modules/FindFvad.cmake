#.rst:
# FindFvad
# --------
# Finds libfvad, a voice activity detector (WebRTC's), for the speech sync of subtitles (Hades)
#
# This will define the following target:
#
#   ${APP_NAME_LC}::Fvad - The libfvad library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})
  find_path(FVAD_INCLUDE_DIR NAMES fvad.h)
  find_library(FVAD_LIBRARY NAMES fvad)

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(Fvad REQUIRED_VARS FVAD_LIBRARY FVAD_INCLUDE_DIR)

  if(FVAD_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} UNKNOWN IMPORTED)
    set_target_properties(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} PROPERTIES
                                                                     IMPORTED_LOCATION "${FVAD_LIBRARY}"
                                                                     INTERFACE_INCLUDE_DIRECTORIES "${FVAD_INCLUDE_DIR}"
                                                                     INTERFACE_COMPILE_DEFINITIONS HAVE_LIBFVAD)
  else()
    if(Fvad_FIND_REQUIRED)
      message(FATAL_ERROR "libfvad was not found.")
    endif()
  endif()

  mark_as_advanced(FVAD_INCLUDE_DIR FVAD_LIBRARY)
endif()
