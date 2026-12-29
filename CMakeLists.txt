cmake_minimum_required(VERSION 3.22)
project(zepisco VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(zepisco
    PRODUCT_NAME "zepis.co"
    COMPANY_NAME "zepis"
    PLUGIN_MANUFACTURER_CODE Zpco
    PLUGIN_CODE Zps1
    FORMATS VST3
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    VST3_CATEGORIES Instrument Drum
    NEEDS_WEBVIEW2 TRUE)

juce_add_binary_data(ui SOURCES ui/index.html)
target_sources(zepisco PRIVATE Source/Plugin.cpp)
target_compile_definitions(zepisco PUBLIC
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(zepisco PRIVATE ui juce::juce_audio_utils juce::juce_gui_extra
    PUBLIC juce::juce_recommended_config_flags)
