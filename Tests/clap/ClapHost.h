// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// A minimal CLAP host for the built plugin, shared by the tests in this folder (macOS: it runs the
// main run loop).

#include <clap/clap.h>

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace claphost
{
constexpr std::uint32_t blockSize = 512;

inline int failures = 0;

inline void check(bool ok, const std::string& what)
{
    if (!ok)
        ++failures;
    std::printf("  %s %s\n", ok ? "ok    " : "FAILED", what.c_str());
}

inline std::string list(const std::vector<int>& positions)
{
    std::string text = "impulses out at:";
    for (const int p : positions)
        text += " " + std::to_string(p);
    return positions.empty() ? text + " none" : text;
}

/** The host side; one plugin at a time. */
struct HostState
{
    int restartRequests = 0, latencyChanges = 0;
    bool callbackRequested = false;
};
inline HostState hostState;

/** Most hosts can say which thread they are on; a plugin then tells them things at once. Otherwise it
    asks for a callback on the main thread first. Set it before the plugin is made. */
inline bool hostKnowsThreads = false;
inline bool processing = false;
inline const clap_host_thread_check_t hostThreads{[](const clap_host_t*) { return !processing; },
                                                  [](const clap_host_t*) { return processing; }};

inline const clap_host_latency_t hostLatency{[](const clap_host_t*) { ++hostState.latencyChanges; }};

inline const clap_host_t host{
    CLAP_VERSION_INIT, nullptr, "Eburklang Opto test", "", "", "1",
    [](const clap_host_t*, const char* id) -> const void*
    {
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
            return &hostLatency;
        return hostKnowsThreads && std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0 ? &hostThreads : nullptr;
    },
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
        state = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
        render = extension<clap_plugin_render_t>(CLAP_EXT_RENDER);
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
        const bool activated = plugin->activate(plugin, 48000.0, 1, blockSize);
        processing = true;
        const bool started = plugin->start_processing(plugin);
        processing = false;
        if (!activated || !started)
            check(false, "the plugin can't be activated");
        active = true;
    }

    void deactivate()
    {
        if (!std::exchange(active, false))
            return;

        processing = true;
        plugin->stop_processing(plugin);
        processing = false;
        plugin->deactivate(plugin);
    }

    /** A parameter's new value at this sample of a block. */
    clap_event_param_value_t event(const char* name, double value, std::uint32_t at = 0) const
    {
        for (std::uint32_t i = 0; i < params->count(plugin); ++i)
        {
            clap_param_info_t info{};
            params->get_info(plugin, i, &info);

            if (std::strcmp(info.name, name) != 0)
                continue;

            clap_event_param_value_t e{};
            e.header = {sizeof(e), at, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            e.param_id = info.id;
            e.cookie = info.cookie;
            e.note_id = -1;
            e.port_index = e.channel = e.key = -1;
            e.value = value;
            return e;
        }

        throw std::runtime_error(std::string("no parameter ") + name);
    }

    double get(const char* name) const
    {
        double value = 0.0;
        if (!params->get_value(plugin, event(name, 0.0).param_id, &value))
            throw std::runtime_error(std::string("no value of ") + name);
        return value;
    }

    void set(const char* name, double value)
    {
        const std::vector<clap_event_param_value_t> one{event(name, value)};
        const auto in = list(one);
        params->flush(plugin, &in, &ignoreEvents);
    }

    void setOffline(bool offline) { render->set(plugin, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME); }

    std::vector<char> save() const
    {
        std::vector<char> data;
        const clap_ostream_t stream{&data, [](const clap_ostream_t* s, const void* from, std::uint64_t size)
                                    {
                                        const auto* bytes = static_cast<const char*>(from);
                                        auto& to = *static_cast<std::vector<char>*>(s->ctx);
                                        to.insert(to.end(), bytes, bytes + size);
                                        return static_cast<std::int64_t>(size);
                                    }};
        if (!state->save(plugin, &stream))
            throw std::runtime_error("the plugin doesn't save its state");
        return data;
    }

    bool load(const std::vector<char>& data)
    {
        std::pair<const std::vector<char>*, std::size_t> source{&data, 0};
        const clap_istream_t stream{&source, [](const clap_istream_t* s, void* to, std::uint64_t size)
                                    {
                                        auto& [bytes, at] = *static_cast<decltype(source)*>(s->ctx);
                                        const auto count = std::min(static_cast<std::size_t>(size), bytes->size() - at);
                                        std::memcpy(to, bytes->data() + at, count);
                                        at += count;
                                        return static_cast<std::int64_t>(count);
                                    }};
        return state->load(plugin, &stream);
    }

    /** One block of silence, or with an impulse at this sample. */
    void process(Transport transport, int impulse = -1)
    {
        std::vector<float> in(blockSize);

        if (impulse >= 0)
            in[static_cast<std::size_t>(impulse)] = 0.1f;

        process(transport, in, {});
    }

    /** One block of this signal in both channels, with these events in order of time. */
    void process(Transport transport, std::vector<float> in, const std::vector<clap_event_param_value_t>& events)
    {
        const auto frames = in.size();
        std::vector<float> silence(frames), left(frames), right(frames);
        float* mainIn[]{in.data(), in.data()};
        float* key[]{silence.data(), silence.data()};
        float* mainOut[]{left.data(), right.data()};
        const clap_audio_buffer_t ins[]{{mainIn, nullptr, 2, 0, 0}, {key, nullptr, 2, 0, 0}};
        clap_audio_buffer_t outs[]{{mainOut, nullptr, 2, 0, 0}};
        clap_event_transport_t position{};
        position.header = {sizeof(position), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
        position.flags = transport == Transport::Playing ? CLAP_TRANSPORT_IS_PLAYING : 0u;
        const auto inEvents = list(events);
        const clap_process_t block{time,    static_cast<std::uint32_t>(frames),
                                   transport == Transport::None ? nullptr : &position,
                                   ins,     outs,
                                   inputs,  1,
                                   &inEvents, &ignoreEvents};
        processing = true;
        const auto status = plugin->process(plugin, &block);
        processing = false;

        // Checked on every block, but said only if it goes wrong.
        if (status == CLAP_PROCESS_ERROR)
            check(false, "process() reports an error at sample " + std::to_string(time));

        for (const auto* channel : {&left, &right})
            if (!std::all_of(channel->begin(), channel->end(), [](float x) { return std::isfinite(x); }))
                check(false, "the output isn't finite in the block at sample " + std::to_string(time));

        time += static_cast<std::int64_t>(frames);
        output.insert(output.end(), left.begin(), left.end());
    }

    /** Lets the plugin's timers and main-thread callbacks run. */
    void runMainThread()
    {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.15, false);
        answerCallback();
    }

    /** The callback the plugin asked for, if it did. */
    void answerCallback()
    {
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

    /** The left channel so far. */
    const std::vector<float>& getOutput() const { return output; }

private:
    static clap_input_events_t list(const std::vector<clap_event_param_value_t>& events)
    {
        return {const_cast<std::vector<clap_event_param_value_t>*>(&events),
                [](const clap_input_events_t* l)
                { return static_cast<std::uint32_t>(static_cast<const std::vector<clap_event_param_value_t>*>(l->ctx)->size()); },
                [](const clap_input_events_t* l, std::uint32_t i)
                { return &(*static_cast<const std::vector<clap_event_param_value_t>*>(l->ctx))[i].header; }};
    }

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
    const clap_plugin_state_t* state = nullptr;
    const clap_plugin_render_t* render = nullptr;
    std::uint32_t inputs = 1;
    std::int64_t time = 0;
    bool active = false;
    std::vector<float> output;
};

/** Loads the plugin named by the arguments, <binary> <bundle>, and runs the checks. The exit code. */
template <typename Checks>
int runChecks(int argc, char** argv, Checks&& checks)
{
    if (argc != 3)
    {
        std::printf("usage: %s <plugin binary> <plugin bundle>\n", argv[0]);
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

    checks(factory);
    entry->deinit();
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
} // namespace claphost
