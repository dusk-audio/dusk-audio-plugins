// Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
//
// Sessions saved by older TapeMachine 2 builds reopen as they were saved.
//
// 1.0.1 added seven hidden calibration parameters (levelHmfTrim, levelHfTrim, lpQ, progHmfTrim,
// progHfTrim, reproSubBell, progLfTrim) and 1.0.14 four more (playbackTrim, sustainPresence,
// sustainUpperMid, sustainAir). The factory presets set them; at their defaults the plugin plays as
// the builds without them did. A session saved before a parameter existed does not name it, and the
// VST3, CLAP and AU wrappers load the session's saved program before its saved parameters, so the
// parameter used to keep that program's value:
//   * a 1.0.13 CLAP session (saved with program 0 always) or VST3 session (program 0 unless the
//     host's program menu was used) reopened with Big 456 Master's calibration, 0.78 dB quieter,
//     and VST3 showed the host 0 while the DSP played the trim;
//   * an AU session saved on a factory preset from the host's menu took that preset's calibration
//     (Sunbaked Cassette 4.64 dB quieter);
//   * a 1.0.0 session has taken the saved program's hidden trims since 1.0.1: Big 456 Master's
//     (progLfTrim +18 dB among them) in CLAP and in VST3 as above, in AU those of the factory preset
//     it was saved on, if any.
// DAF_PLUGIN_DEFAULT_MISSING_PARAMETERS_ON_RESTORE (DafPluginInfo.h) makes a parameter the session
// does not name take its default instead.
//
// For every factory program, a session as 1.0.13 and as 1.0.0 saved it (the latter with the
// framework's section markers and bypass symbol from before its rename) restores the parameters it
// does not name to their defaults and every other parameter to its saved value, and a 1.0.14 session
// restores all of them. Each session is saved on the program twice:
//   * as the program left it, right after it was picked;
//   * with every value it names moved afterwards (movedValues()), away from the value the program
//     sets (the default for bypass and oversampling, which no program sets) and from the default as
//     well wherever the parameter has a third value. A saved value the restore does not apply stays
//     at the program's, which only these sessions tell apart from the saved one. A switch the program
//     sets away from its default can only move back to the default; the session as the program left
//     it is the one that shows such a switch set to its default as if the session did not name it.
// What is held, per format:
//   * CLAP (Linux and macOS): the values the host reads; a 1.0.13 session, and a 1.0.0 one on
//     program 0, as the program left it plays the same samples as the same state naming the missing
//     parameters at their defaults (with every value moved the plugin is bypassed, where the missing
//     parameters have no say in what it plays);
//   * VST3 (Linux and macOS): the values the plugin saves again and those the host reads, on an
//     instance whose every value was away from its default before;
//   * AU (macOS), with the class info Logic keeps: the values, and a factory preset the host loads,
//     after a 1.0.13 session as the program left it or into a new instance, sets its calibration.
//
//   TapeMachine2SessionRecallTest clap|vst3|au <plugin binary>
//
// Linux and macOS only (dlopen).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <dlfcn.h>

#include "clap/entry.h"
#include "clap/plugin.h"
#include "clap/ext/params.h"
#include "clap/ext/state.h"
#include "clap/factory/plugin-factory.h"

#include "travesty/base.h"
#include "travesty/bstream.h"
#include "travesty/component.h"
#include "travesty/edit_controller.h"
#include "travesty/factory.h"

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#endif

#include "TapeMachineParams.hpp"
#include "TapeMachinePresets.hpp"

namespace
{
int gFailures = 0;

void check(const bool ok, const std::string& what)
{
    if (! ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++gFailures;
    }
}

bool closeTo(const double a, const double b)
{
    return std::fabs(a - b) <= 1.0e-4;
}

// The parameters each release added, which sessions saved before it do not name.
constexpr uint32_t kAddedIn1001[] = { kParamLevelHmfTrim, kParamLevelHfTrim, kParamLpQ, kParamProgHmfTrim,
                                      kParamProgHfTrim, kParamReproSubBell, kParamProgLfTrim };
constexpr uint32_t kAddedIn1014[] = { kParamPlaybackTrim, kParamSustainPresence, kParamSustainUpperMid,
                                      kParamSustainAir };

template <size_t N>
bool among(const uint32_t (&list)[N], const uint32_t index)
{
    return std::find(list, list + N, index) != list + N;
}

// The build that saved a session.
enum class SavedBy { v1_0_0, v1_0_13, v1_0_14 };

const char* label(const SavedBy by)
{
    return by == SavedBy::v1_0_0 ? "1.0.0" : by == SavedBy::v1_0_13 ? "1.0.13" : "1.0.14";
}

// Whether a session saved by `by` names parameter `index`: every parameter but the meters that the
// build had.
bool names(const SavedBy by, const uint32_t index)
{
    if (tmIsOutputParameter(index))
        return false;
    if (by != SavedBy::v1_0_14 && among(kAddedIn1014, index))
        return false;
    if (by == SavedBy::v1_0_0 && among(kAddedIn1001, index))
        return false;
    return true;
}

// The symbol a session saved by `by` names a parameter by: bypass goes by the framework's designation
// symbol, "dpf_bypass" before its rename.
std::string symbol(const SavedBy by, const uint32_t index)
{
    if (index == kParamBypass)
        return by == SavedBy::v1_0_0 ? "dpf_bypass" : "daf_bypass";
    return kTmParams[index].id;
}

// The values factory program `program` gives every parameter: its own for those it sets, the
// defaults for the rest (bypass and the hidden oversampling).
std::vector<float> programValues(const int program)
{
    std::vector<float> values(kParamCount);
    for (uint32_t i = 0; i < kParamCount; ++i)
        values[i] = kTmParams[i].def;
    tmApplyPreset(program, [&values](const uint32_t id, const float value) { values[id] = value; });
    return values;
}

// What a restore of a session saved by `by` with `values` must leave: the saved values, and the
// defaults of the parameters the session does not name.
std::vector<float> restoredValues(const SavedBy by, const std::vector<float>& values)
{
    std::vector<float> restored(values);
    for (uint32_t i = 0; i < kParamCount; ++i)
        if (! tmIsOutputParameter(i) && ! names(by, i))
            restored[i] = kTmParams[i].def;
    return restored;
}

bool anyAddedIn1014NonZero(const std::vector<float>& values)
{
    for (const uint32_t added : kAddedIn1014)
        if (values[added] != 0.0f)
            return true;
    return false;
}

std::string name(const int program)
{
    return std::string(kTmPresets[program].name) + " (program " + std::to_string(program) + ")";
}

// What a session saved on a factory program names: the values the program set, saved right after it
// was picked, or every one of them moved afterwards (movedValues()).
enum class Edit { none, moved };

const char* label(const Edit edit)
{
    return edit == Edit::none ? "as the program left it" : "with every value moved";
}

// A choice or switch moved off `from`: the nearest other value that is not the default either, the
// lower one first; the default when that is the only other value.
float movedChoice(const TmParam& param, const float from)
{
    for (float distance = 1.0f; distance <= param.max - param.min; distance += 1.0f)
        for (const float to : { from - distance, from + distance })
            if (to >= param.min && to <= param.max && to != param.def)
                return to;
    return param.def;
}

// A knob turned off `from`: an eighth of its range towards the far end of the range, or two eighths
// when one would land near the default.
float movedKnob(const TmParam& param, const float from)
{
    const float eighth = (param.max - param.min) / 8.0f;
    const float step = from <= (param.min + param.max) / 2.0f ? eighth : -eighth;
    return std::fabs(from + step - param.def) >= eighth / 2.0f ? from + step : from + 2.0f * step;
}

// The values of a session saved on factory program `program` after every parameter was moved off the
// value the program left it at.
std::vector<float> movedValues(const int program)
{
    const std::vector<float> loaded = programValues(program);
    std::vector<float> moved(loaded);
    for (uint32_t i = 0; i < kParamCount; ++i)
    {
        if (tmIsOutputParameter(i))
            continue;
        const TmParam& param = kTmParams[i];
        moved[i] = param.kind == 'c' || param.kind == 'b' ? movedChoice(param, loaded[i]) : movedKnob(param, loaded[i]);
        check(moved[i] != loaded[i] && moved[i] >= param.min && moved[i] <= param.max,
              name(program) + ": " + param.id + " must move to another value in its range");
    }
    return moved;
}

std::vector<float> savedValues(const int program, const Edit edit)
{
    return edit == Edit::none ? programValues(program) : movedValues(program);
}

std::string what(const SavedBy by, const Edit edit, const int program, const uint32_t index)
{
    return name(program) + ", " + label(by) + " session " + label(edit) + ": " + kTmParams[index].id
         + (names(by, index) ? " must take its saved value" : " must take its default");
}

// A VST3 or CLAP state as the DAF wrappers write one: the program, then the parameters by symbol,
// with the section markers of the build that saved it.
std::string textState(const SavedBy by, const int program, const std::vector<float>& values)
{
    const std::string markers(by == SavedBy::v1_0_0 ? "__dpf_" : "__daf_");
    std::string state;
    const auto token = [&state](const std::string& value) { state += value; state += '\0'; };
    token(markers + "program__");
    token(std::to_string(program));
    token(markers + "parameters_begin__");
    for (uint32_t i = 0; i < kParamCount; ++i)
    {
        if (! names(by, i))
            continue;
        char text[64];
        std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(values[i]));
        token(symbol(by, i));
        token(text);
    }
    token(markers + "parameters_end__");
    state += '\xfe';
    state += '\0';
    return state;
}

// --------------------------------------------------------------------------------------------------------------------
// CLAP

const void* CLAP_ABI hostGetExtension(const clap_host_t*, const char*) { return nullptr; }
void CLAP_ABI hostRequest(const clap_host_t*) {}
const clap_host_t kHost = {
    CLAP_VERSION_INIT, nullptr, "TapeMachine2SessionRecallTest", "Dusk Audio", "https://dusk-audio.github.io/", "1.0.0",
    hostGetExtension, hostRequest, hostRequest, hostRequest
};

struct ClapLibrary {
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;
    const char* id = nullptr;

    bool open(const char* const path)
    {
        void* const handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr)
            return false;
        entry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
        if (entry == nullptr || ! entry->init(path))
            return false;
        factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        if (factory == nullptr || factory->get_plugin_count(factory) != 1)
            return false;
        id = factory->get_plugin_descriptor(factory, 0)->id;
        return true;
    }
};

struct ClapReadStream {
    const std::string& data;
    size_t offset = 0;
    clap_istream_t stream;

    explicit ClapReadStream(const std::string& state)
        : data(state)
    {
        stream.ctx = this;
        stream.read = [](const clap_istream_t* const s, void* const buffer, const uint64_t size) -> int64_t {
            ClapReadStream* const self = static_cast<ClapReadStream*>(s->ctx);
            const size_t count = std::min<size_t>(size, self->data.size() - self->offset);
            std::memcpy(buffer, self->data.data() + self->offset, count);
            self->offset += count;
            return static_cast<int64_t>(count);
        };
    }
};

struct ClapInstance {
    const clap_plugin_t* plugin = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    bool active = false;

    ~ClapInstance()
    {
        if (plugin == nullptr)
            return;
        if (active)
        {
            plugin->stop_processing(plugin);
            plugin->deactivate(plugin);
        }
        plugin->destroy(plugin);
    }

    // creates the plugin and loads `saved` into it, as a host opening a session does
    bool open(const ClapLibrary& library, const std::string& saved)
    {
        plugin = library.factory->create_plugin(library.factory, &kHost, library.id);
        if (plugin == nullptr || ! plugin->init(plugin))
            return false;
        params = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
        if (params == nullptr || state == nullptr)
            return false;
        ClapReadStream stream(saved);
        return state->load(plugin, &stream.stream);
    }

    // what the host reads, or NAN if it cannot
    float value(const uint32_t index)
    {
        double value = 0.0;
        return params->get_value(plugin, index, &value) ? static_cast<float>(value) : NAN;
    }

    // Two seconds of a stereo test signal (a slow sweep with a quieter detuned partner) through the
    // plugin, activated after the state was loaded as when a host opens a session.
    std::vector<float> render()
    {
        constexpr double kRate = 48000.0;
        constexpr uint32_t kBlock = 512;
        constexpr uint32_t kBlocks = 188; // ~2 s
        std::vector<float> out;
        if (! plugin->activate(plugin, kRate, 1, kBlock) || ! plugin->start_processing(plugin))
            return out;
        active = true;

        float inL[kBlock], inR[kBlock], outL[kBlock], outR[kBlock];
        float* ins[2] = { inL, inR };
        float* outs[2] = { outL, outR };
        clap_audio_buffer_t input = {}, output = {};
        input.data32 = ins;
        input.channel_count = 2;
        output.data32 = outs;
        output.channel_count = 2;
        clap_input_events_t inEvents = {};
        inEvents.size = [](const clap_input_events_t*) -> uint32_t { return 0; };
        inEvents.get = [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; };
        clap_output_events_t outEvents = {};
        outEvents.try_push = [](const clap_output_events_t*, const clap_event_header_t*) { return true; };

        double phaseL = 0.0, phaseR = 0.0;
        for (uint32_t b = 0; b < kBlocks; ++b)
        {
            for (uint32_t i = 0; i < kBlock; ++i)
            {
                const double t = (b * kBlock + i) / kRate;
                const double freq = 40.0 * std::pow(200.0, t / 2.0); // 40 Hz to 8 kHz over 2 s
                phaseL += 2.0 * M_PI * freq / kRate;
                phaseR += 2.0 * M_PI * freq * 1.01 / kRate;
                inL[i] = static_cast<float>(0.35 * std::sin(phaseL));
                inR[i] = static_cast<float>(0.25 * std::sin(phaseR));
            }
            clap_process_t process = {};
            process.steady_time = static_cast<int64_t>(b) * kBlock;
            process.frames_count = kBlock;
            process.audio_inputs = &input;
            process.audio_outputs = &output;
            process.audio_inputs_count = 1;
            process.audio_outputs_count = 1;
            process.in_events = &inEvents;
            process.out_events = &outEvents;
            if (plugin->process(plugin, &process) == CLAP_PROCESS_ERROR)
                return {};
            out.insert(out.end(), outL, outL + kBlock);
            out.insert(out.end(), outR, outR + kBlock);
        }
        return out;
    }
};

int runClap(const char* const path)
{
    ClapLibrary library;
    if (! library.open(path))
    {
        std::fprintf(stderr, "FAIL: could not load the CLAP at %s\n", path);
        return 1;
    }

    int programsWithCalibration = 0;
    for (int program = 0; program < kNumTmPresets; ++program)
    {
        programsWithCalibration += anyAddedIn1014NonZero(programValues(program)) ? 1 : 0;

        for (const Edit edit : { Edit::none, Edit::moved })
        {
            const std::vector<float> values = savedValues(program, edit);
            for (const SavedBy by : { SavedBy::v1_0_13, SavedBy::v1_0_0, SavedBy::v1_0_14 })
            {
                const std::vector<float> expected = restoredValues(by, values);
                ClapInstance session;
                if (! session.open(library, textState(by, program, values)))
                {
                    check(false, name(program) + ": a " + label(by) + " state " + label(edit) + " must load");
                    continue;
                }
                for (uint32_t i = 0; i < kParamCount; ++i)
                    if (! tmIsOutputParameter(i))
                        check(session.value(i) == expected[i], what(by, edit, program, i));

                // the missing parameters at their defaults play as the same state naming them so; as the
                // program left it only, since with every value moved the plugin is bypassed, where the
                // missing parameters have no say in what it plays
                if (edit == Edit::none && (by == SavedBy::v1_0_13 || (by == SavedBy::v1_0_0 && program == 0)))
                {
                    ClapInstance named;
                    if (! named.open(library, textState(SavedBy::v1_0_14, program, expected)))
                    {
                        check(false, name(program) + ": a state naming every parameter must load");
                        continue;
                    }
                    const std::vector<float> a = session.render(), b = named.render();
                    check(! a.empty() && a == b,
                          name(program) + ", " + label(by) + " session " + label(edit)
                              + ": must play as the same state naming the missing parameters at their defaults");
                }
            }
        }
    }

    // the calibration under test is really there: most programs set some of it
    check(programsWithCalibration >= kNumTmPresets / 2, "most factory programs must set the 1.0.14 calibration");

    library.entry->deinit();
    if (gFailures == 0)
        std::printf("TapeMachine 2 CLAP session recall: %d programs passed\n", kNumTmPresets);
    return gFailures == 0 ? 0 : 1;
}

// --------------------------------------------------------------------------------------------------------------------
// VST3

uint32_t V3_API vst3Ref(void*) { return 1; }

// A host stream: read() hands out `data`, write() appends to it.
struct HostStream : v3_bstream_cpp {
    std::string data;
    size_t offset = 0;
    HostStream* const selfptr = this;
    v3_bstream** handle() { return (v3_bstream**) &selfptr; }

    HostStream(const HostStream&) = delete;
    HostStream& operator=(const HostStream&) = delete;

    explicit HostStream(const std::string& contents = std::string())
        : data(contents)
    {
        query_interface = queryInterface;
        ref = vst3Ref;
        unref = vst3Ref;
        stream.read = read;
        stream.write = write;
        stream.seek = seek;
        stream.tell = tell;
    }

    static HostStream* self(void* const handle) { return *static_cast<HostStream**>(handle); }

    static v3_result V3_API queryInterface(void* const handle, const v3_tuid iid, void** const obj)
    {
        if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_bstream_iid))
        {
            *obj = handle;
            return V3_OK;
        }
        *obj = nullptr;
        return V3_NO_INTERFACE;
    }

    static v3_result V3_API read(void* const handle, void* const buffer, const int32_t size, int32_t* const done)
    {
        HostStream* const s = self(handle);
        const size_t count = std::min<size_t>(static_cast<size_t>(std::max<int32_t>(size, 0)), s->data.size() - s->offset);
        std::memcpy(buffer, s->data.data() + s->offset, count);
        s->offset += count;
        if (done != nullptr)
            *done = static_cast<int32_t>(count);
        return V3_OK;
    }

    static v3_result V3_API write(void* const handle, void* const buffer, const int32_t size, int32_t* const done)
    {
        if (size > 0)
            self(handle)->data.append(static_cast<const char*>(buffer), static_cast<size_t>(size));
        if (done != nullptr)
            *done = size;
        return V3_OK;
    }

    static v3_result V3_API seek(void*, int64_t, int32_t, int64_t*) { return V3_NOT_IMPLEMENTED; }
    static v3_result V3_API tell(void*, int64_t*) { return V3_NOT_IMPLEMENTED; }
};

struct Vst3Module {
    v3_plugin_factory** factory = nullptr;
    v3_tuid componentCid = {};
    bool (*moduleExit)() = nullptr;

    bool open(const char* const path)
    {
        void* const lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr)
            return false;
       #if defined(__APPLE__)
        bool (*moduleEntry)(void*) = (bool (*)(void*)) dlsym(lib, "bundleEntry");
        moduleExit = (bool (*)()) dlsym(lib, "bundleExit");
       #else
        bool (*moduleEntry)(void*) = (bool (*)(void*)) dlsym(lib, "ModuleEntry");
        moduleExit = (bool (*)()) dlsym(lib, "ModuleExit");
       #endif
        const void* (*getFactory)() = (const void* (*)()) dlsym(lib, "GetPluginFactory");
        if (getFactory == nullptr || (moduleEntry != nullptr && ! moduleEntry(lib)))
            return false;
        factory = (v3_plugin_factory**) getFactory();
        if (factory == nullptr)
            return false;
        for (int32_t i = 0, n = v3_cpp_obj(factory)->num_classes(factory); i < n; ++i)
        {
            v3_class_info info = {};
            if (v3_cpp_obj(factory)->get_class_info(factory, i, &info) == V3_OK
                && std::strcmp(info.category, "Audio Module Class") == 0)
            {
                std::memcpy(componentCid, info.class_id, sizeof(v3_tuid));
                return true;
            }
        }
        return false;
    }
};

struct Vst3Instance {
    v3_component** component = nullptr;
    v3_edit_controller** controller = nullptr;
    std::map<std::string, v3_param_id> idByTitle;

    ~Vst3Instance()
    {
        if (controller != nullptr)
            v3_cpp_obj_unref(controller);
        if (component != nullptr)
        {
            v3_cpp_obj_terminate(component);
            v3_cpp_obj_unref(component);
        }
    }

    bool create(const Vst3Module& module)
    {
        if (v3_cpp_obj(module.factory)->create_instance(module.factory, module.componentCid, v3_component_iid,
                                                         (void**) &component) != V3_OK
            || component == nullptr || v3_cpp_obj_initialize(component, nullptr) != V3_OK
            || v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller) != V3_OK
            || controller == nullptr)
            return false;
        for (int32_t i = 0, n = v3_cpp_obj(controller)->get_parameter_count(controller); i < n; ++i)
        {
            v3_param_info info = {};
            if (v3_cpp_obj(controller)->get_parameter_info(controller, i, &info) != V3_OK)
                return false;
            std::string title;
            for (int c = 0; c < 128 && info.title[c] != 0; ++c)
                title.push_back(static_cast<char>(info.title[c]));
            idByTitle[title] = info.param_id;
        }
        return true;
    }

    bool load(const std::string& saved)
    {
        HostStream stream(saved);
        return v3_cpp_obj(component)->set_state(component, stream.handle()) == V3_OK;
    }

    // what the plugin holds, from the state it saves now, by symbol
    std::map<std::string, float> saved()
    {
        std::map<std::string, float> values;
        HostStream stream;
        if (v3_cpp_obj(component)->get_state(component, stream.handle()) != V3_OK)
            return values;
        std::vector<std::string> tokens;
        for (size_t start = 0; start < stream.data.size();)
        {
            const size_t end = stream.data.find('\0', start);
            tokens.push_back(stream.data.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        bool inParameters = false;
        for (size_t t = 0; t + 1 < tokens.size(); ++t)
        {
            if (tokens[t] == "__daf_parameters_begin__") { inParameters = true; continue; }
            if (tokens[t] == "__daf_parameters_end__") break;
            if (inParameters)
            {
                values[tokens[t]] = std::strtof(tokens[t + 1].c_str(), nullptr);
                ++t;
            }
        }
        return values;
    }

    // the plain value the edit controller reports to the host, or NAN
    double hostValue(const uint32_t index)
    {
        const auto it = idByTitle.find(kTmParams[index].name);
        if (it == idByTitle.end())
            return NAN;
        const double normalized = v3_cpp_obj(controller)->get_parameter_normalised(controller, it->second);
        return v3_cpp_obj(controller)->normalised_parameter_to_plain(controller, it->second, normalized);
    }
};

int runVst3(const char* const path)
{
    Vst3Module module;
    if (! module.open(path))
    {
        std::fprintf(stderr, "FAIL: could not load the VST3 at %s\n", path);
        return 1;
    }

    // A 1.0.14 state with every parameter away from its default (at the end of its range the default
    // is not at), loaded before each restore so that the host's copy of every value starts away from
    // the default the restore must leave.
    std::vector<float> offDefaults(kParamCount);
    for (uint32_t i = 0; i < kParamCount; ++i)
        offDefaults[i] = kTmParams[i].def != kTmParams[i].max ? kTmParams[i].max : kTmParams[i].min;
    const std::string beforeState = textState(SavedBy::v1_0_14, 0, offDefaults);

    for (int program = 0; program < kNumTmPresets; ++program)
    {
        for (const Edit edit : { Edit::none, Edit::moved })
        {
            const std::vector<float> values = savedValues(program, edit);
            for (const SavedBy by : { SavedBy::v1_0_13, SavedBy::v1_0_0, SavedBy::v1_0_14 })
            {
                const std::vector<float> expected = restoredValues(by, values);
                Vst3Instance session;
                if (! session.create(module) || ! session.load(beforeState)
                    || ! session.load(textState(by, program, values)))
                {
                    check(false, name(program) + ": a " + label(by) + " state " + label(edit) + " must load");
                    continue;
                }
                const std::map<std::string, float> plugin = session.saved();
                for (uint32_t i = 0; i < kParamCount; ++i)
                {
                    if (tmIsOutputParameter(i))
                        continue;
                    const auto it = plugin.find(symbol(SavedBy::v1_0_14, i));
                    check(it != plugin.end() && closeTo(it->second, expected[i]),
                          what(by, edit, program, i) + " in the plugin");
                    if (i != kParamBypass)
                        check(closeTo(session.hostValue(i), expected[i]),
                              what(by, edit, program, i) + " in what the host reads");
                }
            }
        }
    }

    if (module.moduleExit != nullptr)
        module.moduleExit();
    if (gFailures == 0)
        std::printf("TapeMachine 2 VST3 session recall: %d programs passed\n", kNumTmPresets);
    return gFailures == 0 ? 0 : 1;
}

// --------------------------------------------------------------------------------------------------------------------
// AU

#if defined(__APPLE__)
struct AuUnit {
    AudioUnit unit = nullptr;

    explicit AuUnit(AudioComponent component)
    {
        if (AudioComponentInstanceNew(component, &unit) != noErr)
            unit = nullptr;
    }
    ~AuUnit()
    {
        if (unit != nullptr)
            AudioComponentInstanceDispose(unit);
    }

    float value(const uint32_t index)
    {
        AudioUnitParameterValue value = 0.0f;
        return AudioUnitGetParameter(unit, index, kAudioUnitScope_Global, 0, &value) == noErr ? value : NAN;
    }

    // The class info as the DAF AU wrapper of the build that saved it writes it, which is what Logic
    // keeps in a session.
    bool load(const SavedBy by, const SInt32 program, const std::vector<float>& values)
    {
        if (unit == nullptr)
            return false;
        CFMutableDictionaryRef data = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                &kCFTypeDictionaryValueCallBacks);
        CFNumberRef programRef = CFNumberCreate(nullptr, kCFNumberSInt32Type, &program);
        CFDictionarySetValue(data, CFSTR("program"), programRef);
        CFRelease(programRef);
        CFMutableArrayRef paramsRef = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
        for (uint32_t i = 0; i < kParamCount; ++i)
        {
            if (! names(by, i))
                continue;
            CFStringRef keyRef = CFStringCreateWithCString(nullptr, symbol(by, i).c_str(), kCFStringEncodingASCII);
            CFNumberRef valueRef = CFNumberCreate(nullptr, kCFNumberFloat32Type, &values[i]);
            CFDictionaryRef entry = CFDictionaryCreate(nullptr, reinterpret_cast<const void**>(&keyRef),
                                                       reinterpret_cast<const void**>(&valueRef), 1,
                                                       &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
            CFArrayAppendValue(paramsRef, entry);
            CFRelease(entry);
            CFRelease(keyRef);
            CFRelease(valueRef);
        }
        CFDictionarySetValue(data, CFSTR("params"), paramsRef);
        CFRelease(paramsRef);
        CFMutableDictionaryRef classInfo = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                     &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(classInfo, CFSTR(kAUPresetDataKey), data);
        CFRelease(data);
        const OSStatus status = AudioUnitSetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0,
                                                     &classInfo, sizeof(classInfo));
        CFRelease(classInfo);
        return status == noErr;
    }

    // a factory preset from the host's menu
    bool pickFactoryPreset(const SInt32 number)
    {
        if (unit == nullptr)
            return false;
        AUPreset preset = { number, nullptr };
        return AudioUnitSetProperty(unit, kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0,
                                    &preset, sizeof(preset)) == noErr;
    }
};

int runAu(const char* const path)
{
    void* const handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    using Factory = void* (*)(const AudioComponentDescription*);
    const Factory factory = handle != nullptr ? reinterpret_cast<Factory>(dlsym(handle, "PluginAUFactory")) : nullptr;
    if (factory == nullptr)
    {
        std::fprintf(stderr, "FAIL: could not load the AU at %s\n", path);
        return 1;
    }
    static Factory sFactory = factory;
    AudioComponentDescription description = { 'aufx', 'DsTM', 'Dusk', 0, 0 };
    AudioComponent component = AudioComponentRegister(
        &description, CFSTR("Dusk Audio: TapeMachine 2 (session recall test)"), 0x10000,
        [](const AudioComponentDescription* desc) -> AudioComponentPlugInInterface* {
            return static_cast<AudioComponentPlugInInterface*>(sFactory(desc));
        });
    if (component == nullptr)
    {
        std::fprintf(stderr, "FAIL: could not register the AU\n");
        return 1;
    }

    for (int program = 0; program < kNumTmPresets; ++program)
    {
        // saved on this factory preset from the host's menu
        for (const Edit edit : { Edit::none, Edit::moved })
        {
            const std::vector<float> values = savedValues(program, edit);
            for (const SavedBy by : { SavedBy::v1_0_13, SavedBy::v1_0_0, SavedBy::v1_0_14 })
            {
                const std::vector<float> expected = restoredValues(by, values);
                AuUnit session(component);
                if (! session.load(by, program, values))
                {
                    check(false, name(program) + ": a " + label(by) + " AU class info " + label(edit) + " must load");
                    continue;
                }
                for (uint32_t i = 0; i < kParamCount; ++i)
                    if (! tmIsOutputParameter(i))
                        check(session.value(i) == expected[i], what(by, edit, program, i));

                // the host then picks another factory preset: its calibration applies
                if (edit == Edit::none && by == SavedBy::v1_0_13)
                {
                    const int next = (program + 1) % kNumTmPresets;
                    const std::vector<float> nextValues = programValues(next);
                    check(session.pickFactoryPreset(next), name(next) + ": a factory preset must load after a restore");
                    for (uint32_t i = 0; i < kParamCount; ++i)
                        if (! tmIsOutputParameter(i))
                            check(session.value(i) == nextValues[i],
                                  name(next) + ": " + kTmParams[i].id
                                      + " must take the factory preset's value when the host loads it after a restore");
                }
            }
        }

        // a factory preset the host loads into a new instance
        const std::vector<float> values = programValues(program);
        AuUnit fresh(component);
        if (! fresh.pickFactoryPreset(program))
        {
            check(false, name(program) + ": a factory preset must load");
            continue;
        }
        for (uint32_t i = 0; i < kParamCount; ++i)
            if (! tmIsOutputParameter(i))
                check(fresh.value(i) == values[i], name(program) + ": " + kTmParams[i].id
                                                       + " must take the factory preset's value");
    }

    if (gFailures == 0)
        std::printf("TapeMachine 2 AU session recall: %d programs passed\n", kNumTmPresets);
    return gFailures == 0 ? 0 : 1;
}
#endif
} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "clap") == 0)
        return runClap(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "vst3") == 0)
        return runVst3(argv[2]);
#if defined(__APPLE__)
    if (argc == 3 && std::strcmp(argv[1], "au") == 0)
        return runAu(argv[2]);
#endif
    std::fprintf(stderr, "usage: %s clap|vst3|au <plugin binary>\n", argv[0]);
    return 2;
}
