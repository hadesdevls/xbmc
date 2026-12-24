set(SOURCES GraphicContext.cpp
            Mode48Trial.cpp
            OSScreenSaver.cpp
            Resolution.cpp
            WindowSystemFactory.cpp
            WinSystem.cpp)

set(HEADERS ExactRateElsewhere.h
            GraphicContext.h
            ScreenShape.h
            Mode48.h
            Mode48Trial.h
            MonitorChoice.h
            OSScreenSaver.h
            Resolution.h
            WinEvents.h
            WindowSystemFactory.h
            WinSystem.h
            XBMC_events.h
            VideoModeChange.h
            VideoSizeMode.h
            VideoSync.h)

core_add_library(windowing)
