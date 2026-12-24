set(SOURCES TestActiveAreaZoom.cpp
            TestAudioFrameChannels.cpp
            TestBlurayDiscImage.cpp
            TestBlurayPip.cpp
            TestBlurayPipClip.cpp
            TestDiscPip.cpp
            TestDVDSubtitlesLibass.cpp
            TestFieldShader.cpp
            TestFilmMemory.cpp
            TestOverlayRendererUtil.cpp
            TestStereoEyeSize.cpp
            TestVideoCodecPictureFormat.cpp
            TestVideoPlayer.cpp)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES TestDVPlaybackPolicyAv1.cpp)
endif()

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES TestDVDInputStreamBluray.cpp)
endif()

core_add_test_library(videoplayer_test)
