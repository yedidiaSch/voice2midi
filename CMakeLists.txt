cmake_minimum_required(VERSION 3.22)
project(Voice2Midi VERSION 0.1.0 LANGUAGES C CXX)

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
set(WARN -Wall -Wextra -Wpedantic)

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
set_source_files_properties(src/dsp/yin.cpp PROPERTIES
  COMPILE_OPTIONS "-fassociative-math;-fno-signed-zeros;-fno-trapping-math")

# ---------------- CLI tools ----------------
if(V2M_BUILD_TOOLS)
  find_package(PkgConfig)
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
add_executable(live_tests tests/test_live.cpp)
target_link_libraries(live_tests PRIVATE v2m_core)
add_test(NAME live_tests COMMAND live_tests)

# ---------------- JUCE plugin ----------------
if(V2M_BUILD_PLUGIN AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt)
  add_subdirectory(third_party/JUCE EXCLUDE_FROM_ALL)

  juce_add_plugin(Voice2Midi
    PRODUCT_NAME "Voice2Midi"
    COMPANY_NAME "toneDetector"
    BUNDLE_ID "com.tonedetector.voice2midi"
    PLUGIN_MANUFACTURER_CODE Tndt
    PLUGIN_CODE V2md
    FORMATS VST3 Standalone
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT TRUE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VST3_CATEGORIES Fx Analyzer
    COPY_PLUGIN_AFTER_BUILD TRUE)

  target_sources(Voice2Midi PRIVATE
    src/plugin/PluginProcessor.cpp
    src/plugin/PluginEditor.cpp)
  target_compile_definitions(Voice2Midi PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)
  target_link_libraries(Voice2Midi
    PRIVATE v2m_core juce::juce_audio_utils juce::juce_audio_processors
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)
elseif(V2M_BUILD_PLUGIN)
  message(WARNING "third_party/JUCE not found: plugin disabled. Clone JUCE 8 there to enable.")
endif()
