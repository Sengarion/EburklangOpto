// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// The built plugin in a small CLAP host (ClapHost.h): Oversampling is changed in an open project, which
// is then exported.
//
// Expected values: given a moment, the export is the same as that of a project saved with the choice.
// Exported in the same instant, as only a script can, the host has no chance to hear of a new latency,
// so the file keeps to the former factor and its latency, from start to end.
//
//   ExportAfterChangeTest <plugin binary> <plugin bundle> off|8x       (macOS: it runs the main run loop)

#include "ClapHost.h"

#include <array>

using namespace claphost;

namespace
{
constexpr double off = 0.0, eightTimes = 3.0; // the Oversampling choices

int restarts = 0; ///< by messageLoop()

const char* name(double choice)
{
    return std::array{"Off", "2x", "4x", "8x"}[static_cast<std::size_t>(choice)];
}

int latencyOf(double choice)
{
    return std::array{0, 49, 61, 65}[static_cast<std::size_t>(choice)]; // docs/HOW_IT_WORKS.md
}

/** The host's message loop for 0.15 s. Like REAPER it restarts the plugin when asked, even in an export. */
void messageLoop(Plugin& plugin)
{
    plugin.runMainThread();

    if (std::exchange(hostState.restartRequests, 0) > 0)
    {
        ++restarts;
        plugin.deactivate();
        plugin.activate();
    }
}

/** The first two seconds of an offline export: a loud tone after a moment of silence. The message loop
    goes on meanwhile, so that a plugin that changes or reports something has the chance to. */
std::vector<float> exportTone(Plugin& plugin)
{
    plugin.setOffline(true);
    plugin.takeImpulses();

    for (int start = 0; start < 96000; start += static_cast<int>(blockSize))
    {
        if (start % (48 * static_cast<int>(blockSize)) == 24 * static_cast<int>(blockSize))
            messageLoop(plugin);

        std::vector<float> in(blockSize);
        for (int n = 0; n < static_cast<int>(blockSize); ++n)
            if (start + n >= 4800)
                in[static_cast<std::size_t>(n)] = static_cast<float>(0.5 * std::cos(0.17 * (start + n)));
        plugin.process(Transport::Playing, in, {});
    }

    return plugin.getOutput();
}

/** What the live host does between two turns of its message loop: a few blocks, if it sends any. */
void live(Plugin& plugin, Transport transport, bool sendsBlocks)
{
    for (int n = 0; sendsBlocks && n < 14; ++n) // 0.15 s of sound in 0.15 s
        plugin.process(transport);

    messageLoop(plugin);
}

double largestDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    double largest = a.size() == b.size() ? 0.0 : 1.0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        largest = std::max(largest, static_cast<double>(std::abs(a[i] - b[i])));
    return largest;
}

std::vector<float> reference(const clap_plugin_factory_t* factory, double choice)
{
    Plugin plugin(factory);
    plugin.set("Tolerance", 0.0);
    plugin.set("Oversampling", choice);
    plugin.activate();
    return exportTone(plugin);
}

struct Before
{
    const char* what;
    Transport transport;
    bool sendsBlocks; ///< false: an idle host, which doesn't call process
    bool stopsFirst;  ///< the transport plays during the change and stops after it
    bool idlesThen;   ///< after the change it calls process no more
};

enum class Export
{
    AtOnce, ///< not a block and no message between the change and the export
    Midway, ///< one block, so the change has begun, and the host has heard nothing of it
    Settled ///< the change is finished: the host has been told the new latency
};

/** measure: the delay of the first offline block; otherwise the whole file. */
void checkExport(const clap_plugin_factory_t* factory, const Before& before, double choice, Export when, bool measure,
                 const std::vector<float>& expected)
{
    Plugin plugin(factory);
    plugin.set("Tolerance", 0.0);
    if (measure)
        plugin.set("Mix", 0.0); // the dry path, a whole-sample delay
    plugin.activate();
    for (int n = 0; n < 2; ++n)
        live(plugin, before.transport, before.sendsBlocks);

    plugin.set("Oversampling", choice);
    if (before.stopsFirst || before.idlesThen)
        live(plugin, before.transport, before.sendsBlocks);
    const auto after = before.stopsFirst ? Transport::Stopped : before.transport;

    // Until it is finished, as the panel tells a user, not for a fixed time: a busy computer's timers are late.
    for (int n = 0; when == Export::Settled && n < 100 && plugin.latency() != latencyOf(choice); ++n)
        live(plugin, after, before.sendsBlocks && !before.idlesThen);

    if (when == Export::Midway)
        plugin.process(after);

    const double used = when == Export::Settled ? choice : 2.0;
    const int told = plugin.latency();
    const std::string what = std::string(before.what) + ", " +
                             (when == Export::Settled ? "settled" : when == Export::Midway ? "midway" : "at once");

    if (!measure)
    {
        restarts = 0;
        const double difference = largestDifference(exportTone(plugin), expected);
        check(difference < 1.0e-6 && restarts == 0 && plugin.latency() == told,
              what + ": the whole file is that of a project saved with " + name(used) + ", largest difference " +
                  std::to_string(difference) + ", restarts " + std::to_string(restarts));
        return;
    }

    plugin.setOffline(true);
    plugin.takeImpulses();
    plugin.process(Transport::Playing, 100); // the first offline block
    plugin.process(Transport::Playing);
    const auto out = plugin.takeImpulses();
    check(out == std::vector<int>{100 + latencyOf(used)} && told == latencyOf(used) && plugin.latency() == told,
          what + ": asked for " + name(plugin.get("Oversampling")) + ", latency told " + std::to_string(told) +
              ", first offline block: " + list(out) + " for one at 100, expected as at " + name(used));
}
} // namespace

int main(int argc, char** argv)
{
    const std::string last = argc == 4 ? argv[3] : "";

    if (last != "off" && last != "8x")
    {
        std::puts("name the choice: off or 8x");
        return 2;
    }

    return runChecks(3, argv, [choice = last == "off" ? off : eightTimes](const clap_plugin_factory_t* factory)
    {
        const auto former = reference(factory, 2.0);

        const auto chosen = reference(factory, choice);
        check(largestDifference(former, chosen) > 1.0e-3, std::string("4x and ") + name(choice) + " differ");

        for (const Before& before :
             {Before{"Stopped, input live", Transport::Stopped, true, false, false},
              Before{"Changed while playing, then stopped", Transport::Playing, true, true, false},
              Before{"Changed while playing, then idle", Transport::Playing, true, false, true},
              Before{"No transport", Transport::None, true, false, false},
              Before{"Stopped, host idle", Transport::Stopped, false, false, false}})
            for (const bool measure : {true, false})
            {
                hostKnowsThreads = measure; // half of the checks with each kind of host
                checkExport(factory, before, choice, Export::Settled, measure, chosen);
                if (!before.stopsFirst && !before.idlesThen)
                    for (const Export soon : {Export::AtOnce, Export::Midway})
                        checkExport(factory, before, choice, soon, measure, former);
            }
    });
}
