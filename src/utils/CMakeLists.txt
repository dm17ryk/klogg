# klogg_utils_core: utilities that need only Qt Core (plus Network and Concurrent). The search
# chain behind the command-line cilogg_grep links this target, so it never loads Qt Gui or
# Widgets and runs on a headless host (#295).
add_library(
  klogg_utils_core
  ${CMAKE_CURRENT_SOURCE_DIR}/include/atomicflag.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/uuid.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/dispatch_to.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/perfcounter.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/progress.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/synchronization.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/overload_visitor.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/resourcewrapper.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/crc32.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/cpu_info.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/runnable_lambda.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/cpu_info.cpp
)

set_target_properties(klogg_utils_core PROPERTIES AUTOMOC ON)

target_include_directories(klogg_utils_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(
  klogg_utils_core
  PUBLIC project_options
         project_warnings
         klogg_version
         klogg_logging
         Qt${QT_VERSION_MAJOR}::Core
         Qt${QT_VERSION_MAJOR}::Network
         Qt${QT_VERSION_MAJOR}::Concurrent
         whereami
         type_safe
         klogg_mimalloc_wrapper
)

# klogg_utils: the core utilities plus the GUI helpers (openfilehelper.h, clipboard.h,
# active_screen.h), for the GUI application and its libraries.
add_library(klogg_utils INTERFACE)
target_link_libraries(
  klogg_utils
  INTERFACE klogg_utils_core
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Widgets
)
