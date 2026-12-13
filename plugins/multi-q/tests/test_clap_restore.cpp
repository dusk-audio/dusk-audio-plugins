// #467. Exercise the JUCE CLAP binary with saved Tube state, without an editor.
#include <clap/clap.h>
#include <dlfcn.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace
{
constexpr int frames = 512;
using Samples = std::array<float, frames>;
using State = std::vector<unsigned char>;

struct Host
{
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_latency_t* latency = nullptr;
    const clap_plugin_state_t* state = nullptr;
    int restarts = 0, changes = 0, notified = -1;
    bool callback = false;
    int64_t time = 0;

    static Host& self(const clap_host_t* h) { return *static_cast<Host*>(h->host_data); }

    clap_host_t api{CLAP_VERSION, this, "Multi-Q restore test", "Dusk Audio", "", "1",
        [](const clap_host_t*, const char* id) -> const void* {
            static const clap_host_latency_t ext{[](const clap_host_t* h) {
                auto& host = self(h);
                ++host.changes;
                host.notified = static_cast<int>(host.latency->get(host.plugin));
            }};
            return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &ext : nullptr;
        },
        [](const clap_host_t* h) { ++self(h).restarts; },
        [](const clap_host_t*) {},
        [](const clap_host_t* h) { self(h).callback = true; }};

    explicit Host(const clap_plugin_factory_t* factory)
    {
        plugin = factory->create_plugin(factory, &api, "com.dusk-audio.multi-q");
        if (!plugin || !plugin->init(plugin)) throw std::runtime_error("CLAP initialization failed");
        params = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
        latency = static_cast<const clap_plugin_latency_t*>(plugin->get_extension(plugin, CLAP_EXT_LATENCY));
        state = static_cast<const clap_plugin_state_t*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
        if (!params || !latency || !state) throw std::runtime_error("missing CLAP extensions");
    }

    ~Host() { plugin->destroy(plugin); }

    void service()
    {
        if (callback)
        {
            callback = false;
            plugin->on_main_thread(plugin);
        }
    }

    clap_output_events_t output{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};

    void set(const char* key, double value)
    {
        clap_event_param_value_t event{};
        event.header = {sizeof(event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        for (; *key; ++key)
            event.param_id = 31u * event.param_id + static_cast<unsigned char>(*key);
        event.note_id = event.port_index = event.channel = event.key = -1;
        event.value = value;
        clap_input_events_t events{&event, [](const clap_input_events_t*) { return 1u; },
            [](const clap_input_events_t* list, uint32_t) -> const clap_event_header_t* {
                return &static_cast<const clap_event_param_value_t*>(list->ctx)->header;
            }};
        params->flush(plugin, &events, &output);
        service();
    }

    State save()
    {
        State bytes;
        clap_ostream_t stream{&bytes, [](const clap_ostream_t* out, const void* src, uint64_t n) -> int64_t {
            auto& dest = *static_cast<State*>(out->ctx);
            auto data = static_cast<const unsigned char*>(src);
            dest.insert(dest.end(), data, data + n);
            return n;
        }};
        if (!state->save(plugin, &stream)) throw std::runtime_error("save failed");
        return bytes;
    }

    void load(const State& bytes)
    {
        struct Reader { const State& data; size_t pos = 0; } reader{bytes};
        clap_istream_t stream{&reader, [](const clap_istream_t* in, void* dest, uint64_t n) -> int64_t {
            auto& r = *static_cast<Reader*>(in->ctx);
            auto count = std::min<size_t>(n, r.data.size() - r.pos);
            std::memcpy(dest, r.data.data() + r.pos, count);
            r.pos += count;
            return count;
        }};
        if (!state->load(plugin, &stream)) throw std::runtime_error("load failed");
        service();
    }

    void activate()
    {
        if (!plugin->activate(plugin, 48000, 1, frames)) throw std::runtime_error("activate failed");
        service();
    }

    float render(int blocks, bool silent)
    {
        if (!plugin->start_processing(plugin)) throw std::runtime_error("start failed");
        Samples left{}, right{};
        float* channels[]{left.data(), right.data()};
        clap_audio_buffer_t audio{channels, nullptr, 2, 0, 0};
        clap_input_events_t empty{nullptr, [](const clap_input_events_t*) { return 0u; },
            [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
        clap_process_t block{};
        block.frames_count = frames;
        block.audio_inputs = block.audio_outputs = &audio;
        block.audio_inputs_count = block.audio_outputs_count = 1;
        block.in_events = &empty;
        block.out_events = &output;
        float result = silent ? 0.0f : 1.0f;
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < frames; ++i)
                left[i] = right[i] = silent ? 0.0f : 0.1f * std::sin(0.13f * (b * frames + i));
            block.steady_time = time;
            time += frames;
            if (plugin->process(plugin, &block) == CLAP_PROCESS_ERROR) throw std::runtime_error("process failed");
            for (auto* ch : channels)
            {
                float peak = 0;
                for (int i = 0; i < frames; ++i)
                {
                    if (!std::isfinite(ch[i])) throw std::runtime_error("non-finite CLAP output");
                    peak = std::max(peak, std::abs(ch[i]));
                }
                result = silent ? std::max(result, peak) : std::min(result, peak);
            }
        }
        plugin->stop_processing(plugin);
        service();
        return result;
    }
};

State tubeState(const clap_plugin_factory_t* factory, double os)
{
    Host source(factory);
    source.set("eq_type", 1.0); // Tube
    source.set("pultec_lf_boost_gain", 0.4);
    source.set("pultec_hf_boost_gain", 0.3);
    source.set("hq_enabled", os);
    return source.save();
}

bool test(const clap_plugin_factory_t* factory, double os)
{
    const auto saved = tubeState(factory, os);
    const auto switched = tubeState(factory, os == 0.0 ? 1.0 : 0.0);

    // No previous block exists when a host loads state after activation.
    // Run this separately from the deterministic stale-buffer check below.
    Host cold(factory);
    cold.activate();
    cold.load(saved);
    const float first = cold.render(1, true);
    float playing = cold.render(40, false);
    cold.plugin->deactivate(cold.plugin);

    Host h(factory);
    h.load(saved);
    h.activate();
    // Check both channels in every block for 427 ms, including the first
    // block and the reported dropout past 100 ms. Dry input peaks at 0.1.
    playing = std::min(playing, h.render(40, false));
    const int latency = static_cast<int>(h.latency->get(h.plugin));
    std::printf("OS %.1f: latency %d notified %d changes %d restarts %d\n",
                os, latency, h.notified, h.changes, h.restarts);
    bool ok = h.changes == 1 && h.notified == latency && h.restarts == 0;

    // Prime the history again before each independent discontinuity.
    h.plugin->reset(h.plugin);
    const float resetPeak = h.render(1, true);
    playing = std::min(playing, h.render(40, false));
    h.plugin->deactivate(h.plugin);
    h.activate();
    const float reactivated = h.render(1, true);
    playing = std::min(playing, h.render(40, false));
    h.plugin->deactivate(h.plugin);
    h.activate();
    h.load(switched); // Restore after activation, before processing any audio.
    const float late = h.render(1, true);
    playing = std::min(playing, h.render(40, false));
    std::printf("minimum block peak %g\n", playing);
    std::printf("silence peaks: cold %g, reset %g, reactivated %g, late restore %g\n",
                first, resetPeak, reactivated, late);
    ok &= playing > 0.11f;
    ok &= first < 1e-6f;
    ok &= resetPeak < 1e-6f;
    ok &= reactivated < 1e-6f;
    ok &= late < 1e-6f;

    // Unchanged reactivations should be quiet. A live limiter edit still
    // needs a restart, then one notification with 1 ms of extra lookahead.
    const int previous = h.restarts;
    h.set("limiter_enabled", 1.0);
    h.plugin->deactivate(h.plugin);
    h.activate();
    std::printf("limiter: restart delta %d, total notifications %d, notified %d\n",
                h.restarts - previous, h.changes, h.notified);
    ok &= h.restarts == previous + 1 && h.changes == 2 && h.notified == latency + 48;
    h.plugin->deactivate(h.plugin);
    return ok;
}
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { std::fprintf(stderr, "%s\n", dlerror()); return 1; }
    auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry"));
    if (!entry || !entry->init(argv[1])) return 1;
    auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory) return 1;
    bool ok = true;
    for (double os : {0.0, 0.5, 1.0})
        ok &= test(factory, os);
    entry->deinit();
    dlclose(lib);
    return ok ? 0 : 1;
}
