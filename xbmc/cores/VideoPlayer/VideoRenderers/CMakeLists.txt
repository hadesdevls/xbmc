set(SOURCES ActiveAreaZoom.cpp
            BaseRenderer.cpp
            ColorManager.cpp
            OverlayRenderer.cpp
            OverlayRendererUtil.cpp
            RenderFactory.cpp
            RenderFlags.cpp
            RenderManager.cpp
            DebugRenderer.cpp
            StereoDepth.cpp
            StereoDepthCapture.cpp
            StereoDepthMeter.cpp)

set(HEADERS ActiveAreaZoom.h
            BaseRenderer.h
            ClockFirst.h
            ColorManager.h
            DebugInfo.h
            OverlayRenderer.h
            OverlayColour.h
            OverlayWholeScale.h
            OverlayShape.h
            OverlayVisibleSet.h
            OverlayRendererUtil.h
            RenderFactory.h
            RenderFlags.h
            RenderQueueOrder.h
            SceneAhead.h
            ClockAlign.h
            StartSkips.h
            SubtitleBars.h
            SubtitleKeptPosition.h
            SubtitleLift.h
            PictureExtras.h
            VideoInGuiPass.h
            VsyncPhase.h
            RenderInfo.h
            RenderManager.h
            DebugRenderer.h
            StereoDepth.h
            StereoDepthCapture.h
            StereoDepthMeter.h)

if(CORE_SYSTEM_NAME STREQUAL windows OR CORE_SYSTEM_NAME STREQUAL windowsstore)
  list(APPEND SOURCES WinRenderer.cpp
                      OverlayRendererDX.cpp)
  list(APPEND HEADERS WinRenderer.h
                      OverlayRendererDX.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGl OR TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES FrameBufferObject.cpp)
  list(APPEND HEADERS FrameBufferObject.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES LinuxRendererGL.cpp
                      OverlayRendererGL.cpp)
  list(APPEND HEADERS LinuxRendererGL.h
                      OverlayRendererGL.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGLES AND ("android" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "ios" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "tvos" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "gbm" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "x11" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "wayland" IN_LIST CORE_PLATFORM_NAME_LC))
  list(APPEND SOURCES LinuxRendererGLES.cpp
                      OverlayPipGLES.cpp
                      OverlayRendererGLES.cpp
                      SubtitleBarsGLES.cpp)
  list(APPEND HEADERS HalvesUploadGLES.h
                      LinuxRendererGLES.h
                      OverlayPipGLES.h
                      OverlayRendererGLES.cpp
                      RepeatedPictureGLES.h
                      SubtitleBarsGLES.h)
endif()

option(ENABLE_DVBRIDGE "Build experimental native DV bridge (requires patched dependencies)" OFF)
if(ENABLE_DVBRIDGE)
  if(NOT TARGET ${APP_NAME_LC}::OpenGLES OR NOT "gbm" IN_LIST CORE_PLATFORM_NAME_LC OR
     NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "DVBridge requires the GBM/OpenGL ES platform")
  endif()
  set(DVBRIDGE_SOURCE_DIR "${CMAKE_SOURCE_DIR}/tools/dvbridge" CACHE PATH "DVBridge common source directory")
  add_subdirectory("${DVBRIDGE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dvbridge-core")
  file(READ "${DVBRIDGE_SOURCE_DIR}/pack_gles300.vert" DVBRIDGE_VERTEX_SOURCE)
  file(READ "${DVBRIDGE_SOURCE_DIR}/pack_gles300.frag" DVBRIDGE_FRAGMENT_SOURCE)
  configure_file(DVBridgeShaders.h.in DVBridgeShaders.h @ONLY)
  list(APPEND SOURCES DVBridgeGLES.cpp PictureExtrasGLES.cpp)
  list(APPEND HEADERS DVBridgeGLES.h DVBridgeLayers.h DVBlackStep.h DVConversionWay.h DVMmrTableChoice.h
                      PictureExtrasGLES.h
                      UpscalerChoice.h)
  # Hades: the video analyser (HadesScopesService.h), OpenGL ES 3.1 compute on the same platform
  list(APPEND SOURCES HadesScopesGL.cpp HadesScopesService.cpp)
  list(APPEND HEADERS HadesScopes.h HadesScopesBars.h HadesScopesDraw.h HadesScopesFrames.h HadesScopesGL.h
              HadesScopesInput.h HadesScopesNumbers.h HadesScopesRoom.h HadesScopesSent.h
              HadesScopesService.h)
endif()

core_add_library(videorenderers)
if(ENABLE_DVBRIDGE)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
  target_include_directories(${CORE_LIBRARY} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(${CORE_LIBRARY} PRIVATE HAVE_DVBRIDGE=1)
endif()
