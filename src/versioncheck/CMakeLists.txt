add_library(
  klogg_versioncheck STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include/updatetypes.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/updatearguments.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/updatefiles.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/installprepare.h
  ${CMAKE_CURRENT_SOURCE_DIR}/include/versionchecker.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/updatefiles.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/installprepare.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/updatetypes.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/versionchecker.cpp
)

set_target_properties(klogg_versioncheck PROPERTIES AUTOMOC ON)

target_include_directories(klogg_versioncheck PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(
  klogg_versioncheck
  PUBLIC project_options
         project_warnings
         klogg_settings
         klogg_utils
         klogg_karchive
         # Sign in with GitHub (#339): the release check sends the account's token.
         klogg_github
         Qt${QT_VERSION_MAJOR}::Network
)

if(WIN32)
  # installprepare.cpp asks the Restart Manager which processes use a file.
  target_link_libraries(klogg_versioncheck PRIVATE rstrtmgr)
endif()
