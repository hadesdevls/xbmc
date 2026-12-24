set(SOURCES Channel.cpp
            HadesWeb.cpp
            Live.cpp
            Noise.cpp
            Parts.cpp
            Phones.cpp
            Service.cpp
            WebCalibration.cpp
            WebFilm.cpp
            WebHand.cpp
            WebKey.cpp
            WebLibrary.cpp
            WebMeter.cpp
            WebMoments.cpp
            WebPc.cpp
            WebPicture.cpp
            WebProjector.cpp
            WebRoom.cpp
            WebScreen.cpp
            WebSettings.cpp
            WebSound.cpp
            WebSpeakers.cpp)

set(HEADERS Actions.h
            CalibrationFiles.h
            Channel.h
            Displays.h
            HadesWeb.h
            History.h
            InputLevel.h
            Live.h
            Moments.h
            NextUp.h
            Noise.h
            Orders.h
            Parts.h
            Phones.h
            SentFiles.h
            Service.h
            SettingsList.h
            SoundCurve.h
            Told.h
            WebKey.h
            Windows.h
            rescue/Confine.h
            rescue/Helper.h
            rescue/Key.h)

core_add_library(network_hadesweb)

# (a calibration is looked at before it is kept: WebCalibration.cpp)
if(ENABLE_DVBRIDGE)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
endif()
