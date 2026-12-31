# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only

# Catch2 suite, as two executables.
include(Catch)

# DSP tests (Tests/dsp/*.cpp): no JUCE at all, so they build and run fast and
# catch any JUCE include in Source/dsp/. JUCE's recommended flag targets only add compiler
# options (optimisation, warnings), not JUCE headers.
file(GLOB ORLUMEOPTO_DSP_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dsp/*.cpp")

add_executable(OrlumeOptoDSPTests ${ORLUMEOPTO_DSP_TEST_SOURCES})

target_link_libraries(OrlumeOptoDSPTests
    PRIVATE
        OrlumeOptoDSP
        Catch2::Catch2WithMain
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# The scoring behind the published accuracy figures is tested too (OptoEvaluationTests.cpp).
target_include_directories(OrlumeOptoDSPTests PRIVATE "${PROJECT_SOURCE_DIR}/tools")
target_compile_definitions(OrlumeOptoDSPTests
    PRIVATE ORLUMEOPTO_FROZEN_MANIFEST="${PROJECT_SOURCE_DIR}/tools/fit/opto2a_frozen.txt")

catch_discover_tests(OrlumeOptoDSPTests)

# Plugin tests (Tests/plugin/*.cpp) run through the JUCE AudioProcessor.
file(GLOB ORLUMEOPTO_PLUGIN_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/plugin/*.cpp")

add_executable(OrlumeOptoTests ${ORLUMEOPTO_PLUGIN_TEST_SOURCES})

# Link the plugin's shared-code library and copy its compile definitions and include paths
# (JUCE module settings, JucePlugin_* macros, Source/), so tests compile the same headers the
# plugin does.
target_link_libraries(OrlumeOptoTests
    PRIVATE
        OrlumeOpto
        Catch2::Catch2WithMain)

target_compile_definitions(OrlumeOptoTests
    PRIVATE
        $<TARGET_PROPERTY:OrlumeOpto,COMPILE_DEFINITIONS>
        ORLUMEOPTO_LEGACY_STATES="${CMAKE_CURRENT_SOURCE_DIR}/plugin/legacy")

target_include_directories(OrlumeOptoTests
    PRIVATE
        $<TARGET_PROPERTY:OrlumeOpto,INCLUDE_DIRECTORIES>)

catch_discover_tests(OrlumeOptoTests)

# A processor-only test cannot detect a CLAP wrapper returning unconditional success.
# The validator exits successfully on warnings, so require a passing result explicitly.
find_program(CLAP_VALIDATOR_EXECUTABLE clap-validator HINTS "$ENV{HOME}/.local/bin")
if(APPLE AND CLAP_VALIDATOR_EXECUTABLE)
    add_test(NAME "CLAP rejects random state"
        COMMAND "${CLAP_VALIDATOR_EXECUTABLE}" validate --json -t "^state-invalid-random$"
                "$<TARGET_BUNDLE_DIR:OrlumeOpto_CLAP>")
    set_tests_properties("CLAP rejects random state" PROPERTIES
        PASS_REGULAR_EXPRESSION [=["code"[ ]*:[ ]*"success"]=])
endif()

# What the host is told about an Oversampling change, on the built CLAP. macOS only: the plugin's
# timers need the system's main loop, which this small host only runs there.
if(APPLE)
    add_executable(OversamplingSwitchTest clap/OversamplingSwitchTest.cpp)
    target_compile_features(OversamplingSwitchTest PRIVATE cxx_std_20)
    target_link_libraries(OversamplingSwitchTest
        PRIVATE
            clap
            "-framework CoreFoundation"
            juce::juce_recommended_warning_flags)
    add_dependencies(OversamplingSwitchTest OrlumeOpto_CLAP)
    add_test(NAME "CLAP: Oversampling changes without losing audio"
        COMMAND OversamplingSwitchTest "$<TARGET_FILE:OrlumeOpto_CLAP>"
                "$<TARGET_BUNDLE_DIR:OrlumeOpto_CLAP>")
endif()
