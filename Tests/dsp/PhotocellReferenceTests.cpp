// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// FIX./2A's photocell (dsp::TwoStageOpto) against an independent solution of its equations: the ones
// in its comment and on the wiki's Timing page, solved here with a fourth-order Runge-Kutta method and
// an exact inversion of the balance between free and bound electrons. The plugin takes shortcuts there
// (one step per sample, the balance's slope after the traps); this is what they cost.
//
// And what must hold whatever is played: never above the target, never below zero, finite, and dark
// again after silence.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/ControlPath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

using Catch::Matchers::WithinAbs;
namespace dsp = eburklangopto::dsp;

namespace
{
class Reference
{
public:
    Reference(double rate, double attackScale, double releaseScale)
        : h(1.0 / rate), attack(attackScale), release(releaseScale)
    {
    }

    double process(double targetDb)
    {
        const auto a = slope(state, targetDb), b = slope(moved(a, h / 2), targetDb),
                   c = slope(moved(b, h / 2), targetDb), d = slope(moved(c, h), targetDb);
        for (std::size_t i = 0; i < state.size(); ++i)
            state[i] += h / 6 * (a[i] + 2 * b[i] + 2 * c[i] + d[i]);
        return 20.0 * std::log10(1.0 + freeOf(state[4]));
    }

private:
    using State = std::array<double, 5>; // s1, s2, s3, quick, M

    /** n from M = n + B n / (n + H). */
    double freeOf(double m) const
    {
        const double b = m - p.bound - p.boundHalf;
        const double root = std::hypot(b, 2.0 * std::sqrt(p.boundHalf * std::max(m, 0.0)));
        return b > 0.0 ? 0.5 * (b + root) : 2.0 * p.boundHalf * std::max(m, 0.0) / (root - b);
    }

    State moved(const State& by, double step) const
    {
        State s = state;
        for (std::size_t i = 0; i < s.size(); ++i)
            s[i] += step * by[i];
        return s;
    }

    State slope(const State& s, double targetDb) const
    {
        const double n = freeOf(s[4]);
        const double gr = 20.0 * std::log10(1.0 + n);
        const double missing = std::clamp(p.loopGain * (targetDb - gr), -150.0, 17.372);
        const double lit = (std::pow(10.0, targetDb / 20.0) - 1.0) * std::pow(10.0, missing / 20.0);
        State d{};
        double caught = 0.0;

        for (std::size_t j = 0; j < 4; ++j)
        {
            const bool quick = j == 3;
            const double keeps = release * (quick ? p.quickSeconds : p.slowSeconds * std::pow(4.0, j));
            d[j] = (quick ? p.quickCapture : p.slowCapture) / attack * n *
                       ((quick ? p.quickDensity : p.slowDensity) - s[j]) -
                   s[j] / keeps;
            caught += d[j];
        }

        d[4] = (lit - n) / (p.decaySeconds * release) - caught;
        return d;
    }

    const dsp::TwoStageOptoParams p;
    double h, attack, release;
    State state{};
};

struct Difference
{
    double largest = 0.0, rms = 0.0;
};

Difference compare(double seconds, const std::function<double(double)>& targetAt, double rate = 48000.0,
                   double attackScale = 1.0, double releaseScale = 1.0)
{
    dsp::TwoStageOpto cell;
    cell.prepare(rate);
    cell.setTimeScales(attackScale, releaseScale);
    Reference reference(rate, attackScale, releaseScale);
    Difference d;
    const long count = std::lround(seconds * rate);

    for (long i = 0; i < count; ++i)
    {
        const double target = targetAt(static_cast<double>(i) / rate);
        const double e = std::abs(cell.process(target) - reference.process(target));
        d.largest = std::max(d.largest, e);
        d.rms += e * e / static_cast<double>(count);
    }

    d.rms = std::sqrt(d.rms);
    return d;
}
} // namespace

TEST_CASE("Photocell: release after 1 to 20 dB held for 1 ms to 1 s, against its equations", "[photocell]")
{
    // 0.1 dB is far below what the recordings can tell apart (docs/VALIDATION.md: 0.5 dB and more).
    for (const double db : {1.0, 3.0, 6.0, 10.0, 15.0, 20.0})
        for (const double held : {0.001, 0.01, 0.1, 1.0})
        {
            INFO(db << " dB held " << held << " s");
            const auto d = compare(held + 1.0, [&](double t) { return t < held ? db : 0.0; });
            CHECK(d.largest < 0.1);
            CHECK(d.rms < 0.02);
        }
}

TEST_CASE("Photocell: long exposure and long recovery, against its equations", "[photocell]")
{
    const auto d = compare(75.0, [](double t) { return t < 60.0 ? 10.0 : 0.0; });
    CHECK(d.largest < 0.1);
    CHECK(d.rms < 0.005);
}

TEST_CASE("Photocell: programme-like targets, every rate it runs at, the widest units", "[photocell]")
{
    const auto bursts = [](double t) { return std::fmod(t, 0.1) < 0.001 ? 20.0 : 0.0; };
    const auto passages = [](double t) { return std::fmod(t, 0.5) < 0.25 ? 20.0 : 3.0; };
    const auto ripple = [](double t) { return t < 1.0 ? 6.0 + 2.0 * std::sin(628.0 * t) : 0.0; };

    // It runs at 44.1 to 88.2 kHz; the units' times (UnitVariations.h) stay well within +-40 %.
    for (const double rate : {44100.0, 48000.0, 88200.0})
        for (const double scale : {0.7, 1.0, 1.4})
        {
            INFO(rate << " Hz, times x " << scale);
            CHECK(compare(2.0, bursts, rate, scale, 1.0 / scale).largest < 0.1);
            CHECK(compare(2.0, passages, rate, scale, 1.0 / scale).largest < 0.1);
            CHECK(compare(2.0, ripple, rate, scale, 1.0 / scale).largest < 0.1);
        }
}

TEST_CASE("Photocell: stays in range under impulses and deep compression, and gets dark", "[photocell]")
{
    dsp::TwoStageOpto cell;
    cell.prepare(48000.0);
    unsigned random = 1;
    double low = 0.0, highest = 0.0, lastTarget = 0.0, ceiling = 0.0;
    bool finite = true;

    // Impulses of up to 60 dB, some a single sample long.
    for (long i = 0; i < 48000 * 10; ++i)
    {
        random = random * 1664525u + 1013904223u;
        lastTarget = (random >> 28) == 0 ? 60.0 * static_cast<double>(random & 0xffff) / 65536.0 : 0.0;
        ceiling = std::max(ceiling, lastTarget);
        const double gr = cell.process(lastTarget);
        finite = finite && std::isfinite(gr);
        low = std::min(low, gr);
        highest = std::max(highest, gr);
    }

    CHECK(finite);
    CHECK_THAT(low, WithinAbs(0.0, 0.0));
    CHECK(highest <= ceiling);

    // 40 dB, the deepest the control path asks for, for a minute: exactly that, then back to nothing.
    double gr = 0.0;
    for (long i = 0; i < 48000 * 60; ++i)
        gr = cell.process(40.0);
    CHECK_THAT(gr, WithinAbs(40.0, 1.0e-6));

    for (long i = 0; i < 48000 * 60; ++i)
        gr = cell.process(0.0);
    CHECK_THAT(gr, WithinAbs(0.0, 1.0e-3));
}
