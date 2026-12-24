set(SOURCES TestActiveAreaZoom.cpp
            TestAudioFrameChannels.cpp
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

core_add_test_library(videoplayer_test)
