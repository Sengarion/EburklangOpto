// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// The built plugin in a small CLAP host (ClapHost.h), as REAPER opens and renders a project: it
// activates the plugin, loads the project's state after that, and renders offline.
//
// Expected values: the latency must change before the first block, while the host can still act on it
// (by a restart, which is how CLAP changes a latency). A restart asked for during the render would
// come in the middle of the file. An impulse comes out once, at the latency the host was told.
//
//   OfflineRenderTest <plugin binary> <plugin bundle>       (macOS: it runs the main run loop)

#include "ClapHost.h"

using namespace claphost;

namespace
{
constexpr double off = 0.0, eightTimes = 3.0; // the Oversampling choices
constexpr int offLatency = 0, fourTimesLatency = 61, eightTimesLatency = 65;

/** stoppedBlock: one block comes before the host says that it renders, with the transport stopped. */
void checkRender(const clap_plugin_factory_t* factory, double project, bool stoppedBlock, bool restarts)
{
    const int expected = project > 0.0 ? eightTimesLatency : offLatency;
    std::printf("Project with %s; the host %s threads, %s, %s\n", project > 0.0 ? "8x" : "Off",
                hostKnowsThreads ? "knows its" : "doesn't know its",
                stoppedBlock ? "sends a stopped block first" : "renders at once",
                restarts ? "restarts the plugin when asked" : "never restarts it");
    std::vector<char> saved;
    {
        Plugin source(factory);
        source.set("Mix", 0.0);
        source.set("Oversampling", project);
        saved = source.save();
    }

    Plugin plugin(factory);
    plugin.set("Mix", 0.0); // the dry path, a whole-sample delay; set here too, as Mix glides to a new value
    plugin.activate();
    check(plugin.latency() == fourTimesLatency, "a new plugin starts at 4x");
    check(plugin.load(saved), "the state is loaded");
    plugin.answerCallback();
    check(hostState.restartRequests == 1 && plugin.latency() == expected,
          "the host is told before the first block: latency " + std::to_string(plugin.latency()) +
              ", restart requests " + std::to_string(hostState.restartRequests));

    if (restarts && hostState.restartRequests > 0)
    {
        plugin.deactivate();
        plugin.activate();
    }

    const int told = plugin.latency();
    hostState.restartRequests = 0;

    if (stoppedBlock)
        plugin.process(Transport::Stopped);

    plugin.setOffline(true);
    plugin.takeImpulses();

    for (int n = 0; n < 3; ++n)
    {
        plugin.process(Transport::Playing, 100);
        plugin.runMainThread();
        plugin.process(Transport::Playing);
        const auto out = plugin.takeImpulses();
        check(out == std::vector<int>{100 + told} && plugin.latency() == told && hostState.restartRequests == 0,
              "the render keeps its latency, " + list(out) + ", restart requests " +
                  std::to_string(hostState.restartRequests));
    }
}
} // namespace

int main(int argc, char** argv)
{
    return runChecks(argc, argv, [](const clap_plugin_factory_t* factory)
    {
        for (const bool threads : {true, false})
        {
            hostKnowsThreads = threads;

            for (const double project : {off, eightTimes})
                for (const bool stoppedBlock : {false, true})
                    for (const bool restarts : {true, false})
                        checkRender(factory, project, stoppedBlock, restarts);
        }
    });
}
