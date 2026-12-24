set(SOURCES AEResampleFactory.cpp
            AESinkFactory.cpp
            Encoders/AEEncoderFFmpeg.cpp
            Engines/ActiveAE/ActiveAE.cpp
            Engines/ActiveAE/ActiveAEBuffer.cpp
            Engines/ActiveAE/ActiveAEFilter.cpp
            Engines/ActiveAE/ActiveAESink.cpp
            Engines/ActiveAE/ActiveAEStream.cpp
            Engines/ActiveAE/ActiveAESound.cpp
            Engines/ActiveAE/ActiveAESettings.cpp
            Sinks/AESinkNULL.cpp
            Utils/AEBitstreamPacker.cpp
            Utils/AEChannelInfo.cpp
            Utils/AEDeviceInfo.cpp
            Utils/AELimiter.cpp
            Utils/AEPackIEC61937.cpp
            Utils/AEPcmChain.cpp
            Utils/AEPcmFile.cpp
            Utils/AEPeqControl.cpp
            Utils/AEPeqDesign.cpp
            Utils/AEPeqImport.cpp
            Utils/AEPeqProcessor.cpp
            Utils/AEPeqStore.cpp
            Utils/AERoomConvolver.cpp
            Utils/AERoomDesign.cpp
            Utils/AERoomFile.cpp
            Utils/AERoomProcessor.cpp
            Utils/AESpeakerTest.cpp
            Utils/AESpeakers.cpp
            Utils/AEStreamInfo.cpp
            Utils/AEUtil.cpp
            Utils/PackerMAT.cpp)

set(HEADERS AEResampleFactory.h
            AESinkFactory.h
            Encoders/AEEncoderFFmpeg.h
            Engines/ActiveAE/ActiveAE.h
            Engines/ActiveAE/ActiveAEBuffer.h
            Engines/ActiveAE/ActiveAEDeviceChange.h
            Engines/ActiveAE/ActiveAEFollowDisplay.h
            Engines/ActiveAE/ActiveAEKeptOutputs.h
            Engines/ActiveAE/ActiveAEFilter.h
            Engines/ActiveAE/ActiveAEFlushRequest.h
            Engines/ActiveAE/ActiveAESink.h
            Engines/ActiveAE/ActiveAESinkSound.h
            Engines/ActiveAE/ActiveAESound.h
            Engines/ActiveAE/ActiveAESuspendedChanges.h
            Engines/ActiveAE/ActiveAESyncLanding.h
            Engines/ActiveAE/ActiveAEStream.h
            Engines/ActiveAE/ActiveAESettings.h
            Interfaces/AE.h
            Interfaces/AEEncoder.h
            Interfaces/AEResample.h
            Interfaces/AESink.h
            Interfaces/AESound.h
            Interfaces/AEStream.h
            Interfaces/IAudioCallback.h
            Interfaces/ThreadedAE.h
            Sinks/AESinkNULL.h
            Utils/AEAudioFormat.h
            Utils/AEBackCentre.h
            Utils/AEBitstreamPacker.h
            Utils/AECardPlace.h
            Utils/AEChannelData.h
            Utils/AEChannelInfo.h
            Utils/AEDeviceInfo.h
            Utils/AELimiter.h
            Utils/AEPackIEC61937.h
            Utils/AEPcmChannels.h
            Utils/AEPcmChain.h
            Utils/AEPcmControl.h
            Utils/AEPcmFile.h
            Utils/AEPcmStore.h
            Utils/AEPeqControl.h
            Utils/AEPeqDesign.h
            Utils/AEPeqImport.h
            Utils/AEPeqOutput.h
            Utils/AEPeqProcessor.h
            Utils/AEPeqStore.h
            Utils/AEPeqText.h
            Utils/AERingBuffer.h
            Utils/AERoomConvolver.h
            Utils/AERoomDesign.h
            Utils/AERoomFile.h
            Utils/AERoomProcessor.h
            Utils/AESpeakerTest.h
            Utils/AESpeakers.h
            Utils/AEStreamData.h
            Utils/AEStreamInfo.h
            Utils/AEUtil.h
            Utils/AudioPresentation.h
            Utils/AudioSettingsLive.h
            Utils/AudioSettingsWatch.h
            Utils/DialnormOverride.h
            Utils/DTSFirstFrame.h
            Utils/DownmixLevels.h
            Utils/GpuClockHold.h
            Utils/PackerMAT.h
            Utils/PassthroughPause.h
            Utils/PcmPause.h
            Utils/EAC3Burst.h
            Utils/TrueHDTimes.h
            Utils/TrueHDSyncScale.h)

if(TARGET ${APP_NAME_LC}::Alsa)
  list(APPEND SOURCES Sinks/AESinkALSA.cpp
                      Utils/AEELDParser.cpp)
  list(APPEND HEADERS Sinks/AESinkALSA.h
                      Utils/AEELDParser.h)

  if(NOT "x11" IN_LIST CORE_PLATFORM_NAME_LC)
    list(APPEND SOURCES Sinks/alsa/ALSAHControlMonitor.cpp)
    list(APPEND HEADERS Sinks/alsa/ALSAHControlMonitor.h)
  endif()

  if(TARGET ${APP_NAME_LC}::UDEV)
    list(APPEND SOURCES Sinks/alsa/ALSADeviceMonitor.cpp)
    list(APPEND HEADERS Sinks/alsa/ALSADeviceMonitor.h)
  endif()
endif()

if(TARGET ${APP_NAME_LC}::PulseAudio)
  list(APPEND SOURCES Sinks/AESinkPULSE.cpp)
  list(APPEND HEADERS Sinks/AESinkPULSE.h)
endif()

if(TARGET ${APP_NAME_LC}::Pipewire)
  list(APPEND SOURCES Sinks/pipewire/AESinkPipewire.cpp
                      Sinks/pipewire/Pipewire.cpp
                      Sinks/pipewire/PipewireContext.cpp
                      Sinks/pipewire/PipewireCore.cpp
                      Sinks/pipewire/PipewireNode.cpp
                      Sinks/pipewire/PipewireProxy.cpp
                      Sinks/pipewire/PipewireRegistry.cpp
                      Sinks/pipewire/PipewireStream.cpp
                      Sinks/pipewire/PipewireThreadLoop.cpp)
  list(APPEND HEADERS Sinks/pipewire/AESinkPipewire.h
                      Sinks/pipewire/Pipewire.h
                      Sinks/pipewire/PipewireContext.h
                      Sinks/pipewire/PipewireCore.h
                      Sinks/pipewire/PipewireNode.h
                      Sinks/pipewire/PipewireProxy.h
                      Sinks/pipewire/PipewireRegistry.h
                      Sinks/pipewire/PipewireStream.h
                      Sinks/pipewire/PipewireThreadLoop.h)
endif()

if(TARGET ${APP_NAME_LC}::Sndio)
  list(APPEND SOURCES Sinks/AESinkSNDIO.cpp)
  list(APPEND HEADERS Sinks/AESinkSNDIO.h)
endif()

if(TARGET ${APP_NAME_LC}::FFMPEG)
  list(APPEND SOURCES Engines/ActiveAE/ActiveAEResampleFFMPEG.cpp)
  list(APPEND HEADERS Engines/ActiveAE/ActiveAEResampleFFMPEG.h)
endif()

if(CORE_SYSTEM_NAME MATCHES windows)
  list(APPEND SOURCES Sinks/AESinkWASAPI.cpp
                      Sinks/AESinkXAudio.cpp
                      Sinks/windows/AESinkFactoryWin.cpp
                      Sinks/windows/AESinkFactoryWinRT.cpp)
  list(APPEND HEADERS Sinks/AESinkWASAPI.h
                      Sinks/AESinkXAudio.h
                      Sinks/windows/AESinkFactoryWin.h)

  if(CORE_SYSTEM_NAME STREQUAL windowsstore)
    list(APPEND SOURCES Sinks/windows/AESinkFactoryWin10.cpp)
  else()
    list(APPEND SOURCES Sinks/AESinkDirectSound.cpp
                        Sinks/windows/AESinkFactoryWin32.cpp)
    list(APPEND HEADERS Sinks/AESinkDirectSound.h)
  endif()
endif()

if(CORE_SYSTEM_NAME STREQUAL osx)
  list(APPEND SOURCES Sinks/AESinkDARWINOSX.cpp
                      Sinks/darwin/CoreAudioHelpers.cpp
                      Sinks/osx/AEDeviceEnumerationOSX.cpp
                      Sinks/osx/CoreAudioChannelLayout.cpp
                      Sinks/osx/CoreAudioDevice.cpp
                      Sinks/osx/CoreAudioHardware.cpp
                      Sinks/osx/CoreAudioStream.cpp)
  list(APPEND HEADERS Sinks/AESinkDARWINOSX.h
                      Sinks/darwin/CoreAudioHelpers.h
                      Sinks/osx/AEDeviceEnumerationOSX.h
                      Sinks/osx/CoreAudioChannelLayout.h
                      Sinks/osx/CoreAudioDevice.h
                      Sinks/osx/CoreAudioHardware.h
                      Sinks/osx/CoreAudioStream.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL darwin_embedded)
  list(APPEND SOURCES Sinks/darwin/CoreAudioHelpers.cpp)
  list(APPEND HEADERS Sinks/darwin/CoreAudioHelpers.h)
  if("ios" IN_LIST CORE_PLATFORM_NAME_LC)
    list(APPEND SOURCES Sinks/AESinkDARWINIOS.mm)
    list(APPEND HEADERS Sinks/AESinkDARWINIOS.h)
  elseif("tvos" IN_LIST CORE_PLATFORM_NAME_LC)
    list(APPEND SOURCES Sinks/AESinkDARWINTVOS.mm)
    list(APPEND HEADERS Sinks/AESinkDARWINTVOS.h)
  endif()
endif()

if(CORE_SYSTEM_NAME STREQUAL android)
  list(APPEND SOURCES Sinks/AESinkAUDIOTRACK.cpp)
  list(APPEND HEADERS Sinks/AESinkAUDIOTRACK.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL freebsd)
  list(APPEND SOURCES Sinks/AESinkOSS.cpp)
  list(APPEND HEADERS Sinks/AESinkOSS.h)
endif()

core_add_library(audioengine)
target_include_directories(${CORE_LIBRARY} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(NOT CORE_SYSTEM_NAME STREQUAL windows AND NOT CORE_SYSTEM_NAME STREQUAL windowsstore)
  if(HAVE_SSE)
    target_compile_options(${CORE_LIBRARY} PRIVATE -msse)
  endif()
  if(HAVE_SSE2)
    target_compile_options(${CORE_LIBRARY} PRIVATE -msse2)
  endif()
endif()
