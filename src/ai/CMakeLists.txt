# AI provider layer (#263 step 1): cloud (Anthropic API) and local endpoint providers, off by default;
# Ask AI (#261): scope, redaction, size cap, citations and history.
add_library(klogg_ai STATIC
  include/aiprovider.h src/aiprovider.cpp
  include/aihttpprovider.h src/aihttpprovider.cpp
  include/aifakeprovider.h src/aifakeprovider.cpp
  include/aisettings.h src/aisettings.cpp
  include/aiask.h src/aiask.cpp
  include/aiservice.h src/aiservice.cpp)
set_target_properties(klogg_ai PROPERTIES AUTOMOC ON)
target_include_directories(klogg_ai PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klogg_ai PUBLIC project_options project_warnings klogg_settings
  Qt${QT_VERSION_MAJOR}::Core Qt${QT_VERSION_MAJOR}::Network
  PRIVATE klogg_version)
# Keys in the operating system credential store when QtKeychain was built.
if(TARGET klogg_qtkeychain)
  target_sources(klogg_ai PRIVATE src/aikeychainstore.cpp)
  target_link_libraries(klogg_ai PRIVATE klogg_qtkeychain)
endif()
