# AI provider layer (#263 step 1): cloud (Anthropic API) and local endpoint providers, off by default;
# Ask AI (#261): scope, redaction, size cap, citations and history;
# natural-language search (#340): search proposals, checked with CILogg's regex engine;
# semantic search (#351): per-file vector indexes from a local embeddings endpoint;
# local setup help (#311): local server detection, machine recommendation, speed test.
add_library(klogg_ai STATIC
  include/aiprovider.h src/aiprovider.cpp
  include/aihttpprovider.h src/aihttpprovider.cpp
  include/aifakeprovider.h src/aifakeprovider.cpp
  include/aisettings.h src/aisettings.cpp
  include/aiask.h src/aiask.cpp
  include/aisearch.h src/aisearch.cpp
  include/aiembed.h src/aiembed.cpp
  include/aiembedservice.h src/aiembedservice.cpp
  include/ailocalsetup.h src/ailocalsetup.cpp src/aimodelcatalog.cpp src/aimachineinfo.cpp
  include/aiservice.h src/aiservice.cpp)
set_target_properties(klogg_ai PROPERTIES AUTOMOC ON)
target_include_directories(klogg_ai PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klogg_ai PUBLIC project_options project_warnings klogg_settings
  Qt${QT_VERSION_MAJOR}::Core Qt${QT_VERSION_MAJOR}::Network
  PRIVATE klogg_version klogg_regex)
# Keys in the operating system credential store when QtKeychain was built.
if(TARGET klogg_qtkeychain)
  target_sources(klogg_ai PRIVATE src/aikeychainstore.cpp)
  target_link_libraries(klogg_ai PRIVATE klogg_qtkeychain)
  # On Linux QtKeychain is built only with Qt DBus: the store checks the session bus with it.
  if(UNIX AND NOT APPLE)
    target_link_libraries(klogg_ai PRIVATE Qt${QT_VERSION_MAJOR}::DBus)
    target_compile_definitions(klogg_ai PRIVATE CILOGG_AI_SESSION_BUS_CHECK=1)
  endif()
endif()
