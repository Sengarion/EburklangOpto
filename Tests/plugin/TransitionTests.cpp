// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// Changing Oversampling while sound keeps coming. A stopped transport still carries live inputs, so
// the change may not be heard: no gap, no click, no other level, and the gain reduction goes on.
//
// Expected values: the level before the change; a plugin that always ran at the new factor, fed the
// same signal; whole-sample latencies (0, 49, 61, 65 at 48 kHz).

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "FittedProcessor.h"
#include "PluginProcessor.h"
#include "TestPlayHead.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numbers>
#include <utility>
#include <vector>

using Catch::Matchers::WithinAbs;

namespace
{
constexpr int latencies[]{0, 49, 61, 65}; // at 48 kHz

/** A host: a transport, a stream that never pauses, a message thread that ticks 20 times a second. */
struct Host
{
    explicit Host(int oversampling, double sampleRate = 48000.0, int blockSize = 128, bool mono = false,
                  bool sidechain = false)
        : rate(sampleRate), block(blockSize)
    {
        juce::AudioProcessor::BusesLayout layout;
        const auto main = mono ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
        layout.inputBuses.add(main);
        layout.inputBuses.add(sidechain ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled());
        layout.outputBuses.add(main);
        REQUIRE(p.setBusesLayout(layout));
        p.setPlayHead(&transport);
        choose(oversampling);
    }

    void set(const char* id, float value)
    {
        auto* parameter = p.getValueTreeState().getParameter(id);
        REQUIRE(parameter != nullptr);
        parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    }

    void choose(int choice) { set("oversampling", static_cast<float>(choice)); }

    void prepare()
    {
        p.prepareToPlay(rate, block);
        prepared = true;
    }

    void run(double seconds)
    {
        if (!prepared)
            prepare();

        juce::MidiBuffer midi;

        for (const auto end = made + static_cast<int>(seconds * rate); made < end; made += block)
        {
            juce::AudioBuffer<float> buffer(p.getTotalNumInputChannels(), block);

            for (int i = 0; i < block; ++i)
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                    buffer.setSample(ch, i, signal(ch, made + i));

            if (bypassed)
                p.processBlockBypassed(buffer, midi);
            else
                p.processBlock(buffer, midi);

            for (int ch = 0; ch < std::min(2, p.getTotalNumOutputChannels()); ++ch)
                out[ch].insert(out[ch].end(), buffer.getReadPointer(ch), buffer.getReadPointer(ch) + block);
            reduction.push_back(p.getGainReductionDb());

            if ((sinceTick += block) >= rate / 20.0)
            {
                sinceTick = 0;
                p.updateFromMessageThread();
            }
        }
    }

    /** Blocks without a sample, as some hosts send to hand over parameters. */
    void sendEmptyBlocks()
    {
        if (!prepared)
            prepare();

        juce::AudioBuffer<float> nothing(p.getTotalNumInputChannels(), 0);
        juce::MidiBuffer midi;
        for (int i = 0; i < 3; ++i)
            p.processBlock(nothing, midi);
    }

    FittedProcessor p;
    eburklangopto::test::TestPlayHead transport; // stopped
    double rate;
    int block, made = 0, sinceTick = 0;
    bool bypassed = false, prepared = false;
    std::function<float(int, int)> signal;
    std::vector<float> out[2];
    std::vector<float> reduction;
};

std::function<float(int, int)> sine(double hz, double level, double rate = 48000.0)
{
    return [=](int, int i) { return static_cast<float>(level * std::sin(2.0 * std::numbers::pi * hz * i / rate)); };
}

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1.0e-12)); }

double rms(const std::vector<float>& x, std::size_t from, std::size_t count)
{
    double sum = 0.0;
    for (std::size_t i = from; i < from + count; ++i)
        sum += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return std::sqrt(sum / static_cast<double>(count));
}

/** The largest second difference: a click stands out in it. */
double roughness(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double worst = 0.0;
    for (std::size_t i = std::max<std::size_t>(from, 2); i < to; ++i)
        worst = std::max(worst, std::abs(static_cast<double>(x[i]) - 2.0 * static_cast<double>(x[i - 1]) +
                                         static_cast<double>(x[i - 2])));
    return worst;
}

/** From `from` on, every 2 ms has the level of the 0.1 s before, and nothing clicks. */
void checkSteady(const Host& host, std::size_t from, int channel = 0)
{
    const auto& x = host.out[channel];
    const auto window = static_cast<std::size_t>(0.002 * host.rate);
    const auto before = static_cast<std::size_t>(0.1 * host.rate);
    const double level = rms(x, from - before, before);
    double least = 1.0e9, most = -1.0e9;

    for (std::size_t i = from; i + window <= x.size(); i += 8)
    {
        const double now = db(rms(x, i, window) / level);
        least = std::min(least, now);
        most = std::max(most, now);
    }

    const double usual = roughness(x, from - before, from), now = roughness(x, from, x.size());
    CAPTURE(least, most, usual, now);
    CHECK(least > -0.25);
    CHECK(most < 0.25);
    CHECK(now < 1.1 * usual);
}
} // namespace

TEST_CASE("A live 1 kHz tone goes on through a change of Oversampling", "[transition]")
{
    // 48 kHz, blocks of 128, stereo, peak 0.03, 375 blocks at 4x; then the first 40 samples.
    for (const int to : {2, 0, 1, 3})
    {
        CAPTURE(to);
        Host host(2);
        host.signal = sine(1000.0, 0.03);
        host.run(1.0);
        const auto start = host.out[0].size();
        const double before = db(rms(host.out[0], start - 4800, 4800));
        host.choose(to);
        host.run(128.0 / 48000.0);
        // 40 samples aren't a whole period of 48: their level can be up to 0.9 dB off.
        CHECK_THAT(db(rms(host.out[0], start, 40)), WithinAbs(before, 1.0));
    }
}

TEST_CASE("Live sound keeps its level through every change, mono or stereo, at every Mix, and in bypass", "[transition]")
{
    const int from = GENERATE(0, 1, 2, 3), to = GENERATE(0, 1, 2, 3);

    if (from == to)
        return;

    struct Case
    {
        double rate;
        int block;
        double hz;
        bool mono, bypassed;
        float mix, stereoMode;
    };
    for (const auto& c : {Case{48000.0, 128, 1000.0, false, false, 100.0f, 0.0f}, Case{48000.0, 1000, 4000.0, false, false, 100.0f, 1.0f},
                          Case{48000.0, 32, 1000.0, true, false, 100.0f, 0.0f}, Case{44100.0, 64, 997.0, false, false, 50.0f, 2.0f},
                          Case{48000.0, 128, 1000.0, false, false, 0.0f, 3.0f}, Case{48000.0, 128, 1000.0, false, true, 100.0f, 0.0f},
                          Case{96000.0, 256, 2000.0, false, false, 100.0f, 2.0f}})
    {
        CAPTURE(from, to, c.rate, c.block, c.hz, c.mono, c.bypassed, c.mix, c.stereoMode);
        Host host(from, c.rate, c.block, c.mono);
        host.set("mix", c.mix);
        host.set("stereoMode", c.stereoMode);
        host.signal = sine(c.hz, 0.03, c.rate);
        host.bypassed = c.bypassed;
        host.run(1.0);
        const auto start = host.out[0].size();
        host.choose(to);
        host.run(0.8);
        for (int ch = 0; ch < (c.mono ? 1 : 2); ++ch)
            checkSteady(host, start, ch);
        CHECK_FALSE(host.p.isOversamplingPending());
        CHECK(host.p.getActivePipeline() == EburklangOptoAudioProcessor::effectivePipeline(c.rate, to));
        if (c.rate == 48000.0)
            CHECK(host.p.getLatencySamples() == latencies[to]);
    }
}

TEST_CASE("Under compression, a change is as if the new factor had always run", "[transition]")
{
    const int timing = GENERATE(0, 1, 2, 3);
    const bool sidechain = GENERATE(false, true), levelMatch = GENERATE(false, true);

    for (const auto& [from, to] : {std::pair{2, 0}, std::pair{0, 3}, std::pair{1, 2}})
    {
        CAPTURE(timing, sidechain, levelMatch, from, to);
        Host changing(from, 48000.0, 128, false, sidechain), never(from, 48000.0, 128, false, sidechain),
            always(to, 48000.0, 128, false, sidechain);
        juce::Random random(3);
        std::vector<float> noise(3 * 48000);

        // Noise that swells and fades, so that the release is never at rest. It stays far below 20 kHz,
        // where the factors' own filters differ.
        std::array<float, 4> low{};
        for (std::size_t i = 0; i < noise.size(); ++i)
        {
            float x = 3.0f * (random.nextFloat() - 0.5f);
            for (auto& state : low)
                x = state += 0.25f * (x - state);
            noise[i] = x * (1.0f + 0.95f * std::sin(static_cast<float>(i) * 0.0004f));
        }

        for (auto* host : {&changing, &never, &always})
        {
            host->set("timing", static_cast<float>(timing));
            host->set("threshold", -25.0f);
            host->set("release", 2.0f);
            host->set("stereoMode", 1.0f);
            host->set("scSource", sidechain ? 1.0f : 0.0f);
            host->set("levelMatch", levelMatch ? 1.0f : 0.0f);
            // The channels differ, and so does the sidechain.
            host->signal = [&](int ch, int i)
            { return (ch % 2 == 0 ? 1.0f : 0.3f) * noise[static_cast<std::size_t>(ch < 2 ? i : (i + 7000) % 140000)]; };
            host->run(1.2);
        }

        changing.choose(to);
        const auto block = changing.reduction.size();
        for (auto* host : {&changing, &never, &always})
            host->run(1.2);

        // Two factors differ a little by themselves. The change may add next to nothing to that.
        double usual = 0.0, worst = 0.0;
        for (std::size_t i = block; i < always.reduction.size(); ++i)
        {
            const auto wanted = static_cast<double>(always.reduction[i]);
            usual = std::max(usual, std::abs(static_cast<double>(never.reduction[i]) - wanted));
            worst = std::max(worst, std::abs(static_cast<double>(changing.reduction[i]) - wanted));
        }

        CAPTURE(usual, worst);
        CHECK(always.reduction.back() > 3.0f);
        CHECK(worst < usual + 0.05);

        // And at the end the same sound, to -50 dB.
        for (const auto& [a, b] : {std::pair{&changing.out[0], &always.out[0]}, std::pair{&changing.out[1], &always.out[1]}})
        {
            double difference = 0.0, whole = 0.0;
            for (std::size_t i = a->size() - 9600; i < a->size(); ++i)
            {
                difference += std::pow(static_cast<double>((*a)[i] - (*b)[i]), 2.0);
                whole += std::pow(static_cast<double>((*b)[i]), 2.0);
            }
            CHECK(10.0 * std::log10(difference / whole) < -50.0);
        }
    }
}

TEST_CASE("A change made while playing is carried out on the live sound after the stop", "[transition]")
{
    Host host(2);
    host.signal = sine(1000.0, 0.03);
    host.transport.playing = true;
    host.run(1.0);
    const auto start = host.out[0].size();
    host.choose(0);
    host.run(0.5);
    CHECK(host.p.isOversamplingPending());
    CHECK(host.p.getActivePipeline() == 2);
    CHECK(host.p.getLatencySamples() == latencies[2]);
    host.transport.playing = false;
    host.run(0.8);
    checkSteady(host, start);
    CHECK_FALSE(host.p.isOversamplingPending());
    CHECK(host.p.getLatencySamples() == latencies[0]);
}

TEST_CASE("Starting the transport in the middle of a change disturbs nothing", "[transition]")
{
    const double after = GENERATE(0.05, 0.21, 0.3);
    const int from = GENERATE(0, 3);
    CAPTURE(after, from);
    Host host(from, 48000.0, 64);
    host.signal = sine(2000.0, 0.03);
    host.run(1.0);
    const auto start = host.out[0].size();
    host.choose(3 - from);
    host.run(after);
    host.transport.playing = true;
    host.run(0.8);
    checkSteady(host, start);
    CHECK(host.p.getActivePipeline() == 3 - from);
}

TEST_CASE("Changing back and forth faster than a change takes stays smooth and ends on the last choice", "[transition]")
{
    const double every = GENERATE(0.003, 0.05, 0.215, 0.33);
    CAPTURE(every);
    Host host(1);
    host.signal = sine(1000.0, 0.03);
    host.run(1.0);
    const auto start = host.out[0].size();

    for (int i = 0; i < 24; ++i)
    {
        host.choose((i * 3 + i / 3) % 4);
        host.run(every);
    }

    host.choose(3);
    host.run(1.2);
    checkSteady(host, start);
    CHECK(host.p.getActivePipeline() == 3);
    CHECK(host.p.getLatencySamples() == latencies[3]);
}

TEST_CASE("Timing, bypass and knobs may move during a change of Oversampling", "[transition]")
{
    // The same moves without the change show what is usual. A tone well below the threshold's knee,
    // so Timing doesn't move the level; then compressed, where the reduction must agree.
    for (const float threshold : {20.0f, -30.0f})
    {
        CAPTURE(threshold);
        Host changing(2), always(2);

        for (auto* host : {&changing, &always})
        {
            host->set("threshold", threshold);
            host->set("release", 1.0f);
            host->signal = sine(300.0, 0.1);
            host->run(1.0);
            const auto start = host->out[0].size();
            if (host == &changing)
                host->choose(0);
            host->run(0.05);
            host->set("timing", 3.0f);
            host->run(0.007);
            host->set("timing", 0.0f);
            host->run(0.1);
            host->bypassed = true;
            host->set("outputTrim", 3.0f);
            host->run(0.07);
            host->bypassed = false;
            host->set("timing", 3.0f);
            host->run(0.05);
            host->set("outputTrim", 0.0f);
            host->run(0.6);
            CAPTURE(roughness(host->out[0], start, host->out[0].size()));
            // 0.1 at 300 Hz has a second difference of 1.5e-4; +3 dB makes 2.2e-4.
            CHECK(roughness(host->out[0], start, host->out[0].size()) < 3.0e-4);
        }

        for (std::size_t i = 0; i < always.reduction.size(); ++i)
            REQUIRE_THAT(changing.reduction[i], WithinAbs(always.reduction[i], 0.3));
    }
}

TEST_CASE("Without a transport, or offline, a choice changes no sample until the restart", "[transition]")
{
    const bool offline = GENERATE(false, true);
    CAPTURE(offline);
    Host changing(2), still(2);

    for (auto* host : {&changing, &still})
    {
        host->transport.known = offline;
        host->p.setNonRealtime(offline);
        host->set("threshold", -20.0f);
        host->signal = sine(700.0, 0.4);
        host->run(0.5);
    }

    changing.choose(3);
    changing.run(1.0);
    still.run(1.0);
    CHECK(changing.out[0] == still.out[0]);
    CHECK(changing.p.isOversamplingPending());
    changing.p.prepareToPlay(48000.0, 128); // the restart the host was asked for
    CHECK_FALSE(changing.p.isOversamplingPending());
    CHECK(changing.p.getActivePipeline() == 3);
    CHECK(changing.p.getLatencySamples() == latencies[3]);
}

TEST_CASE("A reset in the middle of a change finishes it", "[transition]")
{
    // Hosts reset the plugin when playback starts; the choice was made while it was stopped.
    Host host(2);
    host.signal = sine(1000.0, 0.03);
    host.run(0.5);
    host.choose(0);
    host.run(0.1);
    host.p.reset();
    host.transport.playing = true;
    host.run(0.2);
    CHECK_FALSE(host.p.isOversamplingPending());
    CHECK(host.p.getActivePipeline() == 0);
    CHECK(host.p.getLatencySamples() == 0);
}

TEST_CASE("The message thread never makes a block silent", "[transition]")
{
    // The host pauses, the message thread takes up the change, and sound comes back: the block after
    // the pause carries it, whatever the message thread is doing.
    Host host(2);
    host.set("mix", 0.0f); // a whole-sample delay
    host.signal = [](int, int) { return 0.01f; };
    host.run(0.5);
    host.choose(0);
    for (int n = 0; n < 5; ++n)
        host.p.updateFromMessageThread();
    CHECK_FALSE(host.p.isOversamplingPending());
    CHECK(host.p.getActivePipeline() == 0);
    CHECK(host.p.getLatencySamples() == 0);
    const auto start = host.out[0].size();
    host.run(0.1);
    for (std::size_t i = start; i < host.out[0].size(); ++i)
        REQUIRE_THAT(host.out[0][i], WithinAbs(0.01, 1.0e-6));
}

TEST_CASE("After long compression, at the widest Tolerance, a change leaves the release alone", "[transition][units]")
{
    // Both channels their own unit, 12 s of deep compression for the photocell's memory to fill, then
    // the change at the start of the release. A plugin with the same units that never changes shows
    // what is expected.
    const int timing = GENERATE(0, 1, 2, 3);
    const int to = GENERATE(0, 3);
    CAPTURE(timing, to);
    Host changing(2), still(2);
    changing.set("tolerance", 100.0f);
    changing.set("timing", static_cast<float>(timing));
    changing.set("threshold", -35.0f);
    changing.set("release", 5.0f);
    changing.set("stereoMode", 1.0f);
    juce::MemoryBlock state;
    changing.p.getStateInformation(state);
    still.p.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    REQUIRE(still.p.getUnits() == changing.p.getUnits());

    for (auto* host : {&changing, &still})
    {
        host->signal = [](int ch, int i)
        {
            const double level = i < 12 * 48000 ? 0.5 : 0.001;
            return static_cast<float>(level * std::sin(2.0 * std::numbers::pi * (ch == 0 ? 500.0 : 700.0) * i / 48000.0));
        };
        host->run(12.02);
    }

    REQUIRE(still.reduction[still.reduction.size() - 20] > 8.0f);
    const auto start = changing.reduction.size();
    changing.choose(to);
    for (auto* host : {&changing, &still})
        host->run(1.5);

    // 65 samples of latency are 1.4 ms: FIXED's 50 ms release moves about half a dB in that time.
    const double allowed = timing == 0 ? 0.6 : 0.15;
    for (std::size_t i = start; i < still.reduction.size(); ++i)
        REQUIRE_THAT(changing.reduction[i], WithinAbs(still.reduction[i], allowed));
    CHECK(changing.p.getActivePipeline() == to);
}

TEST_CASE("The gain reduction takes the same course at every sample rate, and every time", "[compression][rates]")
{
    // Attack and release are times, so the rate may not show: a 500 Hz tone, loud from 0.2 to 0.7 s.
    const int timing = GENERATE(0, 1, 2, 3);
    CAPTURE(timing);
    std::vector<std::vector<float>> courses;

    for (const double rate : {44100.0, 48000.0, 48000.0, 88200.0, 96000.0, 192000.0})
    {
        // Blocks of 1/300 s, or half that: the GR is read at the end of each, and every 512 samples.
        const int parts = rate > 100000.0 ? 2 : 1;
        Host host(2, rate, static_cast<int>(rate / 300.0) / parts);
        host.transport.playing = true;
        host.set("timing", static_cast<float>(timing));
        host.set("threshold", -30.0f);
        host.set("release", 1.0f);
        host.signal = [rate](int, int i)
        {
            const double t = i / rate;
            return static_cast<float>((t > 0.2 && t < 0.7 ? 0.4 : 0.005) * std::sin(2.0 * std::numbers::pi * 500.0 * t));
        };
        host.run(1.999);
        std::vector<float> course;
        for (std::size_t i = static_cast<std::size_t>(parts) - 1; i < host.reduction.size(); i += static_cast<std::size_t>(parts))
            course.push_back(host.reduction[i]);
        courses.push_back(course);

        if (courses.size() == 3)
            CHECK(courses[2] == courses[1]); // the same render again: the same numbers
    }

    CHECK(*std::max_element(courses[1].begin(), courses[1].end()) > 10.0f);

    for (std::size_t c = 0; c < courses.size(); ++c)
    {
        REQUIRE(courses[c].size() == courses[1].size());
        // The latency differs by up to 1.1 ms: much while the tone starts (block 60), little after that.
        for (std::size_t i = 0; i < courses[c].size(); ++i)
        {
            INFO("rate " << c << ", block " << i);
            REQUIRE_THAT(courses[c][i], WithinAbs(courses[1][i], i >= 60 && i < 65 ? 6.0 : 0.8));
        }
    }
}

TEST_CASE("An offline render runs on one engine from start to end, at the latency the host was told", "[transition]")
{
    // A host that restarts the plugin when a new latency is reported would do so in the middle of the render.
    const int from = GENERATE(0, 1, 2, 3), to = GENERATE(0, 1, 2, 3);
    // Between the choice and the render: before the first block, warming up, crossfading, sliding, over.
    const double wait = GENERATE(0.0, 0.1, 0.21, 0.3, 0.5);
    const bool reset = GENERATE(false, true); // some hosts reset the plugin before a render

    if (from == to)
        return;

    CAPTURE(from, to, wait, reset);
    Host host(from, 48000.0, 256), before(from, 48000.0, 256), after(to, 48000.0, 256);

    for (auto* one : {&host, &before, &after})
    {
        one->set("threshold", -20.0f);
        one->signal = sine(700.0, 0.4);
        one->prepare();

        if (wait > 0.0)
            one->run(0.5); // sound is going on; otherwise the choice comes before the first block
    }

    host.choose(to);

    for (auto* one : {&host, &before, &after})
    {
        one->run(std::max(wait, 0.02)); // stopped, and too short for the message thread to report a change made at once
        one->p.setNonRealtime(true);
        one->transport.playing = true;
        if (reset)
            one->p.reset();
    }

    const int told = host.p.getLatencySamples();
    const Host& steady = told == latencies[from] ? before : after; // a change may be over and reported
    REQUIRE(told == steady.p.getLatencySamples());
    CHECK((wait >= 0.3 || &steady == &before));
    const auto start = host.out[0].size();

    for (int i = 0; i < 20; ++i)
    {
        for (auto* one : {&host, &before, &after})
            one->run(0.05);

        CHECK(host.p.getLatencySamples() == told);
        CHECK(host.p.getActivePipeline() == steady.p.getActivePipeline());
    }

    // No jump and no other delay: 4 samples would be -13 dB. The filters fill during the first 1024.
    double worst = 0.0;
    for (std::size_t i = start + 1024; i < host.out[0].size(); ++i)
        worst = std::max(worst, std::abs(static_cast<double>(host.out[0][i]) - static_cast<double>(steady.out[0][i])));
    CHECK(db(worst / 0.4) < -50.0);

    // Once it is over, the choice is carried out and reported.
    host.p.setNonRealtime(false);
    host.transport.playing = false;
    host.run(0.8);
    CHECK(host.p.getActivePipeline() == to);
    CHECK(host.p.getLatencySamples() == latencies[to]);
}

TEST_CASE("A state loaded before the first block takes effect and reports its latency at once", "[transition][state]")
{
    const int from = GENERATE(0, 1, 2, 3), to = GENERATE(0, 1, 2, 3);
    const bool offlineFirst = GENERATE(false, true); // the host may announce the render before or after the state
    CAPTURE(from, to, offlineFirst);
    juce::MemoryBlock saved;
    Host(to).p.getStateInformation(saved);

    Host host(from);
    host.set("mix", 0.0f);
    host.signal = [](int, int i) { return i == 1000 ? 0.1f : 0.0f; };
    host.prepare();
    REQUIRE(host.p.getLatencySamples() == latencies[from]);
    host.p.setNonRealtime(offlineFirst);
    REQUIRE(host.p.restoreState(saved.getData(), static_cast<int>(saved.getSize())));
    CHECK(host.p.getLatencySamples() == latencies[to]);
    CHECK_FALSE(host.p.isOversamplingPending());

    host.set("mix", 0.0f); // the dry path is a whole-sample delay
    host.p.setNonRealtime(true); // the render starts right away
    host.transport.playing = true;
    host.run(0.2);
    CHECK(host.p.getActivePipeline() == to);
    CHECK(host.p.getLatencySamples() == latencies[to]);
    const auto& out = host.out[0];
    CHECK(std::distance(out.begin(), std::max_element(out.begin(), out.end())) == 1000 + latencies[to]);
}

TEST_CASE("What is set or loaded before the first block counts from the first sample", "[transition][state]")
{
    // Hosts prepare the plugin and then load the project or set the controls. Until a block has come there is
    // nothing to glide from: the output is that of a plugin that had these settings when it was prepared.
    enum class Way { Controls, State, ControlsAfterReset };
    const auto way = GENERATE(Way::Controls, Way::State, Way::ControlsAfterReset);
    const bool offline = GENERATE(false, true);
    CAPTURE(static_cast<int>(way), offline);

    const auto adjust = [](Host& host)
    {
        for (const auto& [id, setting] : std::vector<std::pair<const char*, float>>{
                 {"inputDrive", 6.0f}, {"threshold", -25.0f}, {"ratio", 6.0f}, {"attack", 20.0f},
                 {"release", 0.3f}, {"timing", 2.0f}, {"gain", 9.0f}, {"mix", 80.0f}, {"heat", 40.0f},
                 {"stereoMode", 2.0f}, {"outputTrim", -3.0f}, {"tolerance", 100.0f}, {"levelMatch", 1.0f}})
            host.set(id, setting);
    };

    Host early(2), late(2);
    juce::MemoryBlock units;
    early.p.getStateInformation(units); // both on the same two units
    late.p.setStateInformation(units.getData(), static_cast<int>(units.getSize()));
    adjust(early);
    early.prepare();
    late.prepare();

    if (way == Way::State)
    {
        juce::MemoryBlock saved;
        early.p.getStateInformation(saved);
        REQUIRE(late.p.restoreState(saved.getData(), static_cast<int>(saved.getSize())));
    }
    else
        adjust(late);

    if (way == Way::ControlsAfterReset)
        late.p.reset();

    for (auto* host : {&early, &late})
    {
        host->signal = [](int ch, int i)
        { return static_cast<float>((ch == 0 ? 0.3 : 0.2) * std::cos(0.05 * i) + 0.1 * std::cos(0.31 * i + ch)); };
        host->p.setNonRealtime(offline);
        host->transport.playing = true;
        host->run(0.5);
    }

    REQUIRE(rms(early.out[0], 0, 960) > 0.01);

    for (int ch = 0; ch < 2; ++ch)
    {
        double worst = 0.0;
        for (std::size_t i = 0; i < early.out[ch].size(); ++i)
            worst = std::max(worst, std::abs(static_cast<double>(early.out[ch][i]) - static_cast<double>(late.out[ch][i])));
        INFO("channel " << ch << ": largest difference " << db(worst) << " dB");
        CHECK_THAT(worst, WithinAbs(0.0, 0.0));
    }
}

/** The plugin that had the state when it was prepared, and the one that gets it only then: both play the same, to the bit. */
static void checkStateAtFirstBlock(const juce::MemoryBlock& saved, int preparedWith, bool mono, bool emptyBlocks, bool offline)
{
    Host early(2, 48000.0, 128, mono), late(preparedWith, 48000.0, 128, mono);
    REQUIRE(early.p.restoreState(saved.getData(), static_cast<int>(saved.getSize())));
    early.prepare();
    late.prepare();
    if (emptyBlocks)
        late.sendEmptyBlocks();
    REQUIRE(late.p.restoreState(saved.getData(), static_cast<int>(saved.getSize())));
    if (emptyBlocks)
        late.sendEmptyBlocks();

    CHECK(late.p.getLatencySamples() == early.p.getLatencySamples());
    CHECK_FALSE(late.p.isOversamplingPending());

    for (auto* host : {&early, &late})
    {
        host->signal = [](int ch, int i)
        { return static_cast<float>((ch == 0 ? 0.3 : 0.2) * std::cos(0.05 * i) + 0.1 * std::cos(0.31 * i + ch)); };
        host->p.setNonRealtime(offline);
        host->transport.playing = true;
        host->run(0.25);
    }

    REQUIRE(rms(early.out[0], 0, 960) > 0.01);

    for (int ch = 0; ch < (mono ? 1 : 2); ++ch)
    {
        REQUIRE(early.out[ch].size() == late.out[ch].size());
        const auto [a, b] = std::mismatch(early.out[ch].begin(), early.out[ch].end(), late.out[ch].begin());
        INFO("channel " << ch << " differs from sample " << std::distance(early.out[ch].begin(), a));
        CHECK(a == early.out[ch].end());
    }
}

TEST_CASE("A state before the first block: every Oversampling, mono or stereo, also after empty blocks",
          "[transition][state]")
{
    // A block without samples holds no audio, so it doesn't count as the first one.
    const int saves = GENERATE(0, 1, 2, 3), preparedWith = GENERATE(0, 2);
    const bool mono = GENERATE(false, true), emptyBlocks = GENERATE(false, true), offline = GENERATE(false, true);
    CAPTURE(saves, preparedWith, mono, emptyBlocks, offline);

    Host source(saves);
    for (const auto& [id, setting] : std::vector<std::pair<const char*, float>>{
             {"inputDrive", 6.0f}, {"threshold", -25.0f}, {"ratio", 6.0f}, {"gain", 9.0f}, {"mix", 80.0f},
             {"heat", 40.0f}, {"stereoMode", 1.0f}, {"tolerance", 100.0f}, {"levelMatch", 1.0f}})
        source.set(id, setting);
    juce::MemoryBlock saved;
    source.p.getStateInformation(saved);
    checkStateAtFirstBlock(saved, preparedWith, mono, emptyBlocks, offline);
}

TEST_CASE("A state saved by LustreOpto counts from the first sample too", "[transition][state][legacy]")
{
    const auto files = juce::File(EBURKLANGOPTO_LEGACY_STATES).findChildFiles(juce::File::findFiles, false, "*.xml");
    REQUIRE(files.size() == 5);

    for (const auto& file : files)
    {
        INFO(file.getFileName());
        const auto xml = juce::parseXML(file);
        REQUIRE(xml != nullptr);
        juce::MemoryBlock saved;
        juce::AudioProcessor::copyXmlToBinary(*xml, saved);
        for (const bool mono : {false, true})
            checkStateAtFirstBlock(saved, 0, mono, true, false);
    }
}

TEST_CASE("Empty blocks between blocks of audio change nothing", "[transition]")
{
    // And a knob moved after the first block still glides: 20 ms, so the first sample hardly moves.
    Host plain(2), mixed(2);
    for (auto* host : {&plain, &mixed})
    {
        host->signal = [](int, int) { return 0.1f; };
        host->transport.playing = true;
        host->run(0.3);
        if (host == &mixed)
            host->sendEmptyBlocks();
        host->set("outputTrim", 12.0f);
        if (host == &mixed)
            host->sendEmptyBlocks();
        host->run(0.1);
    }
    CHECK(plain.out[0] == mixed.out[0]);

    const auto moved = static_cast<std::size_t>(0.3 * 48000.0);
    const double before = static_cast<double>(mixed.out[0][moved - 1]);
    CHECK(std::abs(db(static_cast<double>(mixed.out[0][moved]) / before)) < 0.1);
    CHECK(db(static_cast<double>(mixed.out[0][moved + 480]) / before) > 3.0);
}

TEST_CASE("A state loaded while blocks are coming waits like any other choice", "[transition][state]")
{
    juce::MemoryBlock saved;
    Host(3).p.getStateInformation(saved);
    Host host(1);
    host.signal = sine(700.0, 0.4);
    host.transport.playing = true;
    host.run(0.2);
    REQUIRE(host.p.restoreState(saved.getData(), static_cast<int>(saved.getSize())));
    host.run(0.2);
    CHECK(host.p.getLatencySamples() == latencies[1]);
    CHECK(host.p.getActivePipeline() == 1);
    CHECK(host.p.isOversamplingPending());
}
