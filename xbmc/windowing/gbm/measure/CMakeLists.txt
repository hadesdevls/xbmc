find_package(LibLZMA REQUIRED)

set(SOURCES Calibration.cpp
            Codes.cpp
            DisplayModel.cpp
            Guide.cpp
            GuideWords.cpp
            Kept.cpp
            MeterLink.cpp)

set(HEADERS Calibration.h
            Codes.h
            Colour.h
            Correction.h
            Curve.h
            DisplayModel.h
            Guide.h
            GuideWords.h
            Kept.h
            MeterLink.h)

if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES Picture.cpp)
  list(APPEND HEADERS Picture.h)
endif()

core_add_library(windowing_gbm_measure)
target_link_libraries(${CORE_LIBRARY} PRIVATE LibLZMA::LibLZMA)
if(ENABLE_DVBRIDGE)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
  target_compile_definitions(${CORE_LIBRARY} PRIVATE HAVE_DVBRIDGE=1)
endif()
