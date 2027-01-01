# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only

# Catch2 suite, as two executables.
include(Catch)

# DSP tests (Tests/dsp/*.cpp): no JUCE at all, so they build and run fast and
# catch any JUCE include in Source/dsp/. JUCE's recommended flag targets only add compiler
# options (optimisation, warnings), not JUCE headers.
file(GLOB EBURKLANGOPTO_DSP_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dsp/*.cpp")

add_executable(EburklangOptoDSPTests ${EBURKLANGOPTO_DSP_TEST_SOURCES})

target_link_libraries(EburklangOptoDSPTests
    PRIVATE
        EburklangOptoDSP
        Catch2::Catch2WithMain
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# The scoring behind the published accuracy figures is tested too (OptoEvaluationTests.cpp).
target_include_directories(EburklangOptoDSPTests PRIVATE "${PROJECT_SOURCE_DIR}/tools")
target_compile_definitions(EburklangOptoDSPTests
    PRIVATE EBURKLANGOPTO_FROZEN_MANIFEST="${PROJECT_SOURCE_DIR}/tools/fit/opto2a_frozen.txt")

catch_discover_tests(EburklangOptoDSPTests)

# Plugin tests (Tests/plugin/*.cpp) run through the JUCE AudioProcessor.
file(GLOB EBURKLANGOPTO_PLUGIN_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/plugin/*.cpp")

add_executable(EburklangOptoTests ${EBURKLANGOPTO_PLUGIN_TEST_SOURCES})

# Link the plugin's shared-code library and copy its compile definitions and include paths
# (JUCE module settings, JucePlugin_* macros, Source/), so tests compile the same headers the
# plugin does.
target_link_libraries(EburklangOptoTests
    PRIVATE
        EburklangOpto
        Catch2::Catch2WithMain)

target_compile_definitions(EburklangOptoTests
    PRIVATE
        $<TARGET_PROPERTY:EburklangOpto,COMPILE_DEFINITIONS>
        EBURKLANGOPTO_LEGACY_STATES="${CMAKE_CURRENT_SOURCE_DIR}/plugin/legacy"
        EBURKLANGOPTO_RESEARCH_BASELINE="${PROJECT_SOURCE_DIR}/tools/fit/research_baseline.json")

target_include_directories(EburklangOptoTests
    PRIVATE
        $<TARGET_PROPERTY:EburklangOpto,INCLUDE_DIRECTORIES>)

catch_discover_tests(EburklangOptoTests)

# The script that judges candidates for a better model, on made-up figures: no recordings needed.
find_package(Python3 3.9 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME "Research baseline: the script's own tests"
        COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/baseline_tests.py")
endif()

# A processor-only test cannot detect a CLAP wrapper returning unconditional success.
# The validator exits successfully on warnings, so require a passing result explicitly.
find_program(CLAP_VALIDATOR_EXECUTABLE clap-validator HINTS "$ENV{HOME}/.local/bin")
if(APPLE AND CLAP_VALIDATOR_EXECUTABLE)
    add_test(NAME "CLAP rejects random state"
        COMMAND "${CLAP_VALIDATOR_EXECUTABLE}" validate --json -t "^state-invalid-random$"
                "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>")
    set_tests_properties("CLAP rejects random state" PROPERTIES
        PASS_REGULAR_EXPRESSION [=["code"[ ]*:[ ]*"success"]=])
endif()

# What the host is told about an Oversampling change, on the built CLAP. macOS only: the plugin's
# timers need the system's main loop, which this small host only runs there.
if(APPLE)
    foreach(test OversamplingSwitchTest OfflineRenderTest ExportAfterChangeTest AutomationTimingTest)
        add_executable(${test} clap/${test}.cpp)
        target_compile_features(${test} PRIVATE cxx_std_20)
        target_link_libraries(${test}
            PRIVATE
                clap
                "-framework CoreFoundation"
                juce::juce_recommended_warning_flags)
        add_dependencies(${test} EburklangOpto_CLAP)
    endforeach()

    add_test(NAME "CLAP: Oversampling changes without losing audio"
        COMMAND OversamplingSwitchTest "$<TARGET_FILE:EburklangOpto_CLAP>"
                "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>")
    add_test(NAME "CLAP: a project's render is never interrupted"
        COMMAND OfflineRenderTest "$<TARGET_FILE:EburklangOpto_CLAP>"
                "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>")
    foreach(choice off 8x) # they wait in real time, so side by side
        add_test(NAME "CLAP: an export after a change of Oversampling to ${choice}"
            COMMAND ExportAfterChangeTest "$<TARGET_FILE:EburklangOpto_CLAP>"
                    "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>" ${choice})
    endforeach()
    add_test(NAME "CLAP: automation takes effect at its sample"
        COMMAND AutomationTimingTest "$<TARGET_FILE:EburklangOpto_CLAP>"
                "$<TARGET_BUNDLE_DIR:EburklangOpto_CLAP>")
endif()
