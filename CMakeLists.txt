cmake_minimum_required(VERSION 3.22)
project(RUST VERSION 0.4.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Windows: runtime statico, il plugin non chiede di installare nulla
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(DEFINED JUCE_SOURCE_DIR_LOCAL)
    add_subdirectory(${JUCE_SOURCE_DIR_LOCAL} JUCE)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.10
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

set(RUST_FORMATS VST3)
if(APPLE)
    list(APPEND RUST_FORMATS AU)
endif()
set(RUST_WEBVIEW2 FALSE)
if(WIN32)
    set(RUST_WEBVIEW2 TRUE)
endif()

juce_add_plugin(Rust
    COMPANY_NAME "INFEED"
    BUNDLE_ID com.infeed.rust
    PLUGIN_MANUFACTURER_CODE Infd
    PLUGIN_CODE IfRs
    FORMATS ${RUST_FORMATS}
    PRODUCT_NAME "RUST"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    AU_MAIN_TYPE kAudioUnitType_Effect
    VST3_CATEGORIES Fx Distortion
    NEEDS_WEBVIEW2 ${RUST_WEBVIEW2})

target_sources(Rust PRIVATE Source/PluginProcessor.cpp Source/WebEditor.cpp)

# interfaccia web (HTML, immagini, font) incorporata nel plugin: funziona offline
juce_add_binary_data(RustUI SOURCES
    ui/index.html ui/knob.webp ui/logo.webp ui/art.webp
    ui/Oswald.ttf ui/ShareTechMono.ttf ui/BigShoulders.ttf)

target_compile_definitions(Rust PUBLIC
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
if(WIN32)
    target_compile_definitions(Rust PUBLIC JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
endif()

target_link_libraries(Rust
    PRIVATE
        RustUI
        juce::juce_audio_processors
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# test offline del plugin intero (parametri, preset, stato, ponte web) senza DAW
option(RUST_TESTS "Build offline plugin test" OFF)
if(RUST_TESTS)
    juce_add_console_app(RustPluginTest PRODUCT_NAME "RustPluginTest")
    target_sources(RustPluginTest PRIVATE tests/plugin_test.cpp Source/PluginProcessor.cpp)
    target_compile_definitions(RustPluginTest PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="RUST" JucePlugin_VersionString="0.1.0" RUST_NO_WEBVIEW=1)
    target_link_libraries(RustPluginTest PRIVATE juce::juce_audio_processors juce::juce_recommended_config_flags)
endif()
