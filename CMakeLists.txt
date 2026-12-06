cmake_minimum_required(VERSION 3.22)
project(MonkTune VERSION 1.0.0)

include(FetchContent)
FetchContent_Declare(JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.4
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(MonkTune
  COMPANY_NAME "Monk"
  PLUGIN_MANUFACTURER_CODE Monk
  PLUGIN_CODE Mtun
  FORMATS VST3
  PRODUCT_NAME "MonkTune"
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT FALSE)

file(GLOB_RECURSE SRC CONFIGURE_DEPENDS Source/*.cpp)
target_sources(MonkTune PRIVATE ${SRC})
target_include_directories(MonkTune PRIVATE Source)
target_compile_features(MonkTune PRIVATE cxx_std_17)
target_compile_definitions(MonkTune PUBLIC
  JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(MonkTune
  PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)

juce_generate_juce_header(MonkTune)
