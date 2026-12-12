# Add test cpp file
add_executable(preview_decoder_fixture previewdecoder_fixture.cpp)
target_link_libraries(preview_decoder_fixture PRIVATE Qt${QT_VERSION_MAJOR}::Core)

# #259b: the program the response process step tests start (prints, sleeps, exits as asked).
add_executable(response_process_fixture response_process_fixture.cpp)
target_link_libraries(response_process_fixture PRIVATE Qt${QT_VERSION_MAJOR}::Core)

# R06b: a process that installs CILogg's crash handlers and crashes on purpose.
add_executable(crash_fixture crash_fixture.cpp)
target_link_libraries(crash_fixture PRIVATE klogg_crash_handler)

add_executable(cilogg_tests
    actionsconfig_test.cpp
    ai_provider_test.cpp
    ai_ask_test.cpp
    ai_search_test.cpp
    ai_embed_test.cpp
    ai_local_setup_test.cpp
    analysissource_test.cpp
    analysisruns_test.cpp
    actionparametersdialog_test.cpp
    responseeditdialog_test.cpp
    actionparameterseditorwidget_test.cpp
    commander_test.cpp
    crashdumps_test.cpp
    diagnostics_test.cpp
    fieldvalue_test.cpp
    datasetcontracts_test.cpp
    valuecounts_commands_test.cpp
    plugins_test.cpp
    plugin_sdk_advanced_test.cpp
    plugin_menus_test.cpp
    plugin_window_test.cpp
    plugin_choices_test.cpp
    plugin_tables_test.cpp
    plugin_trees_test.cpp
    plugin_layout_test.cpp
    plugin_repositories_test.cpp
    plugin_credentials_test.cpp
    plugin_signin_test.cpp
    plugin_github_repositories_test.cpp
    plugin_updates_test.cpp
    configpack_test.cpp
    packmerge_test.cpp
    packexport_test.cpp
    packpropose_test.cpp
    packeditors_test.cpp
    packitemforms_test.cpp
    mcp_test.cpp
    configuration_test.cpp
    highlighterset_test.cpp
    captureevaluator_test.cpp
    configurationexport_test.cpp
    encodingdetector_test.cpp
    importpreviewsdialog_test.cpp
    decoderresult_test.cpp
    legacypreviewdecode_test.cpp
    linepositionarray_test.cpp
    matchlabeler_test.cpp
    patternmatcher_test.cpp
    previewdecodeutils_test.cpp
    previewmatchstage_test.cpp
    previewassembly_test.cpp
    previewservice_test.cpp
    previewdecoder_test.cpp
    previewsource_test.cpp
    previewcommands_test.cpp
    previewroutechoices_test.cpp
    pythonruntime_test.cpp
    pythondecoder_test.cpp
    packpython_test.cpp
    searchbarlayout_test.cpp
    serialcapturesettings_test.cpp
    streamsession_actions_test.cpp
    streamsession_owner_test.cpp
    streamsession_terminal_test.cpp
    streamsession_terminal_input_test.cpp
    terminalcommands_test.cpp
    sessioninfo_test.cpp
    singleinstance_test.cpp
    ${CMAKE_SOURCE_DIR}/src/app/messagereceiver.h
    versionchecker_test.cpp
    github_signin_test.cpp
    installprepare_test.cpp
    wrappedstring_test.cpp
    datasetschema_test.cpp
    datasetreference_test.cpp
    datasetwireschema_test.cpp
    queryspec_test.cpp
    datasetpage_test.cpp
    capturedataset_test.cpp
    logformatregistry_test.cpp
    formatrecognition_test.cpp
    messageassembly_test.cpp
    formatoperations_test.cpp
    sourceformat_test.cpp
    formatschema_test.cpp
    jsonschemasubset.h
    tests_main.cpp
)

set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/fieldvalue_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/datasetcontracts_test.cpp")
# E17f: sparkline gaps are NaN.
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/plugin_layout_test.cpp")

target_link_libraries(cilogg_tests klogg_ui klogg_utils klogg_logging klogg_mcp kdsingleapp Catch2
    Qt${QT_VERSION_MAJOR}::Test)
target_include_directories(cilogg_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/app)
target_compile_definitions(cilogg_tests PRIVATE PLUGIN_FIXTURE_PATH="$<TARGET_FILE:plugin_fixture>"
    PLUGIN_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    FAKE_GIT_PATH="$<TARGET_FILE:fake_git>")
target_compile_definitions(cilogg_tests PRIVATE
    PREVIEW_APP_PATH="$<TARGET_FILE:klogg>"
    CILOGG_APP_DIR="$<TARGET_FILE_DIR:klogg>"
    PREVIEW_PUBLIC_LUA_PATH="${CMAKE_SOURCE_DIR}/test_data/message_decoders/pdu_probe.lua"
    CILOGG_EXAMPLE_PACK_PATH="${CMAKE_SOURCE_DIR}/plugins/examples/protocol-pack"
    CILOGG_ACTIONS_SCHEMA_PATH="${CMAKE_SOURCE_DIR}/schemas/actions.schema.json"
    PREVIEW_DECODER_FIXTURE_PATH="$<TARGET_FILE:preview_decoder_fixture>"
    PREVIEW_FIXTURE_PATH="$<TARGET_FILE:preview_worker_fixture>"
    CRASH_FIXTURE_PATH="$<TARGET_FILE:crash_fixture>"
    RESPONSE_PROCESS_FIXTURE_PATH="$<TARGET_FILE:response_process_fixture>"
    DATASET_WIRE_SCHEMA_PATH="${CMAKE_SOURCE_DIR}/schemas/cilogg-dataset-v1.schema.json"
    FORMAT_SCHEMA_PATH="${CMAKE_SOURCE_DIR}/schemas/cilogg-formats-v1.schema.json"
    TYPED_VALUES_FIXTURE_PATH="${CMAKE_SOURCE_DIR}/test_data/analysis/typed-values.jsonl")
add_dependencies(cilogg_tests plugin_fixture preview_worker_fixture preview_decoder_fixture fake_git klogg
    crash_fixture response_process_fixture)
set_target_properties(
    cilogg_tests
    PROPERTIES AUTOMOC ON
               OUTPUT_NAME "${PRODUCT_UNIT_TEST_EXECUTABLE_NAME}"
)

# The unit tests run as several ctest entries, each a process with its own 180 s timeout (issue #240:
# as one process the suite reached that timeout on Windows x64 and macOS x64). The test specs are
# complements of each other, so every case runs exactly once: the [plugins] cases; the other cases
# of the plugin-repository, pack and bridge slices (E13, E15, E16, E17); and all the rest. Each
# excludes the hidden [.] cases: Catch2 skips them only when no spec is given, and a spec of
# negations alone would run them (independent review of #241). No entry keeps the old name
# cilogg_tests, so a run that names it exactly finds nothing instead of a third of the suite; all
# three carry the label cilogg_unit (ctest -L cilogg_unit) (Sourcery review of #241).
# #307: the crash-fixture cases ([crashdumps]) wait on real and deliberately stalled dumps; with them
# the rest took over 180 s on Windows x64 (157 s before them), so they are a fourth entry.
# #329: the rest reached the budget again on Windows x64 (176-180 s); the preview decoder cases
# ([previewdecoder]: cold TShark starts, worker deadlines and restarts) take about a third of it,
# so they are a fifth entry.
# #259c: the response process-step cases ([process]) start real programs and wait on them, so they
# are a sixth entry.
set(CILOGG_UNIT_TEST_GROUPS
  "cilogg_tests_plugins|~[.][plugins]"
  "cilogg_tests_packs_bridges|~[.]~[plugins][E13],~[.]~[plugins][E15],~[.]~[plugins][E16],~[.]~[plugins][E17]"
  "cilogg_tests_crashdumps|~[.]~[plugins]~[E13]~[E15]~[E16]~[E17][crashdumps]"
  "cilogg_tests_previewdecoder|~[.]~[plugins]~[E13]~[E15]~[E16]~[E17]~[crashdumps][previewdecoder]"
  "cilogg_tests_process|~[.]~[plugins]~[E13]~[E15]~[E16]~[E17]~[crashdumps]~[previewdecoder][process]"
  "cilogg_tests_other|~[.]~[plugins]~[E13]~[E15]~[E16]~[E17]~[crashdumps]~[previewdecoder]~[process]")
foreach(group IN LISTS CILOGG_UNIT_TEST_GROUPS)
  string(FIND "${group}" "|" separator)
  string(SUBSTRING "${group}" 0 ${separator} name)
  math(EXPR start "${separator} + 1")
  string(SUBSTRING "${group}" ${start} -1 spec)
  add_test(
    NAME ${name}
    COMMAND $<TARGET_FILE:cilogg_tests> "${spec}" -platform offscreen
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:klogg>")
  # They share the working directory (portable settings beside the binary), so they never
  # run at the same time, not even under ctest -j.
  set_tests_properties(${name} PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE LABELS cilogg_unit)
endforeach()

set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/datasetschema_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/datasetreference_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/datasetwireschema_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/queryspec_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/datasetpage_test.cpp")
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/capturedataset_test.cpp")
# F02b2: detect_format must refuse an infinite firstLine.
set_exact_floating_point("${CMAKE_CURRENT_SOURCE_DIR}/sourceformat_test.cpp")
