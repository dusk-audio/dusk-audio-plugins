// Issue #458. Exercise the shipping binary through CLAP, with no editor or host
// timer. A host may query latency in changed() and defer request_restart().
#include <clap/clap.h>
#include <dlfcn.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace
{
constexpr int blockSize = 128;

struct Host
{
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_latency_t* latency = nullptr;
    const clap_plugin_params_t* params = nullptr;
    bool activating = false, callbackRequested = false;
    int changes = 0, restarts = 0, notifiedLatency = -1, failures = 0;
    int64_t steadyTime = 0;

    static Host& self(const clap_host_t* h) { return *static_cast<Host*>(h->host_data); }

    void check(bool passed, const char* message)
    {
        if (!passed)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            ++failures;
        }
    }

    static void changed(const clap_host_t* h)
    {
        auto& host = self(h);
        host.check(host.activating, "latency.changed outside activation");
        ++host.changes;
        if (host.activating)
            host.notifiedLatency = static_cast<int>(host.latency->get(host.plugin));
    }

    clap_host_t api{CLAP_VERSION, this, "Multi-Comp PDC test", "Dusk Audio", "", "1",
        [](const clap_host_t*, const char* id) -> const void* {
            static const clap_host_latency_t ext{changed};
            return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &ext : nullptr;
        },
        [](const clap_host_t* h) { ++self(h).restarts; },
        [](const clap_host_t*) {},
        [](const clap_host_t* h) { self(h).callbackRequested = true; }};

    void serviceCallback()
    {
        if (callbackRequested)
        {
            callbackRequested = false;
            plugin->on_main_thread(plugin);
        }
    }

    int reported() const { return static_cast<int>(latency->get(plugin)); }

    void activate(double rate, int expected, bool shouldNotify)
    {
        int oldChanges = changes;
        int oldRestarts = restarts;
        activating = true;
        if (!plugin->activate(plugin, rate, 1, blockSize))
            throw std::runtime_error("activation failed");
        activating = false;
        serviceCallback();
        std::printf("activate %.0f Hz: latency %d, changed %d, callback read %d, restarts %d\n",
                    rate, reported(), changes - oldChanges, notifiedLatency, restarts - oldRestarts);
        check(restarts == oldRestarts, "activation requested another restart");
        check(changes == oldChanges + int(shouldNotify), "wrong number of activation notifications");
        check(reported() == expected, "wrong latency after activation");
        if (shouldNotify)
            check(notifiedLatency == expected, "latency callback observed the previous delay");
    }

    // IDs of this CLAP are the 31-based hashes of the shipping parameter keys.
    // The two lookaheads have the same display name.
    void set(const char* key, double normalized, bool duringProcess = false)
    {
        clap_event_param_value_t event{};
        event.header = {sizeof(event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        for (auto c = key; *c; ++c)
            event.param_id = event.param_id * 31u + static_cast<unsigned char>(*c);
        event.note_id = event.port_index = event.channel = event.key = -1;
        event.value = normalized;
        clap_input_events_t input{&event, [](const clap_input_events_t*) { return 1u; },
            [](const clap_input_events_t* list, uint32_t) -> const clap_event_header_t* {
                return &static_cast<const clap_event_param_value_t*>(list->ctx)->header;
            }};
        if (duringProcess)
            impulsePeak(&input);
        else
            params->flush(plugin, &input, &output);
        double value = 0;
        check(params->get_value(plugin, event.param_id, &value) && std::abs(value - normalized) < 1e-5,
              "parameter change was not accepted");
        serviceCallback();
    }

    clap_output_events_t output{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};

    double impulsePeak(const clap_input_events_t* firstBlockEvents = nullptr)
    {
        std::array<float, blockSize> left{}, right{};
        float* channels[]{left.data(), right.data()};
        clap_audio_buffer_t audio{channels, nullptr, 2, 0, 0};
        clap_input_events_t empty{nullptr, [](const clap_input_events_t*) { return 0u; },
            [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
        clap_process_t block{};
        block.frames_count = blockSize;
        block.audio_inputs = block.audio_outputs = &audio;
        block.audio_inputs_count = block.audio_outputs_count = 1;
        block.out_events = &output;
        float peak = 0;
        int position = -1;
        float next = 0;
        if (!plugin->start_processing(plugin))
            throw std::runtime_error("start_processing failed");
        for (int frame = -4096; frame < 4096; frame += blockSize)
        {
            left.fill(0);
            right.fill(0);
            if (frame == 0)
                left[0] = right[0] = 0.05f;
            block.in_events = frame == -4096 && firstBlockEvents ? firstBlockEvents : &empty;
            block.steady_time = steadyTime;
            steadyTime += blockSize;
            check(plugin->process(plugin, &block) != CLAP_PROCESS_ERROR, "process failed");
            if (frame >= 0)
                for (int i = 0; i < blockSize; ++i)
                {
                    const float magnitude = std::abs(left[i]);
                    if (frame + i == position + 1)
                        next = magnitude;
                    // A symmetric FIR centered between samples has two equal peaks.
                    if (magnitude > peak + 1e-7f)
                    {
                        position = frame + i;
                        peak = magnitude;
                        next = 0;
                    }
                }
        }
        plugin->stop_processing(plugin);
        serviceCallback();
        check(peak > 0.001f, "impulse missing");
        return std::abs(peak - next) < 1e-7f ? position + 0.5 : position;
    }
};

void test(Host& h)
{
    // Measure the oversampling contribution from the wet audio independently.
    h.activating = true;
    if (!h.plugin->activate(h.plugin, 96000, 1, blockSize))
        throw std::runtime_error("initial activation failed");
    h.activating = false;
    h.serviceCallback();
    const int fir = static_cast<int>(std::lround(h.impulsePeak()));
    h.check(fir > 0 && h.reported() == fir && h.notifiedLatency == fir, "initial FIR delay missing");
    h.check(h.restarts == 0, "first activation requested a restart");
    std::printf("default: FIR impulse %d, host notified %d\n", fir, h.notifiedLatency);

    h.plugin->deactivate(h.plugin);
    h.set("mode", 1.0); // Multiband has no bulk crossover delay.
    h.activate(96000, 0, true);
    const double crossoverPeak = h.impulsePeak();
    h.check(crossoverPeak >= 0 && crossoverPeak < 8, "unexpected crossover impulse");
    const int previous = h.restarts;
    h.set("global_lookahead", 0.5, true);
    h.plugin->reset(h.plugin);  // Host reset preserves the timing of the active period.
    const double held = h.impulsePeak();
    std::printf("pending 5 ms: reported %d, impulse shift %+.1f, restart requests %d\n",
                h.reported(), held - crossoverPeak, h.restarts - previous);
    h.check(h.restarts == previous + 1, "active lookahead change did not request exactly one restart");
    h.check(h.reported() == 0 && held == crossoverPeak, "audio or PDC moved before reactivation");
    h.plugin->deactivate(h.plugin);
    h.activate(96000, 480, true);
    const double shifted = h.impulsePeak() - crossoverPeak;
    std::printf("Multiband 5 ms: reported %d, impulse shift %+.1f\n", h.reported(), shifted);
    h.check(shifted == 480, "Multiband wet delay does not match 5 ms");

    const int beforeDigital = h.restarts;
    h.set("mode", 6.0 / 7); // Digital
    h.set("digital_lookahead", 0.3);
    h.check(h.restarts == beforeDigital + 1, "active params.flush did not coalesce restart requests");
    h.plugin->deactivate(h.plugin);
    h.activate(96000, fir + 768, true);
    for (double os : {0.0, 0.5, 1.0})
    {
        h.set("oversampling", os);
        const double peak = h.impulsePeak();
        std::printf("Digital OS %.1f: reported %d, impulse %.1f\n", os, h.reported(), peak);
        // CLAP reports whole samples. The 4x linear-phase FIR centers between two.
        h.check(std::lround(peak) == fir + 768, "Digital wet impulse differs from PDC");
    }
    h.set("mix", 0);
    const double dry = h.impulsePeak();
    std::printf("Digital dry: reported %d, impulse %.1f\n", h.reported(), dry);
    h.check(std::lround(dry) == fir + 768, "parallel dry signal differs from PDC");
    h.set("bypass", 1);
    h.check(h.impulsePeak() == fir + 768, "bypassed signal differs from PDC");
    h.check(h.restarts == beforeDigital + 1, "oversampling, mix or bypass caused a redundant restart");
    h.plugin->deactivate(h.plugin);
    h.activate(48000, fir + 384, true);
    h.check(h.impulsePeak() == fir + 384, "sample-rate change left bypass at its old delay");
    h.plugin->deactivate(h.plugin);
    h.activate(48000, fir + 384, false);
    const int beforeBypassedEdit = h.restarts;
    h.set("mode", 1);
    h.set("global_lookahead", 0);
    h.check(h.impulsePeak() == fir + 384 && h.restarts == beforeBypassedEdit + 1,
            "changing mode and lookahead in bypass lost the restart or moved the dry signal");
    h.plugin->deactivate(h.plugin);
    h.activate(48000, 0, true);
    h.check(h.impulsePeak() == 0, "return to zero left bypass delayed");
    h.plugin->deactivate(h.plugin);

    // With oversampling off the wet impulse exposes even a one-sample error
    // at the end of either lookahead ring.
    h.set("mode", 6.0 / 7);
    h.set("oversampling", 0);
    h.set("global_lookahead", 1);
    h.set("digital_lookahead", 1);
    h.set("bypass", 0);
    h.set("mix", 1);
    h.activate(96000, fir + 1920, true);
    h.check(h.impulsePeak() == fir + 1920, "maximum wet lookaheads differ from PDC");
    h.set("global_sidechain_listen", 1);
    h.plugin->deactivate(h.plugin);
    h.activate(96000, 0, true);
    h.check(h.impulsePeak() < 4, "sidechain Listen retained the wet delay");
    h.plugin->deactivate(h.plugin);
}
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { std::fprintf(stderr, "%s\n", dlerror()); return 1; }
    const auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry"));
    if (!entry || !entry->init(argv[1])) return 1;
    Host h;
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    h.plugin = factory ? factory->create_plugin(factory, &h.api, "com.dusk-audio.multi-comp") : nullptr;
    if (!h.plugin || !h.plugin->init(h.plugin)) return 1;
    h.latency = static_cast<const clap_plugin_latency_t*>(h.plugin->get_extension(h.plugin, CLAP_EXT_LATENCY));
    h.params = static_cast<const clap_plugin_params_t*>(h.plugin->get_extension(h.plugin, CLAP_EXT_PARAMS));
    if (!h.latency || !h.params) return 1;
    test(h);
    h.plugin->destroy(h.plugin);
    entry->deinit();
    dlclose(lib);
    return h.failures ? 1 : 0;
}
