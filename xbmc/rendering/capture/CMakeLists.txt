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
