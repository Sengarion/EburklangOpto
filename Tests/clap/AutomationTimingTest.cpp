// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// The built plugin in a small CLAP host (ClapHost.h): a parameter event in the middle of a block.
//
// Expected values: clap/events.h puts an event at a sample of the block, so nothing before it may
// change. And a host may cut its blocks where it likes, so an event in the middle of a block must give
// the same as a block that begins there with the event at its first sample.
//
//   AutomationTimingTest <plugin binary> <plugin bundle>

#include "ClapHost.h"

#include <algorithm>

using namespace claphost;

namespace
{
struct Move
{
    int at; ///< samples from the start of the render
    const char* name;
    double value;
};

constexpr int warmUp = 11 * static_cast<int>(blockSize), length = warmUp + 6 * static_cast<int>(blockSize);

/** Blocks of `block` samples, each cut again at every move if `cut`. */
std::vector<float> render(const clap_plugin_factory_t* factory, const std::vector<Move>& moves, int block, bool cut)
{
    Plugin plugin(factory);
    plugin.set("Tolerance", 0.0);
    plugin.activate();

    for (int start = 0; start < length;)
    {
        int end = std::min(length, start - start % block + block);

        if (cut)
            for (const auto& m : moves)
                if (m.at > start)
                    end = std::min(end, m.at);

        std::vector<float> in;
        for (int n = start; n < end; ++n)
            in.push_back(static_cast<float>(0.05 * std::cos(0.17 * n)));

        std::vector<clap_event_param_value_t> events;
        for (const auto& m : moves)
            if (m.at >= start && m.at < end)
                events.push_back(plugin.event(m.name, m.value, static_cast<std::uint32_t>(m.at - start)));

        plugin.process(Transport::Playing, in, events);
        start = end;
    }

    return plugin.getOutput();
}

/** The first sample that differs by more than this, or -1. */
int firstDifference(const std::vector<float>& a, const std::vector<float>& b, float threshold)
{
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::abs(a[i] - b[i]) > threshold)
            return static_cast<int>(i);
    return -1;
}

void checkMoves(const clap_plugin_factory_t* factory, const std::string& what, const std::vector<Move>& moves,
                const std::vector<float>& still, int block)
{
    const auto moved = render(factory, moves, block, false);
    const int first = firstDifference(moved, still, 1.0e-7f);
    check(first >= moves.front().at,
          what + ": first change at " + std::to_string(first - warmUp) + ", event at " +
              std::to_string(moves.front().at - warmUp));
    const int wrong = firstDifference(moved, render(factory, moves, block, true), 1.0e-6f);
    check(wrong < 0, what + ": as if the block began at each event" +
                         (wrong < 0 ? "" : ", differs from " + std::to_string(wrong - warmUp)));
}
} // namespace

int main(int argc, char** argv)
{
    return runChecks(argc, argv, [](const clap_plugin_factory_t* factory)
    {
        const auto still = render(factory, {}, blockSize, false);

        for (const int offset : {0, 1, 5, 15, 16, 17, 31, 32, 81, 129, 255, 256, 257, 385, 511})
        {
            const std::vector<Move> moves{{warmUp + offset, "Output Trim", 12.0}};
            checkMoves(factory, "Output Trim at " + std::to_string(offset), moves, still, blockSize);

            // The ramp begins there, not later: a few samples on, it is above 0.0001.
            const int heard = firstDifference(render(factory, moves, blockSize, false), still, 1.0e-4f) - warmUp;
            check(heard >= offset && heard < offset + 16, "  heard from " + std::to_string(heard));
        }

        // Two values for one parameter at the same sample: the host's order counts, so the last one holds.
        for (const int offset : {0, 17, 511})
        {
            const Move first{warmUp + offset, "Output Trim", 12.0}, last{warmUp + offset, "Output Trim", -6.0};
            const auto both = render(factory, {first, last}, blockSize, false);
            const std::string what = "Two events at " + std::to_string(offset);
            check(firstDifference(both, render(factory, {last}, blockSize, false), 0.0f) < 0, what + ": the same as the last alone");
            check(firstDifference(both, render(factory, {first}, blockSize, false), 1.0e-4f) >= 0, what + ": not the first alone");
        }

        checkMoves(factory, "Threshold at 81", {{warmUp + 81, "Threshold", -40.0}}, still, blockSize);

        // In the very first block there is nothing to glide from: an event at its first sample gives what the
        // plugin gives that was activated with the value. One further on starts its glide there.
        const auto fresh = [&](const std::vector<Move>& moves, double trim)
        {
            Plugin plugin(factory);
            plugin.set("Tolerance", 0.0);
            plugin.set("Output Trim", trim);
            plugin.activate();
            std::vector<float> in;
            for (int n = 0; n < static_cast<int>(blockSize); ++n)
                in.push_back(static_cast<float>(0.05 * std::cos(0.17 * n)));
            std::vector<clap_event_param_value_t> events;
            for (const auto& m : moves)
                events.push_back(plugin.event(m.name, m.value, static_cast<std::uint32_t>(m.at)));
            plugin.process(Transport::Playing, in, events);
            return plugin.getOutput();
        };
        check(firstDifference(fresh({{0, "Output Trim", 12.0}}, 0.0), fresh({}, 12.0), 0.0f) < 0,
              "First block, event at 0: as if activated with it");
        for (const int offset : {1, 81, 257})
        {
            const int first = firstDifference(fresh({{offset, "Output Trim", 12.0}}, 0.0), fresh({}, 0.0), 1.0e-7f);
            check(first >= offset, "First block, event at " + std::to_string(offset) + ": first change at " + std::to_string(first));
            checkMoves(factory, "First block, event at " + std::to_string(offset), {{offset, "Output Trim", 12.0}}, still, blockSize);
        }

        // Several events in one block, some at the same sample, some next to each other.
        const std::vector<Move> many{{warmUp + 17, "Output Trim", 6.0},  {warmUp + 18, "Output Trim", 7.0},
                                     {warmUp + 81, "Threshold", -30.0},  {warmUp + 81, "Mix", 0.5},
                                     {warmUp + 129, "Output Trim", 0.0}, {warmUp + 385, "Threshold", -10.0},
                                     {warmUp + 511, "Mix", 1.0},         {warmUp + 515, "Output Trim", 3.0}};
        const auto expected = render(factory, many, blockSize, true);

        for (const int block : {32, 100, 441, 512})
        {
            checkMoves(factory, "Eight events, blocks of " + std::to_string(block), many, still, block);
            const int wrong = firstDifference(render(factory, many, block, false), expected, 1.0e-6f);
            check(wrong < 0, "  the same as in blocks of 512" + (wrong < 0 ? "" : ", but for " + std::to_string(wrong - warmUp)));
        }
    });
}
