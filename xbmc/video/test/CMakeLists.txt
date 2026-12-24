set(SOURCES TestBookmark.cpp
            TestDiscImageProbe.cpp
            TestFilenameAttributes.cpp
            TestGUIWindowVideoBase.cpp
            TestPlayerControllerActions.cpp
            TestSetInfoTag.cpp
            TestStacks.cpp
            TestVideoDatabase.cpp
            TestVideoDatabaseMigration.cpp
            TestVideoDbUrl.cpp
            TestVideoFileItemClassify.cpp
            TestVideoInfoScanner.cpp
            TestVideoInfoScannerArt.cpp
            TestVideoInfoScannerExtras.cpp
            TestVideoInfoTag.cpp
            TestVideoItemArtworkHandler.cpp
            TestVideoStreamSelect.cpp
            TestVideoTagLoaderFFmpeg.cpp
            TestVideoTagLoaderNFO.cpp
            TestVideoThumbLoader.cpp
            TestVideoUtils.cpp)

core_add_test_library(video_test)
