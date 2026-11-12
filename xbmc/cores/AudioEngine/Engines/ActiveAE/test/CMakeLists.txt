set(SOURCES TestActiveAEBuffer.cpp
            TestActiveAEBufferTimes.cpp
            TestActiveAEEngineStats.cpp
            TestActiveAEFilter.cpp
            TestActiveAEFlushRequest.cpp
            TestActiveAEResampleFFMPEG.cpp
            TestActiveAEStream.cpp
            TestActiveAEStreamBuffers.cpp
            TestActiveAESync.cpp)

core_add_test_library(audioengine_activeae_test)
