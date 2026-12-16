set(SOURCES TestBlurayOffsetMetadata.cpp
            TestCCBitstreamParser.cpp
            TestDVDDemuxClient.cpp
            TestDVDDemuxUtils.cpp)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES TestDVHdr10Plus.cpp)
endif()

core_add_test_library(dvddemuxers_test)
