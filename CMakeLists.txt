# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only

# Eburklang Opto: optical compressor modelled on the Tube-Tech CL 1B (VST3, CLAP).
# See docs/HOW_IT_WORKS.md for the model and docs/ARCHITECTURE.md for the rules the code follows.
cmake_minimum_required(VERSION 3.22)

# Must come before project(): otherwise the CLAP wrapper sets macOS 10.11, which Xcode 27 warns about.
# Without CMAKE_OSX_ARCHITECTURES the build is for this Mac's own processor. The downloads are universal and go
# back to macOS 12 (tools/release/package.sh).
set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS version")

project(EburklangOpto VERSION 0.2.10 LANGUAGES C CXX)

# The DSP uses GNU vector types, which Microsoft's own compiler lacks: use clang-cl on Windows.
if (MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "On Windows, build with clang-cl: -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl")
endif()

# x64 only: JUCE compiles parts of its WebP code with a pragma that adds AVX2 or SSE4.1 to every function. Before
# Clang 21 the Windows intrinsics header doesn't compile under it (LLVM issue 95133), so C files get that
# header first. JUCE builds its helper tool in a CMake run of its own, which reads the environment.
if (MSVC AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64")
    string(APPEND CMAKE_C_FLAGS " /FIintrin.h")
    set(ENV{CFLAGS} "$ENV{CFLAGS} /FIintrin.h")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON) # Linux: the static DSP library goes into shared objects
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>") # no redistributable needed

option(EBURKLANGOPTO_BUILD_STANDALONE "Build the development app" OFF)
option(EBURKLANGOPTO_BUILD_TESTS "Build the Catch2 test suite" ON)
if (WIN32)
    set(EBURKLANGOPTO_TOOLS_DEFAULT OFF) # tools/fit maps files the POSIX way
else()
    set(EBURKLANGOPTO_TOOLS_DEFAULT ON)
endif()
option(EBURKLANGOPTO_BUILD_TOOLS "Build the dataset fitting tool (tools/fit)" ${EBURKLANGOPTO_TOOLS_DEFAULT})

include(FetchContent)

# Pinned inputs. JUCE 9.0.5 = d60b7a78030661574a615b586d9325ba7a7fa7dd.
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 9.0.5
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE)

FetchContent_Declare(clap-juce-extensions
    GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
    GIT_TAG 7adee3a1bd4684d4caa5601100e364abccff4b4d
    GIT_SUBMODULES_RECURSE TRUE
    GIT_PROGRESS TRUE)

FetchContent_MakeAvailable(JUCE clap-juce-extensions)
include(cmake/EburklangClapState.cmake)

# Framework-agnostic DSP: no JUCE include paths, so anything in Source/dsp/ that
# includes JUCE fails to compile in EburklangOptoDSPTests. JUCE's recommended flag targets only add
# compiler options (optimisation, warnings).
add_library(EburklangOptoDSP STATIC Source/dsp/TubeStage.cpp)
target_include_directories(EburklangOptoDSP PUBLIC Source)
target_compile_features(EburklangOptoDSP PUBLIC cxx_std_20)
target_link_libraries(EburklangOptoDSP
    PRIVATE
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# Off by default, so that a build never replaces the plugins you work with. macOS only: Windows' VST3 folder
# needs administrator rights.
option(EBURKLANGOPTO_INSTALL "Copy the plugins to ~/Library/Audio/Plug-Ins after building (macOS)" OFF)
if (NOT APPLE)
    set(EBURKLANGOPTO_INSTALL OFF)
endif()

set(EBURKLANGOPTO_JUCE_FORMATS VST3)
if (EBURKLANGOPTO_BUILD_STANDALONE)
    list(APPEND EBURKLANGOPTO_JUCE_FORMATS Standalone)
endif()

# The codes and IDs are FINAL and keep the plugin's former name (LustreOpto, before 0.2.4): hosts find the
# plugin in saved projects by them. See docs/BRAND_MIGRATION.md.
juce_add_plugin(EburklangOpto
    PRODUCT_NAME "Eburklang Opto"
    COMPANY_NAME "Holtackers Audio"
    PLUGIN_MANUFACTURER_CODE Hltk
    PLUGIN_CODE Lopt
    BUNDLE_ID com.holtackers.lustreopto
    FORMATS ${EBURKLANGOPTO_JUCE_FORMATS}
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    VST3_CATEGORIES Fx Dynamics
    COPY_PLUGIN_AFTER_BUILD ${EBURKLANGOPTO_INSTALL})

# CLAP via the wrapper. DO_COPY FALSE: the wrapper's copy step runs before anything signs the
# bundle, so the installed .clap would fail `codesign --verify`.
clap_juce_extensions_plugin(TARGET EburklangOpto
    CLAP_ID "com.holtackers.lustreopto"
    CLAP_FEATURES audio-effect compressor stereo mono
    CLAP_PROCESS_EVENTS_RESOLUTION_SAMPLES 1 # larger: events take effect too early (AutomationTimingTest)
    CLAP_USE_JUCE_PARAMETER_RANGES DISCRETE
    DO_COPY FALSE)

# Ad-hoc sign the whole bundles, then install the CLAP if asked to. JUCE writes the VST3's
# moduleinfo.json after signing it, and signs again only when it installs.
if (APPLE)
    foreach (format VST3 CLAP)
        add_custom_command(TARGET EburklangOpto_${format} POST_BUILD
            COMMAND xcrun codesign --force --sign - "$<TARGET_BUNDLE_DIR:EburklangOpto_${format}>"
            VERBATIM)
    endforeach()
    if (EBURKLANGOPTO_INSTALL)
        set(EBURKLANGOPTO_CLAP_INSTALL_DIR "$ENV{HOME}/Library/Audio/Plug-Ins/CLAP")
        add_custom_command(TARGET EburklangOpto_CLAP POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${EBURKLANGOPTO_CLAP_INSTALL_DIR}/Eburklang Opto.clap"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${EBURKLANGOPTO_CLAP_INSTALL_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>"
                "${EBURKLANGOPTO_CLAP_INSTALL_DIR}/Eburklang Opto.clap"
            VERBATIM)
    endif()
endif()

if (APPLE AND TARGET EburklangOpto_Standalone)
    # The development app is signed locally and never installed.
    add_custom_command(TARGET EburklangOpto_Standalone POST_BUILD
        COMMAND xcrun codesign --force --sign - "$<TARGET_BUNDLE_DIR:EburklangOpto_Standalone>"
        VERBATIM)
endif()

target_sources(EburklangOpto
    PRIVATE
        Source/AnalysisDrawer.cpp
        Source/PluginEditor.cpp
        Source/PluginProcessor.cpp)

target_include_directories(EburklangOpto
    PUBLIC
        Source)

# Rendered UI images (Blender, tools/ui/render_assets.py). Without them the editor draws plain
# shapes, so a checkout without Resources/ui still builds. The contact sheet and the previews
# are for review only.
file(GLOB EBURKLANGOPTO_UI_IMAGES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/Resources/ui/*.png ${CMAKE_CURRENT_SOURCE_DIR}/Resources/ui/*.jpg)
list(FILTER EBURKLANGOPTO_UI_IMAGES EXCLUDE REGEX "contact_sheet")

if (EBURKLANGOPTO_UI_IMAGES)
    juce_add_binary_data(EburklangOptoUiAssets
        HEADER_NAME EburklangOptoUiAssets.h
        NAMESPACE EburklangOptoUi
        SOURCES ${EBURKLANGOPTO_UI_IMAGES})
    target_link_libraries(EburklangOpto PRIVATE EburklangOptoUiAssets)
    target_compile_definitions(EburklangOpto PUBLIC EBURKLANGOPTO_UI_ASSETS=1)
endif()

target_compile_definitions(EburklangOpto
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(EburklangOpto
    PRIVATE
        EburklangOptoDSP
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# Elsewhere, link-time optimisation needs a matching LLVM linker and archiver.
if (APPLE)
    target_link_libraries(EburklangOpto PUBLIC juce::juce_recommended_lto_flags)
endif()

# Dataset fitting tool: runs the plugin's own control path, so
# no JUCE, like the DSP tests. Not installed.
if (EBURKLANGOPTO_BUILD_TOOLS)
    find_package(Threads REQUIRED)
    add_executable(eburklangopto-fit tools/fit/FitControlPath.cpp)
    target_link_libraries(eburklangopto-fit
        PRIVATE
            EburklangOptoDSP
            Threads::Threads
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endif()

if (EBURKLANGOPTO_BUILD_TESTS)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.16.1
        GIT_SHALLOW TRUE
        GIT_PROGRESS TRUE)
    FetchContent_MakeAvailable(Catch2)

    enable_testing()
    add_subdirectory(Tests)
endif()
