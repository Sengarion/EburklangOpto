// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// Signal path at low level: below the knee the plugin is unity
// gain, delayed by exactly the latency it reports, for mono and stereo, with or without a
// sidechain, at any block size, sample rate and oversampling choice.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "PluginProcessor.h"
#include "FittedProcessor.h"
#include "TestPlayHead.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <numbers>
#include <thread>
#include <vector>

using Catch::Matchers::WithinAbs;

namespace
{
bool setLayout(EburklangOptoAudioProcessor& processor, const juce::AudioChannelSet& main,
               const juce::AudioChannelSet& sidechain)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add(main);
    layout.inputBuses.add(sidechain);
    layout.outputBuses.add(main);
    return processor.setBusesLayout(layout);
}

/** A 1 kHz sine at -40 dBFS peak on every channel: far below the default threshold's knee
    (threshold +10 dBu = -12 dBFS, knee from about -21 dBFS), so the opto passes unity. */
double probe(long n, double sampleRate)
{
    return 0.01 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(n) / sampleRate);
}

/** Runs 0.5 s of the probe in blocks and returns channel 0's output. */
std::vector<float> runProbe(EburklangOptoAudioProcessor& processor, double sampleRate, int blockSize)
{
    const int channels = processor.getTotalNumInputChannels();
    const auto total = static_cast<long>(0.5 * sampleRate);
    juce::AudioBuffer<float> buffer(channels, blockSize);
    juce::MidiBuffer midi;
    std::vector<float> out;

    for (long start = 0; start < total; start += blockSize)
    {
        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < blockSize; ++i)
                buffer.setSample(ch, i, static_cast<float>(probe(start + i, sampleRate)));

        processor.processBlock(buffer, midi);

        for (int i = 0; i < blockSize; ++i)
            out.push_back(buffer.getSample(0, i));
    }

    return out;
}

/** RMS difference between the output and the input delayed by `delay`, over the last 0.2 s. */
double misalignment(const std::vector<float>& out, double sampleRate, int delay)
{
    const auto from = static_cast<long>(out.size()) - static_cast<long>(0.2 * sampleRate);
    double sum = 0.0;

    for (auto n = static_cast<std::size_t>(from); n < out.size(); ++n)
    {
        const double e = out[n] - probe(static_cast<long>(n) - delay, sampleRate);
        sum += e * e;
    }

    return std::sqrt(sum / (0.2 * sampleRate));
}

/** Checks that the output is the probe, delayed by the reported latency plus the audio path's
    own group delay: the transformers' two 31.8 kHz poles delay 1 kHz by 2 / (2 pi 31.8 kHz) =
    10 us, which is 0.5 samples at 48 kHz but 1.9 at 192 kHz (none at 44.1/48 kHz with
    oversampling Off, where the poles are left out). So the best
    alignment must fall between the latency and the latency plus that delay (rounded up), and
    there the output must match within the path's level and phase tolerance. */
void checkUnityAtLatency(EburklangOptoAudioProcessor& processor, double sampleRate, int blockSize)
{
    const int latency = processor.getLatencySamples();
    const auto out = runProbe(processor, sampleRate, blockSize);
    const int groupDelay = static_cast<int>(std::ceil(1.0e-5 * sampleRate));
    int best = latency - 3;

    for (int d = latency - 3; d <= latency + groupDelay + 3; ++d)
        if (misalignment(out, sampleRate, d) < misalignment(out, sampleRate, best))
            best = d;

    CHECK(best >= latency);
    CHECK(best <= latency + groupDelay);
    CHECK(misalignment(out, sampleRate, best) < 0.07 * 0.01 / std::sqrt(2.0));
}

} // namespace

TEST_CASE("Below the knee: unity gain at the reported latency, every layout and block size",
          "[passthrough]")
{
    const auto main = GENERATE(juce::AudioChannelSet::mono(), juce::AudioChannelSet::stereo());
    const auto sidechain = GENERATE(juce::AudioChannelSet::disabled(),
                                    juce::AudioChannelSet::mono(), juce::AudioChannelSet::stereo());
    const int blockSize = GENERATE(1, 7, 64, 511, 512, 513, 4096);
    const double sampleRate = GENERATE(44100.0, 48000.0, 96000.0);
    INFO("main " << main.size() << ", sidechain " << sidechain.size() << ", block " << blockSize
                 << ", " << sampleRate << " Hz");

    FittedProcessor processor;
    REQUIRE(setLayout(processor, main, sidechain));
    processor.prepareToPlay(sampleRate, blockSize);
    REQUIRE(processor.getTotalNumInputChannels() == main.size() + sidechain.size());
    CHECK(processor.getActivePipeline() == 2); // default 4x
    checkUnityAtLatency(processor, sampleRate, blockSize);
    processor.releaseResources();
}

TEST_CASE("Below the knee: unity gain at the reported latency, every oversampling choice",
          "[passthrough][oversampling]")
{
    const double sampleRate = GENERATE(44100.0, 48000.0, 96000.0, 192000.0);
    const int choice = GENERATE(0, 1, 2, 3);
    INFO(sampleRate << " Hz, oversampling choice " << choice);

    FittedProcessor processor;
    auto* p = processor.getValueTreeState().getParameter("oversampling");
    p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(choice)));
    processor.prepareToPlay(sampleRate, 512);
    CHECK(processor.getActivePipeline() ==
          EburklangOptoAudioProcessor::effectivePipeline(sampleRate, choice));
    constexpr int delays[]{0, 49, 61, 65}; // JUCE's half-band cascades, whole samples
    CHECK(processor.getLatencySamples() == delays[processor.getActivePipeline()]);
    checkUnityAtLatency(processor, sampleRate, 512);
}

TEST_CASE("Oversampling is capped at a 384 kHz processing rate", "[oversampling]")
{
    // base x factor <= 384 kHz: choice Off / 2x / 4x / 8x -> pipeline index.
    using P = EburklangOptoAudioProcessor;
    const struct
    {
        double rate;
        int expected[4];
    } table[] = {{44100.0, {0, 1, 2, 3}}, {48000.0, {0, 1, 2, 3}},  {88200.0, {0, 1, 2, 2}},
                 {96000.0, {0, 1, 2, 2}}, {192000.0, {0, 1, 1, 1}}, {384000.0, {0, 0, 0, 0}}};

    for (const auto& row : table)
        for (int choice = 0; choice < 4; ++choice)
        {
            INFO(row.rate << " Hz, choice " << choice);
            CHECK(P::effectivePipeline(row.rate, choice) == row.expected[choice]);
        }
}

TEST_CASE("Oversampling waits while the transport plays and changes when it stops",
          "[oversampling]")
{
    const bool bypass = GENERATE(false, true);
    const int requested = GENERATE(0, 1, 3);
    constexpr int delays[]{0, 49, 61, 65}; // JUCE's half-band cascades, whole samples
    FittedProcessor processor;
    eburklangopto::test::TestPlayHead transport;
    transport.playing = true;
    processor.setPlayHead(&transport);
    auto& state = processor.getValueTreeState();
    state.getParameter("mix")->setValueNotifyingHost(0.0f);
    auto* p = state.getParameter("oversampling");
    processor.prepareToPlay(48000.0, 256);
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;

    // An impulse at the block's start comes out exactly `delay` samples later, nothing else.
    const auto checkImpulse = [&](int delay)
    {
        buffer.clear();
        buffer.setSample(0, 0, 0.1f);
        if (bypass)
            processor.processBlockBypassed(buffer, midi);
        else
            processor.processBlock(buffer, midi);
        for (int i = 0; i < 256; ++i)
            REQUIRE_THAT(buffer.getSample(0, i), WithinAbs(i == delay ? 0.1 : 0.0, 1e-7));
    };

    checkImpulse(61);
    p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(requested)));
    CHECK(processor.isOversamplingPending());

    // Playing: the delay and the reported latency stay together at 4x, through a host reset too.
    for (int n = 0; n < 20; ++n)
    {
        checkImpulse(61);
        processor.updateFromMessageThread();
        REQUIRE(processor.getLatencySamples() == 61);
    }
    processor.reset();
    checkImpulse(61);
    REQUIRE(processor.isOversamplingPending());

    // Stopped: the change is carried out on the live sound within half a second (TransitionTests.cpp);
    // the message thread reports the latency once it is complete.
    transport.playing = false;
    for (int n = 0; n < 24000 / 256; ++n)
    {
        buffer.clear();
        processor.processBlock(buffer, midi);
        if (processor.isOversamplingPending())
        {
            processor.updateFromMessageThread();
            REQUIRE(processor.getLatencySamples() == 61);
        }
    }
    checkImpulse(delays[requested]);
    CHECK_FALSE(processor.isOversamplingPending());
    CHECK(processor.getActivePipeline() == requested);
    processor.updateFromMessageThread();
    CHECK(processor.getLatencySamples() == delays[requested]);

    // And it stays there when playback starts again.
    transport.playing = true;
    checkImpulse(delays[requested]);
}

TEST_CASE("A host that stops calling process gets the change from the message thread",
          "[oversampling]")
{
    constexpr int delays[]{0, 49, 61, 65};
    const bool offline = GENERATE(false, true);
    CAPTURE(offline);
    FittedProcessor processor;
    eburklangopto::test::TestPlayHead transport;
    transport.playing = true; // the last block the host sent was playing
    processor.setPlayHead(&transport);
    processor.getValueTreeState().getParameter("mix")->setValueNotifyingHost(0.0f);
    processor.setNonRealtime(offline);
    processor.prepareToPlay(48000.0, 256);
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;
    buffer.clear();
    processor.processBlock(buffer, midi);

    auto* p = processor.getValueTreeState().getParameter("oversampling");
    p->setValueNotifyingHost(p->convertTo0to1(1.0f));
    processor.updateFromMessageThread(); // a block arrived since the last tick: not idle
    REQUIRE(processor.isOversamplingPending());

    for (int n = 0; n < 25; ++n) // 1.25 s: longer than any pause between blocks while playing
        processor.updateFromMessageThread();

    if (offline)
    {
        // An offline render can pause between blocks: it never commits mid-render.
        CHECK(processor.isOversamplingPending());
        CHECK(processor.getLatencySamples() == delays[2]);
        return;
    }

    CHECK_FALSE(processor.isOversamplingPending());
    CHECK(processor.getLatencySamples() == delays[1]);
    buffer.clear();
    buffer.setSample(0, 0, 0.1f);
    processor.processBlock(buffer, midi);
    for (int i = 0; i < 256; ++i)
        REQUIRE_THAT(buffer.getSample(0, i), WithinAbs(i == delays[1] ? 0.1 : 0.0, 1e-7));
}

TEST_CASE("Oversampling stays put while the transport plays, however long the blocks are",
          "[oversampling]")
{
    // A simulated clock: the host sends a block every blockSize / rate seconds, the message thread
    // ticks every 50 ms. The second case is a host that works ahead: normal blocks, in bursts.
    struct Host
    {
        double rate;
        int blockSize;
        int burst; ///< blocks sent back to back
    };
    const auto host = GENERATE(Host{44100.0, 512, 1}, Host{48000.0, 512, 80}, Host{44100.0, 8192, 1},
                               Host{48000.0, 8192, 1}, Host{44100.0, 65536, 1}, Host{192000.0, 65536, 1});
    CAPTURE(host.rate, host.blockSize, host.burst);
    FittedProcessor processor;
    eburklangopto::test::TestPlayHead transport;
    transport.playing = true;
    processor.setPlayHead(&transport);
    processor.prepareToPlay(host.rate, host.blockSize);
    juce::AudioBuffer<float> buffer(2, host.blockSize);
    juce::MidiBuffer midi;
    const double period = host.burst * host.blockSize / host.rate;
    constexpr double tick = 0.05;
    double nextBlocks = 0.0;
    auto* p = processor.getValueTreeState().getParameter("oversampling");
    p->setValueNotifyingHost(0.0f);

    for (double time = 0.013; time < 5.0 * period + 1.0; time += tick)
    {
        for (; nextBlocks <= time; nextBlocks += period)
            for (int n = 0; n < host.burst; ++n)
            {
                buffer.clear();
                processor.processBlock(buffer, midi);
            }

        processor.updateFromMessageThread();
        REQUIRE(processor.isOversamplingPending());
    }

    // The host stops without another block: the change follows, a second and two blocks later.
    const double wait = 1.0 + 2.0 * host.blockSize / host.rate;

    for (double time = 0.0; time < wait + 2.0 * tick; time += tick)
        processor.updateFromMessageThread();

    CHECK_FALSE(processor.isOversamplingPending());
    CHECK(processor.getLatencySamples() == 0);
}

TEST_CASE("Without a transport, Oversampling waits for the restart it asks the host for",
          "[oversampling]")
{
    // Such a host never says that audio has stopped, so each block may be in the middle of it.
    struct RestartListener final : juce::AudioProcessorListener
    {
        int requests = 0;
        void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
        void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override
        {
            requests += details.latencyChanged ? 1 : 0; // the CLAP wrapper: request_restart()
        }
    };

    const bool playHeadGiven = GENERATE(false, true);
    const bool bypass = GENERATE(false, true);
    CAPTURE(playHeadGiven, bypass);
    FittedProcessor processor;
    eburklangopto::test::TestPlayHead transport;
    transport.known = false;
    if (playHeadGiven)
        processor.setPlayHead(&transport);
    auto& state = processor.getValueTreeState();
    state.getParameter("mix")->setValueNotifyingHost(0.0f);
    auto* p = state.getParameter("oversampling");
    processor.prepareToPlay(48000.0, 256);
    RestartListener host;
    processor.addListener(&host);
    juce::AudioBuffer<float> buffer(2, 256);
    juce::MidiBuffer midi;

    const auto checkImpulse = [&](int delay)
    {
        buffer.clear();
        buffer.setSample(0, 0, 0.1f);
        if (bypass)
            processor.processBlockBypassed(buffer, midi);
        else
            processor.processBlock(buffer, midi);
        for (int i = 0; i < 256; ++i)
            REQUIRE_THAT(buffer.getSample(0, i), WithinAbs(i == delay ? 0.1 : 0.0, 1e-7));
    };
    const auto run = [&](int blocks)
    {
        for (int n = 0; n < blocks; ++n)
        {
            checkImpulse(61);
            processor.updateFromMessageThread();
            REQUIRE(processor.getLatencySamples() == 61);
        }
    };

    run(3);
    CHECK(host.requests == 0);

    // One request per new choice, not one per tick; a host may ignore it.
    p->setValueNotifyingHost(0.0f);
    run(50);
    CHECK(processor.isOversamplingPending());
    CHECK(host.requests == 1);

    // Back to the running choice: nothing to do. Asking again is a new request.
    p->setValueNotifyingHost(p->convertTo0to1(2.0f));
    run(5);
    CHECK(host.requests == 1);
    p->setValueNotifyingHost(p->convertTo0to1(1.0f));
    run(5);
    CHECK(host.requests == 2);

    // An offline render is never interrupted.
    p->setValueNotifyingHost(p->convertTo0to1(2.0f));
    run(2);
    processor.setNonRealtime(true);
    p->setValueNotifyingHost(p->convertTo0to1(3.0f));
    run(5);
    CHECK(host.requests == 2);
    processor.setNonRealtime(false);

    // The restart.
    p->setValueNotifyingHost(0.0f);
    processor.prepareToPlay(48000.0, 256);
    CHECK(processor.getLatencySamples() == 0);
    checkImpulse(0);
    processor.removeListener(&host);
}

TEST_CASE("After a stopped block, an idle host gets the change 0.1 s and two blocks later", "[oversampling]")
{
    FittedProcessor processor;
    eburklangopto::test::TestPlayHead transport; // stopped
    processor.setPlayHead(&transport);
    processor.prepareToPlay(48000.0, 8192);
    juce::AudioBuffer<float> buffer(2, 8192);
    juce::MidiBuffer midi;
    buffer.clear();
    processor.processBlock(buffer, midi);
    processor.getValueTreeState().getParameter("oversampling")->setValueNotifyingHost(0.0f);

    // Blocks of 171 ms: a pause of 150 ms may just be the wait for the next one.
    for (int n = 0; n < 4; ++n)
        processor.updateFromMessageThread();
    CHECK(processor.isOversamplingPending());

    for (int n = 0; n < 6; ++n) // 0.5 s in all
        processor.updateFromMessageThread();
    CHECK_FALSE(processor.isOversamplingPending());
}

TEST_CASE("reset() never waits for the engine lock, and still takes effect", "[realtime]")
{
    // CLAP hosts call reset() on the audio thread. prepareToPlay() holds the lock for most of its
    // run, so a reset() that waited would take about as long.
    FittedProcessor processor;
    processor.prepareToPlay(48000.0, 512);
    std::atomic<bool> preparing{true};
    const auto now = [] { return juce::Time::getMillisecondCounterHiRes(); };
    double prepareMs = 0.0;
    std::thread other(
        [&]
        {
            const double start = now();
            for (int n = 0; n < 400; ++n)
                processor.prepareToPlay(48000.0, 512);
            prepareMs = (now() - start) / 400.0;
            preparing = false;
        });
    std::vector<double> times;

    while (preparing)
    {
        const double start = now();
        processor.reset();
        times.push_back(now() - start);
    }

    other.join();
    std::sort(times.begin(), times.end());
    REQUIRE(times.size() > 20);
    INFO("prepareToPlay " << prepareMs << " ms, reset() 90th percentile "
                          << times[times.size() * 9 / 10] << " ms, " << times.size() << " calls");
    CHECK(times[times.size() * 9 / 10] < 0.2 * prepareMs);

    // Nothing stored survives a reset().
    juce::AudioBuffer<float> buffer(2, 512);
    juce::MidiBuffer midi;
    for (int i = 0; i < 512; ++i)
        buffer.setSample(0, i, 0.5f);
    processor.processBlock(buffer, midi);
    processor.reset();
    buffer.clear();
    processor.processBlock(buffer, midi);
    CHECK_FALSE(buffer.getMagnitude(0, 512) > 0.0f);
}

TEST_CASE("Main bus layouts: mono or stereo, input matching output; sidechain optional",
          "[passthrough]")
{
    FittedProcessor processor;
    using Set = juce::AudioChannelSet;

    const auto supported = [&](const Set& in, const Set& out, const Set& sc)
    {
        juce::AudioProcessor::BusesLayout layout;
        layout.inputBuses.add(in);
        layout.inputBuses.add(sc);
        layout.outputBuses.add(out);
        return processor.checkBusesLayoutSupported(layout);
    };

    CHECK(supported(Set::mono(), Set::mono(), Set::disabled()));
    CHECK(supported(Set::stereo(), Set::stereo(), Set::disabled()));
    CHECK(supported(Set::stereo(), Set::stereo(), Set::mono()));
    CHECK(supported(Set::mono(), Set::mono(), Set::stereo()));

    CHECK_FALSE(supported(Set::mono(), Set::stereo(), Set::disabled()));
    CHECK_FALSE(supported(Set::stereo(), Set::mono(), Set::disabled()));
    CHECK_FALSE(supported(Set::create5point1(), Set::create5point1(), Set::disabled()));
    CHECK_FALSE(supported(Set::stereo(), Set::stereo(), Set::create5point1()));
}

TEST_CASE("Default layout is stereo in/out with the sidechain off", "[passthrough]")
{
    FittedProcessor processor;
    CHECK(processor.getMainBusNumInputChannels() == 2);
    CHECK(processor.getMainBusNumOutputChannels() == 2);
    REQUIRE(processor.getBusCount(true) == 2);
    CHECK_FALSE(processor.getBus(true, 1)->isEnabled());
}

TEST_CASE("CPU: real-time load per oversampling choice and Timing mode (hidden; run by name)", "[.][cpu]")
{
    // Stereo, 48 kHz, 512-sample blocks, programme-like noise compressed by about 10 dB.
    // EBURKLANGOPTO_CPU_DRAWER=1 measures with the Harmonics view open (the clean twins running).
    const int drawer =
        juce::SystemStats::getEnvironmentVariable("EBURKLANGOPTO_CPU_DRAWER", "0").getIntValue();

    for (int choice = 0; choice < 4; ++choice)
        for (int timing = 0; timing < 4; ++timing)
    {
        EburklangOptoAudioProcessor processor; // as shipped: Tolerance 100 %
        processor.drawerView.store(drawer);
        auto& apvts = processor.getValueTreeState();

        for (const auto& [id, v] : {std::pair{"oversampling", static_cast<float>(choice)},
                                    std::pair{"timing", static_cast<float>(timing)},
                                    std::pair{"threshold", -20.0f}})
        {
            auto* p = apvts.getParameter(id);
            p->setValueNotifyingHost(p->convertTo0to1(v));
        }

        processor.prepareToPlay(48000.0, 512);
        juce::AudioBuffer<float> buffer(2, 512);
        juce::MidiBuffer midi;
        juce::Random random(1);
        const int blocks = 48000 * 10 / 512; // 10 s of audio
        const auto start = juce::Time::getHighResolutionTicks();

        for (int b = 0; b < blocks; ++b)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 512; ++i)
                    buffer.setSample(ch, i, 0.3f * (random.nextFloat() * 2.0f - 1.0f));

            processor.processBlock(buffer, midi);
        }

        const double seconds = juce::Time::highResolutionTicksToSeconds(
            juce::Time::getHighResolutionTicks() - start);
        std::printf("oversampling choice %d, timing %d: %.2f %% of real time (one core)\n", choice, timing,
                    100.0 * seconds / (blocks * 512.0 / 48000.0));
    }
}
