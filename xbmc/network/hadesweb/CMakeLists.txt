set(SOURCES Channel.cpp
            HadesWeb.cpp
            Noise.cpp
            Parts.cpp
            Phones.cpp
            Service.cpp
            WebFilm.cpp
            WebLibrary.cpp
            WebMoments.cpp
            WebPc.cpp
            WebPicture.cpp
            WebProjector.cpp
            WebSettings.cpp
            WebSound.cpp)

set(HEADERS Actions.h
            Channel.h
            HadesWeb.h
            History.h
            InputLevel.h
            Moments.h
            Noise.h
            Orders.h
            Parts.h
            Phones.h
            Service.h
            SettingsList.h
            SoundCurve.h
            Windows.h)

core_add_library(network_hadesweb)
