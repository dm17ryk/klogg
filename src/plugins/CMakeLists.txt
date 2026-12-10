add_library(klogg_plugins STATIC
  include/azuredevops.h src/azuredevops.cpp
  include/configpack.h src/configpack.cpp
  include/packcanonical.h src/packcanonical.cpp
  include/packmerge.h src/packmerge.cpp
  include/packstore.h src/packstore.cpp
  include/pluginmanifest.h src/pluginmanifest.cpp
  include/plugincatalog.h src/plugincatalog.cpp
  include/pluginfeatures.h src/pluginfeatures.cpp
  include/pluginmenuspec.h src/pluginmenuspec.cpp
  include/pluginnotices.h src/pluginnotices.cpp
  include/pluginwindowspec.h src/pluginwindowspec.cpp
  include/pluginprocess.h src/pluginprocess.cpp
  include/pluginqueries.h src/pluginqueries.cpp
  include/pluginrepositories.h src/pluginrepositories.cpp
  include/pluginrepository.h src/pluginrepository.cpp
  include/pluginstorage.h src/pluginstorage.cpp
  include/pluginmanager.h src/pluginmanager.cpp src/pluginmanagerrepositories.cpp
  src/pluginmanagerpacks.cpp
  src/pluginmanagerpropose.cpp
  include/githubhost.h src/githubhost.cpp
  src/pluginmanagerproposeflow.cpp
  src/pluginmanagerupdates.cpp
  include/pluginupdatechecker.h src/pluginupdatechecker.cpp
  include/processstepsafety.h src/processstepsafety.cpp
  include/pythonruntime.h src/pythonruntime.cpp
  include/repositorycredentials.h src/repositorycredentials.cpp
  include/semanticversion.h src/semanticversion.cpp)
set_target_properties(klogg_plugins PROPERTIES AUTOMOC ON)
target_include_directories(klogg_plugins PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klogg_plugins PUBLIC project_options project_warnings
  klogg_logging klogg_settings klogg_karchive
  # Sign in with GitHub (#339): GitHub repositories use the account when they have no PAT.
  klogg_github
  Qt${QT_VERSION_MAJOR}::Core Qt${QT_VERSION_MAJOR}::Network Qt${QT_VERSION_MAJOR}::Concurrent
  # Gui: pluginmenuspec.cpp parses key sequences (QKeySequence). It used to come in through
  # klogg_settings, which is Qt Core only since #295.
  PRIVATE klogg_version klogg_libgit2 Qt${QT_VERSION_MAJOR}::Gui)
# processstepsafety.cpp resolves an application bundle (.app) to its executable with CFBundle, as
# QProcess does (#259b review round 6).
if(APPLE)
  target_link_libraries(klogg_plugins PRIVATE "-framework CoreFoundation")
endif()
# Personal access tokens in the operating system credential store when QtKeychain was built.
if(TARGET klogg_qtkeychain)
  target_sources(klogg_plugins PRIVATE src/keychainpatstore.cpp)
  target_link_libraries(klogg_plugins PRIVATE klogg_qtkeychain)
endif()
