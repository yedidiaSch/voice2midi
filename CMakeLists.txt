cmake_minimum_required(VERSION 3.22)
project(Voice2Midi VERSION 0.1.0 LANGUAGES C CXX)

# ---------------- product identity ----------------
# The only place the names and IDs are defined (the version is in project() above).
# Packages, installers and workflows derive theirs from these.
set(V2M_PRODUCT_NAME "Voice2Midi")
set(V2M_COMPANY_NAME "toneDetector")
set(V2M_BUNDLE_ID "com.tonedetector.voice2midi") # also the installer IDs
set(V2M_MANUFACTURER_CODE Tndt)
set(V2M_PLUGIN_CODE V2md)

# Release builds on Windows must not need the Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(V2M_BUILD_PLUGIN "Build the JUCE VST3/Standalone plugin" ON)
option(V2M_BUILD_TOOLS "Build CLI tools (tuner, wav2mid)" ON)

find_package(Threads REQUIRED)
if(MSVC)
  set(WARN /W4)
  add_compile_options(/utf-8) # sources and string literals contain non-ASCII characters
else()
  set(WARN -Wall -Wextra -Wpedantic)
endif()

# ---------------- core (no JUCE, real-time safe engine) ----------------
add_library(v2m_core STATIC
  src/core/note.cpp
  src/dsp/yin.cpp
  src/dsp/fft.cpp
  src/dsp/feature_analyzer.cpp
  src/dsp/pitch_tracker.cpp
  src/midi/note_segmenter.cpp
  src/midi/live_segmenter.cpp
  src/engine/live_analyzer.cpp
  src/midi/expression_mapper.cpp
  src/midi/smf_writer.cpp
  src/engine/voice_to_midi.cpp
  src/audio/wav_source.cpp
  src/audio/signal_source.cpp
  src/app/engine.cpp)
target_include_directories(v2m_core PUBLIC src)
target_link_libraries(v2m_core PUBLIC Threads::Threads)
target_compile_options(v2m_core PRIVATE ${WARN})
# Let the YIN difference loop vectorize (float reduction needs reassociation).
if(MSVC)
  set(V2M_YIN_FLAGS "/fp:fast")
else()
  set(V2M_YIN_FLAGS "-fassociative-math;-fno-signed-zeros;-fno-trapping-math")
endif()
set_source_files_properties(src/dsp/yin.cpp PROPERTIES COMPILE_OPTIONS "${V2M_YIN_FLAGS}")

# ---------------- CLI tools ----------------
if(V2M_BUILD_TOOLS)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux") # ALSA only; skips stray pkg-config installs elsewhere
    find_package(PkgConfig)
  endif()
  if(PkgConfig_FOUND)
    pkg_check_modules(ALSA IMPORTED_TARGET alsa)
  endif()
  add_executable(tone_detector src/app/main.cpp src/ui/terminal_display.cpp)
  target_link_libraries(tone_detector PRIVATE v2m_core)
  target_compile_options(tone_detector PRIVATE ${WARN})
  if(ALSA_FOUND)
    target_sources(tone_detector PRIVATE src/audio/alsa_source.cpp)
    target_link_libraries(tone_detector PRIVATE PkgConfig::ALSA)
    target_compile_definitions(tone_detector PRIVATE TONE_HAVE_ALSA)
  endif()

  if(ALSA_FOUND)
    add_executable(v2m_live src/app/live.cpp src/audio/alsa_source.cpp)
    target_link_libraries(v2m_live PRIVATE v2m_core PkgConfig::ALSA)
    target_compile_options(v2m_live PRIVATE ${WARN})
  endif()

  add_executable(wav2mid src/app/wav2mid.cpp)
  target_link_libraries(wav2mid PRIVATE v2m_core)
  target_compile_options(wav2mid PRIVATE ${WARN})
endif()

# ---------------- tests ----------------
enable_testing()
add_executable(core_tests tests/test_main.cpp)
target_link_libraries(core_tests PRIVATE v2m_core)
add_test(NAME core_tests COMMAND core_tests)
add_executable(v2m_tests tests/test_v2m.cpp)
target_link_libraries(v2m_tests PRIVATE v2m_core)
add_test(NAME v2m_tests COMMAND v2m_tests)
add_executable(dsp_tests tests/test_dsp.cpp)
target_link_libraries(dsp_tests PRIVATE v2m_core)
add_test(NAME dsp_tests COMMAND dsp_tests)
add_executable(segmentation_tests tests/test_segmentation.cpp)
target_link_libraries(segmentation_tests PRIVATE v2m_core)
add_test(NAME segmentation_tests COMMAND segmentation_tests)
add_executable(live_tests tests/test_live.cpp)
target_link_libraries(live_tests PRIVATE v2m_core)
add_test(NAME live_tests COMMAND live_tests)
add_executable(qa_tests tests/test_qa.cpp)
target_link_libraries(qa_tests PRIVATE v2m_core)
add_test(NAME qa_tests COMMAND qa_tests)

# ---------------- JUCE plugin ----------------
if(V2M_BUILD_PLUGIN AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt)
  add_subdirectory(third_party/JUCE EXCLUDE_FROM_ALL)

  set(V2M_FORMATS VST3 Standalone)
  if(APPLE)
    list(APPEND V2M_FORMATS AU)
  endif()
  # On Windows the system VST3 folder needs administrator rights, so copying is opt-in there.
  if(WIN32)
    set(V2M_COPY_DEFAULT OFF)
  else()
    set(V2M_COPY_DEFAULT ON)
  endif()
  option(V2M_COPY_PLUGIN "Install the plugin into the user's plugin folder after building" ${V2M_COPY_DEFAULT})

  juce_add_plugin(Voice2Midi
    PRODUCT_NAME "${V2M_PRODUCT_NAME}"
    COMPANY_NAME "${V2M_COMPANY_NAME}"
    BUNDLE_ID "${V2M_BUNDLE_ID}"
    PLUGIN_MANUFACTURER_CODE ${V2M_MANUFACTURER_CODE}
    PLUGIN_CODE ${V2M_PLUGIN_CODE}
    FORMATS ${V2M_FORMATS}
    MICROPHONE_PERMISSION_ENABLED TRUE # macOS standalone gets no input without it
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT TRUE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VST3_CATEGORIES Fx Analyzer
    COPY_PLUGIN_AFTER_BUILD ${V2M_COPY_PLUGIN})

  target_sources(Voice2Midi PRIVATE
    src/plugin/PluginProcessor.cpp
    src/plugin/PluginEditor.cpp)
  target_compile_definitions(Voice2Midi PUBLIC
    V2M_PRODUCT_NAME="${V2M_PRODUCT_NAME}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)
  target_link_libraries(Voice2Midi
    PRIVATE v2m_core juce::juce_audio_utils juce::juce_audio_processors
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

  # Renders the editor to PNG files and checks the processor, without a display or audio device.
  juce_add_console_app(editor_snapshot)
  target_sources(editor_snapshot PRIVATE
    tools/editor_snapshot.cpp
    src/plugin/PluginProcessor.cpp
    src/plugin/PluginEditor.cpp)
  target_compile_definitions(editor_snapshot PRIVATE
    V2M_PRODUCT_NAME="${V2M_PRODUCT_NAME}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1) # to run the editor's timers for a moment
  target_link_libraries(editor_snapshot
    PRIVATE v2m_core juce::juce_audio_utils juce::juce_audio_processors
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

  # Packaging: `cmake -DCONFIG=Release -P <build>/package.cmake` after a build.
  string(TOLOWER "${V2M_PRODUCT_NAME}" V2M_FILE_STEM)
  string(REPLACE " " "-" V2M_FILE_STEM "${V2M_FILE_STEM}")
  set(V2M_ARTEFACTS "${CMAKE_CURRENT_BINARY_DIR}/Voice2Midi_artefacts")
  configure_file(cmake/package.cmake.in "${CMAKE_BINARY_DIR}/package.cmake" @ONLY)
  configure_file(cmake/product.env.in "${CMAKE_BINARY_DIR}/product.env" @ONLY NEWLINE_STYLE LF) # bash reads it
elseif(V2M_BUILD_PLUGIN)
  message(WARNING "third_party/JUCE not found: plugin disabled. Clone JUCE 8 there to enable.")
endif()
