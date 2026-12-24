set(SOURCES TestAEBackCentre.cpp
            TestAEBitstreamPacker.cpp
            TestAEChannelLayout.cpp
            TestAEPackIEC61937.cpp
            TestAEPcmChannels.cpp
            TestAEPcmStore.cpp
            TestAEPeqControl.cpp
            TestAEPeqDesign.cpp
            TestAEPeqImport.cpp
            TestAEPeqProcessor.cpp
            TestAEPeqStore.cpp
            TestAEPeqText.cpp
            TestAERoomDesign.cpp
            TestAERoomFile.cpp
            TestAERoomProcessor.cpp
            TestAESoftClamp.cpp
            TestAESpeakerTest.cpp
            TestAESpeakers.cpp
            TestAEStreamParser.cpp
            TestDTSFirstFrame.cpp
            TestEAC3Burst.cpp
            TestAudioPresentationAC3.cpp
            TestGpuClockHold.cpp
            TestPassthroughPause.cpp
            TestPcmPause.cpp
            TestTrueHDTimes.cpp)

core_add_test_library(audioengine_utils_test)
