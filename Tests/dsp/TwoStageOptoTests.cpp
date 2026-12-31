// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// FIX./2A's two-stage opto release (Source/dsp/ControlPath.h, TwoStageOpto). Expected values come from
// the classic T4-cell leveling amplifier (LA-2A), not from the model:
// - its manuals: attack about 10 ms average; half the GR back in about 60 ms (40...80 ms); complete
//   release program-dependent, 0.5...5 s. "Complete" is taken as within 0.5 dB of no GR;
// - levels measured on a hardware unit's recordings (CREDITS.md) while the programme drops by 12 dB.
// Driven with a GR target in dB, as the timing network is. Times are read at the attenuator (OptoCell),
// because the published ones describe what comes out of the unit.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/ControlPath.h"

#include <algorithm>
#include <cmath>

using Catch::Matchers::WithinAbs;
namespace dsp = eburklangopto::dsp;

namespace
{
constexpr double fs = 48000.0;

int samples(double seconds)
{
    return static_cast<int>(std::lround(seconds * fs));
}

/** The two-stage opto and the attenuator it drives. */
struct Unit
{
    explicit Unit(double sampleRate = fs)
    {
        opto.prepare(sampleRate);
        attenuator.prepare(sampleRate);
    }

    /** One sample; the GR (dB) at the attenuator. */
    double process(double targetDb)
    {
        return -20.0 * std::log10(attenuator.process(opto.process(targetDb)));
    }

    dsp::TwoStageOpto opto;
    dsp::OptoCell attenuator;
};

struct Release
{
    double halfSeconds = -1.0;     ///< until the GR is half of where the release started
    double completeSeconds = -1.0; ///< until it is below 0.5 dB
};

/** Holds `gainReductionDb` for `holdSeconds`, then releases to 0 and times the recovery. */
Release release(double gainReductionDb, double holdSeconds, double sampleRate = fs)
{
    const auto samples = [&](double seconds)
    { return static_cast<int>(std::lround(seconds * sampleRate)); };
    Unit unit(sampleRate);
    double gr = 0.0;

    for (int n = 0; n < samples(holdSeconds); ++n)
        gr = unit.process(gainReductionDb);

    const double start = gr;
    Release r;

    for (int n = 1; n < samples(30.0); ++n)
    {
        gr = unit.process(0.0);
        const double t = static_cast<double>(n) / sampleRate;

        if (r.halfSeconds < 0.0 && gr <= 0.5 * start)
            r.halfSeconds = t;

        if (gr < 0.5)
        {
            r.completeSeconds = t;
            break;
        }
    }

    return r;
}
} // namespace

TEST_CASE("Two-stage opto: attack 10 ms on average", "[opto2]")
{
    // The manuals give one average and no amount of GR. Read here as the geometric mean over light,
    // normal and heavy compression, from a dark cell to 63 % of the GR.
    double product = 1.0;

    for (const double db : {5.0, 10.0, 20.0})
    {
        Unit unit;
        int n = 0;

        while (unit.process(db) < (1.0 - std::exp(-1.0)) * db && n < samples(1.0))
            ++n;

        product *= n / fs;
    }

    CHECK_THAT(std::cbrt(product), WithinAbs(0.010, 0.004));
}

TEST_CASE("Two-stage opto: steady GR equals the target", "[opto2]")
{
    dsp::TwoStageOpto opto;
    opto.prepare(fs);
    double gr = 0.0;

    for (int n = 0; n < samples(10.0); ++n)
        gr = opto.process(12.0);

    CHECK_THAT(gr, WithinAbs(12.0, 0.01));

    for (int n = 0; n < samples(60.0); ++n)
        gr = opto.process(0.0);

    CHECK_THAT(gr, WithinAbs(0.0, 1e-3)); // the slowest trap lets go for many seconds
}

TEST_CASE("Two-stage opto: half the GR back in about 60 ms", "[opto2]")
{
    // "Approximately 60 ms", 40...80 ms: again without an amount of GR. At 10 dB, whatever the
    // length, and on average over light, normal and heavy compression.
    for (const double hold : {0.3, 1.0, 10.0})
    {
        INFO("10 dB held " << hold << " s");
        CHECK_THAT(release(10.0, hold).halfSeconds, WithinAbs(0.060, 0.020));
    }

    const double sum = release(5.0, 1.0).halfSeconds + release(10.0, 1.0).halfSeconds +
                       release(20.0, 1.0).halfSeconds;
    CHECK_THAT(sum / 3.0, WithinAbs(0.060, 0.020));
}

TEST_CASE("Two-stage opto: recovery as recorded from a hardware unit", "[opto2]")
{
    // Median levels at Peak Reduction 4: 3.4 dB before the programme drops, then 1.7, 0.9, 0.5 and
    // 0.3 dB. The quiet programme that goes on may hold a little of that.
    Unit unit;

    for (int n = 0; n < samples(3.0); ++n)
        unit.process(3.4);

    int n = 0;

    for (const auto& [seconds, left] :
         {std::pair{0.1, 1.7}, std::pair{0.45, 0.9}, std::pair{1.2, 0.5}, std::pair{2.4, 0.3}})
    {
        double gr = 0.0;

        for (; n < samples(seconds); ++n)
            gr = unit.process(0.0);

        INFO("after " << seconds << " s");
        CHECK_THAT(gr, WithinAbs(left, 0.35));
        CHECK_THAT(gr / left, WithinAbs(1.0, 0.45));
    }
}

TEST_CASE("Two-stage opto: never above the target", "[opto2]")
{
    // Under steady compression the memory hands over without overshoot.
    dsp::TwoStageOpto opto;
    opto.prepare(fs);
    double largest = 0.0;

    for (int n = 0; n < samples(20.0); ++n)
        largest = std::max(largest, opto.process(n < samples(10.0) ? 10.0 : 20.0));

    CHECK(largest <= 20.0 + 1e-12);
}

TEST_CASE("Two-stage opto: complete release is program-dependent, 0.5...5 s", "[opto2]")
{
    for (const double db : {10.0, 20.0})
    {
        const auto peak = release(db, 0.02);
        const auto phrase = release(db, 0.3);
        const auto passage = release(db, 1.0);
        const auto heavy = release(db, 30.0);
        INFO(db << " dB: peak " << peak.completeSeconds << " s, phrase " << phrase.completeSeconds
                << " s, passage " << passage.completeSeconds << " s, heavy "
                << heavy.completeSeconds << " s");

        for (const auto& r : {phrase, passage, heavy})
        {
            CHECK(r.completeSeconds >= 0.5);
            CHECK(r.completeSeconds <= 5.0);
        }

        // The longer, the slower, until the cell's memory is full.
        CHECK(peak.completeSeconds < phrase.completeSeconds);
        CHECK(phrase.completeSeconds <= passage.completeSeconds);
        CHECK(passage.completeSeconds <= heavy.completeSeconds);
    }

    // The harder, the slower.
    CHECK(release(5.0, 1.0).completeSeconds < release(20.0, 1.0).completeSeconds);
}

TEST_CASE("Two-stage opto: the same release at every processing rate", "[opto2]")
{
    const auto at48 = release(10.0, 1.0);

    for (const double rate : {44100.0, 192000.0, 384000.0})
    {
        INFO(rate << " Hz");
        const auto r = release(10.0, 1.0, rate);
        CHECK_THAT(r.halfSeconds / at48.halfSeconds, WithinAbs(1.0, 0.01));
        CHECK_THAT(r.completeSeconds / at48.completeSeconds, WithinAbs(1.0, 0.01));
    }
}

TEST_CASE("Two-stage opto: the two stages differ by an order of magnitude", "[opto2]")
{
    // From half to complete takes far longer than the first half.
    for (const auto& [db, hold] : {std::pair{10.0, 1.0}, std::pair{20.0, 10.0}})
    {
        INFO(db << " dB held " << hold << " s");
        const auto r = release(db, hold);
        CHECK(r.completeSeconds - r.halfSeconds > 10.0 * r.halfSeconds);
    }
}
