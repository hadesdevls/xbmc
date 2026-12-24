set(SOURCES Calibration.cpp
            DisplayModel.cpp
            Guide.cpp
            GuideWords.cpp
            Kept.cpp
            MeterLink.cpp)

set(HEADERS Calibration.h
            Colour.h
            Correction.h
            Curve.h
            DisplayModel.h
            Guide.h
            GuideWords.h
            Kept.h
            MeterLink.h)

core_add_library(windowing_gbm_measure)
