// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// tools/fit/research_baseline.json has the accuracy of the shipped model. Measuring it again needs the
// recordings (tools/fit/baseline.py); what can be checked without them is that it still is about this model.

#include "dsp/ControlPath.h"
#include "dsp/GainComputer.h"

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <map>
#include <string>

namespace dsp = eburklangopto::dsp;

TEST_CASE("The research baseline was measured with the constants that are shipped", "[baseline]")
{
    const auto baseline = juce::JSON::parse(juce::File(EBURKLANGOPTO_RESEARCH_BASELINE));
    REQUIRE(baseline.isObject());

    // The fitting tool's names for them.
    const dsp::ModelParams model;
    const std::map<std::string, double> shipped{
        {"a0", dsp::TimingFit::attackSeconds[0]},  {"a2", dsp::TimingFit::attackSeconds[1]},
        {"a4", dsp::TimingFit::attackSeconds[2]},  {"r0", dsp::TimingFit::releaseSeconds[0]},
        {"r2", dsp::TimingFit::releaseSeconds[1]}, {"r4", dsp::TimingFit::releaseSeconds[2]},
        {"rk", dsp::TimingFit::releaseKneeDb},     {"on", dsp::OptoConstants::onSeconds},
        {"off", dsp::OptoConstants::offSeconds},   {"beta", dsp::OptoConstants::slowFraction},
        {"knee", dsp::StaticFit::kneeDb},          {"s2", dsp::StaticFit::slopeAtRatio2},
        {"sb", dsp::StaticFit::slopePerRatioStep}, {"offset", dsp::StaticFit::datasetDbuAtZeroDbfs},
        {"neg", model.detectorNegativeGain},       {"lpf", model.detectorLowpassHz}};

    for (const char* part : {"training", "test"})
    {
        const auto constants = baseline["figures"][part]["constants"];
        REQUIRE(constants.isObject());

        for (const auto& [name, value] : shipped)
        {
            INFO(part << ": " << name << ". After a change of the model: tools/fit/baseline.py write");
            REQUIRE(constants.hasProperty(name.c_str()));
            // The file has eight digits.
            CHECK_THAT(static_cast<double>(constants[name.c_str()]), Catch::Matchers::WithinRel(value, 1.0e-6));
        }
    }

    CHECK(baseline["figures"]["bass_training"]["settings"].size() == 9);
    CHECK(baseline["tried"].size() > 0);
}
