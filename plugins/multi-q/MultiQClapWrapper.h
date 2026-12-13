#pragma once

// Included after ClapJuceWrapper in the Multi-Q CLAP target only.
class MultiQClapWrapper final : public ClapJuceWrapper
{
public:
    using ClapJuceWrapper::ClapJuceWrapper;

    void audioProcessorChanged(juce::AudioProcessor* proc, const ChangeDetails& details) override
    {
        // An inactive state load and prepareToPlay can both set JUCE latency.
        // Neither needs a restart. Keep the normal path for live limiter edits.
        ClapJuceWrapper::audioProcessorChanged(proc, details.latencyChanged && !isActive()
            ? details.withLatencyChanged(false) : details);
    }

    bool activate(double rate, uint32_t minFrames, uint32_t maxFrames) noexcept override
    {
        // The upstream callback runs before prepareToPlay. Report only after
        // the FIR and any restored limiter lookahead have their final lengths.
        callLatencyChangeOnNextActivate = false;
        if (!ClapJuceWrapper::activate(rate, minFrames, maxFrames))
            return false;

        const auto latency = latencyGet();
        if (latency != lastLatency && _host.canUseLatency())
            _host.latencyChanged();
        lastLatency = latency;
        return true;
    }

private:
    uint32_t lastLatency = 0;
};
