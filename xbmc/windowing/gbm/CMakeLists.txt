add_subdirectory(drm)
add_subdirectory(measure)

set(SOURCES OptionalsReg.cpp
            BootOptions.cpp
            StereoLines.cpp
            WinSystemGbm.cpp
            WinSystemGbmDisplaySwitch.cpp
            VideoSyncGbm.cpp
            GBMUtils.cpp
            WinSystemGbmEGLContext.cpp
            GBMDPMSSupport.cpp)

set(HEADERS OptionalsReg.h
            BootOptions.h
            DVDisplaySignal.h
            DisplaySwitch.h
            WinSystemGbm.h
            VideoSyncGbm.h
            GBMUtils.h
            WinSystemGbmEGLContext.h
            GBMDPMSSupport.h
            RefreshGrid.h
            StereoLines.h
            FramePackedOwn.h
            FramePackingCheck.h
            DisplayValues.h)

if(TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES WinSystemGbmGLContext.cpp)
  list(APPEND HEADERS WinSystemGbmGLContext.h)
endif()
if(TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES WinSystemGbmGLESContext.cpp
                      WinSystemGbmGLESStereo.cpp
                      OwnScanout.cpp
                      StereoRowInterleave.cpp
                      PictureByHandKodi.cpp)
  list(APPEND HEADERS WinSystemGbmGLESContext.h
                      AddonDraw.h
                      OwnScanout.h
                      StereoGap.h
                      StereoRowInterleave.h
                      WholeBuffer.h
                      DeepColourLock.h
                      LinkBpc.h
                      LinkAgain.h
                      OutputSaid.h
                      AviUnderscan.h
                      Hdr10Menus.h
                      SdrAsHdr10.h
                      EdidReturn.h
                      HdrMoreBits.h
                      DVEngineSettings.h
                      DVPathChoice.h
                      ProfileMapping.h
                      NativeFit.h
                      PictureByHand.h
                      PictureByHandKodi.h)
endif()

core_add_library(windowing_gbm)
if(ENABLE_DVBRIDGE)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
  target_compile_definitions(${CORE_LIBRARY} PRIVATE HAVE_DVBRIDGE=1)
endif()
