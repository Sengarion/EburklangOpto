// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// The built plugin in a small CLAP host (ClapHost.h): changes Oversampling between two blocks of one
// continuous stream. What a processor-only test cannot see is what the host is told, and when.
//
// Expected values: an impulse goes in once, so it must come out once, at the latency the host was
// told (the dry path is a whole-sample delay). CLAP allows a latency to change only while the
// plugin is being activated (clap/ext/latency.h), so until the host restarts the plugin, delay and
// reported latency stay as they were.
//
//   OversamplingSwitchTest <plugin binary> <plugin bundle>       (macOS: it runs the main run loop)

#include "ClapHost.h"

using namespace claphost;

namespace
{
constexpr double off = 0.0, fourTimes = 2.0; // the Oversampling choices
constexpr int offLatency = 0, fourTimesLatency = 61;

std::string list(const std::vector<int>& positions)
{
    std::string text = "impulses out at:";
    for (const int p : positions)
        text += " " + std::to_string(p);
    return positions.empty() ? text + " none" : text;
}

/** An impulse on the last sample of block A, the change, then block B before the main thread runs. */
void checkSwitch(const clap_plugin_factory_t* factory, Transport transport, double from, double to,
                 double mix)
{
    const int before = from > 0.0 ? fourTimesLatency : offLatency;
    const int after = to > 0.0 ? fourTimesLatency : offLatency;
    std::printf("%s, %s, Mix %.0f %%\n",
                transport == Transport::None ? "No transport" : "Playing",
                from > to ? "4x to Off" : "Off to 4x", 100.0 * mix);

    Plugin plugin(factory);
    plugin.set("Mix", mix);
    plugin.set("Oversampling", from);
    plugin.runMainThread();
    plugin.activate();
    for (int n = 0; n < 4; ++n)
        plugin.process(transport);
    plugin.takeImpulses();
    check(plugin.latency() == before, "starts at the old latency");

    plugin.process(transport, blockSize - 1);
    plugin.set("Oversampling", to);
    for (int n = 0; n < 3; ++n)
        plugin.process(transport);
    auto out = plugin.takeImpulses();
    check(out == std::vector<int>{static_cast<int>(blockSize) - 1 + before},
          "the impulse comes out once, " + list(out));

    // The host hears about it, but takes its time: nothing moves until it restarts the plugin.
    for (int n = 0; n < 4; ++n)
    {
        plugin.runMainThread();
        plugin.process(transport, 100);
        plugin.process(transport);
        out = plugin.takeImpulses();
        check(out == std::vector<int>{100 + before} && plugin.latency() == before,
              "same delay and latency while the host hasn't restarted it, " + list(out));
    }

    const int expected = transport == Transport::None ? 1 : 0;
    check(hostState.restartRequests == expected,
          "restart requests: " + std::to_string(hostState.restartRequests) + ", expected " +
              std::to_string(expected));

    plugin.deactivate();
    hostState.latencyChanges = 0;
    plugin.activate();
    plugin.process(transport, 100);
    plugin.process(transport);
    out = plugin.takeImpulses();
    check(out == std::vector<int>{100 + after} && plugin.latency() == after,
          "new delay and latency after the restart, " + list(out));
    check(hostState.latencyChanges == 1, "the host is told once, during the restart");
}
} // namespace

int main(int argc, char** argv)
{
    return runChecks(argc, argv, [](const clap_plugin_factory_t* factory)
    {
        for (const Transport transport : {Transport::None, Transport::Playing})
            for (const double mix : {0.0, 1.0})
            {
                checkSwitch(factory, transport, fourTimes, off, mix);
                checkSwitch(factory, transport, off, fourTimes, mix);
            }
    });
}
