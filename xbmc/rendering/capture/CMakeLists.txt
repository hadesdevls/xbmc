set(SOURCES CaptureBlit.cpp
            CaptureConvert.cpp
            CaptureHandle.cpp
            CaptureMetadata.cpp
            CaptureOwnSize.cpp
            CaptureReadback.cpp
            CaptureService.cpp)

set(HEADERS CaptureBlit.h
            CaptureConvert.h
            CaptureHandle.h
            CaptureMetadata.h
            CaptureOwnSize.h
            CapturePixels.h
            CaptureReadback.h
            CaptureRequest.h
            CaptureService.h
            CaptureTypes.h
            VideoFrameCapture.h)

core_add_library(rendering_capture)
if(ENABLE_DVBRIDGE)
  # Hades: the SDR copy of an HDR screenshot is tone mapped as the SDR output maps the picture
  # (dvbridge_sdr_tone_new(), CaptureConvert.cpp)
  # (HAVE_DVBRIDGE is defined for all of Kodi; the bridge's headers and libplacebo come with its library)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
endif()
