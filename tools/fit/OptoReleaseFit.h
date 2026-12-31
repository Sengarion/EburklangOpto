// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// Fitting FIX./2A's photocell to the LA-2A recordings, for eburklangopto-fit; the scores and the frozen
// evaluation are in OptoReleaseScore.h, the method in docs/VALIDATION.md.
//
//   matched   the shipped cell with threshold, ratio and knee matched to the very recordings that are
//             scored: it isolates the release, and says nothing about predicting them
//   fit       the same, and fits the cell too; training recordings only
//   freeze    as matched on the training recordings, and writes every number to a manifest
//   frozen    scores with a manifest's numbers; nothing is searched
//
// Dial positions 3, 6 and 9 stay out of a fit unless it is told to use all; there only the threshold is
// matched.

#include "OptoReleaseScore.h"

/** Lets the tests see that the frozen evaluation doesn't reach this file. */
#define EBURKLANGOPTO_OPTO_SEARCH 1

#include <functional>

namespace optofit
{
/** Moves one value at a time, by a factor (thresholds: by dB), with a step of its own that grows on
    success and shrinks on failure. */
inline void search(Values& values, const std::vector<std::size_t>& free, int rounds,
                   const std::function<double(const Values&)>& loss)
{
    std::array<double, Values::count> step{};
    for (std::size_t i = 0; i < step.size(); ++i)
        step[i] = i < Values::thresholds ? 0.1 : 0.5;

    double best = loss(values);

    for (int round = 0; round < rounds; ++round)
    {
        for (const auto i : free)
        {
            bool better = false;

            for (const double direction : {1.0, -1.0})
            {
                auto tried = values;
                if (i < Values::thresholds)
                    tried.v[i] *= std::exp(direction * step[i]);
                else
                    tried.v[i] += direction * step[i];

                if (tried.v[Values::slopes] > 0.985 || tried.v[Values::slopes + 1] > 0.985)
                    continue;

                if (const double e = loss(tried); e < best)
                {
                    best = e;
                    values = tried;
                    better = true;
                    break;
                }
            }

            step[i] *= better ? 1.5 : 0.45;
        }
    }
}

/** The values that matching leaves, after printing their scores. */
inline Values match(const std::vector<Recording>& all, bool fitCell, bool everyPosition, int rounds, int threads)
{
    std::vector<std::size_t> used, heldOut;
    for (std::size_t i = 0; i < all.size(); ++i)
        (all[i].position % 3 == 0 ? heldOut : used).push_back(i);

    Values values;
    const auto statics = [](bool out)
    {
        std::vector<std::size_t> f;
        for (std::size_t p = 3; p <= 10; ++p)
            if ((p % 3 == 0) == out)
                f.push_back(Values::thresholds + p - 3);
        return f;
    };
    const auto lossOver = [&](const std::vector<std::size_t>& which)
    { return [&, which](const Values& v) { return total(evaluateAll(all, v, which, threads)).loss(); }; };

    auto free = statics(false);
    for (std::size_t i = Values::slopes; i < Values::thresholds; ++i)
        free.push_back(i);

    if (everyPosition)
    {
        used.insert(used.end(), heldOut.begin(), heldOut.end());
        const auto more = statics(true);
        free.insert(free.end(), more.begin(), more.end());
    }

    if (fitCell)
        for (std::size_t i = 0; i < Values::cell; ++i)
            free.push_back(i);

    search(values, free, rounds, lossOver(used));
    print(everyPosition ? "all positions" : "positions 4, 5, 7, 8, 10", total(evaluateAll(all, values, used, threads)));

    if (!everyPosition)
    {
        search(values, statics(true), 8, lossOver(heldOut));
        print("held out: 3, 6, 9", total(evaluateAll(all, values, heldOut, threads)));
    }

    return values;
}

/** GR left after the training recordings' clean drops, recorded and modelled. */
inline void printRecovery(const std::vector<Recording>& all, const Values& values, int threads)
{
    std::vector<std::size_t> each(all.size());
    for (std::size_t i = 0; i < each.size(); ++i)
        each[i] = i;
    const auto scores = evaluateAll(all, values, each, threads);

    std::puts("position mode   before | left after 0.1, 0.45, 1.2, 2.4 s: recorded | model");
    for (int position = 3; position <= 10; ++position)
        for (std::size_t i = 0; i < all.size(); ++i)
            if (all[i].position == position)
                for (std::size_t d = 0; d < scores[i].left.size(); ++d)
                {
                    std::printf("%5d %8s  %5.1f |", position, all[i].mode == 0 ? "Compress" : "Limit", all[i].before[d]);
                    for (const double v : all[i].left[d])
                        std::printf(" %5.2f", v);
                    std::printf(" |");
                    for (const double v : scores[i].left[d])
                        std::printf(" %5.2f", v);
                    std::puts("");
                }
}
} // namespace optofit
