// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// A minimal CLAP host for the built plugin: changes Oversampling between two blocks of one
// continuous stream. What a processor-only test cannot see is what the host is told, and when.
//
// Expected values: an impulse goes in once, so it must come out once, at the latency the host was
// told (the dry path is a whole-sample delay). CLAP allows a latency to change only while the
// plugin is being activated (clap/ext/latency.h), so until the host restarts the plugin, delay and
// reported latency stay as they were.
//
//   OversamplingSwitchTest <plugin binary> <plugin bundle>       (macOS: it runs the main run loop)

#include <clap/clap.h>

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr std::uint32_t blockSize = 512;
constexpr double off = 0.0, fourTimes = 2.0; // the Oversampling choices
constexpr int offLatency = 0, fourTimesLatency = 61;

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok)
        ++failures;
    std::printf("  %s %s\n", ok ? "ok    " : "FAILED", what.c_str());
}

/** The host side; one plugin at a time. */
struct Host
{
    int restartRequests = 0, latencyChanges = 0;
    bool callbackRequested = false;
} hostState;

const clap_host_latency_t hostLatency{[](const clap_host_t*) { ++hostState.latencyChanges; }};

const clap_host_t host{
    CLAP_VERSION_INIT, nullptr, "Eburklang Opto test", "", "", "1",
    [](const clap_host_t*, const char* id) -> const void*
    { return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &hostLatency : nullptr; },
    [](const clap_host_t*) { ++hostState.restartRequests; },
    [](const clap_host_t*) {},
    [](const clap_host_t*) { hostState.callbackRequested = true; }};

enum class Transport
{
    None, ///< a free-running host: clap_process.transport is null
    Playing,
    Stopped
};

class Plugin
{
public:
    explicit Plugin(const clap_plugin_factory_t* factory)
        : plugin(factory->create_plugin(factory, &host,
                                        factory->get_plugin_descriptor(factory, 0)->id))
    {
        if (plugin == nullptr || !plugin->init(plugin))
            throw std::runtime_error("the plugin doesn't start");

        params = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        latencyExtension = extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
        inputs = extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS)->count(plugin, true);
        hostState = {};
    }

    ~Plugin()
    {
        deactivate();
        plugin->destroy(plugin);
    }

    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    void activate()
    {
        plugin->activate(plugin, 48000.0, 1, blockSize);
        plugin->start_processing(plugin);
    }

    void deactivate()
    {
        plugin->stop_processing(plugin);
        plugin->deactivate(plugin);
    }

    void set(const char* name, double value)
    {
        for (std::uint32_t i = 0; i < params->count(plugin); ++i)
        {
            clap_param_info_t info{};
            params->get_info(plugin, i, &info);

            if (std::strcmp(info.name, name) != 0)
                continue;

            clap_event_param_value_t event{};
            event.header = {sizeof(event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            event.param_id = info.id;
            event.cookie = info.cookie;
            event.note_id = -1;
            event.port_index = event.channel = event.key = -1;
            event.value = value;
            const clap_input_events_t in{
                &event, [](const clap_input_events_t*) -> std::uint32_t { return 1; },
                [](const clap_input_events_t* list, std::uint32_t)
                { return &static_cast<const clap_event_param_value_t*>(list->ctx)->header; }};
            params->flush(plugin, &in, &ignoreEvents);
            return;
        }

        throw std::runtime_error(std::string("no parameter ") + name);
    }

    /** One block of silence, or with an impulse at this sample. */
    void process(Transport transport, int impulse = -1)
    {
        std::vector<float> in(blockSize), silence(blockSize), left(blockSize), right(blockSize);

        if (impulse >= 0)
            in[static_cast<std::size_t>(impulse)] = 0.1f;

        float* mainIn[]{in.data(), in.data()};
        float* key[]{silence.data(), silence.data()};
        float* mainOut[]{left.data(), right.data()};
        const clap_audio_buffer_t ins[]{{mainIn, nullptr, 2, 0, 0}, {key, nullptr, 2, 0, 0}};
        clap_audio_buffer_t outs[]{{mainOut, nullptr, 2, 0, 0}};
        clap_event_transport_t position{};
        position.header = {sizeof(position), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        position.flags = transport == Transport::Playing ? CLAP_TRANSPORT_IS_PLAYING : 0u;
        const clap_input_events_t noEvents{
            nullptr, [](const clap_input_events_t*) -> std::uint32_t { return 0; },
            [](const clap_input_events_t*, std::uint32_t) -> const clap_event_header_t*
            { return nullptr; }};
        const clap_process_t block{time,    blockSize,
                                   transport == Transport::None ? nullptr : &position,
                                   ins,     outs,
                                   inputs,  1,
                                   &noEvents, &ignoreEvents};
        plugin->process(plugin, &block);
        time += blockSize;
        output.insert(output.end(), left.begin(), left.end());
    }

    /** Lets the plugin's timers and main-thread callbacks run. */
    void runMainThread()
    {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.15, false);

        if (std::exchange(hostState.callbackRequested, false))
            plugin->on_main_thread(plugin);
    }

    int latency() const { return static_cast<int>(latencyExtension->get(plugin)); }

    /** Where the output so far has impulses (above a third of the one that went in), then forgets it. */
    std::vector<int> takeImpulses()
    {
        std::vector<int> found;

        for (std::size_t i = 0; i < output.size(); ++i)
            if (std::abs(output[i]) > 0.033f)
                found.push_back(static_cast<int>(i));

        output.clear();
        return found;
    }

private:
    template <typename Extension>
    const Extension* extension(const char* id) const
    {
        const auto* found = static_cast<const Extension*>(plugin->get_extension(plugin, id));
        return found != nullptr ? found
                                : throw std::runtime_error(std::string("no extension ") + id);
    }

    static constexpr clap_output_events_t ignoreEvents{
        nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};

    const clap_plugin_t* plugin;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_latency_t* latencyExtension = nullptr;
    std::uint32_t inputs = 1;
    std::int64_t time = 0;
    std::vector<float> output;
};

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
    if (argc != 3)
    {
        std::puts("usage: OversamplingSwitchTest <plugin binary> <plugin bundle>");
        return 2;
    }

    void* library = dlopen(argv[1], RTLD_NOW);
    const auto* entry =
        library ? static_cast<const clap_plugin_entry_t*>(dlsym(library, "clap_entry")) : nullptr;

    if (entry == nullptr || !entry->init(argv[2]))
    {
        std::puts("can't load the plugin");
        return 2;
    }

    const auto* factory =
        static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));

    for (const Transport transport : {Transport::None, Transport::Playing})
        for (const double mix : {0.0, 1.0})
        {
            checkSwitch(factory, transport, fourTimes, off, mix);
            checkSwitch(factory, transport, off, fourTimes, mix);
        }

    entry->deinit();
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
