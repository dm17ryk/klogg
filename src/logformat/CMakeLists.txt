# F02: versioned format profiles, their registry and bounded format detection.
add_library(
  klogg_logformat STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include/logformatdefinition.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/formatprofilecodec.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/logformatregistry.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/formatrecognition.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/logrecordextractor.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/messagereassembly.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/formatoperations.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/formatprofilestore.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/logformatdefinition.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/formatprofilecodec.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/logformatregistry.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/formatrecognition.cpp
  # MD02a: envelope extraction, payload codecs and bounded message assembly.
  ${CMAKE_CURRENT_SOURCE_DIR}/src/logrecordextractor.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/messagereassembly.cpp
  # F02b: the format commands and the profile store.
  ${CMAKE_CURRENT_SOURCE_DIR}/src/formatoperations.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/formatprofilestore.cpp
  # F02b2: detection on an open source and the per-source format choice.
  ${CMAKE_CURRENT_SOURCE_DIR}/include/sourceformat.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/sourceformat.cpp
  # MD03c1: the decoded-message result contract shared by every decoder backend.
  ${CMAKE_CURRENT_SOURCE_DIR}/include/decoderresult.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/decoderresult.cpp
)

target_include_directories(klogg_logformat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(
  klogg_logformat
  PUBLIC project_options
         project_warnings
         klogg_logdata
         klogg_logging
         Qt${QT_VERSION_MAJOR}::Core
)

if(KLOGG_USE_LTO)
  set_property(TARGET klogg_logformat PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# Match fractions are reported as doubles; every threshold decision is integer arithmetic.
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/src/formatrecognition.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/src/formatprofilecodec.cpp")
# detect_format refuses a non-finite number argument: std::isfinite must see NaN and infinities.
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/src/sourceformat.cpp")
