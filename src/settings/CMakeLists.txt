# klogg_settings: the persisted settings, Qt Core only, so the command-line cilogg_grep can link
# it without Qt Gui (#295). The font, colour and style accessors of Configuration, the style
# manager and the shortcuts are in klogg_settings_gui below.
add_library(
  klogg_settings STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/persistentinfo.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/configuration.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/persistable.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/persistentinfo.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/configuration.h
)

target_include_directories(klogg_settings PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(
  klogg_settings
  PUBLIC project_options
         project_warnings
         klogg_utils_core
         Qt${QT_VERSION_MAJOR}::Core
         Qt${QT_VERSION_MAJOR}::SerialPort
)

add_library(
  klogg_settings_gui STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/configuration_gui.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/shortcuts.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/styles.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/include/styles.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/shortcuts.h
)

target_link_libraries(
  klogg_settings_gui
  PUBLIC klogg_settings
         klogg_utils
         Qt${QT_VERSION_MAJOR}::Gui
         Qt${QT_VERSION_MAJOR}::Widgets
)

if(KLOGG_USE_LTO)
  set_property(TARGET klogg_settings PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  set_property(TARGET klogg_settings_gui PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()
