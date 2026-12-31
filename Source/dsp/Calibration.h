// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// Level calibration and the CL 1B control ranges.
// No JUCE in Source/dsp/. Parameters.h checks its ranges against these with static_asserts, so
// the plugin's parameters and the DSP can't drift apart.

#include <algorithm>
#include <cmath>

namespace eburklangopto::dsp
{
/** Level reference: 0 VU = +4 dBu = -18 dBFS, so 0 dBFS = +22 dBu. Everything that
    talks in dBu (threshold, the spec-sheet THD targets) goes through these. The dataset's own
    calibration is a separate, fitted value (StaticFit in GainComputer.h). */
struct Calibration
{
    static constexpr double dbuAtZeroDbfs = 22.0;
    static constexpr double vuReferenceDbfs = -18.0;
};

inline constexpr double dbuToDbfs(double dbu) noexcept
{
    return dbu - Calibration::dbuAtZeroDbfs;
}

inline constexpr double dbfsToDbu(double dbfs) noexcept
{
    return dbfs + Calibration::dbuAtZeroDbfs;
}

/** Hardware control ranges and fixed timings, from the Lydkraft spec sheet and the manual. */
struct HardwareRanges
{
    static constexpr double thresholdMinDbu = -40.0;
    static constexpr double thresholdMaxDbu = 20.0;
    static constexpr double ratioMin = 2.0;
    static constexpr double ratioMax = 10.0;
    static constexpr double attackMinMs = 0.5;
    static constexpr double attackMaxMs = 300.0;
    static constexpr double releaseMinSeconds = 0.05;
    static constexpr double releaseMaxSeconds = 10.0;
    static constexpr double gainMaxDb = 30.0;

    /** FIXED timing (and the fast branch of FIX./MAN.): attack 1 ms, release 50 ms. */
    static constexpr double fixedAttackMs = 1.0;
    static constexpr double fixedReleaseMs = 50.0;
};

/** Logarithmic knob law: position 0...1 (clamped) to a value in [min, max], equal ratios per
    equal travel. Used for the ratio, attack and release markings. */
inline double logKnobValue(double minValue, double maxValue, double position) noexcept
{
    const double t = std::clamp(position, 0.0, 1.0);
    return minValue * std::pow(maxValue / minValue, t);
}

/** Inverse of logKnobValue(): the knob position 0...1 of a value (clamped to [min, max]). */
inline double logKnobPosition(double minValue, double maxValue, double value) noexcept
{
    const double v = std::clamp(value, minValue, maxValue);
    return std::log(v / minValue) / std::log(maxValue / minValue);
}
} // namespace eburklangopto::dsp
