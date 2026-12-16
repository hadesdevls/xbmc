set(SOURCES AudioSinkAE.cpp
            DVDClock.cpp
            DVDDemuxSPU.cpp
            DVDFileInfo.cpp
            DVDMessage.cpp
            DVDMessageQueue.cpp
            DVDOverlayContainer.cpp
            DVDStreamInfo.cpp
            Edl.cpp
            Edl/EdlParserFactory.cpp
            Edl/EdlParsers/BeyondTVParser.cpp
            Edl/EdlParsers/ComskipParser.cpp
            Edl/EdlParsers/EdlFileParser.cpp
            Edl/EdlParsers/MultipleEpisodeEdlParser.cpp
            Edl/EdlParsers/PvrEdlParser.cpp
            Edl/EdlParsers/VideoReDoParser.cpp
            FilmMemory.cpp
            FilmMemoryItem.cpp
            MatroskaEditionChoice.cpp
            MultiviewDisc.cpp
            PTSTracker.cpp
            SubtitleSeekSearch.cpp
            VideoPlayer.cpp
            VideoPlayerAudio.cpp
            VideoPlayerAudioID3.cpp
            VideoPlayerRadioRDS.cpp
            VideoPlayerSubtitle.cpp
            VideoPlayerTeletext.cpp
            VideoPlayerVideo.cpp
            VideoReferenceClock.cpp)

set(HEADERS AudioSinkAE.h
            ChapterTarget.h
            DVDClock.h
            DVDDemuxSPU.h
            DVDFileInfo.h
            DVDMessage.h
            DVDMessageQueue.h
            DVDOverlayContainer.h
            DVDResource.h
            DVDStreamInfo.h
            DeclaredFrameRate.h
            DecoderDrain.h
            PtsOffsetHistory.h
            TimelineMap.h
            TimelineScan.h
            DrainProgress.h
            FileBitRate.h
            Edl.h
            EofPresentation.h
            Edl/EdlParser.h
            Edl/EdlParserFactory.h
            Edl/EdlParsers/BeyondTVParser.h
            Edl/EdlParsers/ComskipParser.h
            Edl/EdlParsers/EdlFileParser.h
            Edl/EdlParsers/MultipleEpisodeEdlParser.h
            Edl/EdlParsers/PvrEdlParser.h
            Edl/EdlParsers/VideoReDoParser.h
            IVideoPlayer.h
            LivePassthrough.h
            MatroskaEditionChoice.h
            MatroskaHttpRange.h
            MultiviewChoice.h
            MultiviewDisc.h
            FieldCadence.h
            FilmMemory.h
            FilmMemoryItem.h
            FilmTimer.h
            OverlayFrameMatch.h
            PTSTracker.h
            RepeatedField.h
            SeekLeftOut.h
            SourceRate.h
            StereoEyeSize.h
            SubtitleSeekMemory.h
            SubtitleSeekSearch.h
            VideoPlayer.h
            VideoPlayerAudio.h
            VideoPlayerAudioID3.h
            VideoPlayerRadioRDS.h
            VideoPlayerSubtitle.h
            VideoPlayerTeletext.h
            VideoPlayerVideo.h
            VideoReferenceClock.h
            Interface/StreamInfo.h
            Interface/DemuxPacket.h
            Interface/DemuxCrypto.h
            Interface/InputStreamConstants.h
            Interface/TimingConstants.h
            BufferWait.h
            LiveBitrateGap.h)

if("webos" IN_LIST CORE_PLATFORM_NAME_LC)
    list(APPEND SOURCES MediaPipelineWebOS.cpp
                        VideoPlayerAudioWebOS.cpp
                        VideoPlayerVideoWebOS.cpp
                        VideoPlayerWebOS.cpp)
    list(APPEND HEADERS MediaPipelineWebOS.h
                        VideoPlayerAudioWebOS.h
                        VideoPlayerVideoWebOS.h
                        VideoPlayerWebOS.h)
endif()

core_add_library(VideoPlayer)
if(ENABLE_DVBRIDGE)
  # Hades: the library reads the RPUs of a profile 7 stream (dvbridge_probe.h, DVDFileInfo.cpp)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
endif()
