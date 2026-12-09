#pragma once

// Included after the pinned adapter's definition, in the Multi-Comp CLAP target only.
#include "MultiCompActivationLatency.h"

class MultiCompClapWrapper final : public ClapJuceWrapper
{
public:
    using ClapJuceWrapper::ClapJuceWrapper;

    bool init() noexcept override
    {
        timing = dynamic_cast<MultiCompActivationLatency*>(processor.get());
        if (!timing)
            return false;
        timing->useActivationLatency();
        return ClapJuceWrapper::init();
    }

    bool activate(double rate, uint32_t minFrames, uint32_t maxFrames) noexcept override
    {
        const int previous = timing->activationLatencySamples();
        if (!ClapJuceWrapper::activate(rate, minFrames, maxFrames))
            return false;
        restartRequested = false;
        if (timing->activationLatencySamples() != previous && _host.canUseLatency())
            _host.latencyChanged();
        return true;
    }

    uint32_t latencyGet() const noexcept override
    {
        return static_cast<uint32_t>(timing->activationLatencySamples());
    }

    clap_process_status process(const clap_process* block) noexcept override
    {
        const auto status = ClapJuceWrapper::process(block);
        checkLatency();
        return status;
    }

    void paramsFlush(const clap_input_events* in, const clap_output_events* out) noexcept override
    {
        ClapJuceWrapper::paramsFlush(in, out);
        if (isActive())
            checkLatency();
    }

private:
    // process and active params.flush cannot run concurrently. request_restart
    // is thread-safe and works in a headless host without a GUI timer.
    void checkLatency() noexcept
    {
        if (!restartRequested && timing->requestedLatencySamples() != timing->activationLatencySamples())
        {
            restartRequested = true;
            _host.requestRestart();
        }
    }

    MultiCompActivationLatency* timing = nullptr;
    bool restartRequested = false;
};
