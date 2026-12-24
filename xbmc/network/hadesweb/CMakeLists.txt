set(SOURCES Channel.cpp
            HadesWeb.cpp
            Noise.cpp
            Phones.cpp
            Service.cpp)

set(HEADERS Actions.h
            Channel.h
            HadesWeb.h
            InputLevel.h
            Noise.h
            Orders.h
            Phones.h
            Service.h
            Windows.h)

core_add_library(network_hadesweb)
