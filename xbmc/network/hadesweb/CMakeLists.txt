set(SOURCES Channel.cpp
            HadesWeb.cpp
            Noise.cpp
            Phones.cpp
            Service.cpp)

set(HEADERS Channel.h
            HadesWeb.h
            InputLevel.h
            Noise.h
            Orders.h
            Phones.h
            Service.h
            Windows.h)

core_add_library(network_hadesweb)
