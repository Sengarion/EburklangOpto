// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// A short delay for one channel whose length may move by fractions of a sample, so that two signals can be
// brought into step without a jump. Lagrange interpolation through the eight nearest samples (six or four
// within three samples of the newest one); exact at whole samples. At 48 kHz it stays within 0.2 dB up to
// 11 kHz, and next to the newest sample up to 5 kHz. No JUCE in Source/dsp/.

#include <algorithm>
#include <array>
#include <cstddef>

namespace eburklangopto::dsp
{
class SlidingDelay
{
public:
    static constexpr int longest = 100;

    void reset() noexcept { line.fill(0.0f); }

    /** delay: 0...longest samples. */
    float process(float in, double delay) noexcept
    {
        at = (at + 1) % line.size();
        line[at] = in;

        const double wanted = std::clamp(delay, 0.0, static_cast<double>(longest));
        const int whole = static_cast<int>(wanted);
        const double part = wanted - whole;

        if (!(part > 0.0))
            return ago(whole);

        // The points first...last around `whole`, 0 being `whole` itself.
        const int reach = std::clamp(whole + 1, 2, 4);
        const int first = std::max(1 - reach, -whole), last = first + 2 * reach - 1;
        double sum = 0.0;

        for (int j = first; j <= last; ++j)
        {
            double weight = 1.0;

            for (int k = first; k <= last; ++k)
                if (k != j)
                    weight *= (part - k) / (j - k);

            sum += weight * static_cast<double>(ago(whole + j));
        }

        return static_cast<float>(sum);
    }

private:
    float ago(int samples) const noexcept
    {
        return line[(at + line.size() - static_cast<std::size_t>(samples)) % line.size()];
    }

    std::array<float, 128> line{};
    std::size_t at = 0;
};
} // namespace eburklangopto::dsp
