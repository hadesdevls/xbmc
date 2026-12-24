set(SOURCES BlurayOffsetMetadata.cpp
            DemuxMultiSource.cpp
            DVDDemux.cpp
            DVDDemuxBXA.cpp
            DVDDemuxCC.cpp
            DVDDemuxCC/CCBitstreamParserFactory.cpp
            DVDDemuxCC/H264AnnexBBitstreamParser.cpp
            DVDDemuxCC/H264AVCCBitstreamParser.cpp
            DVDDemuxCC/H264CCBitstreamParser.cpp
            DVDDemuxCC/MPEG2CCBitstreamParser.cpp
            DVDDemuxCDDA.cpp
            DVDDemuxClient.cpp
            DVDDemuxFFmpeg.cpp
            DVDDemuxUtils.cpp
            DVDDemuxVobsub.cpp
            DVDFactoryDemuxer.cpp)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND SOURCES DVDDemuxBluray3D.cpp)
endif()

set(HEADERS BlurayAnalysis.h
            BlurayOffsetMetadata.h
            BlurayVc1Rate.h
            DemuxMultiSource.h
            DemuxReadOrder.h
            DemuxReadStall.h
            DVDDemux.h
            DVDDemuxBXA.h
            DVDDemuxCC.h
            DVDDemuxCC/Bitstream.h
            DVDDemuxCC/CaptionBlock.h
            DVDDemuxCC/CCBitstreamParserFactory.h
            DVDDemuxCC/H264AnnexBBitstreamParser.h
            DVDDemuxCC/H264AVCCBitstreamParser.h
            DVDDemuxCC/H264CCBitstreamParser.h
            DVDDemuxCC/ICCBitstreamParser.h
            DVDDemuxCC/MPEG2CCBitstreamParser.h
            DVDDemuxCDDA.h
            DVDDemuxClient.h
            DVDDemuxFFmpeg.h
            MatroskaEditions.h
            MatroskaHeaderRead.h
            MatroskaSubtitlePacket.h
            MatroskaSubtitleSeek.h
            FieldCadenceProbe.h
            Mpeg2SoftTelecine.h
            DVDDemuxUtils.h
            DVDDemuxVobsub.h
            DVDFactoryDemuxer.h)

if(TARGET ${APP_NAME_LC}::Bluray)
  list(APPEND HEADERS DVDDemuxBluray3D.h)
endif()

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES DVLayerMerge.cpp
                      DVHdr10Plus.cpp
                      DoviL1Graph.cpp
                      DoviL1GraphDraw.cpp
                      DoviRpuL1.cpp)
  list(APPEND HEADERS DVLayerMerge.h
                      DVHdr10Plus.h
                      DoviL1Graph.h
                      DoviL1Seen.h
                      DoviRpuL1.h
                      StreamGroupStreams.h)
endif()

core_add_library(dvddemuxers)
if(ENABLE_DVBRIDGE)
  # the probe of the RPU of a stream (dvbridge_probe.h)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
endif()
