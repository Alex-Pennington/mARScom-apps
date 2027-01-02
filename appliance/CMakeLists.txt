cmake_minimum_required(VERSION 3.16)
project(appliance_core C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
add_compile_options(-Wall -Wextra)
# The cipher slot's modules are shared libraries built from the same code.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_INSTALL_DOCDIR share/doc/phoenix-nest-mars)
include(GNUInstallDirs)

# -DPNA_ALE_ONLY=ON builds the ALE side (pna_ale) alone, looking for none of
# the message core's libraries.
option(PNA_ALE_ONLY "Build only pna_ale, the ALE side, with no message core" OFF)
find_package(Threads REQUIRED)
# pna_ale reads greybeard-ale's LQA database (heard_stations), so it needs SQLite.
find_package(SQLite3 REQUIRED)
if(NOT PNA_ALE_ONLY)
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
  find_package(ZLIB REQUIRED)
  find_package(EXPAT REQUIRED)
endif()

# The guide's pages (guide/*.page, src/guide.h), built in the same way.
file(GLOB PNA_PAGE_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/guide/*.page ${CMAKE_CURRENT_SOURCE_DIR}/guide/ste/*.page)
list(SORT PNA_PAGE_FILES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PNA_PAGE_FILES})
set(PNA_PAGES_CPP ${CMAKE_CURRENT_BINARY_DIR}/builtin_pages.cpp)
set(_pna_pages_body "")
set(_pna_ste_body "")
foreach(_f ${PNA_PAGE_FILES})
  file(READ ${_f} _t)
  get_filename_component(_n ${_f} NAME_WE)
  set(_body _pna_pages_body)
  if(_f MATCHES "/guide/ste/")
    set(_body _pna_ste_body)
  endif()
  string(APPEND ${_body} "        {\"${_n}\", R\"PNAPAGE(${_t})PNAPAGE\"},\n")
endforeach()
file(WRITE ${PNA_PAGES_CPP}.new "// Made by CMake from guide/*.page. Don't edit.\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/guide.h\"\nnamespace pna {\nnamespace guide {\nconst std::vector<std::pair<std::string, std::string>>& builtin_texts(bool ste) {\n    static const std::vector<std::pair<std::string, std::string>> t = {\n${_pna_pages_body}    };\n    static const std::vector<std::pair<std::string, std::string>> simplified = {\n${_pna_ste_body}    };\n    return ste ? simplified : t;\n}\n}  // namespace guide\n}  // namespace pna\n")
configure_file(${PNA_PAGES_CPP}.new ${PNA_PAGES_CPP} COPYONLY)

# The ten operator steps (setup/steps.json; src/guide.h, walk), in a file of
# their own: test_guide_language links without builtin_pages.cpp.
set(PNA_WALK_CPP ${CMAKE_CURRENT_BINARY_DIR}/builtin_walk.cpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/setup/steps.json)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/setup/steps.json _pna_walk)
file(WRITE ${PNA_WALK_CPP}.new "// Made by CMake from setup/steps.json. Don't edit.\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/guide.h\"\nnamespace pna {\nnamespace guide {\nnamespace walk {\nconst std::string& model_text() {\n    static const std::string t = R\"PNAWALK(${_pna_walk})PNAWALK\";\n    return t;\n}\n}  // namespace walk\n}  // namespace guide\n}  // namespace pna\n")
configure_file(${PNA_WALK_CPP}.new ${PNA_WALK_CPP} COPYONLY)

# The build and version GUIDE's Ask tells the help runner (help_ask): the git
# commit and its description at configure time, "unknown" outside a checkout.
find_package(Git QUIET)
set(PNA_BUILD_ID unknown)
set(PNA_VERSION_ID unknown)
if(GIT_FOUND)
  execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                  OUTPUT_VARIABLE _id OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc)
  if(_rc EQUAL 0 AND _id)
    set(PNA_BUILD_ID ${_id})
  endif()
  execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --always --dirty WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                  OUTPUT_VARIABLE _ver OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc)
  if(_rc EQUAL 0 AND _ver)
    set(PNA_VERSION_ID ${_ver})
  endif()
endif()
set_source_files_properties(src/api_help.cpp PROPERTIES COMPILE_DEFINITIONS "PNA_BUILD_ID=\"${PNA_BUILD_ID}\";PNA_VERSION_ID=\"${PNA_VERSION_ID}\"")

# The ALE side, as a library of its own: a terminal with no message core
# (store, compose, ACP 126/127/201, received, BBS, forms, route, codress,
# bundle, parts) links this and nothing of pna_core. Its API handlers reach
# the station only through AleHost (src/ale_host.h). The guard below fails
# the configure if a messaging source is ever listed here.
set(PNA_ALE_SOURCES
  src/json.cpp
  src/sha256.cpp
  src/sha1.cpp
  src/run_program.cpp
  src/net.cpp
  src/frame.cpp
  src/frequency_text.cpp
  src/config.cpp
  src/services.cpp
  src/records.cpp
  src/settings.cpp
  src/first_start.cpp
  src/channels.cpp
  src/link_monitor.cpp
  src/s5066.cpp
  src/s5066_client.cpp
  src/gale_key.cpp
  src/line_server.cpp
  src/ale_host.cpp
  src/emcon.cpp
  src/station_view.cpp
  src/tuner.cpp
  src/flac.cpp
  src/api_channels.cpp
  src/api_station.cpp
  src/api_help.cpp
  src/web_server.cpp
  src/api_ale.cpp
  src/api_key.cpp
  src/api_steps.cpp
  src/api_audio.cpp
  src/ale_api.cpp
  src/store_mode.cpp
  src/guide.cpp
  src/help_ask.cpp
  ${PNA_PAGES_CPP}
  ${PNA_WALK_CPP})
set(PNA_MESSAGING_SOURCES
  store acp126 acp127 acp201 compose received bbs api_bbs forms api_forms codress route bundle parts
  filemsg core api_server api_guide api_ops api_inbox api_roundtrip station keys crypto digest ops
  mars_import cipher_slot cipher_check msg_form service_cipher)
foreach(_s ${PNA_ALE_SOURCES})
  get_filename_component(_b ${_s} NAME_WE)
  if(_b IN_LIST PNA_MESSAGING_SOURCES)
    message(FATAL_ERROR "pna_ale lists ${_s}, a messaging source: the ALE side must link with no message core (see README, ALE-only build)")
  endif()
endforeach()
add_library(pna_ale STATIC ${PNA_ALE_SOURCES})
target_include_directories(pna_ale PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(pna_ale PUBLIC Threads::Threads SQLite::SQLite3)

# This test links pna_ale and no other library of ours, so it fails to link if
# pna_ale ever needs the message core.
enable_testing()
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME layer_dependencies COMMAND "${Python3_EXECUTABLE}" -B
           "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_layers.py")
endif()
add_executable(test_ale_only tests/test_ale_only.cpp)
target_link_libraries(test_ale_only PRIVATE pna_ale)
target_compile_definitions(test_ale_only PRIVATE PNA_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}" PNA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME test_ale_only COMMAND test_ale_only)
if(PNA_ALE_ONLY)
  return()
endif()

# The forms built into the program (forms/*.form, docs/forms.md). A member's
# own changes live beside the station's database and need no rebuild; these
# are the ones a box comes with.
file(GLOB PNA_FORM_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/forms/*.form)
list(SORT PNA_FORM_FILES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PNA_FORM_FILES})  # an edited form reconfigures
set(PNA_FORMS_CPP ${CMAKE_CURRENT_BINARY_DIR}/builtin_forms.cpp)
set(_pna_forms_body "")
foreach(_f ${PNA_FORM_FILES})
  file(READ ${_f} _t)
  get_filename_component(_n ${_f} NAME_WE)
  string(APPEND _pna_forms_body "        {\"${_n}\", R\"PNAFORM(${_t})PNAFORM\"},\n")
endforeach()
file(WRITE ${PNA_FORMS_CPP}.new "// Made by CMake from forms/*.form. Don't edit.\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/forms.h\"\nnamespace pna {\nnamespace forms {\nconst std::vector<std::pair<std::string, std::string>>& builtin_texts() {\n    static const std::vector<std::pair<std::string, std::string>> t = {\n${_pna_forms_body}    };\n    return t;\n}\n}  // namespace forms\n}  // namespace pna\n")
configure_file(${PNA_FORMS_CPP}.new ${PNA_FORMS_CPP} COPYONLY)

# Training's sample traffic (src/training.h): the scrubbed MARS samples in
# tests/fixtures, kept byte for byte (they hold the stray bytes of noisy
# receptions), so built in as hex.
file(GLOB PNA_SAMPLE_FILES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mars-samples/*.txt
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mars-samples-b2/*.txt)
list(SORT PNA_SAMPLE_FILES)
set(PNA_SAMPLES_CPP ${CMAKE_CURRENT_BINARY_DIR}/builtin_samples.cpp)
set(_pna_samples_body "")
foreach(_f ${PNA_SAMPLE_FILES})
  file(READ ${_f} _h HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "\\\\x\\1" _h "${_h}")
  get_filename_component(_d ${_f} DIRECTORY)
  get_filename_component(_d ${_d} NAME)
  get_filename_component(_n ${_f} NAME_WE)
  string(APPEND _pna_samples_body "        {\"${_d}/${_n}\", std::string(\"${_h}\", sizeof(\"${_h}\") - 1)},\n")
endforeach()
file(WRITE ${PNA_SAMPLES_CPP}.new "// Made by CMake from tests/fixtures/mars-samples*/*.txt. Don't edit.\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/src/training.h\"\nnamespace pna {\nconst std::vector<std::pair<std::string, std::string>>& training_samples() {\n    static const std::vector<std::pair<std::string, std::string>> t = {\n${_pna_samples_body}    };\n    return t;\n}\n}  // namespace pna\n")
configure_file(${PNA_SAMPLES_CPP}.new ${PNA_SAMPLES_CPP} COPYONLY)

add_library(pna_core STATIC
  src/store.cpp
  src/loopback_modem.cpp
  src/core.cpp
  src/api_server.cpp
  src/greybeard_modem.cpp
  src/acp127.cpp
  src/filemsg.cpp
  src/acp126.cpp
  src/acp201.cpp
  src/compose.cpp
  src/received.cpp
  src/msg_form.cpp
  modules/mars/rules.cpp
  modules/mars/read.cpp
  modules/mars/digest.cpp
  modules/mars/compose.cpp
  modules/ars/rules.cpp
  modules/ars/cipher.cpp
  modules/registry.cpp
  src/ops.cpp
  src/api_ops.cpp
  src/crypto.cpp
  src/digest.cpp
  src/keys.cpp
  src/codress.cpp
  src/station.cpp
  src/bundle.cpp
  src/parts.cpp
    src/forms.cpp
    src/api_forms.cpp
    ${PNA_FORMS_CPP}
    src/api_guide.cpp
    src/training.cpp
    ${PNA_SAMPLES_CPP}
  src/table.cpp
  src/mars_import.cpp
  src/appa.cpp
  src/appa_modem.cpp
  src/cipher_slot.cpp
  src/service_cipher.cpp
  src/cipher_check.cpp
  src/bbs.cpp
  src/api_bbs.cpp
  src/route.cpp
  src/api_roundtrip.cpp
  src/api_inbox.cpp
  modules/pna_aes.cpp
  src/forms_guide.cpp
  src/first_start_core.cpp)
target_link_libraries(pna_core PUBLIC pna_ale SQLite::SQLite3 Threads::Threads OpenSSL::Crypto ZLIB::ZLIB EXPAT::EXPAT ${CMAKE_DL_LIBS})

# Link the initializer directly into every full-core executable (including
# tests). A static archive member with only a constructor can be skipped.
add_library(pna_core_startup OBJECT src/core_startup.cpp)
target_sources(pna_core INTERFACE
  "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:$<TARGET_OBJECTS:pna_core_startup>>")

# Our own cipher as a loadable module (docs/cipher-slot.md), to prove the
# slot and the harness on a real shared library.
add_library(pna-aes MODULE modules/pna_aes_entry.cpp)
set_target_properties(pna-aes PROPERTIES PREFIX "" OUTPUT_NAME "pna-aes")
target_link_libraries(pna-aes PRIVATE pna_core)

add_executable(pna-cipher-check tools/cipher_check.cpp)
target_link_libraries(pna-cipher-check PRIVATE pna_core)

add_executable(appliance-core src/main.cpp)
target_link_libraries(appliance-core PRIVATE pna_core)

add_executable(appliance-cli tools/appliance_cli.cpp)
target_link_libraries(appliance-cli PRIVATE pna_core)

add_executable(pna-keymaster tools/keymaster.cpp)
target_link_libraries(pna-keymaster PRIVATE pna_core)

enable_testing()
# Cipher modules made only for the tests (tests/modules/): a toy text-form
# module and a broken one the harness must fail. Neither is a real cipher.
add_library(test_text_module MODULE tests/modules/text_module.c)
set_target_properties(test_text_module PROPERTIES PREFIX "")
target_link_libraries(test_text_module PRIVATE OpenSSL::Crypto)
add_library(test_broken_module MODULE tests/modules/broken_module.c)
# A module that takes the name of the cipher with the published key.
add_library(test_reserved_module MODULE tests/modules/reserved_module.c)
set_target_properties(test_reserved_module PROPERTIES PREFIX "")
set_target_properties(test_broken_module PROPERTIES PREFIX "")
add_library(test_template_module MODULE sdk/cipher_template.c)
set_target_properties(test_template_module PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
target_include_directories(test_template_module PRIVATE sdk)

foreach(t test_frame test_core test_greybeard test_acp127 test_received test_templates test_compose test_link test_ops test_sched test_config test_crypto test_codress test_station test_badday test_import test_s5066 test_appa test_appa_m110 test_cipher_slot test_cp_link test_acp127_ops test_groundzero test_firststart test_forms test_parts test_guide test_bbs test_inbox test_web test_tuner test_training test_station_view test_settings test_worlds test_route_next test_bbs_worlds test_gale_key test_records test_bbs_migrate test_sis_controller test_setup_status test_scanner_trim test_audio_levels test_capture_audio test_flac test_recordings test_rx_log test_receivers_status test_station_shapes test_recordings_map test_services_s2 test_channels_record test_steps test_ale_call test_roundtrip test_no_service_names test_all_captures test_qsl_any test_receipt_back test_receipt_address test_core_api test_rx_service_link test_standing_busy test_key_cnsa test_send_payload_mode test_help_ask test_voice_no_decoder test_guide_language test_golden test_clear_raw test_form_rules test_service_rules test_ars_cipher test_emcon test_store_lock test_walk_model test_setup_walk)
  add_executable(${t} tests/${t}.cpp)
  target_link_libraries(${t} PRIVATE pna_core)
  target_compile_definitions(${t} PRIVATE PNA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" PNA_BUILD_DIR="${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME ${t} COMMAND ${t})
endforeach()
# test_golden fills the cipher slot with a module that gives the same bytes
# every time. It is for that test only: no cipher, never installed.
add_library(test_fixed_module MODULE tests/modules/fixed_module.c)
set_target_properties(test_fixed_module PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
add_dependencies(test_golden test_fixed_module)
add_dependencies(test_ars_cipher test_text_module test_reserved_module)
add_library(test_fixed_text_module MODULE tests/modules/fixed_text_module.c)
set_target_properties(test_fixed_text_module PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
add_dependencies(test_golden test_fixed_text_module)
# test_firststart runs the real service and CLI.
add_test(NAME test_check_service_tables COMMAND ${CMAKE_COMMAND}
  -DCORE=$<TARGET_FILE:appliance-core>
  -DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/services
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/check-service-tables
  -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_service_tables.cmake)
# The amateur fixture stays the shipped table, byte for byte.
add_test(NAME test_amateur_fixture COMMAND ${CMAKE_COMMAND}
  -DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/services/amateur.json
  -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_amateur_fixture.cmake)
# The test services (AFMARS, AMARS, ARS; greybeard-ale tests/make_test_services.py) load in the core too.
add_test(NAME test_check_test_service_tables COMMAND ${CMAKE_COMMAND}
  -DCORE=$<TARGET_FILE:appliance-core>
  -DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/test-services
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/check-test-service-tables
  -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_service_tables.cmake)

# test_steps again under a TMPDIR longer than a Unix socket path (sun_path,
# 108 bytes) (#33). The padding alone is over 108 characters, so the TMPDIR
# is too long wherever the build directory sits. The setup test makes it.
set(PNA_LONG_TMPDIR ${CMAKE_CURRENT_BINARY_DIR}/long-tmpdir/padding-to-push-a-socket-path-past-sun-path-0123456789/padding-to-push-a-socket-path-past-sun-path-0123456789)
add_test(NAME test_steps_long_tmpdir_setup COMMAND ${CMAKE_COMMAND} -E make_directory ${PNA_LONG_TMPDIR})
set_tests_properties(test_steps_long_tmpdir_setup PROPERTIES FIXTURES_SETUP long_tmpdir)
add_test(NAME test_steps_long_tmpdir COMMAND test_steps)
set_tests_properties(test_steps_long_tmpdir PROPERTIES
  ENVIRONMENT "TMPDIR=${PNA_LONG_TMPDIR}"
  FIXTURES_REQUIRED long_tmpdir)

# test_emcon kills the real service and starts it again.
add_dependencies(test_emcon appliance-core)
# test_setup_walk starts, kills and starts again the real service.
add_dependencies(test_setup_walk appliance-core)
add_dependencies(test_greybeard appliance-core)
add_dependencies(test_firststart appliance-core appliance-cli)
# test_bbs_migrate starts and stops the real service.
add_dependencies(test_bbs_migrate appliance-core)
# test_rx_service_link runs the real service and CLI.
add_dependencies(test_rx_service_link appliance-core appliance-cli)
# test_key_cnsa runs pna-keymaster, with the toy module for another cipher's tape.
add_dependencies(test_key_cnsa pna-keymaster test_text_module)

# Installing: the programs, the example settings, the systemd user service
# and the operator docs. packaging/install.sh does this for one user.
install(TARGETS appliance-core appliance-cli pna-keymaster pna-cipher-check RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
set(BINDIR ${CMAKE_INSTALL_FULL_BINDIR})
set(DOCDIR ${CMAKE_INSTALL_FULL_DOCDIR})
configure_file(packaging/appliance-core.service.in ${CMAKE_CURRENT_BINARY_DIR}/appliance-core.service @ONLY)
install(FILES packaging/cpu-plan.py packaging/appliance.conf.example ${CMAKE_CURRENT_BINARY_DIR}/appliance-core.service
        DESTINATION ${CMAKE_INSTALL_DATADIR}/appliance-core)
install(FILES README.md api/core-api.json docs/api.md docs/gale-web-screens.md docs/quick-start.md docs/crypto.md docs/formats.md docs/stanag-5066-client.md docs/appendix-a-driver.md docs/cipher-slot.md docs/cipher-adapter-guide.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
