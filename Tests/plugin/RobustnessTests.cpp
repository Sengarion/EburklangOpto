// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// What must hold whatever the host does, in every Timing mode: the block size and the transport don't
// change the sound, the stereo link fades over while the photocell recovers, and random automation
// stays finite and within range.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "FittedProcessor.h"
#include "PluginProcessor.h"
#include "TestPlayHead.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <vector>

using Catch::Matchers::WithinAbs;

namespace
{
constexpr double fs = 48000.0;

void set(EburklangOptoAudioProcessor& processor, const char* id, float value)
{
    auto* p = processor.getValueTreeState().getParameter(id);
    REQUIRE(p != nullptr);
    p->setValueNotifyingHost(p->convertTo0to1(value));
}

/** Loud and quiet passages of 0.3 s with a short burst in each quiet one, both channels. */
float programme(long n)
{
    const long at = n % 28800;
    const float level = at < 14400 || (at > 20000 && at < 20240) ? 0.6f : 0.01f;
    return level * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 *
                                               static_cast<double>(n) / fs));
}

/** Renders the programme; beforeBlock(first sample) may change settings. */
std::vector<float> render(EburklangOptoAudioProcessor& processor, long length,
                          const std::function<int(long)>& sizeAt,
                          const std::function<void(long)>& beforeBlock = {})
{
    std::vector<float> out;
    juce::MidiBuffer midi;

    for (long start = 0; start < length;)
    {
        const int size = static_cast<int>(std::min<long>(sizeAt(start), length - start));

        if (beforeBlock)
            beforeBlock(start);

        juce::AudioBuffer<float> buffer(processor.getTotalNumInputChannels(), size);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int i = 0; i < size; ++i)
                buffer.setSample(ch, i, programme(start + i));

        processor.processBlock(buffer, midi);
        for (int i = 0; i < size; ++i)
            out.push_back(buffer.getSample(0, i));
        start += size;
    }

    return out;
}

double largestDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    REQUIRE(a.size() == b.size());
    double largest = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        largest = std::max(largest, static_cast<double>(std::abs(a[i] - b[i])));
    return largest;
}
} // namespace

TEST_CASE("Under compression, the block size doesn't change the sound, in any Timing mode",
          "[robustness]")
{
    for (int timing = 0; timing < 4; ++timing)
        for (const int oversampling : {0, 2})
        {
            CAPTURE(timing, oversampling);
            std::vector<std::vector<float>> renders;

            for (const int size : {512, 64, 37, 0}) // 0: another size for every block
            {
                FittedProcessor processor;
                set(processor, "timing", static_cast<float>(timing));
                set(processor, "oversampling", static_cast<float>(oversampling));
                set(processor, "threshold", -20.0f);
                processor.prepareToPlay(fs, 512);
                renders.push_back(render(processor, 48000, [size](long start)
                                         { return size > 0 ? size : 1 + static_cast<int>(start * 7919 % 512); }));
            }

            for (std::size_t r = 1; r < renders.size(); ++r)
                CHECK(largestDifference(renders[0], renders[r]) < 1.0e-6); // -120 dBFS
        }
}

TEST_CASE("Starting and stopping the transport leaves the release alone, in any Timing mode",
          "[robustness]")
{
    for (int timing = 0; timing < 4; ++timing)
    {
        CAPTURE(timing);
        std::vector<std::vector<float>> renders;

        for (const bool toggles : {false, true})
        {
            FittedProcessor processor;
            eburklangopto::test::TestPlayHead transport;
            transport.playing = true;
            processor.setPlayHead(&transport);
            set(processor, "timing", static_cast<float>(timing));
            set(processor, "threshold", -20.0f);
            processor.prepareToPlay(fs, 256);
            renders.push_back(render(processor, 48000, [](long) { return 256; },
                                     [&](long start)
                                     {
                                         if (toggles)
                                             transport.playing = start / 2560 % 2 == 0;
                                     }));
        }

        CHECK_THAT(largestDifference(renders[0], renders[1]), WithinAbs(0.0, 0.0));
    }
}

TEST_CASE("Random automation of every parameter, block size and transport stays finite and in range",
          "[robustness]")
{
    // Input peaks at 0.6; Input Drive, Gain and Output Trim can add up to 24 + 30 + 24 dB. The output
    // transformer and tubes saturate long before that, but the trim comes after them.
    juce::Random random(20261231);
    EburklangOptoAudioProcessor processor;
    eburklangopto::test::TestPlayHead transport;
    processor.setPlayHead(&transport);
    processor.prepareToPlay(fs, 512);

    float largest = 0.0f, largestGr = 0.0f, smallestGr = 0.0f;
    bool finite = true;

    const auto change = [&](long)
    {
        for (auto* p : processor.getParameters())
            if (random.nextInt(8) == 0)
                p->setValueNotifyingHost(random.nextFloat());

        transport.playing = random.nextInt(3) != 0;
        transport.known = random.nextInt(10) != 0;
        largestGr = std::max(largestGr, processor.getGainReductionDb());
        smallestGr = std::min(smallestGr, processor.getGainReductionDb());
    };

    const auto out = render(processor, 48000 * 12, [&](long) { return 1 + random.nextInt(512); }, change);

    for (const float x : out)
    {
        finite = finite && std::isfinite(x);
        largest = std::max(largest, std::abs(x));
    }

    CHECK(finite);
    CHECK(largest < 0.6f * std::pow(10.0f, 78.0f / 20.0f));
    CHECK(largestGr > 10.0f); // it did compress
    CHECK(largestGr < 80.0f);
    CHECK(smallestGr >= 0.0f);

    // And it recovers: at the defaults again, a quiet tone passes at unity gain.
    for (auto* p : processor.getParameters())
        p->setValueNotifyingHost(p->getDefaultValue());
    transport.playing = false;

    juce::AudioBuffer<float> buffer(processor.getTotalNumInputChannels(), 480);
    juce::MidiBuffer midi;
    for (int b = 0; b < 1500; ++b) // 15 s
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int i = 0; i < 480; ++i)
                buffer.setSample(ch, i, 0.001f * static_cast<float>(std::sin(
                                                     2.0 * std::numbers::pi * i / 48.0)));
        processor.processBlock(buffer, midi);
    }
    CHECK_THAT(20.0 * std::log10(static_cast<double>(buffer.getRMSLevel(0, 0, 480)) * std::sqrt(2.0) / 0.001),
               WithinAbs(0.0, 0.5));
}

TEST_CASE("Linking the channels while the photocell recovers doesn't jump", "[robustness]")
{
    // Left was compressed hard, right was not. Then quiet: Linked takes over within 50 ms, and the
    // right channel goes to the left's gain without a step. 1 dB per ms would be 50 dB in that time.
    FittedProcessor processor;
    set(processor, "timing", 3.0f); // Fix/2A
    set(processor, "threshold", -30.0f);
    set(processor, "stereoMode", 1.0f); // Dual Mono
    processor.prepareToPlay(fs, 48);
    juce::AudioBuffer<float> buffer(processor.getTotalNumInputChannels(), 48); // 1 ms
    juce::MidiBuffer midi;
    double previous = 0.0, fastest = 0.0, last[2]{};

    for (int ms = 0; ms < 1400; ++ms)
    {
        if (ms == 1050 || ms == 1075) // on, and off again in the middle of the fade
            set(processor, "stereoMode", ms == 1050 ? 0.0f : 1.0f);
        if (ms == 1085)
            set(processor, "stereoMode", 0.0f);

        buffer.clear();
        for (int i = 0; i < 48; ++i)
        {
            const float tone = static_cast<float>(std::sin(2.0 * std::numbers::pi * i / 48.0));
            buffer.setSample(0, i, (ms < 1000 ? 0.5f : 0.001f) * tone);
            buffer.setSample(1, i, 0.001f * tone);
        }

        processor.processBlock(buffer, midi);
        for (int ch = 0; ch < 2; ++ch)
            last[ch] = 20.0 * std::log10(static_cast<double>(buffer.getRMSLevel(ch, 0, 48)) + 1.0e-9);

        if (ms > 1040)
            fastest = std::max(fastest, std::abs(last[1] - previous));
        previous = last[1];
    }

    CHECK(fastest > 0.05); // the link did act
    CHECK(fastest < 1.0);
    CHECK_THAT(last[0], WithinAbs(last[1], 0.1));
}
