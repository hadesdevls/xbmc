#.rst:
# FindLibUltraHDR
# ---------------
# Finds the libultrahdr library (Hades: a JPEG photo with a gain map shown in HDR, xbmc/pictures/HdrGainMap.h)
#
# This will define the following target:
#
#   ${APP_NAME_LC}::LibUltraHDR   - The libultrahdr library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})

  include(cmake/scripts/common/ModuleHelpers.cmake)

  set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC libultrahdr)
  set(${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME libuhdr)
  set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}_DISABLE_VERSION ON)

  SETUP_BUILD_VARS()

  SETUP_FIND_SPECS()

  SEARCH_EXISTING_PACKAGES()

  if(${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME}_FOUND)
    add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS PkgConfig::${${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME})

    set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_COMPILE_DEFINITIONS HAVE_LIBULTRAHDR)
    ADD_TARGET_COMPILE_DEFINITION()
  else()
    if(LibUltraHDR_FIND_REQUIRED)
      message(FATAL_ERROR "libultrahdr was not found.")
    endif()
  endif()
endif()
