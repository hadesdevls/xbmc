set(SOURCES TestBlurayOffsetMetadata.cpp
            TestCCBitstreamParser.cpp
            TestDVDDemuxCC.cpp
            TestDVDDemuxClient.cpp
            TestDVDDemuxUtils.cpp)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES TestDVAv1Rpu.cpp
                      TestDVHdr10Plus.cpp)
endif()

core_add_test_library(dvddemuxers_test)
