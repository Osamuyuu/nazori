cmake_minimum_required(VERSION 3.22)

if(APPLE)
    # universal binary (Apple Silicon + Intel), runs on macOS 10.15+
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum macOS version")
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Target architectures")
endif()

project(Nazori VERSION 1.2.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# static MSVC runtime: the plug-in does not depend on a VC++ redistributable being installed
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# ---------------------------------------------------------------- engine (no JUCE)
# nazori_core is pure C++17: the engine API (core/Engine.h) with the STUB implementation (core/EngineStub.cpp; the
# real engine replaces that file), the archive format, the playback resampler, and the port's building blocks
# (core/dsp: numpy / scipy semantics, core/io: array dumps; docs/port.md). The plug-in and every tool link it.
# Every core/**/*.cpp is part of it (CONFIGURE_DEPENDS: a new file is picked up at the next build without editing
# this file), so keep only library sources under core/.
file(GLOB_RECURSE NAZORI_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/core/*.cpp")
file(GLOB_RECURSE NAZORI_CORE_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/core/*.h")
add_library(nazori_core STATIC ${NAZORI_CORE_SOURCES} ${NAZORI_CORE_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/core" FILES ${NAZORI_CORE_SOURCES} ${NAZORI_CORE_HEADERS})
target_include_directories(nazori_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/core")
target_compile_options(nazori_core PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /W4>)
# no fused multiply-add anywhere in the port (core/dsp/FloatingPoint.h): Clang honours the pragma there, GCC needs the
# flag (its GNU modes default to -ffp-contract=fast); for Clang the flag only repeats the pragma
if(NOT MSVC)    # GCC / Clang / Apple Clang drivers (MSVC and clang-cl use the pragma)
    target_compile_options(nazori_core PRIVATE -ffp-contract=off)
endif()
target_compile_definitions(nazori_core PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
set_target_properties(nazori_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------- JUCE
# an existing checkout given with -DNAZORI_JUCE_DIR=..., else ./JUCE, else fetch JUCE 9.0.6
set(NAZORI_JUCE_DIR "" CACHE PATH "Existing JUCE checkout to build against (optional)")
if(NAZORI_JUCE_DIR AND EXISTS "${NAZORI_JUCE_DIR}/CMakeLists.txt")
    add_subdirectory("${NAZORI_JUCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JUCE/CMakeLists.txt")
    add_subdirectory(JUCE)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 9.0.6
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

# ARA SDK 2.3.0 (Apache-2.0), the version JUCE 9.0.6 expects; must be set before any target that uses it
juce_set_ara_sdk_path("${CMAKE_CURRENT_SOURCE_DIR}/third_party/ARA_SDK")

set(NAZORI_FORMATS VST3)
if(APPLE)
    list(APPEND NAZORI_FORMATS AU)
endif()

juce_add_plugin(Nazori
    COMPANY_NAME "Osamuyuu"
    # ARA requires a non-empty information URL in the factory (ARATestHost validates it); this is the house's GitHub
    COMPANY_WEBSITE "https://github.com/Osamuyuu"
    PRODUCT_NAME "Nazori"
    PLUGIN_MANUFACTURER_CODE Rply
    PLUGIN_CODE Nzr1
    FORMATS ${NAZORI_FORMATS}
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    IS_ARA_EFFECT TRUE
    # JUCE wants the C string literal, quotes included; change both when the archive format becomes incompatible
    # (and list the old archive ID in ARA_COMPATIBLE_ARCHIVE_IDS)
    ARA_FACTORY_ID "\"com.osamuyuu.nazori.arafactory.1\""
    ARA_DOCUMENT_ARCHIVE_ID "\"com.osamuyuu.nazori.aradocumentarchive.1\""
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Fx "Pitch Shift"
    AU_MAIN_TYPE kAudioUnitType_Effect
    BUNDLE_ID com.osamuyuu.nazori
    DESCRIPTION "Reference-matching pitch and timing correction (ARA)"
    NEEDS_WEB_BROWSER FALSE
    NEEDS_CURL FALSE)

# the editor's view (EditorView, theme, look-and-feel) is built against a plain ViewState / EditorActions and is also
# compiled into NazoriUiShot; the ARA-facing parts are not
set(NAZORI_UI_SOURCES
    Source/NazoriTheme.cpp
    Source/NazoriLookAndFeel.cpp
    Source/EditorView.cpp
    Source/NoteEditorView.cpp)

set(NAZORI_SOURCES
    ${NAZORI_UI_SOURCES}
    Source/SharedState.cpp
    Source/DocumentController.cpp
    Source/PlaybackRenderer.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)

target_sources(Nazori PRIVATE ${NAZORI_SOURCES})

target_compile_definitions(Nazori
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0)

target_compile_options(Nazori PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

# the exported NazoriTest_Command and the injected allocation failure that tests/check_shell.py drives (both inactive
# unless the environment variable NAZORI_TEST_HOOKS is set); turn off for a release build
option(NAZORI_TEST_HOOKS "Compile the test entry point NazoriTest_Command into the plug-in" ON)
# (only for the files that have test code: turning it off compiles those again, not the whole plug-in)
if(NAZORI_TEST_HOOKS)
    set_property(SOURCE Source/SharedState.cpp Source/DocumentController.cpp Source/NazoriTheme.cpp APPEND PROPERTY COMPILE_DEFINITIONS NAZORI_TEST_HOOKS=1)
endif()

target_link_libraries(Nazori
    PRIVATE
        nazori_core
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# ---------------------------------------------------------------- tools (not shipped)
option(NAZORI_BUILD_TOOLS "Build the engine CLI, the parity dump tool, the ARA test host and the UI snapshot tool" ON)
if(NAZORI_BUILD_TOOLS)
    # engine only: ref.wav tgt.wav -> out.wav (no JUCE)
    add_executable(NazoriCli tools/NazoriCli.cpp)
    target_link_libraries(NazoriCli PRIVATE nazori_core)
    target_compile_options(NazoriCli PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_compile_definitions(NazoriCli PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)

    # engine port parity tool (no JUCE): NazoriDump <command> in.nzd out.nzd; one tools/dump_<module>.cpp per module
    # of the port (picked up by the glob, so adding one needs no edit here); tools/parity/*.py drive it
    file(GLOB NAZORI_DUMP_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/dump_*.cpp")
    add_executable(NazoriDump tools/NazoriDump.cpp tools/DumpTool.h ${NAZORI_DUMP_SOURCES})
    target_link_libraries(NazoriDump PRIVATE nazori_core)
    target_compile_options(NazoriDump PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /W4>)
    target_compile_definitions(NazoriDump PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)

    # allocation-failure and peak-memory probe of the render port (no JUCE). It replaces the global operator new, so
    # it is a tool of its own: tools/oom/drive.py sweeps the failing allocation over render / octaveSpans,
    # tools/oom/memcheck.py checks render::estimateRenderBytes against the bytes a call really holds (docs/port_render.md)
    add_executable(NazoriOomTest tools/oom/oomtest.cpp)
    target_link_libraries(NazoriOomTest PRIVATE nazori_core)
    target_compile_options(NazoriOomTest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /W4>)
    target_compile_definitions(NazoriOomTest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)

    # the same for the engine's entry points, in one process: every allocation failing, a cancel after every allocation
    # (tools/parity/check_engine.py, part oom)
    add_executable(NazoriOomEngine tools/oom/oomengine.cpp)
    target_link_libraries(NazoriOomEngine PRIVATE nazori_core)
    target_compile_options(NazoriOomEngine PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8 /W4>)
    target_compile_definitions(NazoriOomEngine PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)

    # console ARA host on JUCE's ARA hosting classes
    juce_add_console_app(NazoriAraHost PRODUCT_NAME "NazoriAraHost")
    target_sources(NazoriAraHost PRIVATE tools/NazoriAraHost.cpp)
    target_compile_definitions(NazoriAraHost PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_ARA=1
                               JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_compile_options(NazoriAraHost PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(NazoriAraHost PRIVATE nazori_core juce::juce_audio_processors juce::juce_audio_formats
                          PUBLIC juce::juce_recommended_config_flags)

    # the real editor view against a fake model, rendered to PNG
    juce_add_console_app(NazoriUiShot PRODUCT_NAME "NazoriUiShot")
    target_sources(NazoriUiShot PRIVATE tools/NazoriUiShot.cpp ${NAZORI_UI_SOURCES})
    target_compile_definitions(NazoriUiShot PRIVATE "JucePlugin_Name=\"Nazori\"" "JucePlugin_VersionString=\"${PROJECT_VERSION}\""
                               JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_compile_options(NazoriUiShot PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(NazoriUiShot PRIVATE nazori_core juce::juce_gui_basics juce::juce_graphics
                          PUBLIC juce::juce_recommended_config_flags)
endif()
