set(SOURCES BlurayStateSerializer.cpp
            DVDFactoryInputStream.cpp
            DVDInputStream.cpp
            DVDInputStreamFFmpeg.cpp
            DVDInputStreamFile.cpp
            DVDInputStreamMemory.cpp
            DVDInputStreamNavigator.cpp
            DiscSoftTelecineScan.cpp
            DVDStateSerializer.cpp
            InputStreamAddon.cpp
            InputStreamMultiSource.cpp
            InputStreamPVRBase.cpp
            InputStreamPVRChannel.cpp
            InputStreamPVRRecording.cpp)

set(HEADERS BlurayPip.h
            BlurayPipClip.h
            BlurayPipPackets.h
            BlurayPipTail.h
            BluraySecondaryStreams.h
            BlurayStateSerializer.h
            DVDFactoryInputStream.h
            DVDInputStream.h
            DVDInputStreamFFmpeg.h
            DVDInputStreamFile.h
            DVDInputStreamMemory.h
            DVDInputStreamNavigator.h
            DiscSoftTelecine.h
            DiscSoftTelecineScan.h
            DVDStateSerializer.h
            DllDvdNav.h
            InputStreamAddon.h
            InputStreamMultiStreams.h
            InputStreamMultiSource.h
            InputStreamPVRBase.h
            InputStreamPVRChannel.h
            InputStreamPVRRecording.h)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES DVDInputStreamBluray.cpp
                      DVDInputStreamBlurayFile.cpp)
  list(APPEND HEADERS BlurayDiscImage.h
                      BlurayGraphicsImage.h
                      BlurayGraphicsRange.h
                      BlurayJoin.h
                      BlurayMenuState.h
                      BlurayPgLanguage.h
                      BlurayStillWait.h
                      BlurayPreroll.h
                      BlurayTitleTime.h
                      DVDInputStreamBluray.h
                      DVDInputStreamBlurayFile.h)
endif()

core_add_library(dvdinputstreams)
