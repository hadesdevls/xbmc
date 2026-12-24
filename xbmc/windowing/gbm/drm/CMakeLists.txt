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

set(HEADERS BootOption.h
            DRMAtomic.h
            DRMConnector.h
            DRMCrtc.h
            DRMDisplayWatch.h
            DRMEncoder.h
            DRMFramebuffer.h
            DRMLegacy.h
            DRMMonitorConfirm.h
            DRMObject.h
            DRMOutputChoice.h
            DRMPlane.h
            DRMSoundOutputs.h
            DRMStereo.h
            DRMUtils.h
            DetectedProperty.h
            FallbackFrame.h
            HdrPacketAsk.h
            LinkStatus.h
            OffScreenModeSetting.h)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES OutputHandover.cpp)
  list(APPEND HEADERS DVBridgeRefused.h
                      DVDualMode.h
                      OutputHandover.h
                      CtaTiming.h
                      DVHdmi14b.h
                      LibdrmKms.h
                      OutputState.h
                      TransportSpecs.h)
endif()
core_add_library(windowing_gbm_drm)
