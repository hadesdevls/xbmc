set(SOURCES Channel.cpp
            HadesWeb.cpp
            Noise.cpp
            Parts.cpp
            Phones.cpp
            Service.cpp
            WebFilm.cpp
            WebLibrary.cpp)

set(HEADERS Actions.h
            Channel.h
            HadesWeb.h
            InputLevel.h
            Noise.h
            Orders.h
            Parts.h
            Phones.h
            Service.h
            Windows.h)

core_add_library(network_hadesweb)
