# Workbench I01a (#364): message templates from raw log lines (masking, exact and similarity
# grouping, counts, examples, token distributions). No UI and no file access.
add_library(klogg_analysis STATIC
  include/patternanalysis.h
  src/patternmasking.cpp
  src/patternanalysis.cpp)
target_include_directories(klogg_analysis PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klogg_analysis PUBLIC project_options project_warnings
  Qt${QT_VERSION_MAJOR}::Core)
