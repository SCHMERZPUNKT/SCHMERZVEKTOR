cmake_minimum_required(VERSION 3.25)
project(schmerzvector VERSION 0.0.1 LANGUAGES C CXX)  # the one place the version is set

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Dynarmic (fetched by scripts/fetch-deps.sh). Only the A32 frontend is needed.
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
add_subdirectory(external/dynarmic EXCLUDE_FROM_ALL)

add_library(sv_core STATIC src/guest_mem.cpp src/userland.cpp src/jack_hle.cpp src/stubs.cpp src/hle_heap.cpp src/sdl_hle.cpp src/engine.cpp)
target_include_directories(sv_core PUBLIC src)
target_include_directories(sv_core PRIVATE external/stb)
target_compile_definitions(sv_core PUBLIC SV_VERSION="${PROJECT_VERSION}")
target_link_libraries(sv_core PUBLIC dynarmic merry::mcl)
target_compile_options(sv_core PRIVATE -Wall -Wextra)

# Headless tool: runs the guest userland and logs its syscalls (milestone 1).
add_executable(svtrace tools/svtrace.cpp)
target_link_libraries(svtrace PRIVATE sv_core)
target_include_directories(svtrace PRIVATE external/stb)

# Headless host for the engine: what a plugin does, without the plugin (tools/enginetest.cpp).
add_executable(enginetest tools/enginetest.cpp)
target_link_libraries(enginetest PRIVATE sv_core)
target_include_directories(enginetest PRIVATE external/stb)

# The plugin (VST3, AU, standalone). Needs JUCE, fetched by scripts/fetch-deps.sh.
if (EXISTS ${CMAKE_SOURCE_DIR}/external/JUCE/CMakeLists.txt)
    add_subdirectory(external/JUCE EXCLUDE_FROM_ALL)
    juce_add_plugin(SCHMERZVECTOR
        PRODUCT_NAME "SCHMERZVECTOR"
        COMPANY_NAME "SCHMERZPUNKT"
        PLUGIN_MANUFACTURER_CODE Schm
        PLUGIN_CODE Scvc
        FORMATS VST3 AU Standalone
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        VST3_CATEGORIES Instrument Synth
        AU_MAIN_TYPE kAudioUnitType_MusicDevice
        COPY_PLUGIN_AFTER_BUILD FALSE)
    target_sources(SCHMERZVECTOR PRIVATE plugin/ScProcessor.cpp plugin/ScEditor.cpp plugin/PanelView.cpp)
    target_include_directories(SCHMERZVECTOR PRIVATE plugin)
    target_compile_definitions(SCHMERZVECTOR PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(SCHMERZVECTOR PRIVATE sv_core juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
    target_compile_options(SCHMERZVECTOR PRIVATE -Wall -Wextra)

    # Headless host that loads the built VST3 (tools/plugintest.cpp).
    juce_add_console_app(plugintest PRODUCT_NAME "plugintest")
    target_sources(plugintest PRIVATE tools/plugintest.cpp)
    target_compile_definitions(plugintest PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(plugintest PRIVATE juce::juce_audio_processors juce::juce_audio_formats juce::juce_recommended_config_flags)

    # Opens the plugin's editor off screen and writes a PNG (tools/uisnapshot.cpp).
    juce_add_console_app(uisnapshot PRODUCT_NAME "uisnapshot")
    target_sources(uisnapshot PRIVATE tools/uisnapshot.cpp plugin/ScProcessor.cpp plugin/ScEditor.cpp plugin/PanelView.cpp)
    target_include_directories(uisnapshot PRIVATE plugin)
    target_compile_definitions(uisnapshot PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1 JucePlugin_Name="SCHMERZVECTOR" JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(uisnapshot PRIVATE sv_core juce::juce_audio_processors juce::juce_audio_utils juce::juce_gui_basics juce::juce_recommended_config_flags)
endif()
