// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// Changes of the Timing mode that come before the crossfade of the last one has ended, as fast
// automation makes them. The expected values follow from what a crossfade is, not from the code:
// - the output is a weighted mean of the modes' gain reductions, so it stays between the smallest and
//   the largest of them;
// - over a fade of N samples a weight moves by at most 1/N a sample, so the output can't move faster
//   than the modes themselves do plus their spread / N. A step is anything faster.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "DSPTestSupport.h"
#include "dsp/ControlPath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

using Catch::Matchers::WithinAbs;
namespace dsp = eburklangopto::dsp;
namespace test = eburklangopto::dsptest;
using Mode = dsp::TimingMode;

namespace
{
constexpr double fs = 48000.0;
constexpr std::array modes{Mode::Fixed, Mode::Manual, Mode::FixedManual, Mode::FixedOpto};

int samples(double seconds, double rate = fs)
{
    return static_cast<int>(std::lround(seconds * rate));
}

/** What a mode would give now, from the branches it is made of (docs/HOW_IT_WORKS.md, "Timing modes"). */
double valueOf(const dsp::TimingNetwork& t, Mode m)
{
    switch (m)
    {
        case Mode::Fixed:
            return t.getFastBranch();
        case Mode::Manual:
            return t.getManualBranch();
        case Mode::FixedManual:
            break;
        case Mode::FixedOpto:
            return std::max(t.getFastBranch(), t.getOptoBranch());
    }

    return std::max(t.getFastBranch(), t.getManualBranch());
}

dsp::TimingNetwork makeNetwork(Mode mode)
{
    const dsp::ModelParams model;
    dsp::TimingNetwork t;
    t.setMode(mode);
    t.prepare(fs);
    t.setReleaseKneeDb(model.releaseKneeDb);
    t.setFixedTimes(model.attackTimeConstant(1.0e-3), model.releaseTimeConstant(50.0e-3));
    t.setManualTimes(model.attackTimeConstant(10.0e-3), model.releaseTimeConstant(0.5));
    t.reset();
    return t;
}

/** Runs a network and checks both rules above for every sample, over the modes in `heard`. */
struct Watch
{
    dsp::TimingNetwork network;
    std::vector<Mode> heard;
    double last = 0.0;
    double fastest = 0.0; ///< most a sample moved beyond what rule 2 allows
    double outside = 0.0; ///< most the output left the modes' range

    void setMode(Mode m)
    {
        network.setMode(m);
        heard.push_back(m);
    }

    void run(double targetDb, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            std::array<double, 4> before{};
            for (std::size_t k = 0; k < heard.size(); ++k)
                before[static_cast<std::size_t>(heard[k])] = valueOf(network, heard[k]);

            const double out = network.process(targetDb);
            double low = 1.0e9, high = -1.0e9, own = 0.0;

            for (const auto m : heard)
            {
                const double v = valueOf(network, m);
                low = std::min(low, v);
                high = std::max(high, v);
                own = std::max(own, std::abs(v - before[static_cast<std::size_t>(m)]));
            }

            const double allowed = own + (high - low) / samples(dsp::TimingNetwork::switchFadeSeconds);
            fastest = std::max(fastest, std::abs(out - last) - allowed);
            outside = std::max({outside, low - out, out - high});
            last = out;
        }
    }
};
} // namespace

TEST_CASE("An interrupted change of Timing mode goes on from what is heard", "[controlpath][switch]")
{
    struct Moment
    {
        const char* name;
        double heldDb, seconds, targetDb, runSeconds;
    };

    // Where in the programme the first change comes.
    const std::array moments{Moment{"attack", 0.0, 0.1, 20.0, 0.002},
                             Moment{"sustained", 15.0, 1.0, 15.0, 0.01},
                             Moment{"release", 20.0, 1.0, 0.0, 0.03},
                             Moment{"near silence", 0.5, 1.0, 0.0, 0.05}};

    for (const auto& moment : moments)
        for (const auto a : modes)
            for (const auto b : modes)
                for (const auto c : modes)
                    for (const double interval : {0.001, 0.005, 0.010, 0.015})
                    {
                        if (a == b || b == c)
                            continue;

                        Watch w{makeNetwork(a), {a}};
                        w.run(moment.heldDb, samples(moment.seconds));
                        w.run(moment.targetDb, samples(moment.runSeconds));
                        w.fastest = w.outside = 0.0;
                        w.setMode(b);
                        w.run(moment.targetDb, samples(interval));
                        w.setMode(c);
                        w.run(moment.targetDb, samples(0.03));

                        INFO(moment.name << ": mode " << static_cast<int>(a) << " -> " << static_cast<int>(b)
                                         << " -> " << static_cast<int>(c) << " after " << interval << " s");
                        CHECK(w.fastest < 1.0e-6);
                        CHECK(w.outside < 1.0e-6);
                        CHECK_THAT(w.last, WithinAbs(valueOf(w.network, c), 1.0e-12)); // and it arrives
                    }
}

TEST_CASE("Repeated changes of Timing mode make no steps", "[controlpath][switch]")
{
    for (const double interval : {0.001, 0.005, 0.010, 0.015})
    {
        INFO("every " << interval << " s");
        Watch w{makeNetwork(Mode::FixedOpto), {Mode::FixedOpto}};
        w.run(20.0, samples(1.0));
        unsigned random = 1;

        for (int change = 0; change < 200; ++change)
        {
            random = random * 1664525u + 1013904223u;
            w.setMode(modes[random >> 30]);
            // Loud and quiet passages of 0.1 s.
            w.run(static_cast<int>(change * interval / 0.1) % 2 == 0 ? 0.0 : 18.0, samples(interval));
        }

        CHECK(w.fastest < 1.0e-6);
        CHECK(w.outside < 1.0e-6);
    }
}

TEST_CASE("FIX./2A left for 5 ms and taken up again: the gain stays between both modes", "[controlpath][switch]")
{
    // 1 kHz at 0.6, then 0.003; 30 ms later away from FIX./2A, and 5 ms after that back. It must
    // stay between a unit that never left FIX./2A and one that never came back.
    for (const auto away : {Mode::Fixed, Mode::Manual})
        for (const double rate : {44100.0, 48000.0, 192000.0})
        {
            std::array<dsp::ControlPath, 3> units; // back again, never left, never back
            dsp::ControlSettings s;
            s.thresholdDbfs = -36.0;
            s.ratio = 4.0;
            s.releaseSeconds = 0.05;
            s.timing = Mode::FixedOpto;

            for (auto& u : units)
            {
                u.prepare(rate);
                u.setSettings(s);
                u.reset();
            }

            const int drop = samples(1.0, rate), leave = samples(1.03, rate), back = samples(1.035, rate);
            double outside = 0.0;

            for (int n = 0; n < samples(1.3, rate); ++n)
            {
                if (n == leave || n == back)
                {
                    s.timing = n == leave ? away : Mode::FixedOpto;
                    units[0].setSettings(s);

                    if (n == leave)
                        units[2].setSettings(s);
                }

                const double x =
                    (n < drop ? 0.6 : 0.003) * std::sin(2.0 * std::numbers::pi * 1000.0 * n / rate);
                std::array<double, 3> gr{};

                for (std::size_t u = 0; u < units.size(); ++u)
                {
                    double gain = 1.0;
                    units[u].process(&x, 1, &gain, 1);
                    gr[u] = -test::toDb(gain);
                }

                if (n >= leave)
                    outside = std::max({outside, std::min(gr[1], gr[2]) - gr[0], gr[0] - std::max(gr[1], gr[2])});
            }

            INFO("away to mode " << static_cast<int>(away) << " at " << rate << " Hz");
            CHECK(outside < 0.01);
        }
}

TEST_CASE("A new oversampling rate takes over a change of Timing mode", "[controlpath][switch]")
{
    // The other rate's path last ran in another mode. It must go on with the gain that is heard,
    // whether the crossfade has ended (0.1 s) or not (5 ms).
    for (const double since : {0.005, 0.1})
        for (const auto a : modes)
            for (const auto b : modes)
            {
                if (a == b)
                    continue;

                dsp::ControlSettings s;
                s.thresholdDbfs = -36.0;
                s.releaseSeconds = 2.0;
                s.timing = a;
                dsp::ControlPath from, to;
                from.prepare(fs);
                to.prepare(4.0 * fs);
                from.setSettings(s);
                to.setSettings(s);
                from.reset();
                to.reset();

                double gain = 1.0;
                int n = 0;
                const auto run = [&](dsp::ControlPath& path, double rate, double level, double seconds)
                {
                    for (const int end = n + samples(seconds, rate); n < end; ++n)
                    {
                        const double x = level * std::sin(2.0 * std::numbers::pi * 1000.0 * n / rate);
                        path.process(&x, 1, &gain, 1);
                    }
                };
                run(from, fs, 0.6, 1.0);
                run(from, fs, 0.0, 0.03);
                s.timing = b;
                from.setSettings(s);
                run(from, fs, 0.0, since);
                const double heard = test::toDb(gain);

                // As EburklangOptoAudioProcessor hands over.
                to.reset();
                to.setSettings(from.getSettings());
                to.copyEnvelope(from);
                double most = 0.0;
                dsp::ControlPath stay = from;

                for (int k = 0; k < samples(0.03); ++k)
                {
                    const double x = 0.0;
                    double old = 1.0;
                    stay.process(&x, 1, &old, 1);
                    for (int o = 0; o < 4; ++o)
                        to.process(&x, 1, &gain, 1);
                    most = std::max(most, std::abs(test::toDb(gain) - test::toDb(old)));
                }

                INFO("mode " << static_cast<int>(a) << " -> " << static_cast<int>(b) << ", " << since
                             << " s before; " << heard << " dB");
                CHECK(most < 0.1);
            }
}
