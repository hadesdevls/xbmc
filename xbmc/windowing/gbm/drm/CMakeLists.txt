set(SOURCES DRMAtomic.cpp
            DRMConnector.cpp
            DRMCrtc.cpp
            DRMDisplayWatch.cpp
            DRMEncoder.cpp
            DRMLegacy.cpp
            DRMObject.cpp
            DRMPlane.cpp
            DRMUtils.cpp
            OffScreenModeSetting.cpp)

set(HEADERS DRMAtomic.h
            DRMConnector.h
            DRMCrtc.h
            DRMDisplayWatch.h
            DRMEncoder.h
            DRMLegacy.h
            DRMMonitorConfirm.h
            DRMObject.h
            DRMOutputChoice.h
            DRMPlane.h
            DRMSoundOutputs.h
            DRMStereo.h
            DRMUtils.h
            OffScreenModeSetting.h)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES DVBridgeState.cpp)
  list(APPEND HEADERS DVBridgeRefused.h
                      DVBridgeState.h
                      DVHdmi14b.h)
endif()
core_add_library(windowing_gbm_drm)
