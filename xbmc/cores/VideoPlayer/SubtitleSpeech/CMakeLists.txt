set(SOURCES SpeechAlign.cpp
            SubtitleSpeechSync.cpp)

set(HEADERS SpeechAlign.h
            SpeechDetector.h
            SubtitleSpeechSync.h)

# Hades: the voice activity detector is libfvad; without it the speech sync is not available
if(TARGET ${APP_NAME_LC}::Fvad)
  list(APPEND SOURCES SpeechDetector.cpp)
endif()

core_add_library(videoplayer_subtitlespeech)
