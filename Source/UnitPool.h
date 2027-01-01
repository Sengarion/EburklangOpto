// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include "dsp/UnitVariations.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>

/** Deals the 25 units (dsp/UnitVariations.h) to the plugin instances in this process. A new instance
    draws two at random from those the fewest open instances hold, so instances only start sharing
    units once all are taken (from the 13th). Not for the audio thread: it locks. */
class UnitPool
{
public:
    using UnitPair = eburklangopto::dsp::UnitPair;

    /** For tests: a pool of its own with a repeatable order. The plugin uses get(). */
    explicit UnitPool(juce::int64 seed) : random(seed) {}

    static UnitPool& get()
    {
        static UnitPool pool;
        return pool;
    }

    /** Two different units at random, now held by the caller. */
    UnitPair draw()
    {
        const juce::ScopedLock guard(lock);
        return drawPair({none, none});
    }

    /** Takes the caller's pair back and deals it two others. Neither former unit comes up again, however
        few instances hold it: with 12 or more open, the new pair may share a unit with another
        instance instead. */
    UnitPair redraw(UnitPair old)
    {
        const juce::ScopedLock guard(lock);
        const auto pair = drawPair(old);
        giveBack(old);
        return pair;
    }

    /** Takes a given pair (a loaded session's), whoever else holds it: recall comes first. */
    void hold(UnitPair pair)
    {
        if (!pair.isValid())
            return;

        const juce::ScopedLock guard(lock);
        ++holders[static_cast<std::size_t>(pair.first)];
        ++holders[static_cast<std::size_t>(pair.second)];
    }

    void release(UnitPair pair)
    {
        const juce::ScopedLock guard(lock);
        giveBack(pair);
    }

    /** How many open instances' channels have this unit. */
    int holdersOf(int unit) const
    {
        const juce::ScopedLock guard(lock);
        return holders[static_cast<std::size_t>(unit)];
    }

private:
    static constexpr int none = -1;

    UnitPool() { random.setSeedRandomly(); }

    // These three expect the lock to be held.
    UnitPair drawPair(UnitPair excluded)
    {
        UnitPair pair;
        pair.first = drawOne({excluded.first, excluded.second, none});
        pair.second = drawOne({excluded.first, excluded.second, pair.first});
        return pair;
    }

    void giveBack(UnitPair pair)
    {
        if (!pair.isValid())
            return;

        for (const int unit : {pair.first, pair.second})
            if (auto& held = holders[static_cast<std::size_t>(unit)]; held > 0)
                --held;
    }

    /** One of the units with the fewest holders, apart from the excluded ones. */
    int drawOne(const std::array<int, 3>& excluded)
    {
        std::array<int, eburklangopto::dsp::UnitVariations::count> candidates{};
        int found = 0, fewest = 0;

        for (int unit = 0; unit < static_cast<int>(holders.size()); ++unit)
        {
            const int held = holders[static_cast<std::size_t>(unit)];

            if (std::find(excluded.begin(), excluded.end(), unit) != excluded.end() ||
                (found > 0 && held > fewest))
                continue;

            if (found == 0 || held < fewest)
            {
                fewest = held;
                found = 0;
            }

            candidates[static_cast<std::size_t>(found++)] = unit;
        }

        const int unit = candidates[static_cast<std::size_t>(random.nextInt(found))];
        ++holders[static_cast<std::size_t>(unit)];
        return unit;
    }

    juce::CriticalSection lock;
    juce::Random random;
    std::array<int, eburklangopto::dsp::UnitVariations::count> holders{};
};
